#include "image_view.h"
#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

ImageView::ImageView(){
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setMinimumSize(160,110);
}

double ImageView::zoom() const {
    if(!fitToWindow || sourceSize.isEmpty())return manualZoom;
    return devicePixelRatioF()*std::min(double(width())/sourceSize.width(),double(height())/sourceSize.height());
}

QRectF ImageView::imageRect() const {
    const QSizeF size=QSizeF(sourceSize)*(zoom()/devicePixelRatioF());
    return {(width()-size.width())/2+pan.x(),(height()-size.height())/2+pan.y(),size.width(),size.height()};
}

void ImageView::constrainPan(){
    const auto bounds=imageRect();
    const double dx=std::max(0.,(bounds.width()-width())/2),dy=std::max(0.,(bounds.height()-height())/2);
    pan={std::clamp(pan.x(),-dx,dx),std::clamp(pan.y(),-dy,dy)};
}

void ImageView::refresh(){
    constrainPan();
    const auto bounds=imageRect();
    const bool canPan=bounds.width()>width()+.01 || bounds.height()>height()+.01;
    setCursor(canPan?Qt::OpenHandCursor:Qt::ArrowCursor);
    update();
    if(viewChanged)viewChanged();
}

void ImageView::setFrame(QImage frame,QSize originalSize){
    if(sourceSize!=originalSize){fitToWindow=true;pan={};}
    image=std::move(frame);sourceSize=originalSize;
    refresh();
}

void ImageView::setComparison(QImage original,double fraction){
    comparison=std::move(original);if(comparison.isNull())holdOriginal=false;
    split=std::clamp(fraction,0.,1.);update();
}
void ImageView::setInspectionRegion(QRect value){region=value;selecting=false;update();}
void ImageView::setLandmarks(QVector<QRect> boxes,bool compact){landmarks=std::move(boxes);compactLandmarks=compact;update();}
void ImageView::setLandmarkFocus(QRect box,bool prospective){
    if(focusBox==box&&prospective==prospectiveBox)return;
    focusBox=box;prospectiveBox=prospective;update();
}
void ImageView::cancelPointerAction(){
    pointArmed=draggingPoint=selecting=middlePan=false;
    region={};focusBox={};refresh();
}
void ImageView::clearPointInteraction(){
    pointPicked={};beginPointDrag={};movePointDrag={};pointArmed=draggingPoint=false;
}
QPoint ImageView::sourcePixel(QPointF position) const{
    const auto bounds=imageRect();
    return {std::clamp(int(std::floor((position.x()-bounds.x())*sourceSize.width()/bounds.width())),0,sourceSize.width()-1),
            std::clamp(int(std::floor((position.y()-bounds.y())*sourceSize.height()/bounds.height())),0,sourceSize.height()-1)};
}

bool ImageView::needsDetail() const {
    if(image.isNull() || image.size()==sourceSize)return false;
    return zoom()>std::min(double(image.width())/sourceSize.width(),double(image.height())/sourceSize.height())+1e-6;
}

void ImageView::setZoom(double value,QPointF anchor){
    if(image.isNull())return;
    const double old=zoom();
    const double fitScale=devicePixelRatioF()*std::min(double(width())/sourceSize.width(),double(height())/sourceSize.height());
    manualZoom=std::clamp(value,std::min(1./64,fitScale),std::max(64.,fitScale));
    fitToWindow=false;
    const QPointF offset=anchor-QPointF(width()/2.,height()/2.);
    pan=offset-(offset-pan)*(manualZoom/old);
    refresh();
}

void ImageView::zoomBy(double factor,QPointF anchor){setZoom(zoom()*factor,anchor);}
void ImageView::actualSize(){setZoom(1.,QPointF(width()/2.,height()/2.));}
void ImageView::fit(){fitToWindow=true;pan={};refresh();}

QVariantMap ImageView::viewState() const{
    const auto bounds=imageRect();
    if(fitToWindow||bounds.isEmpty())return {{"fit",true}};
    return {{"fit",false},{"zoom",zoom()},{"centerX",.5-pan.x()/bounds.width()},{"centerY",.5-pan.y()/bounds.height()}};
}
void ImageView::restoreView(const QVariantMap& state){
    if(state.value("fit",true).toBool()){fit();return;}
    const double z=state.value("zoom",1.).toDouble();
    if(!std::isfinite(z)||z<=0||image.isNull())return;
    setZoom(z,rect().toRectF().center());const auto bounds=imageRect();
    pan={bounds.width()*(.5-std::clamp(state.value("centerX",.5).toDouble(),0.,1.)),
         bounds.height()*(.5-std::clamp(state.value("centerY",.5).toDouble(),0.,1.))};
    refresh();
}

void ImageView::paintEvent(QPaintEvent*){
    QPainter p(this);p.fillRect(rect(),QColor("#11161d"));
    if(image.isNull())return;
    // Draw only the visible part, including at extreme magnifications.
    const QRectF bounds=imageRect(),visible=bounds.intersected(QRectF(rect()));
    if(visible.isEmpty())return;
    const double sx=image.width()/bounds.width(),sy=image.height()/bounds.height();
    const QRectF source((visible.x()-bounds.x())*sx,(visible.y()-bounds.y())*sy,
                        visible.width()*sx,visible.height()*sy);
    p.setRenderHint(QPainter::SmoothPixmapTransform,zoom()<1.);
    p.drawImage(visible,image,source);
    if(comparison.size()==image.size()){
        const auto fraction=holdOriginal?1.:split;
        const double x=visible.left()+fraction*visible.width();
        p.save();p.setClipRect(QRectF(visible.left(),visible.top(),x-visible.left(),visible.height()));
        p.drawImage(visible,comparison,source);p.restore();
        if(fraction>0 && fraction<1){
            p.setPen(QPen(QColor("#152235"),3));p.drawLine(QPointF(x,visible.top()),QPointF(x,visible.bottom()));
            p.setPen(QPen(QColor("#f4d399"),1));p.drawLine(QPointF(x,visible.top()),QPointF(x,visible.bottom()));
        }
    }
    if(loupe){
        const int side=std::min({156,int(width()*devicePixelRatioF()/2),image.width(),image.height()});
        if(side>1){
            QRect source(std::clamp(hoverPixel.x()-side/2,0,image.width()-side),std::clamp(hoverPixel.y()-side/2,0,image.height()-side),side,side);
            const double span=side/devicePixelRatioF();
            QRectF detail(width()-span-10,12,span,span);
            p.setRenderHint(QPainter::SmoothPixmapTransform,false);p.drawImage(detail,image,source);
            if(comparison.size()==image.size()){p.save();p.setClipRect(detail.adjusted(0,0,-detail.width()*(1-split),0));p.drawImage(detail,comparison,source);p.restore();}
            p.setPen(QColor("#f4d399"));p.drawRect(detail);
            p.drawText(detail.adjusted(3,1,-3,-1),Qt::AlignBottom|Qt::AlignLeft,"1:1");
            p.drawRect(QRectF(bounds.x()+source.x()/sx,bounds.y()+source.y()/sy,side/sx,side/sy));
        }
    }
    if(drawingCircle){
        const double scale=bounds.width()/sourceSize.width(),r=QLineF(circleStart,circleEnd).length()*scale;
        p.setPen(QPen(Qt::yellow,1));p.setBrush(Qt::NoBrush);p.drawEllipse(bounds.topLeft()+QPointF(circleStart)*scale,r,r);
    }
    if(overlayHidden)return;
    if(!region.isEmpty()){
        const double scale=bounds.width()/sourceSize.width();
        const QRectF marker(bounds.x()+region.x()*scale,bounds.y()+region.y()*scale,region.width()*scale,region.height()*scale);
        p.setPen(QPen(Qt::black,2));p.drawRect(marker);
        p.setPen(QPen(QColor("#ffe586"),1,Qt::DashLine));p.drawRect(marker);
    }
    const auto scale=bounds.width()/sourceSize.width();
    for(const auto& area:uncovered){
        p.fillRect(QRectF(bounds.left()+area.x()*scale,bounds.top()+area.y()*scale,area.width()*scale,area.height()*scale),QColor(237,94,68,75));
    }
    auto project=[&](const QRect& box){
        return QRectF(bounds.left()+box.x()*scale,bounds.top()+box.y()*scale,box.width()*scale,box.height()*scale);
    };
    if(compactLandmarks){
        // Draw the footprint before the handles. Overlapping boxes should
        // not obscure the edit handles on a dense two-scale AP grid.
        for(const auto& box:landmarks){
            if(box.width()<=1)continue;
            const auto target=project(box);
            if(!target.intersects(rect()))continue;
            const bool dense=target.width()<12;
            if(!dense){p.setPen(QPen(QColor(0,12,22,82),2));p.drawRect(target);}
            p.setPen(QPen(QColor(87,231,216,dense?85:160),1));
            p.drawRect(target);
        }
    }
    const double marker=compactLandmarks?std::clamp(2.5*scale,1.,2.5):5.;
    for(const auto& box:landmarks){
        const QRectF mapped=project(box);
        if(!mapped.adjusted(-9,-9,9,9).intersects(rect()))continue;
        const QPointF center(bounds.left()+(box.x()+box.width()/2+.5)*scale,bounds.top()+(box.y()+box.height()/2+.5)*scale);
        for(auto pen:{QPen(Qt::black,3),QPen(QColor("#77f1d6"),1)}){
            p.setPen(pen);if(!compactLandmarks&&box.width()>1)p.drawRect(mapped);
            p.drawLine(center-QPointF(marker,0),center+QPointF(marker,0));p.drawLine(center-QPointF(0,marker),center+QPointF(0,marker));
        }
    }
    if(!focusBox.isEmpty()){
        const auto target=project(focusBox);
        const auto center=project(QRect(focusBox.topLeft()+QPoint(focusBox.width()/2,focusBox.height()/2),QSize(1,1))).center();
        p.setPen(QPen(QColor(20,13,4,170),3));p.drawRect(target);
        p.setPen(QPen(QColor("#ffcf64"),prospectiveBox?1:2,prospectiveBox?Qt::DashLine:Qt::SolidLine));
        if(!prospectiveBox)p.setBrush(QColor(255,192,65,35));
        p.drawRect(target);
        p.setBrush(QColor("#ffcf64"));p.setPen(QPen(Qt::black,1));p.drawEllipse(center,3.,3.);
    }
}

void ImageView::resizeEvent(QResizeEvent* event){QWidget::resizeEvent(event);refresh();}
void ImageView::wheelEvent(QWheelEvent* e){
    double steps=e->angleDelta().y()/120.;
    if(!steps)steps=e->pixelDelta().y()/80.;
    if(!steps||image.isNull()){e->ignore();return;}
    zoomBy(std::pow(1.25,std::clamp(steps,-24.,24.)),e->position());e->accept();
}
bool ImageView::nearSplitDivider(QPointF position) const{
    if(comparison.isNull()||comparison.size()!=image.size()||holdOriginal)return false;
    const QRectF visible=imageRect().intersected(QRectF(rect()));
    if(visible.width()<=0||!visible.contains(position))return false;
    const double x=visible.left()+split*visible.width();
    return std::abs(position.x()-x)<=7.;
}
void ImageView::mousePressEvent(QMouseEvent* e){
    if(e->button()==Qt::MiddleButton&&!image.isNull()){
        middlePan=true;press=e->position();setCursor(Qt::ClosedHandCursor);setFocus(Qt::MouseFocusReason);e->accept();return;
    }
    if(e->button()==Qt::RightButton&&pointPicked&&!image.isNull()&&imageRect().contains(e->position())){
        const auto picked=pointPicked;picked(sourcePixel(e->position()),e->button());e->accept();return;
    }
    if(e->button()==Qt::LeftButton){
        if(circleSelected&&!image.isNull()&&imageRect().contains(e->position())){drawingCircle=true;circleStart=circleEnd=sourcePixel(e->position());update();e->accept();return;}
        if(nearSplitDivider(e->position())){
            draggingSplit=true;setFocus(Qt::MouseFocusReason);setCursor(Qt::SplitHCursor);e->accept();return;
        }
        if(regionSelected && !image.isNull() && imageRect().contains(e->position()) &&
           (startRegion?startRegion(e->modifiers()):e->modifiers().testFlag(Qt::ShiftModifier))){
            setFocus(Qt::MouseFocusReason);
            regionStart=sourcePixel(e->position());region=QRect(regionStart,QSize(1,1));selecting=true;
            setCursor(Qt::CrossCursor);update();e->accept();return;
        }
        press=e->position();setFocus(Qt::MouseFocusReason);
        if(panOnly&&panOnly()){pointArmed=false;setCursor(Qt::ClosedHandCursor);e->accept();return;}
        if(beginPointDrag&&!image.isNull()&&imageRect().contains(press)&&beginPointDrag(sourcePixel(press))){
            draggingPoint=true;setCursor(Qt::SizeAllCursor);e->accept();return;
        }
        pointOrigin=press;pointArmed=bool(pointPicked)&&!image.isNull()&&imageRect().contains(press);
        if(cursor().shape()==Qt::OpenHandCursor)setCursor(Qt::ClosedHandCursor);
        e->accept();return;
    }
    QWidget::mousePressEvent(e);
}
void ImageView::mouseMoveEvent(QMouseEvent* e){
    if(drawingCircle){circleEnd=sourcePixel(e->position());update();e->accept();return;}
    if(middlePan&&(e->buttons()&Qt::MiddleButton)){
        pan+=e->position()-press;press=e->position();constrainPan();update();e->accept();return;
    }
    if(!(e->buttons()&Qt::LeftButton)){
        if(nearSplitDivider(e->position()))setCursor(Qt::SplitHCursor);
        else{
            const auto bounds=imageRect();
            const bool canPan=bounds.width()>width()+.01 || bounds.height()>height()+.01;
            setCursor(canPan?Qt::OpenHandCursor:Qt::ArrowCursor);
        }
        if(!image.isNull()&&imageRect().contains(e->position())){
            if(loupe){hoverPixel=sourcePixel(e->position());update();}
            if(pointerMoved)pointerMoved(sourcePixel(e->position()));
        }else if(pointerLeft)pointerLeft();
        return;
    }
    if(draggingSplit){
        const QRectF visible=imageRect().intersected(QRectF(rect()));
        if(visible.width()>0){
            split=std::clamp((e->position().x()-visible.left())/visible.width(),0.,1.);
            update();
            if(splitChanged)splitChanged(split);
        }
        e->accept();return;
    }
    if(draggingPoint&&movePointDrag){movePointDrag(sourcePixel(e->position()),false);e->accept();return;}
    if(selecting){region=QRect(regionStart,sourcePixel(e->position())).normalized();update();e->accept();return;}
    if(pointArmed){
        if((e->position()-pointOrigin).manhattanLength()<QApplication::startDragDistance()){e->accept();return;}
        pointArmed=false;
    }
    pan+=e->position()-press;press=e->position();constrainPan();update();e->accept();
}
void ImageView::mouseReleaseEvent(QMouseEvent* e){
    if(drawingCircle){drawingCircle=false;auto selected=std::move(circleSelected);if(selected)selected(circleStart,sourcePixel(e->position()));update();e->accept();return;}
    if(e->button()==Qt::MiddleButton&&middlePan){middlePan=false;refresh();e->accept();return;}
    if(e->button()==Qt::LeftButton){
        if(draggingSplit){
            draggingSplit=false;refresh();e->accept();return;
        }
        if(draggingPoint&&movePointDrag){
            draggingPoint=false;movePointDrag(sourcePixel(e->position()),true);
        }else if(selecting){
            const auto end=sourcePixel(e->position());
            region=QRect(QPoint(std::min(regionStart.x(),end.x()),std::min(regionStart.y(),end.y())),
                         QPoint(std::max(regionStart.x(),end.x()),std::max(regionStart.y(),end.y())));
            selecting=false;if(regionSelected)regionSelected(region);
        }else if(pointArmed&&pointPicked&&imageRect().contains(e->position())){
            pointArmed=false;const auto picked=pointPicked;picked(sourcePixel(e->position()),e->button());
        }
        pointArmed=false;
        refresh();e->accept();return;
    }
    QWidget::mouseReleaseEvent(e);
}
void ImageView::mouseDoubleClickEvent(QMouseEvent* e){
    if(e->button()==Qt::LeftButton){fit();e->accept();}
    else QWidget::mouseDoubleClickEvent(e);
}
void ImageView::leaveEvent(QEvent* e){
    if(pointerLeft)pointerLeft();
    QWidget::leaveEvent(e);
}
void ImageView::keyPressEvent(QKeyEvent* e){
    if(e->modifiers().testFlag(Qt::AltModifier) || e->modifiers().testFlag(Qt::MetaModifier)){
        QWidget::keyPressEvent(e);return;
    }
    const QPointF center(width()/2.,height()/2.);
    switch(e->key()){
    case Qt::Key_Space:
        if(!comparison.isNull()&&e->modifiers()==Qt::NoModifier){
            holdOriginal=true;update();break;
        }
        if(togglePlay&&e->modifiers()==Qt::NoModifier&&!e->isAutoRepeat()){togglePlay();break;}
        QWidget::keyPressEvent(e);return;
    case Qt::Key_Left:
        if(!stepFrame){QWidget::keyPressEvent(e);return;}
        stepFrame(e->modifiers().testFlag(Qt::ShiftModifier)?-10:-1);break;
    case Qt::Key_Right:
        if(!stepFrame){QWidget::keyPressEvent(e);return;}
        stepFrame(e->modifiers().testFlag(Qt::ShiftModifier)?10:1);break;
    case Qt::Key_Home:
        if(!stepFrame){QWidget::keyPressEvent(e);return;}
        stepFrame(std::numeric_limits<int>::min());break;
    case Qt::Key_End:
        if(!stepFrame){QWidget::keyPressEvent(e);return;}
        stepFrame(std::numeric_limits<int>::max());break;
    case Qt::Key_Plus: case Qt::Key_Equal: zoomBy(1.25,center);break;
    case Qt::Key_Minus: zoomBy(.8,center);break;
    case Qt::Key_1: actualSize();break;
    case Qt::Key_0: fit();break;
    default: QWidget::keyPressEvent(e);return;
    }
    e->accept();
}
void ImageView::keyReleaseEvent(QKeyEvent* e){
    if(e->key()==Qt::Key_Space&&holdOriginal){
        if(!e->isAutoRepeat()){holdOriginal=false;update();}
        e->accept();return;
    }
    QWidget::keyReleaseEvent(e);
}
void ImageView::focusOutEvent(QFocusEvent* e){
    holdOriginal=false;update();QWidget::focusOutEvent(e);
}
