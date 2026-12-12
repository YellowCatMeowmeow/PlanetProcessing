#include "solar_review.h"
#include "solar_frame_selection.h"
#include "solar_sequence_list.h"
#include "solar.hpp"
#include "core.h"
#include "preview_client.h"
#include <QtWidgets>
#include <QtConcurrentRun>
#include <cmath>

#include "solar_scan.h"
#include "observation.h"
namespace SolarScan {
void inspectFrames(QPromise<Scan>& progress,QString path){
    Scan result;
    try{
        auto sequence=solar::loadSequence(path.toStdWString(),false);
        const int count=int(sequence.frames.size());
        progress.setProgressRange(0,count);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        const int side=qBound(1,int(std::sqrt(double(48*1024*1024)/qMax(1,count))),176);
        auto& frames=result.frames;frames.reserve(count);
        for(int i=0;i<count;++i){
            if(progress.isCanceled())return;
            const auto& item=sequence.frames[i];
            const QFileInfo file(QString::fromStdWString(item.path.wstring()));
            hash.addData(file.canonicalFilePath().toUtf8()+'\0'+QByteArray::number(file.size())+'/'+QByteArray::number(file.lastModified().toMSecsSinceEpoch())+'/'+QByteArray::number(qulonglong(item.recordingIndex))+'\n');
            Sample s;s.original=int(item.recordingIndex)+1;
            try{
                try{
                    if(sequence.recording){
                        if(sequence.recording->info.hasTimestamps){
                            s.clock=sequence.recording->timestamp(item.recordingIndex)/10000;s.timeSource="SER UTC";
                        }
                    }else{
                        s.clock=sms::readObservation(item.path).ticks/10000;
                        if(s.clock)s.timeSource="头部 UTC";
                        else if(auto t=solar::captureTime(item.path,0)){
                            s.clock=sms::parseUtc(*t)/10000;s.timeSource="文件名";
                        }
                    }
                }catch(const std::exception&){}
                sms::RasterSize full;constexpr sms::RasterSize limit{192,192};
                sms::Image raw;
                if(auto& reader=sequence.recording){
                    full={reader->info.w,reader->info.h};auto size=full.fit(limit);
                    raw=reader->sampledFrame(item.recordingIndex,size.w,size.h);
                }else raw=sms::readImageSampled(item.path,nullptr,limit,full);
                if(raw.empty())throw std::runtime_error("empty");
                s.size={full.w,full.h};
                auto gray=sms::gray(std::move(raw));solar::Image thumb;
                thumb.w=gray.w;thumb.h=gray.h;thumb.p=std::move(gray.p);
                s.disk=solar::detectDisk(thumb);
                QImage image(thumb.w,thumb.h,QImage::Format_Grayscale8);
                for(int y=0;y<thumb.h;++y){
                    auto* line=image.scanLine(y);
                    for(int x=0;x<thumb.w;++x)line[x]=uchar(255*std::clamp(thumb.at(x,y),0.f,1.f));
                }
                s.thumbnail=image.scaled(side,side,Qt::KeepAspectRatio,Qt::SmoothTransformation);
                if(s.disk.valid){
                    s.disk.x*=double(full.w)/thumb.w;s.disk.y*=double(full.h)/thumb.h;
                    s.disk.r*=double(full.w)/thumb.w;
                }
                for(int y=1;y<thumb.h;++y)for(int x=1;x<thumb.w;++x){
                    const auto p=thumb.at(x,y);
                    s.brightness+=std::max(0.f,p);
                    s.sharpness+=std::abs(p-thumb.at(x-1,y))+std::abs(p-thumb.at(x,y-1));
                }
                s.sharpness/=std::max(1e-8,s.brightness);
                s.brightness/=std::max(1,(thumb.w-1)*(thumb.h-1));
            }catch(const std::exception&){s.reasons<<"无法解码，检查源文件";}
            frames.append(s);progress.setProgressValue(i+1);
        }
        result.stamp=hash.result().toHex();
        QList<double> dt;
        for(int i=1;i<count;++i)if(frames[i-1].clock&&frames[i].clock>frames[i-1].clock)
            dt<<(frames[i].clock-frames[i-1].clock)/1000.;
        std::sort(dt.begin(),dt.end());
        for(int i=0;i<count;++i){
            if(i&&frames[i].clock&&frames[i-1].clock&&!dt.isEmpty()){
                double gap=(frames[i].clock-frames[i-1].clock)/1000.;
                if(gap>1.5*dt[dt.size()/2]||gap<0)frames[i].gap=gap;
            }
            Sample& s=frames[i];if(!s.size.isValid())continue;
            QList<double> levels,sharp,x,y,r,w,h;
            for(int j=qMax(0,i-4);j<=qMin(count-1,i+4);++j){
                if(j==i||!frames[j].size.isValid())continue;
                const Sample& n=frames[j];levels<<n.brightness;sharp<<n.sharpness;w<<n.size.width();h<<n.size.height();
                if(n.disk.valid){x<<n.disk.x-n.size.width()*.5;y<<n.disk.y-n.size.height()*.5;r<<n.disk.r;}
            }
            if(levels.isEmpty())continue;
            auto mid=[](QList<double>& values){
                std::sort(values.begin(),values.end());auto n=values.size();return .5*(values[(n-1)/2]+values[n/2]);
            };
            const double base=mid(levels);
            if(base>1e-6&&std::abs(s.brightness/base-1)>.2)
                s.reasons<<QString("亮度变化 %1%").arg(qRound((s.brightness/base-1)*100));
            if(s.sharpness<mid(sharp)*.62)s.reasons<<"细节明显减弱";
            if(std::abs(s.size.width()/mid(w)-1)>.08||std::abs(s.size.height()/mid(h)-1)>.08)
                s.reasons<<"画幅变化";
            if(r.size()>=2&&r.size()*2>=levels.size()){
                if(!s.disk.valid)s.reasons<<"盘缘不完整或疑似重影";
                else{
                    double radius=mid(r);
                    if(std::hypot(s.disk.x-s.size.width()*.5-mid(x),s.disk.y-s.size.height()*.5-mid(y))>.08*radius)
                        s.reasons<<"盘心偏移";
                    if(std::abs(s.disk.r/radius-1)>.08)s.reasons<<"半径跳变";
                }
            }
        }
    }catch(const std::exception&){result.problem="无法读取序列。请确认文件存在，并检查图像或录像是否可打开。";}
    progress.addResult(std::move(result));
}

}
namespace {
using namespace SolarScan;
class Review final : public QDialog {
    QString source;
    QVariantMap params;
    ReviewApply apply;
    QList<Sample> samples;
    QTableWidget* table=new QTableWidget;
    QCheckBox* flagged=new QCheckBox("只看异常帧");
    QLabel* status=new QLabel;
    QPushButton *commit,*key,*report;
    QList<QLabel*> pictures;
    PreviewClient client;
    QStringList ids;
    QFutureWatcher<Scan> scan;
    QMap<int,QVariantMap> keys;
    QUndoStack history;
    struct Edit final : QUndoCommand {
        Review& review;
        int row;
        Qt::CheckState value;
        bool initial=true;
        Edit(Review& r,int i,Qt::CheckState v):review(r),row(i),value(v){}
        void change(Qt::CheckState next){
            {QSignalBlocker block(review.table);review.table->item(row,0)->setCheckState(next);}
            if(review.table->isRowHidden(row))review.flagged->setChecked(false);
            review.table->setCurrentCell(row,1);
        }
        void redo()override{if(!initial)change(value);initial=false;}
        void undo()override{change(value==Qt::Checked?Qt::Unchecked:Qt::Checked);}
    };
    void showNeighbors(){
        for(auto id:ids)client.cancel(id);ids.clear();
        int row=table->currentRow();
        for(int k=0;k<3;++k){
            auto* label=pictures[k];int i=row+k-1;label->clear();
            if(row<0||i<0||i>=samples.size()){label->setText("—");continue;}
            label->setText("载入中…");
            ids<<client.send({{"op","preview"},{"path",source},{"frame",i},{"solar_sequence",true},{"max_size",360}},
                [label](QJsonObject data){
                    auto image=PreviewClient::decodeImage(data);
                    if(image.isNull())label->setText("此帧无法显示");
                    else label->setPixmap(QPixmap::fromImage(image.scaled(label->size(),Qt::KeepAspectRatio,Qt::SmoothTransformation)));
                });
        }
        key->setEnabled(row>=0&&!params.value("layer-recipe").toMap().isEmpty());
    }
    void filter(){
        int first=-1,n=0;
        for(int i=0;i<samples.size();++i){
            bool suspect=!samples[i].reasons.isEmpty();n+=suspect;
            table->setRowHidden(i,flagged->isChecked()&&!suspect);
            if(first<0&&!table->isRowHidden(i))first=i;
        }
        status->setText(QString("已扫描 %1 帧，建议复核 %2 帧。勾选表示保留，系统不会自行剔除。").arg(samples.size()).arg(n));
        table->setCurrentCell(first,1);
        if(first<0)showNeighbors();
    }
    void populate(Scan result){
        if(!result.problem.isEmpty()){status->setText(result.problem);return;}
        samples=std::move(result.frames);
        auto saved=params.value("screen-selection").toMap();
        QBitArray drop(samples.size());
        if(!saved.isEmpty()&&QFileInfo(saved["source"].toString())==QFileInfo(source)){
            try{
                if(saved["count"].toInt()!=samples.size())throw std::runtime_error("count");
                for(auto [a,b]:pp::parseSolarFrameRanges(saved["excluded"].toString().toStdString(),samples.size()))
                    drop.fill(true,a,b);
            }catch(...){status->setText("筛帧清单与素材不符，请先核对原序列。");return;}
        }
        table->setRowCount(samples.size());
        for(int i=0;i<samples.size();++i){
            const auto& s=samples[i];
            auto* box=new QTableWidgetItem;box->setCheckState(drop.testBit(i)?Qt::Unchecked:Qt::Checked);
            table->setItem(i,0,box);
            table->setItem(i,1,new QTableWidgetItem(QString::number(s.original)));
            table->setItem(i,2,new QTableWidgetItem(s.reasons.join(" · ")));
            table->setItem(i,3,new QTableWidgetItem(QString("%1 × %2").arg(s.size.width()).arg(s.size.height())));
        }
        connect(table,&QTableWidget::itemChanged,this,[this](QTableWidgetItem* item){
            if(item->column()==0)history.push(new Edit(*this,item->row(),item->checkState()));
        });
        commit->setEnabled(true);report->setEnabled(true);flagged->setEnabled(true);filter();
        setProperty("ready",true);
    }
    void readReport(){
        auto path=QFileDialog::getOpenFileName(this,"打开同一素材导出的盘面估算记录",{},"盘面记录 (estimated-disks.json)");
        if(path.isEmpty())return;
        QFile file(path);
        if(!file.open(QIODevice::ReadOnly)||file.size()>16*1024*1024){status->setText("无法打开盘面记录");return;}
        auto array=QJsonDocument::fromJson(file.readAll()).array();
        QHash<int,int> mapping;
        for(int i=0;i<samples.size();++i)mapping.insert(samples[i].original,i);
        int found=0;
        for(auto v:array){
            int n=mapping.value(v.toObject()["original_frame"].toInt(),-1);if(n<0)continue;
            auto& s=samples[n];QString text="导出时使用邻帧估算";
            if(!s.reasons.contains(text))s.reasons<<text;
            table->item(n,2)->setText(s.reasons.join(" · "));++found;
        }
        filter();if(!found)status->setText("没有匹配的原帧号。旧记录只有输出序号时，请使用本次自动扫描结果。");
    }
    void setKey(){
        int i=table->currentRow();if(i<0)return;
        const auto& s=samples[i];
        QDialog dlg(this);dlg.setWindowTitle(QString("原帧 %1 · 修正盘面").arg(s.original));
        auto* form=new QFormLayout(&dlg);
        auto* help=new QLabel("输入稳像后线性画布上的像素坐标。应用到当前配方中跟随盘面的蒙版。");
        help->setWordWrap(true);form->addRow(help);
        auto field=[&](QString title,double value){
            auto* spin=new QDoubleSpinBox;spin->setRange(0,100000);spin->setValue(value);form->addRow(title,spin);return spin;
        };
        auto old=keys.value(i);
        auto* x=field("盘心 X",old.value("x",s.disk.valid?s.disk.x:s.size.width()*.5).toDouble());
        auto* y=field("盘心 Y",old.value("y",s.disk.valid?s.disk.y:s.size.height()*.5).toDouble());
        auto* r=field("半径",old.value("r",s.disk.valid?s.disk.r:s.size.height()*.4).toDouble());r->setMinimum(.01);
        auto* ok=new QPushButton("记录关键帧");form->addRow(ok);
        connect(ok,&QPushButton::clicked,&dlg,&QDialog::accept);
        if(dlg.exec()){
            keys[i]={{"frame",s.original-1},{"x",x->value()},{"y",y->value()},{"r",r->value()}};
            table->item(i,2)->setText(s.reasons.join(" · ")+"  ✓ 手动盘面");
        }
    }
    void save(){
        QBitArray drop(samples.size());
        for(int i=0;i<samples.size();++i)drop[i]=table->item(i,0)->checkState()!=Qt::Checked;
        if(drop.count(false)==0){status->setText("请至少保留一帧");return;}
        auto recipe=params.value("layer-recipe").toMap();
        if(!keys.isEmpty()){
            int changed=0;
            std::function<QVariantList(QVariantList)> visit=[&](QVariantList entries){
                for(auto& entry:entries){
                    auto layer=entry.toMap();auto mask=layer["mask"].toMap();
                    if(layer["kind"]=="group")layer["layers"]=visit(layer["layers"].toList());
                    if(mask["space"]=="disk"){
                        auto list=mask["originalKeys"].toList();
                        for(const auto& k:keys){
                            list.removeIf([&](const QVariant& v){return v.toMap()["frame"]==k["frame"];});list<<k;
                        }
                        mask["originalKeys"]=list;layer["mask"]=mask;++changed;
                    }
                    entry=layer;
                }
                return entries;
            };
            recipe["layers"]=visit(recipe["layers"].toList());
            if(!changed){status->setText("当前配方没有跟随盘面的蒙版，请先添加盘面蒙版或清除关键帧。");return;}
        }
        apply(drop,keys.isEmpty()?QVariantMap{}:recipe);accept();
    }
public:
    Review(QWidget* parent,QString path,QVariantMap settings,ReviewApply callback)
        :QDialog(parent),source(path),params(settings),apply(callback){
        setWindowTitle("太阳序列 · 异常帧复核");setObjectName("solarReview");resize(980,690);
        auto* box=new QVBoxLayout(this);
        auto* tools=new QHBoxLayout;box->addLayout(tools);
        flagged->setChecked(true);flagged->setEnabled(false);tools->addWidget(flagged);
        report=new QPushButton("载入盘面估算记录…");report->setEnabled(false);tools->addWidget(report);
        key=new QPushButton("设盘面关键帧…");key->setEnabled(false);key->setToolTip("需要先载入包含盘面蒙版的图层配方");tools->addWidget(key);
        auto* clear=new QPushButton("撤销本次关键帧");tools->addWidget(clear);tools->addStretch();
        for(bool redo:{false,true}){
            auto* action=redo?history.createRedoAction(this,"重做"):history.createUndoAction(this,"撤销");
            action->setShortcut(redo?QKeySequence::Redo:QKeySequence::Undo);
            action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
            auto* button=new QToolButton;button->setDefaultAction(action);tools->addWidget(button);addAction(action);
            action->setObjectName(redo?"redoReview":"undoReview");
        }
        auto* progress=new QProgressBar;box->addWidget(progress);
        auto* photos=new QHBoxLayout;box->addLayout(photos,2);
        for(auto label:{"上一帧","当前帧","下一帧"}){
            auto* col=new QVBoxLayout;photos->addLayout(col,1);
            auto* title=new QLabel(label);title->setAlignment(Qt::AlignCenter);col->addWidget(title);
            auto* p=new QLabel("—");p->setMinimumSize(100,100);p->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
            p->setAlignment(Qt::AlignCenter);p->setStyleSheet("background:#11151a;color:#eff3fa;");
            pictures<<p;col->addWidget(p,1);
        }
        table->setObjectName("reviewRows");table->setColumnCount(4);table->setHorizontalHeaderLabels({"保留","原帧号","建议复核原因","画幅"});
        table->verticalHeader()->hide();table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);table->setColumnWidth(0,60);table->setColumnWidth(3,145);
        table->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Stretch);box->addWidget(table,2);
        status->setText("扫描盘面、亮度及清晰度…  可以随时取消，原清单不变。");box->addWidget(status);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");box->addWidget(buttons);
        for(bool keep:{false,true}){
            auto* b=buttons->addButton(keep?"保留并前进":"排除并前进",QDialogButtonBox::ActionRole);
            connect(b,&QPushButton::clicked,this,[this,keep]{
                int row=table->currentRow();if(row<0)return;
                table->item(row,0)->setCheckState(keep?Qt::Checked:Qt::Unchecked);
                while(++row<table->rowCount())if(!table->isRowHidden(row)){table->setCurrentCell(row,1);break;}
            });
        }
        commit=buttons->addButton("应用复核结果",QDialogButtonBox::AcceptRole);commit->setEnabled(false);
        commit->setObjectName("applyReview");
        connect(commit,&QPushButton::clicked,this,[this]{save();});
        connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
        connect(key,&QPushButton::clicked,this,[this]{setKey();});
        connect(clear,&QPushButton::clicked,this,[this]{keys.clear();for(int i=0;i<samples.size();++i)table->item(i,2)->setText(samples[i].reasons.join(" · "));});
        connect(report,&QPushButton::clicked,this,[this]{readReport();});
        connect(flagged,&QCheckBox::toggled,this,[this]{filter();});
        connect(table,&QTableWidget::currentCellChanged,this,[this]{showNeighbors();});
        connect(&scan,&QFutureWatcher<Scan>::progressRangeChanged,progress,&QProgressBar::setRange);
        connect(&scan,&QFutureWatcher<Scan>::progressValueChanged,progress,&QProgressBar::setValue);
        connect(&scan,&QFutureWatcher<Scan>::finished,this,[this,progress]{
            progress->hide();if(!scan.isCanceled())populate(scan.result());
        });
        scan.setFuture(QtConcurrent::run(inspectFrames,source));
    }
    ~Review()override{scan.cancel();for(auto id:ids)client.cancel(id);}
};
}
void openSolarReview(QWidget* parent,QString source,QVariantMap settings,ReviewApply apply){
    auto* review=new Review(parent,source,settings,std::move(apply));
    review->setAttribute(Qt::WA_DeleteOnClose);review->open();
}
