#include "native_paths.h"
#include "lunar_workbench.h"
#include "workspace.h"
#include "workspace_support.h"
#include "processing_queue.h"
#include "core.h"
#include <QtWidgets>
#include <QtConcurrentRun>

namespace {
struct Frame {
    QString path;
    QSize size;
    QImage proxy;
    sms::Image intensity;
};
QVector<Frame> load(QStringList paths){
    QVector<Frame> frames;
    for(const auto& path:paths){
        try{
            sms::RasterSize size;
            auto im=sms::gray(sms::readImageSampled(path.toStdWString(),nullptr,{640,640},size));
            if(im.empty())return {};
            QImage preview(im.w,im.h,QImage::Format_Grayscale8);
            for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x)
                preview.scanLine(y)[x]=uchar(255*std::clamp(im.at(x,y),0.f,1.f));
            frames.append(Frame{path,{size.w,size.h},preview,std::move(im)});
        }catch(const std::exception&){return {};}
    }
    return frames;
}
struct Match {QPointF offset;double score=-1,gain=1;};
Match matchPair(const Frame& a,const Frame& b){
    auto& ref=a.intensity;auto& src=b.intensity;
    auto score=[&](int dx,int dy,int step){
        double xx=0,yy=0,xy=0,x=0,y=0,n=0;
        for(int j=qMax(0,-dy);j<qMin(src.h,ref.h-dy);j+=step)
            for(int i=qMax(0,-dx);i<qMin(src.w,ref.w-dx);i+=step){
                double u=ref.at(i+dx,j+dy),v=src.at(i,j);
                if(u<=.005||v<=.005||u>=.995||v>=.995)continue;
                x+=u;y+=v;xx+=u*u;yy+=v*v;xy+=u*v;++n;
            }
        if(n<32||n*step*step<.10*qMin(src.w*src.h,ref.w*ref.h))return Match{};
        const double denom=std::sqrt(std::max(0.,(n*xx-x*x)*(n*yy-y*y)));
        if(denom<.00001*n*n)return Match{};
        return Match{QPointF(dx,dy),(n*xy-x*y)/denom,std::clamp(x/y,.4,2.5)};
    };
    Match best;
    int stride=qMax(1,qMax(ref.w,ref.h)/72);
    for(int j=-src.h+stride;j<ref.h;j+=stride)for(int i=-src.w+stride;i<ref.w;i+=stride){
        auto candidate=score(i,j,stride);
        if(candidate.score>best.score)best=candidate;
    }
    auto coarse=best.offset.toPoint();best={};
    for(int j=-stride;j<=stride;++j)for(int i=-stride;i<=stride;++i){
        auto candidate=score(coarse.x()+i,coarse.y()+j,2);
        if(candidate.score>best.score)best=candidate;
    }
    best.offset=QPointF(best.offset.x()*a.size.width()/ref.w,best.offset.y()*a.size.height()/ref.h);
    return best;
}
class Canvas final : public QGraphicsView {
public:
    std::function<void(QPointF)> pin;
    void mousePressEvent(QMouseEvent* e)override{
        if(e->button()==Qt::LeftButton&&pin){pin(mapToScene(e->pos()));return;}
        QGraphicsView::mousePressEvent(e);
    }
    void wheelEvent(QWheelEvent* e)override{
        double k=e->angleDelta().y()>0?1.2:1/1.2;scale(k,k);
    }
};
class Mosaic final : public QWidget {
    Workspace& host;
    QVector<Frame> frames;
    QVector<QGraphicsPixmapItem*> items;
    QVector<double> gains;
    QGraphicsScene scene;
    Canvas* canvas=new Canvas;
    QListWidget* list=new QListWidget;
    QComboBox* anchor=new QComboBox;
    QLabel* hint=new QLabel("正在读取缩略图…");
    QDoubleSpinBox* gain=new QDoubleSpinBox;
    QSpinBox* feather=new QSpinBox;
    QPushButton* save=nullptr;
    QProcess* active=nullptr;
    QVector<QPointF> pins;
    int row()const{return list->currentRow();}
    QTransform matrix(int i)const{
        auto& f=frames[i];
        return QTransform::fromScale(double(f.proxy.width())/f.size.width(),double(f.proxy.height())/f.size.height())*items[i]->sceneTransform();
    }
    void transform(int i,const QTransform& t){
        auto& f=frames[i];
        items[i]->setPos(QPointF());items[i]->setTransform(QTransform::fromScale(double(f.size.width())/f.proxy.width(),double(f.size.height())/f.proxy.height())*t);
    }
    void fit(){
        auto rect=scene.itemsBoundingRect();
        scene.setSceneRect(rect.adjusted(-25,-25,25,25));
        canvas->fitInView(scene.sceneRect(),Qt::KeepAspectRatio);
    }
    void refresh(){
        pins.clear();canvas->pin={};
        if(row()<0)return;
        QSignalBlocker block(gain);gain->setValue(gains[row()]);
        for(int i=0;i<items.size();++i){
            auto* item=items[i];item->setVisible(list->item(i)->checkState()==Qt::Checked);
            item->setOpacity(i==row()&&i!=anchor->currentIndex()?.62:1.);
            item->setZValue(i==row()?2:i==anchor->currentIndex()?1:0);
            item->setFlag(QGraphicsItem::ItemIsMovable,i==row()&&i!=anchor->currentIndex());
        }
        hint->setText("选中分块后拖动定位 · 滚轮缩放 · 底图锁定 · 预览仅显示几何和重叠");
    }
    void controls(){
        int a=anchor->currentIndex(),b=row();if(a==b||b<0)return;
        refresh();hint->setText("依次点底图的两个地貌特征，再在选中分块上按同一顺序点这两处。");
        items[b]->hide();
        canvas->pin=[this,a,b](QPointF point){
            const int index=pins.size()<2?a:b;
            auto uv=matrix(index).inverted().map(point);
            if(!QRectF(QPointF(),frames[index].size).contains(uv))return;
            pins<<point;
            hint->setText(QString("对应点 %1 / 4").arg(pins.size()));
            if(pins.size()==2){items[a]->hide();items[b]->show();items[b]->setOpacity(1);hint->setText("在选中分块上按相同顺序点两处");}
            if(pins.size()<4)return;
            auto u=pins[1]-pins[0],v=pins[3]-pins[2];
            double sq=QPointF::dotProduct(v,v);
            if(sq>4&&QPointF::dotProduct(u,u)>4){
                double x=QPointF::dotProduct(u,v)/sq,y=(v.x()*u.y()-v.y()*u.x())/sq;
                auto t=QTransform::fromTranslate(-pins[2].x(),-pins[2].y())*QTransform(x,y,-y,x,0,0)*QTransform::fromTranslate(pins[0].x(),pins[0].y());
                transform(b,matrix(b)*t);
            }
            QTimer::singleShot(0,this,[this]{refresh();fit();});
        };
    }
    void run(QString output){
        if(output.isEmpty()||active||frames.isEmpty())return;
        if(!output.endsWith(".fits",Qt::CaseInsensitive))output+=".fits";
        QJsonArray tiles;
        for(int i=0;i<items.size();++i){
            auto t=matrix(i);auto& frame=frames[i];
            tiles.append(QJsonObject{{"path",frame.path},{"w",frame.size.width()},{"h",frame.size.height()},
                {"gain",gains[i]},{"enabled",list->item(i)->checkState()==Qt::Checked},
                {"transform",QJsonArray{t.m11(),t.m12(),t.m21(),t.m22(),t.dx(),t.dy()}}});
        }
        auto* job=worker(this);auto* recipe=new QTemporaryFile(job);
        auto bytes=QJsonDocument(QJsonObject{{"tiles",tiles},{"feather",feather->value()},{"version",1}}).toJson();
        if(!recipe->open()||recipe->write(bytes)!=bytes.size()){job->deleteLater();hint->setText("无法写入临时配方");return;}
        recipe->close();active=job;save->setEnabled(false);
        auto reset=[this,job]{active=nullptr;save->setEnabled(true);job->deleteLater();};
        connect(job,&QProcess::finished,this,[=,this](int code,QProcess::ExitStatus exit){
            if(!code&&exit==QProcess::NormalExit){
                hint->setText("拼接完成 · 已同时保存覆盖计数、来源索引和拼接记录");host.openAsset(output);
            }else hint->setText("未生成拼图 · "+QString::fromUtf8(job->readAllStandardError()).trimmed());
            reset();
        });
        connect(job,&QProcess::errorOccurred,this,[=,this](auto error){
            if(error==QProcess::FailedToStart){hint->setText("无法启动图像处理程序");reset();}
        });
        ProcessingQueue::instance().submit(*job,pp::workerPath("pp_image"),{"lunar-mosaic",recipe->fileName(),output},
            {"月面分块拼接",output,[=,this]{ProcessingQueue::instance().cancel(*job);hint->setText("已取消");reset();},[job]{job->kill();}});
        hint->setText("已提交计算队列 · 可在队列中取消");
    }
public:
    Mosaic(Workspace& owner,QStringList paths):host(owner){
        auto* box=new QVBoxLayout(this);auto* tools=new QHBoxLayout;box->addLayout(tools);
        tools->addWidget(new QLabel("底图"));tools->addWidget(anchor);
        auto action=[&](QString name,auto fn){
            auto* btn=new QPushButton(name);tools->addWidget(btn);
            connect(btn,&QPushButton::clicked,this,[this,fn]{if(row()>=0)fn();});return btn;
        };
        action("适合画面",[this]{refresh();fit();});
        action("右转 90°",[this]{if(row()!=anchor->currentIndex()){transform(row(),QTransform().rotate(90)*matrix(row()));fit();}});
        action("水平镜像",[this]{if(row()!=anchor->currentIndex()){transform(row(),QTransform::fromScale(-1,1)*matrix(row()));fit();}});
        action("两点配准",[this]{controls();});
        auto* match=action("自动平移与增益",[this]{
            int a=anchor->currentIndex(),b=row();if(a==b)return;
            auto* watcher=new QFutureWatcher<Match>(this);
            hint->setText("寻找共同地貌…");list->setEnabled(false);anchor->setEnabled(false);
            connect(watcher,&QFutureWatcherBase::finished,this,[=,this]{
                auto m=watcher->result();watcher->deleteLater();list->setEnabled(true);anchor->setEnabled(true);
                if(m.score<.78){hint->setText("未找到可靠重叠，试试两点配准。");return;}
                transform(b,QTransform::fromTranslate(m.offset.x(),m.offset.y())*matrix(a));
                gains[b]=qBound(.1,gains[a]*m.gain,8.);refresh();fit();setProperty("offset",m.offset);
                hint->setText(QString("平移候选 · 相关系数 %1 · 增益 %2 · 请检查重合细节").arg(m.score,0,'f',3).arg(gains[b]));
            });
            watcher->setFuture(QtConcurrent::run(matchPair,frames[a],frames[b]));
        });
        match->setObjectName("matchTile");
        auto* middle=new QHBoxLayout;box->addLayout(middle,1);
        list->setMaximumWidth(215);middle->addWidget(list);canvas->setScene(&scene);middle->addWidget(canvas,1);
        canvas->setBackgroundBrush(QColor("#17212c"));canvas->setRenderHint(QPainter::SmoothPixmapTransform);
        canvas->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
        auto* bottom=new QHBoxLayout;box->addLayout(bottom);
        bottom->addWidget(new QLabel("选中块增益"));gain->setRange(.1,8);gain->setDecimals(4);gain->setSingleStep(.05);
        bottom->addWidget(gain);bottom->addWidget(new QLabel("边缘羽化 px"));feather->setRange(0,4096);feather->setValue(64);bottom->addWidget(feather);
        bottom->addStretch();save=new QPushButton("生成浮点 FITS…");bottom->addWidget(save);
        hint->setWordWrap(true);box->addWidget(hint);
        connect(save,&QPushButton::clicked,this,[this]{run(QFileDialog::getSaveFileName(this,"输出月面拼图",host.resultsDir+"/Moon.fits","FITS (*.fits)"));});
        connect(gain,&QDoubleSpinBox::valueChanged,this,[this](double value){if(row()>=0)gains[row()]=value;});
        auto* watcher=new QFutureWatcher<QVector<Frame>>(this);
        connect(watcher,&QFutureWatcherBase::finished,this,[=,this]{
            frames=watcher->result();watcher->deleteLater();
            if(frames.size()<2){hint->setText("请选择至少两张可读取的图像");return;}
            double x=0;
            for(int i=0;i<frames.size();++i){
                auto& frame=frames[i];items<<scene.addPixmap(QPixmap::fromImage(frame.proxy));gains<<1;
                transform(i,QTransform::fromTranslate(x,0));x+=frame.size.width()*.8;
                auto* label=new QListWidgetItem(QString("%1 · %2").arg(i+1).arg(QFileInfo(frame.path).fileName()),list);
                label->setCheckState(Qt::Checked);label->setToolTip(frame.path);anchor->addItem(QString::number(i+1));
            }
            connect(list,&QListWidget::currentRowChanged,this,[this]{refresh();});
            connect(list,&QListWidget::itemChanged,this,[this]{refresh();});
            connect(anchor,&QComboBox::currentIndexChanged,this,[this]{refresh();});
            list->setCurrentRow(1);fit();setProperty("ready",true);
        });
        watcher->setFuture(QtConcurrent::run(load,paths));
    }
};
}
QWidget* makeLunarWorkbench(Workspace& host,QStringList paths){return new Mosaic(host,std::move(paths));}
