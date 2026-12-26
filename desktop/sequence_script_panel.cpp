#include "sequence_script_panel.h"
#include "catalog.h"
#include "tool_icon_registry.h"
#include "preview_pixels.h"
#include <QtWidgets>
#include <QtConcurrentRun>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>

namespace {
struct Sample {
    QSize size;
    int count=0;
    QImage image;
    std::array<int,96> luminance{},brightest{};
    QVector<float> sortedPeaks;
    struct Level {float value;int atLeast;};
    QVector<Level> sensorPeaks;
    bool deferredMeter=false;
    QString error;

    qsizetype saturated(double cutoff) const{
        if(sensorPeaks.isEmpty())
            return sortedPeaks.cend()-std::lower_bound(sortedPeaks.cbegin(),sortedPeaks.cend(),cutoff);
        const auto it=std::lower_bound(sensorPeaks.cbegin(),sensorPeaks.cend(),cutoff,
            [](const Level& level,double limit){return level.value<limit;});
        return it==sensorPeaks.cend()?0:it->atLeast;
    }
};

int histogramBin(float value){return std::isfinite(value)?int(qBound(0.f,value,1.f)*95):0;}

// Count large SER frames strip by strip, without sorting millions of floats.
// Use the reader's raw CFA values and its exact float scale at threshold ties.
void measureSensor(Sample& result,const sms::SerReader& sequence,uint32_t index,const std::atomic_bool& cancel){
    const auto& info=sequence.info;
    const int range=info.bits<=8?255:(1<<info.bits)-1;
    const float scale=1.f/range;
    auto& levels=result.sensorPeaks;
    levels.resize(info.bits<=8?256:65536);
    for(int i=0;i<levels.size();++i)levels[i]={i*scale,0};
    const int rows=std::max(1,262144/info.w);
    for(int y=0;y<info.h;y+=rows){
        if(cancel.load())return;
        const auto tile=sequence.frame(index,-1,true,false,{0,y,info.w,std::min(rows,info.h-y)});
        const auto gray=tile.c==1?sms::Image{}:sms::gray(tile);
        const auto& lum=tile.c==1?tile.p:gray.p;
        for(size_t i=0;i<lum.size();++i){
            const auto* p=tile.p.data()+i*tile.c;
            const float peak=tile.c==1?p[0]:std::max({p[0],p[1],p[2]});
            ++result.luminance[histogramBin(lum[i])];
            ++result.brightest[histogramBin(peak)];
            // All possible 8/16-bit codes round-trip through the float scale.
            ++levels[int(peak*range+.5f)].atLeast;
        }
    }
    for(int i=int(levels.size())-2;i>=0;--i)levels[i].atLeast+=levels[i+1].atLeast;
}

Sample readSample(const QString& path,int index,int detail,const std::shared_ptr<std::atomic_bool>& cancel,
                  bool refining,bool scrubbing){
    Sample result;
    try{
        const sms::SerReader sequence(path.toStdWString(),cancel.get(),sms::SequenceMetadata::Preview);
        const auto& info=sequence.info;
        result.size={info.w,info.h};
        result.count=int(std::min<uint32_t>(info.frames,std::numeric_limits<int>::max()));
        if(cancel->load()||index>=result.count)return result;
        const auto size=sms::RasterSize{info.w,info.h}.fit({640*detail,400*detail});
        const auto pixels=sequence.sampledFrame(uint32_t(index),size.w,size.h);
        result.image=previewPixels(pixels,{pixels.w,pixels.h},{},cancel.get());
        if(cancel->load()||refining)return result;
        const auto area=uint64_t(info.w)*info.h;
        if(info.format=="SER"&&area>1024*1024&&area<=std::numeric_limits<int>::max()){
            if(!scrubbing){
                measureSensor(result,sequence,uint32_t(index),*cancel);
                return result;
            }
            result.deferredMeter=true;
        }
        // The worker screens un-interpolated sensor pixels. Keep a bounded
        // full-resolution sample in the existing background task so adjusting
        // the saturation threshold only requires a binary search on the UI.
        const bool native=pixels.w==info.w&&pixels.h==info.h;
        const bool measure=area<=1024*1024&&(native||info.format=="SER");
        sms::Image sensor;
        if(measure&&(!native||sms::isMosaicColor(info.color)))sensor=sequence.frame(uint32_t(index),-1,true);
        const auto& raw=sensor.empty()?pixels:sensor;
        const auto gray=sms::gray(raw);
        if(measure)result.sortedPeaks.reserve(qsizetype(gray.p.size()));
        for(size_t i=0;i<gray.p.size();++i){
            ++result.luminance[histogramBin(gray.p[i])];
            const auto* c=raw.p.data()+i*raw.c;
            const float peak=*std::max_element(c,c+raw.c);
            ++result.brightest[histogramBin(peak)];
            if(measure&&!std::isnan(peak))result.sortedPeaks.push_back(peak);
        }
        if(!cancel->load())std::sort(result.sortedPeaks.begin(),result.sortedPeaks.end());
    }catch(const std::exception& e){
        result.sensorPeaks.clear();result.sortedPeaks.clear();
        result.error=QString::fromUtf8(e.what());
    }
    return result;
}

QRect selection(const QVariantMap& p,QSize size,bool anchor){
    if(anchor)return {p["x"].toInt()-1,p["y"].toInt()-1,p["width"].toInt(),p["height"].toInt()};
    if(p["use-crop"]!="启用")return {{0,0},size};
    const int x=p["crop-x"].toInt(),y=p["crop-y"].toInt(),w=p["crop-width"].toInt(),h=p["crop-height"].toInt();
    return {x,y,w?w:size.width()-x,h?h:size.height()-y};
}

class GeometryCanvas final : public QWidget {
public:
    GeometryCanvas(){
        setMinimumHeight(140);setMaximumHeight(380);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
        setAccessibleName("当前输入帧和选区");
        setProperty("zoomFactor",1.);setProperty("panOffset",QPointF());
    }
    Sample sample;
    int page=0;
    QVariantMap settings;
    std::function<void(QRect)> select;
    std::function<void(int)> seek;
    std::function<void()> zoomChanged;
    int detailLevel() const {return zoom>2?4:zoom>1?2:1;}
    void fit(){setView(1.,{});}
    void magnify(double factor){zoomAt(factor,viewport().center());}
    void reconfigure(){
        dragging=false;panning=false;
        setCursor(editable()?Qt::CrossCursor:zoom>1?Qt::OpenHandCursor:Qt::ArrowCursor);
        setToolTip((editable()?QString("左键拖动框选。"):QString())+
            "滚轮缩放，按住右键或中键平移，双击恢复适应。\n← / → 逐帧，Shift 加速，Home / End 跳至首尾。");
        update();
    }
private:
    bool dragging=false,panning=false;
    double zoom=1;
    QPointF start,end,offset,panStart;
    bool editable() const {return !sample.image.isNull()&&(page==1||page==2);}
    int graphWidth() const {return page==0&&width()>=400?width()*2/5:0;}
    QRectF viewport() const {return {4.,4.,double(qMax(1,width()-graphWidth()-8)),double(qMax(1,height()-8))};}
    QSizeF displaySize(double factor) const {
        auto size=sample.size;
        if(page==3){
            const auto crop=selection(settings,size,false);
            if(crop.isValid())size=crop.size();
            if(settings["rotate"]=="90°"||settings["rotate"]=="270°")size.transpose();
        }
        if(size.isEmpty())return {};
        return QSizeF(size).scaled(viewport().size(),Qt::KeepAspectRatio)*factor;
    }
    QPointF bounded(QPointF pos,double factor) const {
        const auto extent=displaySize(factor)-viewport().size();
        const auto x=qMax(0.,extent.width()*.5),y=qMax(0.,extent.height()*.5);
        return {qBound(-x,pos.x(),x),qBound(-y,pos.y(),y)};
    }
    QRectF imageRect() const {
        QRectF image(QPointF(),displaySize(zoom));
        image.moveCenter(viewport().center()+bounded(offset,zoom));
        return image;
    }
    void setView(double factor,QPointF pos){
        const bool changed=zoom!=factor;
        zoom=factor;offset=bounded(pos,zoom);
        setProperty("zoomFactor",zoom);setProperty("panOffset",offset);
        if(changed&&zoomChanged)zoomChanged();
        if(!panning)reconfigure();else update();
    }
    void zoomAt(double factor,QPointF anchor){
        if(sample.image.isNull()||dragging||panning)return;
        const auto next=qBound(1.,zoom*factor,16.);
        // Keep the pixel under the pointer still unless it hits a canvas edge.
        setView(next,anchor-viewport().center()+(imageRect().center()-anchor)*(next/zoom));
    }
    void wheelEvent(QWheelEvent* event) override {
        const auto delta=event->angleDelta().y();
        if(!viewport().contains(event->position())||!delta){event->ignore();return;}
        zoomAt(std::pow(1.25,delta/120.),event->position());event->accept();
    }
    void keyPressEvent(QKeyEvent* event) override {
        const int step=event->modifiers().testFlag(Qt::ShiftModifier)?10:1;
        switch(event->key()){
        case Qt::Key_Left:seek(-step);break;
        case Qt::Key_Right:seek(step);break;
        case Qt::Key_Home:seek(-std::numeric_limits<int>::max());break;
        case Qt::Key_End:seek(std::numeric_limits<int>::max());break;
        case Qt::Key_Plus:case Qt::Key_Equal:magnify(1.5);break;
        case Qt::Key_Minus:magnify(1./1.5);break;
        case Qt::Key_0:fit();break;
        case Qt::Key_Escape:reconfigure();break;
        default:QWidget::keyPressEvent(event);return;
        }
        event->accept();
    }
    void drawHistogram(QPainter& p,int y,const std::array<int,96>& bins,const QString& title,QColor color,double threshold){
        const int left=width()-graphWidth()+5,w=graphWidth()-20,h=height()/2-34;
        const double scale=std::log1p(*std::max_element(bins.begin(),bins.end()));
        if(!scale)return;
        p.setPen(color);
        const auto legend=title+(threshold<0?" · 关闭":" · "+QString::number(threshold,'g',4));
        p.drawText(left,y+17,fontMetrics().elidedText(legend,Qt::ElideRight,w));
        const int bottom=y+23+h;
        p.fillRect(left,y+23,w,h,QColor("#243448"));
        for(int i=0;i<int(bins.size());++i){
            const auto bar=h*std::log1p(bins[i])/scale;
            p.fillRect(QRectF(left+i*w/96.,bottom-bar,w/96.+.25,bar),color);
        }
        if(threshold>=0){
            const int x=left+qRound(threshold*(w-1));
            p.setPen(QPen(Qt::white,1.5,Qt::DashLine));p.drawLine(x,y+22,x,bottom+2);
        }
    }
    QRect dragRect() const {
        const auto source=imageRect();
        auto pos=[&](QPointF p){
            return QPoint(qBound(0,int((p.x()-source.left())*sample.size.width()/source.width()),sample.size.width()-1),
                          qBound(0,int((p.y()-source.top())*sample.size.height()/source.height()),sample.size.height()-1));
        };
        return QRect(pos(start),pos(end)).normalized();
    }
    void mousePressEvent(QMouseEvent* event) override {
        if(sample.image.isNull()||!viewport().contains(event->position()))return;
        if(zoom>1&&(event->button()==Qt::RightButton||event->button()==Qt::MiddleButton||
                    (!editable()&&event->button()==Qt::LeftButton))){
            panning=true;dragging=false;start=event->position();panStart=bounded(offset,zoom);
            setCursor(Qt::ClosedHandCursor);return;
        }
        if(editable()&&event->button()==Qt::LeftButton&&imageRect().contains(event->position())){
            dragging=true;start=end=event->position();update();
        }
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        if(panning){setView(zoom,panStart+event->position()-start);return;}
        if(dragging){end=event->position();update();}
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if(panning){panning=false;setView(zoom,panStart+event->position()-start);return;}
        if(!dragging||event->button()!=Qt::LeftButton)return;
        end=event->position();dragging=false;update();
        if(QLineF(start,end).length()>=3&&select)select(dragRect());
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if(event->button()==Qt::LeftButton&&viewport().contains(event->position()))fit();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.fillRect(rect(),QColor("#101821"));p.setPen(QColor("#d7e4f5"));
        if(sample.image.isNull()){
            p.drawText(rect(),Qt::AlignCenter,sample.error.isEmpty()?"请选择录像或图像序列":sample.error);
            return;
        }
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        const auto src=imageRect();
        auto map=[&](QRect r){
            double sx=src.width()/sample.size.width(),sy=src.height()/sample.size.height();
            return QRectF(src.x()+r.x()*sx,src.y()+r.y()*sy,r.width()*sx,r.height()*sy);
        };
        if(page==3){
            const auto crop=selection(settings,sample.size,false);
            if(crop.isValid()&&QRect(QPoint(),sample.size).contains(crop)){
                const auto image=sample.image.copy(QRectF(crop.x()*double(sample.image.width())/sample.size.width(),
                    crop.y()*double(sample.image.height())/sample.size.height(),crop.width()*double(sample.image.width())/sample.size.width(),
                    crop.height()*double(sample.image.height())/sample.size.height()).toAlignedRect());
                auto oriented=image.mirrored(settings["flip-x"]=="启用",settings["flip-y"]=="启用")
                    .transformed(QTransform().rotate(settings["rotate"].toString().chopped(1).toInt()));
                p.setClipRect(viewport());p.drawImage(src,oriented);
            }else p.drawText(rect(),Qt::AlignCenter,"请先修正裁切范围");
            return;
        }
        p.save();p.setClipRect(viewport());p.drawImage(src,sample.image);p.restore();
        if(graphWidth()){
            const bool screen=settings["screen"]=="启用";
            drawHistogram(p,0,sample.luminance,"亮度阈值",QColor("#65d8c5"),
                          screen&&settings["check-disk"]=="启用"?settings["threshold"].toDouble():-1.);
            drawHistogram(p,height()/2,sample.brightest,"过曝阈值",QColor("#ffbe78"),
                          screen&&settings["max-saturated"].toInt()>=0?settings["saturation"].toDouble():-1.);
        }
        p.setClipRect(viewport());
        if(page==1&&settings["tracking"]=="disk"&&!dragging){
            const auto c=src.center();
            p.setPen(QPen(QColor("#51e4cf"),1.5));
            p.drawLine(c-QPointF(8,0),c+QPointF(8,0));p.drawLine(c-QPointF(0,8),c+QPointF(0,8));
        }
        if(!dragging&&!(page==1&&settings["tracking"]=="anchor")&&!(page==2&&settings["use-crop"]=="启用"))return;
        const auto area=dragging?dragRect():selection(settings,sample.size,page==1);
        const auto frame=map(area).intersected(src);
        QPainterPath mask;mask.addRect(src);if(!frame.isEmpty())mask.addRect(frame);
        p.fillPath(mask,QColor(0,0,0,140));
        p.setPen(QPen(QColor("#4ee2cf"),1.5));
        if(!frame.isEmpty())p.drawRect(frame);
        if(dragging)p.drawText(rect().adjusted(8,4,-8,-4),Qt::AlignLeft|Qt::AlignTop,
                              QString("%1 × %2").arg(area.width()).arg(area.height()));
    }
};

class FrameScrubber final : public QSlider {
public:
    FrameScrubber():QSlider(Qt::Horizontal){setMinimumWidth(48);setTracking(true);}
private:
    int frameAt(double x) const {
        QStyleOptionSlider info;initStyleOption(&info);
        const int handle=style()->pixelMetric(QStyle::PM_SliderLength,&info,this);
        return QStyle::sliderValueFromPosition(minimum(),maximum(),qRound(x)-handle/2,qMax(1,width()-handle),info.upsideDown);
    }
    void mousePressEvent(QMouseEvent* e) override{
        if(e->button()!=Qt::LeftButton){QSlider::mousePressEvent(e);return;}
        setSliderDown(true);setSliderPosition(frameAt(e->position().x()));e->accept();
    }
    void mouseMoveEvent(QMouseEvent* e) override{
        if(!isSliderDown()){QSlider::mouseMoveEvent(e);return;}
        setSliderPosition(frameAt(e->position().x()));e->accept();
    }
    void mouseReleaseEvent(QMouseEvent* e) override{
        if(e->button()!=Qt::LeftButton||!isSliderDown()){QSlider::mouseReleaseEvent(e);return;}
        setSliderPosition(frameAt(e->position().x()));setSliderDown(false);e->accept();
    }
};
}

class SequenceGeometry final : public QWidget {
public:
    SequenceGeometry(SequenceScriptPanel* panel):QWidget(panel){
        setObjectName("preprocessGeometry");
        auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(4);
        canvas=new GeometryCanvas;canvas->setObjectName("preprocessCanvas");layout->addWidget(canvas,1);
        auto* row=new QHBoxLayout;row->setSpacing(3);layout->addLayout(row);
        auto button=[row](QString id,QString text,QString description){
            auto* b=new QToolButton;b->setObjectName("preprocess"+id);b->setText(text);
            b->setToolTip(description);b->setAccessibleName(description);row->addWidget(b);return b;
        };
        previous=button("PrevFrame","‹","上一帧（←）");
        slider=new FrameScrubber;slider->setObjectName("preprocessFrameSlider");
        slider->setToolTip("点击直接定位，拖动查看原帧");row->addWidget(slider,1);
        next=button("NextFrame","›","下一帧（→）");
        previous->setAutoRepeat(true);next->setAutoRepeat(true);
        spin=new QSpinBox;spin->setObjectName("preprocessFrameNumber");spin->setKeyboardTracking(false);
        spin->setAccessibleName("原帧序号");spin->setToolTip("输入原帧序号并按回车跳转");
        total=new QLabel;row->addWidget(spin);row->addWidget(total);row->addSpacing(4);
        auto* minus=button("ZoomOut","−","缩小（−）");
        auto* fit=button("Fit","适应","恢复适应窗口（双击或按 0）");
        auto* plus=button("ZoomIn","+","放大（+）");
        connect(plus,&QToolButton::clicked,this,[this]{canvas->magnify(1.5);});
        connect(minus,&QToolButton::clicked,this,[this]{canvas->magnify(1./1.5);});
        connect(fit,&QToolButton::clicked,this,[this]{canvas->fit();});
        detailTimer.setSingleShot(true);detailTimer.setInterval(150);
        connect(&detailTimer,&QTimer::timeout,this,[this]{
            const auto& sample=canvas->sample;
            if(loading||slider->isSliderDown()||sample.image.isNull())return;
            if(sample.deferredMeter){startLoad();return;}
            if(sample.size==sample.image.size()||canvas->detailLevel()<=loadedDetail)return;
            startLoad(true);
        });
        canvas->zoomChanged=[this,fit]{
            const auto factor=canvas->property("zoomFactor").toDouble();
            fit->setText(factor>1?QString::number(factor,'g',3)+"×":QString("适应"));
            detailTimer.start();
        };
        canvas->seek=[this](int delta){
            spin->setValue(int(qBound(qint64(1),qint64(spin->value())+delta,qint64(spin->maximum()))));
        };
        connect(previous,&QToolButton::clicked,this,[this]{canvas->seek(-1);});
        connect(next,&QToolButton::clicked,this,[this]{canvas->seek(1);});
        feedback=new QLabel;feedback->setWordWrap(true);feedback->setTextFormat(Qt::PlainText);layout->addWidget(feedback);
        feedback->setObjectName("preprocessFeedback");
        canvas->select=[this,panel](QRect box){
            if(!panel->setParameters||property("frameNumber").toInt()!=spin->value())return;
            if(canvas->page==1){
                const auto bounds=canvas->sample.size;
                if(bounds.width()<64||bounds.height()<64||box.x()>=5000||box.y()>=5000){
                    feedback->setText("锚点框至少为 64 × 64，左上角坐标不得超过 5000。");return;
                }
                const int w=qBound(64,box.width(),512),h=qBound(64,box.height(),512);
                panel->setParameters({{"tracking","anchor"},{"x",qMin(box.x(),bounds.width()-w)+1},
                    {"y",qMin(box.y(),bounds.height()-h)+1},{"width",w},{"height",h}});
            }else panel->setParameters({{"use-crop","启用"},{"crop-x",box.x()},{"crop-y",box.y()},
                                         {"crop-width",box.width()},{"crop-height",box.height()}});
        };
        connect(slider,&QSlider::valueChanged,spin,&QSpinBox::setValue);
        connect(slider,&QSlider::sliderReleased,this,[this]{detailTimer.start();});
        connect(spin,&QSpinBox::valueChanged,slider,&QSlider::setValue);
        connect(spin,&QSpinBox::valueChanged,this,[this]{request();});
        connect(&loader,&QFutureWatcher<Sample>::finished,this,[this]{
            loading=false;
            if(cancel->load()){startLoad();return;}
            auto sample=loader.result();
            if(refining){
                // A delayed high-resolution replacement must not cancel a
                // selection/pan in progress or change the screening histogram.
                if(!sample.image.isNull()){canvas->sample.image=std::move(sample.image);canvas->update();}
                if(canvas->detailLevel()>loadedDetail)detailTimer.start();
                return;
            }
            if(sample.image.isNull())sample.error="无法读取当前帧，请检查素材";
            canvas->sample=std::move(sample);
            setRange(canvas->sample.count);
            setProperty("sourceWidth",canvas->sample.size.width());
            setProperty("sourceHeight",canvas->sample.size.height());
            setProperty("frameNumber",canvas->sample.image.isNull()?0:loadedFrame);
            updateFeedback();
            // Publish intermediate frames during continuous scrubbing but
            // collapse all queued slider events to the latest requested frame.
            if(loadedFrame!=spin->value())request();
            else if(canvas->sample.deferredMeter||canvas->detailLevel()>loadedDetail)detailTimer.start();
        });
        setRange(0);
    }
    ~SequenceGeometry() override {if(cancel)cancel->store(true);}
    void synchronize(const QString& path,int page,const QVariantMap& p){
        canvas->page=page;canvas->settings=p;
        if(path!=source){
            if(cancel)cancel->store(true);
            source=path;setRange(0);
            canvas->fit();
            canvas->sample={};setProperty("sourceWidth",0);setProperty("sourceHeight",0);setProperty("frameNumber",0);
            request();
        }
        updateFeedback();
    }
private:
    GeometryCanvas* canvas;
    QLabel *total,*feedback;
    QSpinBox* spin;
    QSlider* slider;
    QToolButton *previous,*next;
    QTimer detailTimer;
    int loadedDetail=1,loadedFrame=0;
    bool loading=false,refining=false;
    QString source;
    QFutureWatcher<Sample> loader;
    std::shared_ptr<std::atomic_bool> cancel;
    void setRange(int count){
        const QSignalBlocker a(slider),b(spin);
        slider->setRange(1,qMax(1,count));spin->setRange(1,qMax(1,count));
        slider->setEnabled(count>1);spin->setEnabled(count>1);
        previous->setEnabled(spin->value()>1);next->setEnabled(spin->value()<count);
        total->setText(QString("/ %1").arg(count));setProperty("frameCount",count);
    }
    void request(){
        if(loading&&refining)cancel->store(true);
        previous->setEnabled(spin->value()>1);next->setEnabled(spin->value()<spin->maximum());
        detailTimer.stop();
        if(canvas->sample.image.isNull())canvas->sample.error=source.isEmpty()?QString():"正在读取原帧…";
        else feedback->setText(QString("当前画面为第 %1 帧，正在定位到第 %2 帧…").arg(property("frameNumber").toInt()).arg(spin->value()));
        canvas->reconfigure();
        if(!loading)startLoad();
    }
    void startLoad(bool higherResolution=false){
        if(source.isEmpty())return;
        loading=true;refining=higherResolution;loadedFrame=spin->value();
        loadedDetail=slider->isSliderDown()?1:canvas->detailLevel();
        cancel=std::make_shared<std::atomic_bool>(false);
        loader.setFuture(QtConcurrent::run(readSample,source,loadedFrame-1,loadedDetail,cancel,refining,slider->isSliderDown()));
    }
    void updateFeedback(){
        canvas->reconfigure();
        const auto& p=canvas->settings;
        const auto size=canvas->sample.size;
        const int page=canvas->page;
        const auto box=selection(p,size,page==1);
        const bool valid=box.isValid()&&QRect(QPoint(),size).contains(box);
        const QString dim=QString("%1 × %2").arg(size.width()).arg(size.height());
        QString note;
        if(size.isEmpty())note="选择素材后可逐帧查看原片。";
        else if(page==0){
            const auto& sample=canvas->sample;
            const int limit=p.value("max-saturated",20).toInt();
            if(sample.deferredMeter)note=dim+" px · 拖动时显示抽样分布，松开后统计原始像素。";
            else if(sample.sortedPeaks.isEmpty()&&sample.sensorPeaks.isEmpty())note=dim+" px · 抽样直方图，仅显示分布。筛选时按原始像素计数。";
            else if(p["screen"]!="启用"||limit<0)note=dim+" px · 原始像素直方图，已关闭过曝筛选。";
            else{
                const auto cutoff=p.value("saturation",.99).toDouble();
                const auto n=sample.saturated(cutoff);
                note=QString("第 %1 帧 · 过曝 %2 像素，上限 %3 · %4").arg(property("frameNumber").toInt())
                    .arg(n).arg(limit).arg(n>limit?"超过上限，将剔除":"未超过过曝上限");
            }
        }
        else if(page==1){
            if(p["tracking"]=="anchor"&&!valid)note="锚点框超出画面，请在原帧上重新框选。";
            else note=dim+" px · 拖动框选地表锚点，坐标从 1 开始，边长 64–512 px。";
        }else if(!valid)note="裁切区域超出原图，请重新框选或调整坐标和尺寸。";
        else if(page==2)note=QString("原帧 %1 → 裁切 %2 × %3 px · 拖动框选，坐标从 0 开始。").arg(dim).arg(box.width()).arg(box.height());
        else{
            auto out=box.size();
            if(p["rotate"]=="90°"||p["rotate"]=="270°")out.transpose();
            const int bin=qMax(1,p["bin-factor"].toInt());
            if(qMin(out.width(),out.height())<bin)note="合像素边长超过裁切后的尺寸，请减小边长。";
            else note=QString("方向示意 · 预计输出 %1 × %2 px%3").arg(out.width()/bin).arg(out.height()/bin)
                .arg(out.width()%bin||out.height()%bin?"，边缘不足整块的像素将舍弃":"");
        }
        feedback->setText(note);
    }
};

int SequenceScriptPanel::pageFor(const QString& key) const{
    if(key=="post-steps")return 4;
    if(preprocess){
        if(key=="use-crop"||key.startsWith("crop-"))return 2;
        if(key=="rotate"||key.startsWith("flip-")||key.startsWith("bin-"))return 3;
        if(QStringList{"tracking","x","y","width","height","reject"}.contains(key))return 1;
        return 0;
    }
    if(key=="reference-utc"||key=="weights")return 1;
    if(key=="green"||key=="blue"||key=="luma")return 3;
    if(key=="limb-darkening"||key=="contribution"||key=="output-orientation"||key.startsWith("satellite-"))return 2;
    return 0;
}
QFormLayout* SequenceScriptPanel::section(const QString& key) const {return forms[pageFor(key)];}

SequenceScriptPanel::SequenceScriptPanel(QWidget* parent,ToolIconRegistry* icons,const Tool& tool)
    :QWidget(parent),preprocess(tool.id=="script-preprocess"){
    const QStringList titles=preprocess?QStringList{"质量筛选","居中与跟踪","裁切范围","方向与合像素","追加处理"}:
                                        QStringList{"盘面定标","逐图权重","去自转合成","颜色合成","追加处理"};
    const QStringList ids=preprocess?QStringList{"planet-screen","pipp-anchor","crop","menu-bin","process-container"}:
                                     QStringList{"derotation-calibrate","derotate-stack","derotate-combine","rgb-combine","process-container"};
    for(const auto& field:tool.fields)keys[pageFor(field.key)].append(field.key);
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* top=new QHBoxLayout;layout->addLayout(top);
    summary=new QLabel;summary->setWordWrap(true);summary->setTextFormat(Qt::PlainText);top->addWidget(summary,1);
    preview=new QPushButton("预览至此步");preview->setObjectName("sequencePreviewStage");top->addWidget(preview);
    auto* body=new QHBoxLayout;layout->addLayout(body,1);
    steps=new QListWidget;steps->setObjectName("sequenceScriptSteps");steps->setMinimumWidth(151);steps->setMaximumWidth(187);
    steps->setIconSize({24,24});body->addWidget(steps);
    auto* right=new QVBoxLayout;body->addLayout(right,1);
    if(preprocess){geometry=new SequenceGeometry(this);right->addWidget(geometry,1);}
    auto* pages=new QStackedWidget;pages->setObjectName("sequenceScriptPages");right->addWidget(pages,1);
    for(int i=0;i<titles.size();++i){
        auto* item=new QListWidgetItem(QString("%1. %2").arg(i+1).arg(titles[i]),steps);
        item->setSizeHint({0,36});item->setToolTip(titles[i]);
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);
        auto* page=new QWidget;auto* column=new QVBoxLayout(page);column->setContentsMargins(6,4,6,4);
        auto* heading=new QLabel(titles[i]);auto font=heading->font();font.setBold(true);heading->setFont(font);column->addWidget(heading);
        forms[i]=new QFormLayout;forms[i]->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        forms[i]->setRowWrapPolicy(QFormLayout::WrapLongRows);
        const bool expandable=i==4||(!preprocess&&i==1);
        column->addLayout(forms[i],expandable?1:0);
        if(!expandable)column->addStretch();
        scroll->setWidget(page);pages->addWidget(scroll);
    }
    auto refresh=[this,ids,icons]{
        if(icons)for(int i=0;i<ids.size();++i)if(auto* tool=findTool(ids[i]))steps->item(i)->setIcon(icons->render(*tool));
    };
    refresh();if(icons)connect(icons,&ToolIconRegistry::iconsChanged,this,refresh);
    connect(steps,&QListWidget::currentRowChanged,pages,&QStackedWidget::setCurrentIndex);
    connect(steps,&QListWidget::currentRowChanged,this,[this]{updatePage();});
    connect(preview,&QPushButton::clicked,this,[this]{if(previewStage)previewStage(previewParameters());});
    steps->setCurrentRow(0);
}

void SequenceScriptPanel::synchronize(const QString& source,const QVariantMap& parameters){
    settings=parameters;
    if(preprocess){
        const bool screen=settings["screen"]=="启用",disk=settings["check-disk"]=="启用";
        auto show=[this](const QString& key,bool visible){
            const int i=pageFor(key),row=keys[i].indexOf(key);
            if(row>=0&&row<forms[i]->rowCount())forms[i]->setRowVisible(row,visible);
        };
        show("check-disk",screen);
        for(const auto* k:{"diameter","margin","threshold"})show(k,screen&&disk);
        show("max-saturated",screen);show("saturation",screen&&settings["max-saturated"].toInt()>=0);
        for(const auto* k:{"x","y","width","height","reject"})show(k,settings["tracking"]=="anchor");
        for(const auto* k:{"crop-x","crop-y","crop-width","crop-height"})show(k,settings["use-crop"]=="启用");
        show("bin-mode",settings["bin-factor"].toInt()>1);
    }
    setProperty("inputPath",source);
    updatePage();
}

void SequenceScriptPanel::updatePage(){
    const int page=steps->currentRow();
    QString note;
    if(page==4)note="追加的处理程序将在主流程完成后按列表顺序运行。";
    else if(preprocess){
        if(page==0)note=settings["screen"]=="启用"?"检查出框和过曝。拖动原帧滑条可查看序列的不同位置。":"已跳过筛选，后续步骤将使用完整序列。";
        if(page==1)note=settings["tracking"]=="disk"?"十字表示居中目标。预览可检查稳像后的结果。":"整盘素材可用质心居中，局部纹理可用地表锚点。";
        if(page==2)note="裁切在稳像后执行。下图以原帧示意选区，预览可查看实际效果。";
        if(page==3)note="先翻转，再旋转，最后合像素。";
    }else{
        if(page==0)note=settings["calibrations"].toString().isEmpty()?"运行时逐图定标。已有定标记录可直接载入复核。":"已载入定标文件，将跳过自动定标。";
        if(page==1)note="点击图像行查看原片，编辑权重或取消勾选可调整参考时刻。";
        if(page==2)note="按参考时刻合成主图。卫星保护半径为 0 时关闭保护。";
        if(page==3){
            const bool green=!settings["green"].toString().isEmpty(),blue=!settings["blue"].toString().isEmpty();
            if(green!=blue)note="请同时提供 G、B 两张主图，或将两项都留空。";
            else if(green)note="去自转主图作为 R 通道，加入 G、B 主图，可选 L 通道。";
            else note=settings["luma"].toString().isEmpty()?"不选通道文件时直接输出去自转主图。":"使用 L 通道替换去自转主图的亮度。";
        }
    }
    if(geometry){
        geometry->setVisible(page!=4);
        geometry->synchronize(property("inputPath").toString(),page,settings);
    }
    summary->setText(note);
    preview->setText(!preprocess&&page<2?"预览去自转合成":page==4?"预览完整流程":"预览至此步");
}
QVariantMap SequenceScriptPanel::previewParameters() const{
    QVariantMap p=settings;
    const int page=steps->currentRow();
    if(page<4)p.remove("post-steps");
    if(preprocess){
        if(page<3){p["rotate"]="0°";p["flip-x"]="关闭";p["flip-y"]="关闭";p["bin-factor"]=1;}
        if(page<2)p["use-crop"]="关闭";
        if(page<1)p["tracking"]="none";
    }else if(page<3){
        p["green"]=QString();p["blue"]=QString();p["luma"]=QString();
    }
    return p;
}
