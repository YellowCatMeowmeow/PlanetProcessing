#include "solar_regions.h"
#include <QtWidgets>

namespace {
QRectF region(QString csv){
    auto v=csv.split(',');
    return {v.value(0).toDouble(),v.value(1).toDouble(),v.value(2).toDouble(),v.value(3).toDouble()};
}
QString encode(QRectF r){
    if(r.isEmpty())return {};
    return QString("%1,%2,%3,%4").arg(r.x(),0,'f',7).arg(r.y(),0,'f',7).arg(r.width(),0,'f',7).arg(r.height(),0,'f',7);
}
class Regions final : public QWidget {
public:
    QImage image;
    QRectF meter,protect;
    QPointF start;
    bool exclude=false;
    QRectF bounds()const{
        auto size=image.size().scaled(this->size(),Qt::KeepAspectRatio);
        return {QPointF((width()-size.width())*.5,(height()-size.height())*.5),QSizeF(size)};
    }
    QPointF normalized(QPointF p)const{
        auto b=bounds();
        return {qBound(0.,(p.x()-b.x())/b.width(),1.),qBound(0.,(p.y()-b.y())/b.height(),1.)};
    }
    void mousePressEvent(QMouseEvent* e)override{start=normalized(e->position());}
    void mouseMoveEvent(QMouseEvent* e)override{
        if(e->buttons()&Qt::LeftButton){(exclude?protect:meter)=QRectF(start,normalized(e->position())).normalized();update();}
    }
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);auto b=bounds();p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.fillRect(rect(),Qt::black);p.drawImage(b,image);
        for(auto r:{meter,protect})if(!r.isEmpty()){
            p.setPen(QPen(r==meter?QColor("#5bffd3"):QColor("#ff9465"),2));
            p.drawRect(QRectF(b.x()+r.x()*b.width(),b.y()+r.y()*b.height(),r.width()*b.width(),r.height()*b.height()));
        }
    }
};
}
QVariantMap solarRegions(QWidget* owner,const SolarScan::Sample& ref,const QVariantMap& params){
    if(ref.thumbnail.isNull())return {};
    QDialog dialog(owner);dialog.setWindowTitle(QString("时序局部平场 · 参考原帧 %1").arg(ref.original));
    auto* box=new QVBoxLayout(&dialog);
    auto* mode=new QComboBox;mode->addItems({"青色 · 安静区，固定局部平场的亮度基准","橙色 · 保护活动区，不参与估计，不施加局部补偿"});
    auto* line=new QHBoxLayout;box->addLayout(line);line->addWidget(mode);
    auto* clear=new QPushButton("清除此区");line->addWidget(clear);
    auto* canvas=new Regions;canvas->setMinimumSize(365,320);canvas->image=ref.thumbnail;
    canvas->meter=region(params["flat-meter"].toString());canvas->protect=region(params["flat-protect"].toString());
    canvas->setCursor(Qt::CrossCursor);box->addWidget(canvas,1);
    QObject::connect(mode,&QComboBox::currentIndexChanged,&dialog,[canvas](int i){canvas->exclude=i==1;});
    QObject::connect(clear,&QPushButton::clicked,&dialog,[canvas]{(canvas->exclude?canvas->protect:canvas->meter)={};canvas->update();});
    auto* tip=new QLabel("在参考帧上拖出矩形。两区随稳像画布固定，保护区仍会应用全局亮度匹配。基准区建议宽高大于画面的 5%。");
    tip->setWordWrap(true);box->addWidget(tip);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);box->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    dialog.resize(610,630);
    if(dialog.exec()!=QDialog::Accepted)return {};
    return {{"flat-meter",encode(canvas->meter)},{"flat-protect",encode(canvas->protect)}};
}

// Proxy-only tracking. Do not turn weak correlations into geometrical corrections.
QList<QPointF> trackRegion(const QList<SolarScan::Sample>& frames,int ref,QString area){
    auto box=region(area);if(box.isEmpty())return {};
    const auto& src=frames[ref].thumbnail;
    auto center=box.center();
    auto w=qBound(3,int(src.width()*box.width()*.5),16),h=qBound(3,int(src.height()*box.height()*.5),16);
    QList<QPointF> out(frames.size(),QPointF(-1,-1));out[ref]=center;
    QPoint a(qRound(center.x()*src.width()),qRound(center.y()*src.height()));
    if(!src.rect().contains(QRect(a-QPoint(w,h),a+QPoint(w,h))))return {};
    for(int dir:{-1,1}){
        QPointF previous=center;
        for(int i=ref+dir;i>=0&&i<frames.size();i+=dir){
            if(frames[qMax(i,i-dir)].gap)break;
            auto& target=frames[i].thumbnail;
            QPoint pos(qRound(previous.x()*target.width()),qRound(previous.y()*target.height()));
            double best=.6;QPoint pick(-1,-1);
            for(int dy=-4;dy<=4;++dy)for(int dx=-4;dx<=4;++dx){
                QPoint b=pos+QPoint(dx,dy);
                if(!target.rect().contains(QRect(b-QPoint(w,h),b+QPoint(w,h))))continue;
                double sx=0,sy=0,xx=0,yy=0,xy=0,n=0;
                for(int y=-h;y<=h;++y)for(int x=-w;x<=w;++x){
                    double u=src.constScanLine(a.y()+y)[a.x()+x],v=target.constScanLine(b.y()+y)[b.x()+x];
                    sx+=u;sy+=v;xx+=u*u;yy+=v*v;xy+=u*v;++n;
                }
                double score=(n*xy-sx*sy)/std::sqrt(qMax(1.,(n*xx-sx*sx)*(n*yy-sy*sy)));
                if(score>best){best=score;pick=b;}
            }
            if(pick.x()<0)break;
            out[i]=previous=QPointF(double(pick.x())/target.width(),double(pick.y())/target.height());
        }
    }
    return out;
}
