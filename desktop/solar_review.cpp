#include "solar_review.h"
#include "solar_frame_selection.h"
#include "preview_client.h"
#include <QtWidgets>
#include <QtConcurrentRun>
#include <cmath>

#include "solar_scan.h"
namespace {
using namespace SolarScan;
class ReviewPicture final : public QLabel {
    QImage original,image;
    double gain=1;
    QList<QRectF> overlay;
    void paintEvent(QPaintEvent* event)override{
        QLabel::paintEvent(event);
        if(image.isNull())return;
        QRect view(QPoint(),image.size().scaled(size(),Qt::KeepAspectRatio));
        view.moveCenter(rect().center());
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(view,image);
        painter.setPen(QPen(QColor("#ffb33d"),1.5));
        painter.setBrush(QColor(255,160,40,30));
        for(const auto& r:overlay)
            painter.drawRect(QRectF(view.x()+view.width()*r.x(),view.y()+view.height()*r.y(),
                                    view.width()*r.width(),view.height()*r.height()));
    }
public:
    void display(const QImage& next,const QString& fallback={}){
        original=next;
        setText(next.isNull()?fallback:QString());
        setGain(gain);
    }
    void setGain(double k){
        gain=k;
        image=original;
        if(!original.isNull()&&gain>1){
            image=original.convertToFormat(QImage::Format_RGB32);
            std::array<int,256> lut;
            for(int i=0;i<256;++i)lut[i]=qMin(255,qRound(i*gain));
            for(int y=0;y<image.height();++y){
                auto* line=reinterpret_cast<QRgb*>(image.scanLine(y));
                for(int x=0;x<image.width();++x){
                    const auto p=line[x];line[x]=qRgb(lut[qRed(p)],lut[qGreen(p)],lut[qBlue(p)]);
                }
            }
        }
        update();
    }
    void mark(const Sample* s){
        overlay.clear();
        if(s&&s->disk.valid&&s->size.isValid()){
            const auto& d=s->disk;
            for(int i=0;i<81;++i)if(s->shadow.test(i)){
                const auto side=.18*d.r;
                overlay.append({(d.x+side*(i%9-4.5))/s->size.width(),
                                (d.y+side*(i/9-4.5))/s->size.height(),
                                side/s->size.width(),side/s->size.height()});
            }
        }
        setProperty("shadowCells",overlay.size());
        update();
    }
};

class Review final : public QDialog {
    QString source;
    QVariantMap params;
    ReviewApply apply;
    QList<Sample> samples;
    QTableWidget* table=new QTableWidget;
    enum Filter { Suspects,Shadows,Flats,All,Meridian };
    QComboBox* flagged=new QComboBox;
    QCheckBox* highlight=new QCheckBox("标出疑似云影");
    QCheckBox* brighten=new QCheckBox("联动增亮");
    QMap<int,QString> flatNotes;
    QMap<int,QJsonObject> linear;
    QLabel* status=new QLabel;
    QPushButton *commit,*key,*report,*exportTable;
    QList<ReviewPicture*> pictures;
    QTimer refresh;
    PreviewClient client;
    QStringList ids;
    QFutureWatcher<Scan> scan;
    Priority focus=std::make_shared<std::atomic_int>(0);
    bool complete=false;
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
            if(review.table->isRowHidden(row))review.flagged->setCurrentIndex(All);
            review.table->setCurrentCell(row,1);
        }
        void redo()override{if(!initial)change(value);initial=false;}
        void undo()override{change(value==Qt::Checked?Qt::Unchecked:Qt::Checked);}
    };
    void markShadow(){
        const int row=table->currentRow();
        auto* sample=row>=0&&row<samples.size()&&!table->isRowHidden(row)?&samples[row]:nullptr;
        pictures[1]->mark(highlight->isChecked()?sample:nullptr);
    }
    void adjustDisplay(){
        // The same linear display gain preserves relative brightness between
        // the three frames. Base it on small grayscale images, not the order
        // in which the asynchronous full previews happen to arrive.
        const int row=table->currentRow();
        double gain=1;
        if(brighten->isChecked()&&row>=0){
            std::array<int,256> counts{};int n=0;
            for(int i=qMax(0,row-1);i<=qMin(int(samples.size())-1,row+1);++i){
                const auto& im=samples[i].thumbnail;
                for(int y=0;y<im.height();++y){
                    const uchar* line=im.constScanLine(y);
                    for(int x=0;x<im.width();++x)++counts[line[x]];
                    n+=im.width();
                }
            }
            int peak=255,skip=n/500;
            while(peak>0&&(skip-=counts[peak])>=0)--peak;
            if(peak>0)gain=qBound(1.,222./peak,5.);
        }
        brighten->setToolTip(QString("三幅图统一显示倍率 ×%1，仅影响本窗口，原片和输出保持不变。").arg(gain,0,'f',2));
        for(auto* picture:pictures)picture->setGain(gain);
    }
    void showNeighbors(){
        refresh.stop();
        for(auto id:ids)client.cancel(id);ids.clear();
        int row=table->currentRow();
        if(row>=0&&table->isRowHidden(row))row=-1;
        if(row>=0)focus->store(row);
        for(int k=0;k<3;++k){
            int i=row+k-1;
            if(row<0||i<0||i>=samples.size())pictures[k]->display({},"—");
            else pictures[k]->display(samples[i].thumbnail,"载入中…");
        }
        markShadow();adjustDisplay();
        if(row>=0)refresh.start();
        key->setEnabled(complete&&row>=0&&!params.value("layer-recipe").toMap().isEmpty());
    }
    void loadDetails(){
        int row=table->currentRow();
        if(row<0||table->isRowHidden(row))return;
        for(int k=0;k<3;++k){
            int i=row+k-1;
            if(i<0||i>=samples.size())continue;
            ids<<client.send({{"op","preview"},{"path",source},{"frame",i},{"solar_sequence",true},{"max_size",360}},
                [this,k,i](QJsonObject data){
                    auto image=PreviewClient::decodeImage(data);
                    pictures[k]->display(image.isNull()?samples[i].thumbnail:image,"此帧无法显示");
                });
        }
    }
    bool matches(const Sample& s)const{
        switch(flagged->currentIndex()){
        case Shadows:return s.shadow.any();
        case Flats:return flatNotes.contains(s.original);
        case Meridian:return s.meridianTransition;
        case All:return true;
        default:return !s.reasons.isEmpty()||flatNotes.contains(s.original)||s.meridianTransition;
        }
    }
    QString description(int i)const{
        const auto& s=samples[i];
        auto reasons=s.reasons;
        if(flatNotes.contains(s.original))reasons.prepend(flatNotes.value(s.original));
        if(s.meridianTransition){
            auto label=linear.value(s.original)["meridian_transition"].toBool()?QString("翻中天分界"):QString("疑似翻中天");
            if(s.clock)label+=" · "+s.timeSource+" "+QTime::fromMSecsSinceStartOfDay(int(s.clock%86400000)).toString("HH:mm:ss");
            reasons.prepend(label);
        }
        const auto turn=meridianNote(linear.value(s.original));
        if(!turn.isEmpty())reasons.append(turn);
        if(keys.contains(i))reasons.append("✓ 手动盘面");
        return reasons.join(" · ");
    }
    void filter(){
        int first=-1,n=0,clouds=0,flats=0,turns=0;
        for(int i=0;i<samples.size();++i){
            const auto& s=samples[i];clouds+=s.shadow.any();flats+=flatNotes.contains(s.original);
            n+=!s.reasons.isEmpty()||flatNotes.contains(s.original)||s.meridianTransition;
            turns+=s.meridianTransition;
            table->setRowHidden(i,!matches(s));
            if(first<0&&!table->isRowHidden(i))first=i;
        }
        if(complete){
            flagged->setItemText(Suspects,QString("全部异常 (%1)").arg(n));
            flagged->setItemText(Shadows,QString("疑似云影 (%1)").arg(clouds));
            flagged->setItemText(Flats,QString("平场待复核 (%1)").arg(flats));
            flagged->setItemText(All,QString("全部帧 (%1)").arg(samples.size()));
            flagged->setItemText(Meridian,QString("翻中天 (%1)").arg(turns));
        }
        status->setText(complete?QString("已扫描 %1 帧，建议复核 %2 帧。勾选表示手动保留，启用自动筛帧后还会按筛选条件判断。").arg(samples.size()).arg(n)
                                :QString("正在后台扫描，可先浏览和勾选。疑似异常会随邻帧加载更新。"));
        const int row=table->currentRow();
        if(row<0||table->isRowHidden(row))table->setCurrentCell(first,1);
        if(first<0){
            showNeighbors();
            if(complete)status->setText("当前分类没有匹配帧，可切换到「全部帧」查看原片。");
        }else{markShadow();adjustDisplay();}
    }
    void populate(Scan result){
        if(!result.problem.isEmpty()){status->setText(result.problem);return;}
        complete=result.part==Scan::Complete;
        if(complete&&!params.value("solar-report").toString().isEmpty()&&!result.reportMatched)
            setWindowTitle("异常帧复核 · 成片记录无法读取或原片已变化，仅显示本次原片检查");
        if(!samples.isEmpty()){
            int first=-1;
            QSignalBlocker block(table);
            for(int i=0;i<result.frames.size();++i){
                const int row=result.offset+i;
                auto& s=samples[row];s=result.frames[i];
                const auto reason=description(row);
                table->item(row,2)->setText(reason);table->item(row,2)->setToolTip(reason);
                table->item(row,3)->setText(s.size.isValid()?QString("%1 × %2").arg(s.size.width()).arg(s.size.height()):"—");
                if(!complete){
                    bool visible=matches(s);table->setRowHidden(row,!visible);
                    if(first<0&&visible)first=row;
                }
            }
            block.unblock();
            if(!complete){
                int row=table->currentRow();
                if(row<0){if(first>=0)table->setCurrentCell(first,1);}
                else if(table->isRowHidden(row))filter();
                else if(row>=result.offset-1&&row<=result.offset+result.frames.size()){markShadow();adjustDisplay();}
                return;
            }
            finish();return;
        }
        if(result.part==Scan::Batch)return;
        linear=std::move(result.measures);
        for(auto it=linear.cbegin();it!=linear.cend();++it)
            if(it.value()["flat_review"].toBool())flatNotes.insert(it.key(),flatReason(it.value()));
        auto saved=params.value("screen-selection").toMap();
        QBitArray drop(result.frames.size());
        if(!saved.isEmpty()&&QFileInfo(saved["source"].toString())==QFileInfo(source)){
            try{
                if(saved["count"].toInt()!=drop.size())throw std::runtime_error("count");
                for(auto [a,b]:pp::parseSolarFrameRanges(saved["excluded"].toString().toStdString(),drop.size()))
                    drop.fill(true,a,b);
            }catch(...){status->setText("筛帧清单与素材不符，请先核对原序列。");return;}
        }
        samples=std::move(result.frames);
        table->setRowCount(samples.size());
        for(int i=0;i<samples.size();++i){
            const auto& s=samples[i];
            auto* box=new QTableWidgetItem;box->setCheckState(drop.testBit(i)?Qt::Unchecked:Qt::Checked);
            table->setItem(i,0,box);
            table->setItem(i,1,new QTableWidgetItem(QString::number(s.original)));
            auto* reason=new QTableWidgetItem(description(i));reason->setToolTip(reason->text());table->setItem(i,2,reason);
            table->setItem(i,3,new QTableWidgetItem(s.size.isValid()?QString("%1 × %2").arg(s.size.width()).arg(s.size.height()):"—"));
        }
        connect(table,&QTableWidget::itemChanged,this,[this](QTableWidgetItem* item){
            if(item->column()==0)history.push(new Edit(*this,item->row(),item->checkState()));
        });
        flagged->setEnabled(true);
        if(params.value("prefer-flat-review").toBool()&&!flatNotes.isEmpty()){
            QSignalBlocker hold(flagged);
            flagged->setCurrentIndex(Flats);
        }
        if(complete)finish();
        else{filter();setProperty("indexed",true);}
    }
    void finish(){
        commit->setEnabled(true);report->setEnabled(true);exportTable->setEnabled(true);filter();
        key->setEnabled(table->currentRow()>=0&&!params.value("layer-recipe").toMap().isEmpty());
        setProperty("ready",true);
    }
    void saveTable(){
        if(!complete)return;
        auto path=QFileDialog::getSaveFileName(this,"导出所有原帧的复核记录","太阳复核.csv","CSV 表格 (*.csv)");
        if(path.isEmpty())return;
        QSaveFile file(path);
        if(!file.open(QIODevice::WriteOnly)){
            status->setText("无法写入复核表，请检查目标文件夹或文件是否被占用。");return;
        }
        QTextStream out(&file);out.setEncoding(QStringConverter::Utf8);out.setGenerateByteOrderMark(true);
        out<<"清单序号,原帧号,手选保留,拍摄时刻,时间来源,与前帧间隔(秒),宽,高,缩略图平均亮度,相对细节,疑似云影格数,"
             "上次测光,校正后亮度,实际增益,平场峰值,平场有效覆盖率,平场邻帧数,平场限幅格数,复核原因\r\n";
        for(int i=0;i<samples.size();++i){
            const auto& s=samples[i];
            out<<i+1<<','<<s.original<<','<<(table->item(i,0)->checkState()==Qt::Checked?1:0)<<',';
            if(s.clock)out<<QTime::fromMSecsSinceStartOfDay(int(s.clock%86400000)).toString("HH:mm:ss.zzz");
            out<<','<<s.timeSource<<',';
            if(i>0&&s.clock&&samples[i-1].clock)out<<(s.clock-samples[i-1].clock)/1000.;
            out<<',';
            if(s.size.isValid())out<<s.size.width()<<','<<s.size.height()<<','<<s.brightness<<','<<s.sharpness;
            else out<<",,,";
            out<<','<<int(s.shadow.count());
            const auto m=linear.value(s.original);
            for(const auto* field:{"brightness","corrected","applied_gain","flat_peak","flat_coverage","flat_neighbors","flat_limited"}){
                out<<',';
                if(m[field].isDouble())out<<m[field].toDouble();
            }
            out<<",\""<<description(i).replace("\"","\"\"")<<"\"\r\n";
        }
        out.flush();
        if(out.status()!=QTextStream::Ok||!file.commit()){status->setText("复核记录导出失败，请检查磁盘空间。");return;}
        status->setText(QString("已导出全部 %1 帧复核记录，手选状态仍需点击「应用复核结果」写回。").arg(samples.size()));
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
            table->item(n,2)->setText(description(n));++found;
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
            table->item(i,2)->setText(description(i));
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
        flagged->setObjectName("reviewFilter");flagged->setMinimumContentsLength(13);
        flagged->addItems({"全部异常","疑似云影","平场待复核","全部帧","翻中天"});
        flagged->setEnabled(false);tools->addWidget(flagged);
        highlight->setObjectName("reviewShadowOverlay");highlight->setChecked(true);
        highlight->setToolTip("橙色方格表示相对邻帧明显变暗的采样区，仅用于复核，原片和输出不变。");
        tools->addWidget(highlight);
        brighten->setObjectName("reviewBrighten");brighten->setChecked(true);tools->addWidget(brighten);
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
        auto* progress=scanProgress(scan,this);box->addWidget(progress);
        auto* photos=new QHBoxLayout;box->addLayout(photos,2);
        for(auto label:{"上一帧","当前帧","下一帧"}){
            auto* col=new QVBoxLayout;photos->addLayout(col,1);
            auto* title=new QLabel(label);title->setAlignment(Qt::AlignCenter);col->addWidget(title);
            auto* p=new ReviewPicture;p->setText("—");p->setMinimumSize(100,100);p->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
            if(pictures.size()==1)p->setObjectName("reviewCurrent");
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
        exportTable=buttons->addButton("导出复核表…",QDialogButtonBox::ActionRole);
        exportTable->setObjectName("exportSolarReview");exportTable->setEnabled(false);
        exportTable->setToolTip("按原始顺序将全部帧的手选状态、亮度、细节和复核提示导出为 CSV。当前分类不会限制导出的行。");
        connect(exportTable,&QPushButton::clicked,this,[this]{saveTable();});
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
        connect(clear,&QPushButton::clicked,this,[this]{keys.clear();for(int i=0;i<samples.size();++i)table->item(i,2)->setText(description(i));});
        connect(report,&QPushButton::clicked,this,[this]{readReport();});
        refresh.setSingleShot(true);refresh.setInterval(90);
        connect(&refresh,&QTimer::timeout,this,[this]{loadDetails();});
        connect(highlight,&QCheckBox::toggled,this,[this]{markShadow();});
        connect(brighten,&QCheckBox::toggled,this,[this]{adjustDisplay();});
        connect(flagged,&QComboBox::currentIndexChanged,this,[this]{filter();});
        connect(table,&QTableWidget::currentCellChanged,this,[this]{showNeighbors();});
        connect(&scan,&QFutureWatcher<Scan>::resultReadyAt,this,[this,progress](int index){
            if(scan.isCanceled())return;
            auto update=scan.resultAt(index);
            if(update.part==Scan::Complete){
                progress->hide();
                setProperty("scanCached",update.cached);
            }
            populate(std::move(update));
        });
        focus->store(params.value("reference",1).toInt()-1);
        scan.setFuture(QtConcurrent::run(inspectFrames,source,focus,params.value("solar-report").toString()));
    }
    ~Review()override{scan.cancel();for(auto id:ids)client.cancel(id);}
};
}
void openSolarReview(QWidget* parent,QString source,QVariantMap settings,ReviewApply apply){
    auto* review=new Review(parent,source,settings,std::move(apply));
    review->setAttribute(Qt::WA_DeleteOnClose);review->open();
}
