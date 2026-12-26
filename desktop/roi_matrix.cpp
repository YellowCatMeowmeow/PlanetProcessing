#include "roi_matrix.h"
#include "workspace.h"
#include "core.h"
#include <QtWidgets>
#include <QtConcurrentRun>

namespace {
constexpr int side=128;
struct Patch {sms::Image pixels;QSize canvas;QPoint origin;};
using Matrix=QVector<QVector<Patch>>;
Matrix samplePatches(QStringList paths,QList<QPoint> centers){
    Matrix grid;
    for(auto& path:paths){
        QVector<Patch> column;
        try{
            auto in=sms::readImage(path.toStdWString());
            for(auto center:centers){
                const int w=qMin(in.w,side),h=qMin(in.h,side);
                int x0=qBound(0,in.w*center.x()/100-w/2,in.w-w);
                int y0=qBound(0,in.h*center.y()/100-h/2,in.h-h);
                sms::Image out(w,h,in.c);
                for(int y=0;y<h;++y)std::copy_n(&in.at(x0,y+y0),w*in.c,&out.at(0,y));
                column.append({std::move(out),{in.w,in.h},{x0,y0}});
            }
        }catch(const std::exception&){column.clear();}
        grid.append(std::move(column));
    }
    return grid;
}
QWidget* tile(const Patch& patch,const Patch* reference,int mode){
    const auto& im=patch.pixels;
    if(mode==2&&(!reference||patch.canvas!=reference->canvas||im.c!=reference->pixels.c))return new QLabel("画幅或通道不同，无法相减");
    QImage image(im.w,im.h,QImage::Format_RGB32);
    double sum=0,sq=0;int high=0,n=0;
    for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x){
        int rgb[3]={};
        for(int c=0;c<im.c;++c){
            double v=im.at(x,y,c);
            if(!std::isfinite(v))continue;
            sum+=v;sq+=v*v;high+=v>=1;++n;
            if(mode==1&&x>0&&x<im.w-1&&y>0&&y<im.h-1)
                v+=v-.25*(im.at(x-1,y,c)+im.at(x+1,y,c)+im.at(x,y-1,c)+im.at(x,y+1,c));
            if(mode==2)v=.5+4*(v-reference->pixels.at(x,y,c));
            rgb[c]=int(std::clamp(v,0.,1.)*255+.5);
        }
        if(im.c==1)rgb[1]=rgb[2]=rgb[0];
        image.setPixel(x,y,qRgb(rgb[0],rgb[1],rgb[2]));
    }
    auto* cell=new QWidget;auto* column=new QVBoxLayout(cell);column->setContentsMargins(2,2,2,2);
    auto* picture=new QLabel;picture->setAlignment(Qt::AlignCenter);picture->setPixmap(QPixmap::fromImage(image));column->addWidget(picture);
    n=qMax(1,n);
    auto* stats=new QLabel(QString("σ %1  饱和 %2%").arg(std::sqrt(qMax(0.,sq/n-sum*sum/n/n)),0,'f',4).arg(100.*high/n,0,'f',1));
    stats->setAlignment(Qt::AlignCenter);stats->setToolTip(QString("原图采样 · 左上角 %1,%2 · %3 × %4 · σ 为原始样本标准差").arg(patch.origin.x()).arg(patch.origin.y()).arg(im.w).arg(im.h));
    column->addWidget(stats);return cell;
}
}
QWidget* makeRoiMatrix(Workspace& host,const QStringList& paths,const QStringList& names){
    auto* pane=new QWidget;pane->setObjectName("roiMatrix");
    auto* box=new QVBoxLayout(pane);
    auto* line=new QHBoxLayout;box->addLayout(line);
    auto* mode=new QComboBox;mode->addItems({"原生像素","统一轻锐化","与首列差值 ×4（中灰为零）"});
    line->addWidget(mode);auto* refresh=new QPushButton("更新检查位置");line->addWidget(refresh);
    auto* status=new QLabel;line->addWidget(status);line->addStretch();
    auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);box->addWidget(scroll);
    auto* area=new QWidget;scroll->setWidget(area);auto* grid=new QGridLayout(area);
    auto* watch=new QFutureWatcher<Matrix>(pane);
    QVector<QPair<QSpinBox*,QSpinBox*>> points;
    for(int i=0;i<3;++i){
        auto* panel=new QWidget;auto* form=new QFormLayout(panel);auto* x=new QSpinBox;auto* y=new QSpinBox;
        for(auto* spin:{x,y}){spin->setRange(0,100);spin->setSuffix("%");}
        x->setValue(i==0?50:i==1?84:5);y->setValue(i==2?5:50);
        form->addRow(new QLabel(QStringList{"盘面","盘缘","背景"}[i]));form->addRow("X",x);form->addRow("Y",y);
        points.append(qMakePair(x,y));grid->addWidget(panel,i+1,0);
    }
    for(int j=0;j<paths.size();++j){
        auto* head=new QPushButton(names.value(j,QFileInfo(paths[j]).fileName()));head->setToolTip(paths[j]);
        grid->addWidget(head,0,j+1);
        QObject::connect(head,&QPushButton::clicked,&host,[&host,path=paths[j]]{host.openAsset(path);});
    }
    auto display=[=]{
        if(!watch->isFinished()||watch->isCanceled())return;
        auto matrix=watch->result();
        for(int j=0;j<matrix.size();++j)for(int i=0;i<3;++i){
            if(auto* old=grid->itemAtPosition(i+1,j+1))delete old->widget();
            const Patch* ref=matrix.front().isEmpty()?nullptr:&matrix.front()[i];
            grid->addWidget(matrix[j].isEmpty()?new QLabel("原图不可读"):tile(matrix[j][i],ref,mode->currentIndex()),i+1,j+1);
        }
        refresh->setEnabled(true);status->setText("128 px · 统计来自原片 · 差值要求同一坐标系");
        pane->setProperty("ready",true);
    };
    QObject::connect(watch,&QFutureWatcher<Matrix>::finished,pane,display);
    QObject::connect(mode,&QComboBox::currentIndexChanged,pane,display);
    QObject::connect(refresh,&QPushButton::clicked,pane,[=]{
        refresh->setEnabled(false);status->setText("正在读取…");QList<QPoint> centers;
        for(auto pair:points)centers.append(QPoint(pair.first->value(),pair.second->value()));
        watch->setFuture(QtConcurrent::run(samplePatches,paths,centers));
    });
    refresh->click();return pane;
}
