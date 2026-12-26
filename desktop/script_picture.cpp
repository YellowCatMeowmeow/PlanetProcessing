#include "script_picture.h"
#include "image_view.h"
#include "preview_client.h"
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>

// Keep the overview available throughout a pan. Only the visible part of a
// large source needs to cross the preview-service pipe at full resolution.
class ScriptImageView final : public ImageView {
public:
    QSize source;
    QImage detail;
    QRect area;
    QRect visiblePixels() const{
        const auto bounds=imageRect();
        if(bounds.isEmpty())return {};
        const double k=devicePixelRatioF()/zoom();
        return QRectF(-bounds.x()*k,-bounds.y()*k,width()*k,height()*k)
            .toAlignedRect().intersected(QRect(QPoint(),source));
    }
protected:
    void mouseDoubleClickEvent(QMouseEvent* e) override{
        if(e->button()==Qt::LeftButton&&fitting()){
            zoomBy(1./zoom(),e->position());e->accept();
        }else ImageView::mouseDoubleClickEvent(e);
    }
    void mouseMoveEvent(QMouseEvent* e) override{
        ImageView::mouseMoveEvent(e);
        if((e->buttons()&Qt::LeftButton)&&viewChanged)viewChanged();
    }
    void paintEvent(QPaintEvent* e) override{
        ImageView::paintEvent(e);
        if(detail.isNull()||!needsDetail())return;
        const double k=zoom()/devicePixelRatioF();
        const QRectF target(imageRect().topLeft()+QPointF(area.topLeft())*k,QSizeF(area.size())*k);
        QPainter p(this);p.setRenderHint(QPainter::SmoothPixmapTransform,zoom()<1.);
        p.drawImage(target,detail);
    }
};

ScriptPicture::ScriptPicture(PreviewClient* service,bool showHistogram,QWidget* parent)
    :QWidget(parent),client(service),view(new ScriptImageView),histogram(showHistogram){
    setMinimumSize(210,histogram?190:108);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    view->setParent(this);view->setObjectName("scriptImageView");view->setMinimumSize(0,0);view->hide();
    view->setAccessibleName("输入原图");view->setToolTip("滚轮缩放，拖动平移。双击切换 1:1 与适应窗口。\n按 + / − 缩放，1 查看原像素，0 适应窗口。");
    setFocusProxy(view);
    view->viewChanged=[this]{viewChanged();};
    delay.setInterval(50);delay.setSingleShot(true);
    connect(&delay,&QTimer::timeout,this,&ScriptPicture::render);
    message="选择输入素材后显示原图";
}
ScriptPicture::~ScriptPicture(){
    if(client&&!pending.isEmpty())client->cancel(pending);
}
void ScriptPicture::setFrame(const QString& source,int index,bool force){
    if(!force&&source==path&&frame==index)return;
    const bool replace=force||path!=source;
    if(replace||!readingFrame){
        if(client&&!pending.isEmpty())client->cancel(pending);
        ++ticket;pending.clear();readingFrame=false;
    }
    if(replace){
        delay.stop();view->hide();picture={};view->detail={};view->area={};
        view->fit();setProperty("frameNumber",{});
    }
    frame=qMax(0,index);path=source;setProperty("loaded",false);
    frameQueued=!path.isEmpty();
    setProperty("detailLoaded",false);setProperty("detailRect",QRect());
    message=path.isEmpty()?"选择输入素材后显示原图":"正在读取原图…";update();
    // Coalesce scrubbing without restarting the timer on every move. Keep the
    // last decoded frame and its own number visible until its successor arrives.
    if(isVisible()&&frameQueued&&!readingFrame&&!delay.isActive())delay.start(20);
}
void ScriptPicture::showEvent(QShowEvent* e){
    QWidget::showEvent(e);
    if(frameQueued&&!readingFrame)delay.start(20);
    else if(!picture.isNull())viewChanged();
}
QRect ScriptPicture::imageArea() const{
    const int line=fontMetrics().height()+8;
    return rect().adjusted(4,4,-4,-line-(histogram?line+64:0));
}
void ScriptPicture::resizeEvent(QResizeEvent* e){
    QWidget::resizeEvent(e);view->setGeometry(imageArea());
}
void ScriptPicture::viewChanged(){
    if(picture.isNull())return;
    const auto scale=std::min(1.,view->zoom());
    const bool ready=!view->needsDetail()||(!view->detail.isNull()&&view->area.contains(view->visiblePixels())&&
        view->detail.width()+.5>=scale*view->area.width()&&view->detail.height()+.5>=scale*view->area.height());
    setProperty("fitMode",view->fitting());setProperty("zoomScale",view->zoom());
    if(frameQueued||readingFrame){update();return;}
    setProperty("detailLoaded",ready);
    if(client&&!pending.isEmpty()){client->cancel(pending);pending.clear();}
    delay.stop();if(!ready&&isVisible())delay.start(50);
    update();
}
void ScriptPicture::renderDetail(){
    auto area=view->visiblePixels();
    if(area.isEmpty())return;
    const int pad=qMin(128,qMax(12,area.width()/12));
    area=area.adjusted(-pad,-pad,pad,pad).intersected(QRect(QPoint(),view->source));
    const int span=qMax(area.width(),area.height());
    const auto size=qMin(span,int(std::ceil(span*view->zoom()))+2);
    const QJsonObject request{{"op","preview"},{"path",path},{"frame",frame},{"native",size>=span},{"max_size",size},
                              {"roi",QJsonArray{area.x(),area.y(),area.width(),area.height()}}};
    pending=client->send(request,[self=QPointer<ScriptPicture>(this),version=ticket,area](const QJsonObject& response){
        if(!self||version!=self->ticket)return;
        self->pending.clear();
        const auto detail=PreviewClient::decodeImage(response);
        if(detail.isNull()){self->message="局部原图读取失败";self->update();return;}
        self->view->area=area;self->view->detail=detail;
        self->setProperty("detailRect",area);self->setProperty("detailLoaded",true);
        self->view->update();self->update();
    });
}
void ScriptPicture::render(){
    if(!client||path.isEmpty()||!isVisible()||readingFrame)return;
    if(!frameQueued&&!picture.isNull()){renderDetail();return;}
    frameQueued=false;readingFrame=true;
    const QJsonObject request{{"op","preview"},{"path",path},{"frame",frame},{"native",false},{"max_size",800}};
    pending=client->send(request,[self=QPointer<ScriptPicture>(this),version=ticket,requested=frame](const QJsonObject& response){
        if(!self||version!=self->ticket)return;
        self->pending.clear();self->readingFrame=false;
        self->frameQueued=self->frame!=requested;
        auto im=PreviewClient::decodeImage(response);
        self->message=response.value("error").toString("无法显示此帧");
        if(!im.isNull()){
            self->view->detail={};self->view->area={};
            self->message.clear();
            self->picture=im.convertToFormat(QImage::Format_RGB32);
            self->caption=QString("原图   %1 × %2").arg(response["width"].toInt()).arg(response["height"].toInt());
            if(response["frames"].toInt()>1)self->caption+=QString("   ·   第 %1 / %2 帧").arg(requested+1).arg(response["frames"].toInt());
            if(self->histogram){
                self->bins.fill(0);
                for(int y=0;y<im.height();++y){
                    const auto* row=reinterpret_cast<const QRgb*>(self->picture.constScanLine(y));
                    for(int x=0;x<im.width();++x)++self->bins[qGray(row[x])/2];
                }
            }
            self->view->source=QSize(response["width"].toInt(),response["height"].toInt());
            self->view->setGeometry(self->imageArea());
            self->view->setFrame(self->picture,self->view->source);self->view->show();
            self->setProperty("frameNumber",requested+1);self->setProperty("loaded",!self->frameQueued);
        }else if(!self->frameQueued){
            self->picture={};self->view->hide();self->setProperty("frameNumber",{});
        }
        if(self->frameQueued&&self->isVisible())self->delay.start(0);
        self->update();
    });
}
void ScriptPicture::paintEvent(QPaintEvent*){
    QPainter p(this);p.fillRect(rect(),QColor("#111924"));p.setPen(QColor("#d5e2eb"));
    if(picture.isNull()){p.drawText(rect().adjusted(12,6,-12,-6),Qt::AlignCenter|Qt::TextWordWrap,message);return;}
    const int line=fontMetrics().height()+8;
    const auto zoom=QString::number(qRound(view->zoom()*100))+"%";
    const auto note=(frameQueued||readingFrame)?QString(" → 第 %1 帧").arg(frame+1):
        property("detailLoaded").toBool()?QString():message.isEmpty()?QString(" · 读取细节…"):" · "+message;
    const auto info=zoom+"   ·   "+caption+note;
    p.drawText(QRect(2,imageArea().bottom()+1,width()-4,line),Qt::AlignCenter,fontMetrics().elidedText(info,Qt::ElideMiddle,width()-6));
    if(!histogram)return;
    const int base=height()-line-3;
    const double peak=std::log1p(*std::max_element(bins.begin(),bins.end()));
    p.setPen(QColor("#80bfdf"));
    for(int i=0;i<int(bins.size());++i){
        const double h=std::log1p(bins[i])*54/qMax(.01,peak);
        p.fillRect(QRectF(8+i*(width()-16)/128.,base-h,(width()-16)/128.+.5,h),p.pen().color());
    }
    p.drawText(QRect(2,base,width()-4,line),Qt::AlignCenter,"预览亮度分布   ·   对数计数");
}
