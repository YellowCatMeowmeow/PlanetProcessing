#include "planet_fit.h"
#include "core.h"
#include <QtWidgets>
#include <QtConcurrentRun>
namespace {
class FitView final : public QWidget {
public:
    QImage image;
    int widthPx=1,heightPx=1;
    double cx=0,cy=0,rx=1,ry=1,north=0,step=.25;
    bool locked=false,rotating=false;
    std::function<void()> changed;
    double scale()const{return std::min(double(width())/widthPx,double(height())/heightPx);}
    QPointF pad()const{return {(width()-scale()*widthPx)/2,(height()-scale()*heightPx)/2};}
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);p.fillRect(rect(),QColor("#101821"));if(image.isNull())return;
        p.setRenderHints(QPainter::Antialiasing|QPainter::SmoothPixmapTransform);
        p.translate(pad());p.scale(scale(),scale());
        p.drawImage(QRectF(0,0,widthPx,heightPx),image);
        p.translate(cx+.5,cy+.5);p.rotate(north);
        p.setPen(QPen(locked?QColor("#f6ad45"):QColor("#42e3bd"),1.3/scale()));
        p.drawEllipse(QRectF(-rx,-ry,2*rx,2*ry));p.drawLine(QPointF(-rx,0),QPointF(rx,0));
        p.drawLine(QPointF(0,-ry*1.1),QPointF(0,ry));
        p.drawEllipse(QPointF(0,-ry),5/scale(),5/scale());
        p.setPen(QPen(QColor(100,230,214,135),1/scale(),Qt::DashLine));
        for(double k:{-.5,.5})p.drawLine(QPointF(-.866*rx,k*ry),QPointF(.866*rx,k*ry));
    }
    void mousePressEvent(QMouseEvent* e)override{
        if(locked||image.isNull())return;
        setFocus();rotating=e->button()==Qt::RightButton;mouseMoveEvent(e);
    }
    void mouseMoveEvent(QMouseEvent* e)override{
        if(locked||image.isNull()||!e->buttons())return;
        auto point=(e->position()-pad())/scale()-QPointF(.5,.5);
        if(rotating)north=std::atan2(point.x()-cx,cy-point.y())*180/3.141592653589793;
        else{cx=qBound(0.,point.x(),widthPx-1.);cy=qBound(0.,point.y(),heightPx-1.);}
        changed();update();
    }
    void keyPressEvent(QKeyEvent* e)override{
        if(locked||image.isNull())return;
        switch(e->key()){
        case Qt::Key_Left:cx=qMax(0.,cx-step);break;
        case Qt::Key_Right:cx=qMin(widthPx-1.,cx+step);break;
        case Qt::Key_Up:cy=qMax(0.,cy-step);break;
        case Qt::Key_Down:cy=qMin(heightPx-1.,cy+step);break;
        default:QWidget::keyPressEvent(e);return;
        }
        changed();update();
    }
};
QImage proxy(QString path){
    try{
        sms::RasterSize full;auto im=sms::gray(sms::readImageSampled(path.toStdWString(),nullptr,{960,960},full));
        QImage picture(im.w,im.h,QImage::Format_Grayscale8);
        for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x)
            picture.scanLine(y)[x]=uchar(255*std::clamp(im.at(x,y),0.f,1.f));
        return picture;
    }catch(const std::exception&){return {};}
}
}
void reviewPlanetFits(QWidget* owner,QString path,int index,std::function<void(QString)> apply){
    if(path.isEmpty())path=QFileDialog::getOpenFileName(owner,"选择「多图盘面定标」的结果",{},"定标记录 (*.json)");
    if(path.isEmpty())return;
    QFile in(path);QJsonObject record;
    if(in.open(QIODevice::ReadOnly))record=QJsonDocument::fromJson(in.readAll()).object();
    auto frames=record["frames"].toArray();
    if(record["format"]!="planetprocessing-derotation-calibrations/1"||frames.isEmpty()){
        QMessageBox::information(owner,"盘缘复核","请选择「多图盘面定标」生成的 JSON 记录。");return;
    }
    QDialog dialog(owner);dialog.setWindowTitle("逐图盘缘与北向复核");dialog.resize(820,610);
    auto* layout=new QVBoxLayout(&dialog);auto* line=new QHBoxLayout;layout->addLayout(line);
    auto* canvas=new FitView;canvas->setMinimumSize(340,320);canvas->setFocusPolicy(Qt::StrongFocus);line->addWidget(canvas,1);
    auto* form=new QFormLayout;line->addLayout(form);
    auto* cursor=new QSpinBox;cursor->setRange(1,int(frames.size()));cursor->setObjectName("planetFitFrame");form->addRow("图像序号",cursor);
    auto* name=new QLabel;name->setWordWrap(true);name->setMaximumWidth(245);form->addRow(name);
    auto* lock=new QCheckBox("锁定本张几何");form->addRow(lock);
    auto spin=[&](QString label,double lo,double hi){
        auto* field=new QDoubleSpinBox;field->setRange(lo,hi);field->setDecimals(3);field->setSingleStep(.25);form->addRow(label,field);return field;
    };
    auto* x=spin("盘心 X",0,999999);auto* y=spin("盘心 Y",0,999999);
    auto* r=spin("赤道半径",1,999999);auto* angle=spin("顺时针北向 °",-360,360);
    auto* step=spin("方向键步长",.01,10);step->setValue(.25);
    auto* tip=new QLabel("左键定位盘心，方向键微移。右键指向北极，绿色椭圆应贴合行星本体。土星请避开环。");
    tip->setWordWrap(true);tip->setMaximumWidth(245);form->addRow(tip);
    auto* actions=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);layout->addWidget(actions);
    auto* save=actions->button(QDialogButtonBox::Save);save->setText("另存定标并带入");
    int current=-1;
    auto publish=[&]{
        if(current<0)return;
        auto obj=frames[current].toObject();
        obj["cx"]=canvas->cx;obj["cy"]=canvas->cy;obj["equatorial_radius_px"]=canvas->rx;
        obj["apparent_polar_radius_px"]=canvas->ry;obj["north_clockwise_deg"]=canvas->north;
        obj["review_locked"]=canvas->locked;frames[current]=obj;
        for(auto* field:{x,y,r,angle})field->setEnabled(!canvas->locked);
        canvas->update();
    };
    auto reflect=[&]{
        QSignalBlocker b1(x),b2(y),b3(r),b4(angle),b5(lock);
        x->setValue(canvas->cx);y->setValue(canvas->cy);r->setValue(canvas->rx);angle->setValue(canvas->north);lock->setChecked(canvas->locked);
        for(auto* field:{x,y,r,angle})field->setEnabled(!canvas->locked);
    };
    canvas->changed=[&]{reflect();publish();};
    for(auto* field:{x,y,r,angle})QObject::connect(field,&QDoubleSpinBox::valueChanged,&dialog,[&]{
        canvas->cx=x->value();canvas->cy=y->value();canvas->north=angle->value();canvas->ry*=r->value()/canvas->rx;canvas->rx=r->value();publish();
    });
    QObject::connect(lock,&QCheckBox::toggled,&dialog,[&](bool enabled){canvas->locked=enabled;publish();});
    QObject::connect(step,&QDoubleSpinBox::valueChanged,&dialog,[&](double d){canvas->step=d;});
    auto select=[&](int pos){
        current=pos-1;auto obj=frames[current].toObject();auto file=obj["file"].toString();
        canvas->image={};canvas->widthPx=qMax(1,obj["width"].toInt());canvas->heightPx=qMax(1,obj["height"].toInt());
        canvas->locked=obj["review_locked"].toBool();canvas->cx=obj["cx"].toDouble();canvas->cy=obj["cy"].toDouble();
        canvas->north=obj["north_clockwise_deg"].toDouble();canvas->rx=qMax(1.,obj["equatorial_radius_px"].toDouble());canvas->ry=obj["apparent_polar_radius_px"].toDouble();
        {QSignalBlocker bx(x),by(y);x->setMaximum(canvas->widthPx-1.);y->setMaximum(canvas->heightPx-1.);}
        reflect();canvas->update();name->setText(QFileInfo(file).fileName()+" · "+obj["time_source"].toString());
        auto* watcher=new QFutureWatcher<QImage>(&dialog);
        QObject::connect(watcher,&QFutureWatcherBase::finished,&dialog,[&,watcher,pos]{
            watcher->deleteLater();if(current!=pos-1)return;
            canvas->image=watcher->result();canvas->update();if(canvas->image.isNull())name->setText("源图缺失，请重新定位素材");
        });
        watcher->setFuture(QtConcurrent::run(proxy,file));
    };
    cursor->setValue(qBound(1,index+1,int(frames.size())));select(cursor->value());
    QObject::connect(cursor,&QSpinBox::valueChanged,&dialog,select);
    QObject::connect(actions,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(actions,&QDialogButtonBox::accepted,&dialog,[&]{
        auto out=QFileDialog::getSaveFileName(&dialog,"另存盘面定标",QFileInfo(path).dir().filePath("reviewed.json"),"JSON (*.json)");
        if(out.isEmpty())return;
        if(QFileInfo(out)==QFileInfo(path)){name->setText("请选择新的文件名，保留原记录");return;}
        record["frames"]=frames;auto bytes=QJsonDocument(record).toJson();
        QSaveFile output(out);
        if(!output.open(QIODevice::WriteOnly)||output.write(bytes)!=bytes.size()||!output.commit()){name->setText("请检查输出目录权限和可用空间");return;}
        apply(out);dialog.accept();
    });
    dialog.exec();
}
