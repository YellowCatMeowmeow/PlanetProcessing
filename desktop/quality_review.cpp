#include "workspace.h"
#include "quality_review.h"
#include "quality_ranking.h"
#include "parameter_control.h"
#include <QtWidgets>
#include <QtConcurrent/QtConcurrentRun>
#include <cmath>

class QualityPlot final : public QWidget {
public:
    std::shared_ptr<const QualityRanking> data;
    std::function<void(int)> selected;
    int position=0,keep=0;
    bool chronological=false;
    QualityPlot(){setMinimumSize(320,145);setObjectName("qualityPlot");}
    int rankAt(int i) const {return chronological?data->chronological[i]:i;}
    void setData(std::shared_ptr<const QualityRanking> value){
        data=std::move(value);position=keep=0;
        if(!data){envelope.clear();update();return;}
        const auto n=data->ranked.size();
        lo=hi=data->ranked.front().value;
        const int buckets=std::min<int>(int(n),1024);envelope.resize(buckets);
        for(int j=0;j<buckets;++j){
            const auto start=qsizetype(j)*n/buckets,end=qsizetype(j+1)*n/buckets;
            float low=data->ranked[data->chronological[start]].value,high=low;
            for(auto i=start;i<end;++i){
                const auto v=data->ranked[data->chronological[i]].value;low=std::min(low,v);high=std::max(high,v);
            }
            envelope[j]={low,high};lo=std::min(lo,low);hi=std::max(hi,high);
        }
        update();
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.fillRect(rect(),QColor("#18212d"));
        if(!data)return;
        const QRect g=graph();if(g.width()<2||g.height()<2)return;
        const auto n=data->ranked.size();
        auto heightAt=[&](float v){return g.bottom()-g.height()*(v-lo)/std::max(1e-20f,hi-lo);};
        p.setPen(QColor("#526272"));p.drawLine(g.bottomLeft(),g.bottomRight());p.drawLine(g.bottomLeft(),g.topLeft());
        p.setPen(QColor("#e1e7f1"));p.drawText(4,g.top()+10,QString::number(hi,'g',3));p.drawText(4,g.bottom(),QString::number(lo,'g',3));
        p.drawText(QRect(g.left(),g.bottom()+4,g.width(),24),Qt::AlignCenter,chronological?"有效帧拍摄顺序":"质量排名");
        if(!chronological){
            p.fillRect(QRectF(g.left(),g.top(),g.width()*double(keep)/n,g.height()),QColor(61,138,103,60));
            QPolygonF line;
            for(int x=0;x<=g.width();++x)line<<QPointF(g.left()+x,heightAt(data->ranked[qsizetype(x)*(n-1)/g.width()].value));
            p.setRenderHint(QPainter::Antialiasing);p.setPen(QPen(QColor("#83d3be"),1.5));p.drawPolyline(line);
        }else{
            p.setPen(QPen(QColor("#83d3be"),1));QPolygonF line;
            for(int i=0;i<envelope.size();++i){
                const auto x=g.left()+double(i)*g.width()/std::max<qsizetype>(1,envelope.size()-1);
                auto [low,high]=envelope[i];p.drawLine(QPointF(x,heightAt(low)),QPointF(x,heightAt(high)));
                line<<QPointF(x,heightAt((low+high)*.5f));
            }
            p.drawPolyline(line);
        }
        const auto x=g.left()+double(position)*g.width()/std::max<qsizetype>(1,n-1);
        p.setPen(QPen(QColor("#ffca77"),1));p.drawLine(QPointF(x,g.top()),QPointF(x,g.bottom()));
    }
    void mousePressEvent(QMouseEvent* e) override {if(e->button()==Qt::LeftButton)pick(e->position().x());}
    void mouseMoveEvent(QMouseEvent* e) override {if(e->buttons()&Qt::LeftButton)pick(e->position().x());}
private:
    QRect graph() const{return rect().adjusted(62,14,-14,-32);}
    void pick(double x){
        if(!data||!selected)return;
        const auto g=graph();selected(int(std::lround(std::clamp((x-g.left())/g.width(),0.,1.)*(data->ranked.size()-1))));
    }
    QVector<QPair<float,float>> envelope;
    float lo=0,hi=0;
};
QualityReview::QualityReview(const QVariantMap& preset,QWidget* parent):QWidget(parent){
    setObjectName("qualityReview");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    state=new QLabel;state->setTextFormat(Qt::PlainText);state->setWordWrap(true);layout->addWidget(state);
    plot=new QualityPlot;layout->addWidget(plot,1);
    controls=new QWidget;auto* form=new QVBoxLayout(controls);form->setContentsMargins(0,0,0,0);layout->addWidget(controls);
    auto* posRow=new QHBoxLayout;form->addLayout(posRow);
    order=new QComboBox;order->setObjectName("qualityOrder");order->addItems({"质量排名","拍摄顺序"});posRow->addWidget(order);
    slider=new QSlider(Qt::Horizontal);slider->setObjectName("qualityPosition");slider->setAccessibleName("选中位置");posRow->addWidget(slider,1);
    number=new QSpinBox;number->setKeyboardTracking(false);posRow->addWidget(number);
    auto* previewButton=new QPushButton("预览此帧");previewButton->setObjectName("qualityPreview");posRow->addWidget(previewButton);
    auto* options=new QFormLayout;form->addLayout(options);
    const auto& fields=findTool("ranked-export")->fields;
    percent=new ParameterControl(fields[1],preset.value("percent",fields[1].initial),this);
    count=new ParameterControl(fields[2],preset.value("top",fields[2].initial),this);
    options->addRow(fields[1].label,percent);options->addRow(fields[2].label,count);
    delay=new QTimer(this);delay->setSingleShot(true);delay->setInterval(90);
    connect(delay,&QTimer::timeout,this,&QualityReview::previewFrame);
    connect(order,&QComboBox::currentIndexChanged,this,[this](int index){
        if(!ranking)return;
        const int rank=plot->rankAt(plot->position);plot->chronological=index==1;
        plot->position=plot->chronological?int(ranking->chronological.indexOf(rank)):rank;
        const QSignalBlocker blockSlider(slider),blockNumber(number);
        slider->setValue(plot->position+1);number->setValue(plot->position+1);redraw();
    });
    connect(number,&QSpinBox::valueChanged,slider,&QSlider::setValue);
    connect(slider,&QSlider::valueChanged,this,[this](int pos){
        if(!ranking)return;
        number->setValue(pos);plot->position=pos-1;redraw();delay->start();
    });
    plot->selected=[this](int pos){if(slider->value()==pos+1)previewFrame();else slider->setValue(pos+1);};
    for(auto* control:{percent,count})connect(control,&ParameterControl::valueChanged,this,&QualityReview::redraw);
    connect(previewButton,&QPushButton::clicked,this,&QualityReview::previewFrame);
    clear();
}
void QualityReview::clear(){
    ++loadVersion;delay->stop();ranking.reset();requestedPath.clear();plot->setData({});
    controls->hide();plot->hide();state->setText("先分析素材，或打开已有质量记录。");
}
void QualityReview::load(const QString& path){
    clear();requestedPath=QFileInfo(path).absoluteFilePath();
    show();
    state->setText("正在读取质量分析…");
    auto* watcher=new QFutureWatcher<std::shared_ptr<QualityRanking>>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,version=loadVersion]{
        const auto data=watcher->result();watcher->deleteLater();
        if(version!=loadVersion)return;
        if(!data->error.isEmpty()){state->setText(data->error);return;}
        const QSignalBlocker blockSlider(slider),blockNumber(number);
        ranking=data;plot->setData(data);plot->chronological=order->currentIndex()==1;
        slider->setRange(1,int(data->ranked.size()));number->setRange(1,int(data->ranked.size()));
        slider->setValue(1);number->setValue(1);plot->show();controls->show();redraw();
        if(ready)ready(requestedPath,*ranking);
    });
    watcher->setFuture(QtConcurrent::run([path=requestedPath]{return std::make_shared<QualityRanking>(readQualityRanking(path));}));
}
QString QualityReview::source() const{
    return ranking?ranking->source:QString();
}
bool QualityReview::matchesSource(const QString& path) const{
    return ranking&&!path.isEmpty()&&QFileInfo(ranking->source)==QFileInfo(path);
}
QVariantMap QualityReview::exportParameters() const{
    return {{"ranking",ranking?ranking->path:requestedPath},{"percent",percent->value()},{"top",count->value()}};
}
void QualityReview::setExportParameters(const QVariantMap& params){
    if(params.contains("percent"))percent->setValue(params.value("percent"));
    if(params.contains("top"))count->setValue(params.value("top"));
}
void QualityReview::previewFrame(){
    if(ranking&&isVisible())preview(*ranking,ranking->ranked[plot->rankAt(plot->position)].frame);
}
void QualityReview::redraw(){
    if(!ranking)return;
    const int n=int(ranking->ranked.size()),rank=plot->rankAt(plot->position);
    const auto point=ranking->ranked[rank];
    const int exact=count->value().toInt();
    if(exact>n){count->setValue(n);return;}
    plot->keep=exact?exact:std::max(1,int(std::lround(n*percent->value().toDouble()*.01)));
    state->setText(QString("%1   ·   原片第 %2 帧   ·   排名 %3 / %4   ·   质量 %5   ·   导出 %6 帧")
        .arg(QFileInfo(ranking->source).fileName()).arg(point.frame+1).arg(rank+1).arg(n).arg(point.value,0,'g',5).arg(plot->keep));
    plot->update();
}
void Workspace::analysisPlot(const QString& path){
    const auto absolute=QFileInfo(path).absoluteFilePath();
    for(auto* window:workspaceWindows()){
        if(window->property("rankingReport")==absolute||window->property("rankingFile")==absolute){
            activateDocument(window);return;
        }
    }
    openTool(*findTool("analyze"),{{"ranking",absolute}});
}
