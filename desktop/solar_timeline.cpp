#include "solar_timeline.h"
#include "solar_scan.h"
#include "solar_regions.h"
#include "solar_frame_selection.h"
#include "solar_frame_list.h"
#include <QtWidgets>
#include <QtConcurrentRun>

namespace {
using namespace SolarScan;
class Timeline final : public QWidget {
    QFutureWatcher<Scan> scan;
    Priority focus=std::make_shared<std::atomic_int>(0);
    QPointer<SolarFrameList> list;
    QString source;
    std::function<QVariantMap()> values;
    std::function<void(QVariantMap)> change,preview;
    Scan data;
    QBitArray excluded,marks;
    QVector<double> positions;
    QStringList notes;
    QTimer playback;
    QList<QPointF> trace;
    QMap<int,QJsonObject> measures;
    int row=0,first=0,last=0;
    QWidget* chart=new QWidget;
    QSpinBox* cursor=new QSpinBox;
    QComboBox* axis=new QComboBox;
    QLabel* status=new QLabel;
    QLineEdit* note=new QLineEdit;
    QPushButton* play=nullptr;
    bool ready()const{return list&&!data.frames.empty()&&list->property("timelineSource").toString()==source;}
    void persist(){
        if(!ready())return;
        QVariantMap labels;
        for(int i=0;i<marks.size();++i)if(marks[i]||!notes[i].isEmpty())labels[QString::number(i)]=notes[i];
        list->setProperty("timelineState",QVariantMap{{"version",1},{"stamp",data.stamp},{"source",source},
            {"row",row},{"in",first},{"out",last},{"axis",axis->currentIndex()},{"labels",labels}});
    }
    void showRow(int i){
        if(!ready())return;
        row=qBound(0,i,int(data.frames.size()-1));
        focus->store(row);
        if(isVisible()&&!playback.isActive())list->followTimeline(row);
        QSignalBlocker block(cursor);cursor->setValue(row+1);
        note->setText(notes[row]);
        updateStatus();chart->update();persist();
    }
    void updateStatus(){
        const auto& s=data.frames[row];
        int kept=excluded.size()-excluded.count(true),out=row+1;
        for(int j=0;j<=row;++j)out-=excluded[j]?1:0;
        const auto p=values();
        QStringList info{QString("原 %1").arg(s.original),excluded[row]?QString("已排除"):QString("手选后 %1").arg(out),
            QString("保留 %1 · %2 秒").arg(kept).arg(kept/qMax(.01,p.value("export-fps",15).toDouble()),0,'f',2),
            QString("参考 %1").arg(p["reference"].toInt()),QString("区间 %1–%2").arg(first+1).arg(last+1)};
        if(s.clock)info<<s.timeSource+" "+QTime::fromMSecsSinceStartOfDay(int(s.clock%86400000)).toString("HH:mm:ss");
        if(s.meridianTransition)info.prepend(measures.value(s.original)["meridian_transition"].toBool()?"上次成片 · 翻中天分界":"疑似翻中天");
        const auto turn=meridianNote(measures.value(s.original));
        if(!turn.isEmpty())info<<turn;
        if(measures.contains(s.original)){
            auto m=measures[s.original];
            info<<QString("整帧 ×%1 · 局部峰值 ×%2").arg(m["applied_gain"].toDouble(),0,'f',3).arg(m["flat_peak"].toDouble(1),0,'f',3);
            if(m["flat_review"].toBool())info.prepend(flatReason(m));
        }
        if(s.gap)info<<QString("距上一帧 %1 秒").arg(s.gap);
        if(!trace.isEmpty())info<<(trace[row].x()<0?"活动区未跟踪":QString("活动区 %1%, %2%").arg(trace[row].x()*100,0,'f',1).arg(trace[row].y()*100,0,'f',1));
        if(marks[row])info<<"★";
        info<<s.reasons;
        if(p["enable-screen"]=="1"&&p["screen-mode"]!="manual")info<<"自动筛选前";
        status->setText(info.join("   ·   "));status->setToolTip(status->text());
    }
    void sync(){
        if(!ready())return;
        excluded.fill(false,data.frames.size());
        auto saved=list->selection();
        if(QFileInfo(saved["source"].toString())==QFileInfo(source)&&saved["count"].toInt()==excluded.size()){
            try{for(auto [a,b]:pp::parseSolarFrameRanges(saved["excluded"].toString().toStdString(),excluded.size()))
                excluded.fill(true,a,b);}
            catch(const std::exception&){status->setText("手选范围已失效，请重新确认。");return;}
        }
        showRow(row);
    }
    void mark(bool remove){
        if(!ready())return;
        auto next=excluded;next.setBit(row,remove);
        if(next.count(false)==0){status->setText("请至少保留一帧");return;}
        auto p=values();
        change({{"enable-screen","1"},{"screen-mode",p["screen-mode"]=="auto"&&p["enable-screen"]=="1"?"both":
            p["screen-mode"]=="both"?"both":"manual"}});
        list->applyReview(next);sync();
    }
    void seek(int direction,bool dropped=false){
        if(!ready())return;
        int n=int(excluded.size());
        for(int j=1;j<=n;++j){
            int i=(row+j*direction+n)%n;
            if(dropped?excluded[i]:marks[i]||data.frames[i].gap||data.frames[i].meridianTransition||!data.frames[i].reasons.isEmpty()||measures.value(data.frames[i].original)["flat_review"].toBool()){showRow(i);return;}
        }
    }
    void findReference(){
        if(data.part!=Scan::Complete){status->setText("原片扫描完成后即可推荐参考帧。");return;}
        const auto p=values();
        const bool disk=p["enable-align"]=="1"&&(p["align-mode"]=="disk"||p["align-mode"]=="hybrid");
        const int pick=suggestedReference(data,excluded,first,last,disk);
        if(pick<0){
            status->setText("当前区间内没有合适的候选帧，请扩大区间或手动选择。");return;
        }
        playback.stop();play->setText("原片循环");
        showRow(pick);
        status->setText(QString("推荐原帧 %1 · 参考帧保持不变，按 R 可采用此帧。").arg(data.frames[pick].original));
        status->setToolTip(status->text());
    }
    void runRange(){
        if(!ready()||!preview)return;
        auto p=values();
        if(QJsonDocument::fromVariant(p["layer-recipe"]).toJson().contains("\"ordered\"")){
            status->setText("逐帧绑定的图层需要使用完整序列预览，以免错配。");return;
        }
        QBitArray drop=excluded;
        if(p["enable-screen"]!="1"||p["screen-mode"]=="auto")drop.fill(false);
        drop.fill(true,0,first);drop.fill(true,last+1,drop.size());
        if(!drop.count(false)){status->setText("区间内没有保留帧。");return;}
        QStringList ranges;
        for(int i=0;i<drop.size();){
            if(!drop[i]){++i;continue;}
            int a=++i;while(i<drop.size()&&drop[i])++i;
            ranges<<(i==a?QString::number(i):QString("%1-%2").arg(a).arg(i));
        }
        int ref=p["reference"].toInt()-1;
        if(ref<0||ref>=drop.size()||drop[ref]){
            ref=first;while(drop[ref])++ref;
            p["reference"]=ref+1;
        }
        p["screen-mode"]=p["enable-screen"]=="1"&&p["screen-mode"]!="manual"?"both":"manual";
        p["enable-screen"]="1";
        p["screen-selection"]=QVariantMap{{"count",int(drop.size())},{"source",source},{"excluded",ranges.join(',')}};
        p["range-title"]=QString("区间 %1–%2 · 参考 %3").arg(first+1).arg(last+1).arg(ref+1);
        preview(p);
    }
    void axisChanged(){
        positions.clear();if(!ready())return;
        const auto& f=data.frames;
        bool byTime=axis->currentIndex()==1;
        for(int i=0;i<f.size();++i)if(!f[i].clock||(i&&f[i].clock<=f[i-1].clock))byTime=false;
        if(!byTime&&axis->currentIndex()){
            QSignalBlocker b(axis);axis->setCurrentIndex(0);
            QToolTip::showText(axis->mapToGlobal(QPoint()),"拍摄时间缺失或倒序，保留原顺序。",axis);
        }
        for(int i=0;i<f.size();++i)positions<<(byTime?double(f[i].clock-f.front().clock)/qMax<qint64>(1,f.back().clock-f.front().clock):double(i)/qMax<qsizetype>(1,f.size()-1));
        persist();chart->update();
    }
    void paint(){
        QPainter p(chart);p.fillRect(chart->rect(),QColor("#16212e"));
        if(!ready()||positions.isEmpty()){
            p.setPen(Qt::white);p.drawText(chart->rect(),Qt::AlignCenter,"请在当前素材的筛帧页打开时间轴");return;
        }
        int w=chart->width(),h=chart->height(),side=qMin(h-4,w/7),left=3*side+61;
        auto x=[&](int i){return left+qRound(positions[i]*(w-left-10));};
        const auto& f=data.frames;
        for(int j=-1;j<=1;++j){
            int i=row+j;if(i<0||i>=f.size())continue;
            QRect rect((j+1)*side+2,(h-side)/2+2,side-4,side-4);
            const auto& image=f[i].thumbnail;
            if(image.isNull()){
                p.setPen(QColor("#a8bdcf"));
                p.drawText(rect,Qt::AlignCenter,QString::number(f[i].original)+"\n"+(f[i].reasons.isEmpty()?"载入中":"无法解码"));
                continue;
            }
            auto thumb=image.scaled(rect.size(),Qt::KeepAspectRatio,Qt::SmoothTransformation);
            auto origin=rect.center()-thumb.rect().center();
            p.drawImage(origin,thumb);
            if(!trace.empty()&&trace[i].x()>=0){
                p.setPen(QPen(QColor("#ff966c"),2));
                p.drawEllipse(QPointF(origin)+QPointF(trace[i].x()*thumb.width(),trace[i].y()*thumb.height()),5,5);
            }
            p.setPen(j?QColor("#94abbf"):QColor("#40d9ea"));p.drawRect(rect);
            p.drawText(rect.adjusted(4,2,-2,-2),Qt::AlignLeft|Qt::AlignTop,QString::number(f[i].original));
        }
        p.fillRect(QRect(x(first)-2,1,x(last)-x(first)+5,h-2),QColor("#20374a"));
        p.setPen(QColor("#c1d7e9"));
        QStringList names{"亮度",measures.isEmpty()?"盘心":"平场","标记","手选"};
        for(int i=0;i<4;++i)p.drawText(left-47,(2*i+1)*h/8+4,names[i]);
        double peak=.0001;
        for(const auto& s:f)peak=qMax(peak,s.brightness);
        for(auto m:measures)peak=std::max({peak,m["brightness"].toDouble(),m["corrected"].toDouble()});
        QPolygonF light,center,corrected;
        for(int i=0;i<f.size();++i){
            int xx=x(i);
            if(f[i].gap){
                p.fillRect(QRect(x(i-1)+1,0,qMax(1,xx-x(i-1)-1),h),QColor(228,152,67,60));
                p.setPen(QColor("#f1a947"));p.drawLine(xx,0,xx,h*3/4);
            }
            const auto m=measures.value(f[i].original);
            if(!m.isEmpty()){
                light<<QPointF(xx,4+h*.21*(1-m["brightness"].toDouble()/peak));
                corrected<<QPointF(xx,4+h*.21*(1-m["corrected"].toDouble()/peak));
                center<<QPointF(xx,h*(.47-.20*qMin(1.,m["flat_rms"].toDouble()*10)));
            }else if(measures.isEmpty()&&!f[i].thumbnail.isNull())light<<QPointF(xx,4+h*.21*(1-f[i].brightness/peak));
            if(f[i].thumbnail.isNull()&&data.part==Scan::Index){
                p.setPen(QPen(QColor("#f7c552"),1.5));p.drawPolyline(light);light.clear();
                p.setPen(QPen(QColor("#91affc"),1.5));p.drawPolyline(center);center.clear();
            }
            if(measures.isEmpty()&&f[i].disk.valid){
                double offset=std::hypot(f[i].disk.x-f[i].size.width()*.5,f[i].disk.y-f[i].size.height()*.5);
                center<<QPointF(xx,h*(.47-.20*qMin(1.,offset/qMax(1.,f[i].disk.r)*4)));
            }
            if(marks[i]||!f[i].reasons.isEmpty()||f[i].gap||m["flat_review"].toBool())
                p.fillRect(xx-1,h*5/8-5,3,10,marks[i]?QColor("#fff37c"):QColor("#f19c63"));
            if(f[i].meridianTransition)p.fillRect(xx-2,h*5/8-8,5,16,QColor("#c579ff"));
            p.fillRect(xx-1,h*7/8-4,i+1<f.size()?qMax(2,x(i+1)-xx):3,8,excluded[i]?QColor("#ff7274"):QColor("#44ae9d"));
        }
        p.setPen(QPen(QColor("#f7c552"),1.5));p.drawPolyline(light);
        p.setPen(QPen(QColor("#91affc"),1.5));p.drawPolyline(center);
        p.setPen(QPen(QColor("#66f1ad"),1.5));p.drawPolyline(corrected);
        p.setPen(QPen(Qt::white,2));p.drawLine(x(row),0,x(row),h);
    }
    bool eventFilter(QObject* obj,QEvent* e)override{
        if(obj!=chart)return false;
        if(e->type()==QEvent::Paint){paint();return true;}
        if(!ready())return false;
        if(e->type()==QEvent::Wheel){showRow(row+(static_cast<QWheelEvent*>(e)->angleDelta().y()>0?-1:1));return true;}
        if(e->type()==QEvent::MouseButtonPress||e->type()==QEvent::MouseMove){
            auto* me=static_cast<QMouseEvent*>(e);
            if(!(me->buttons()&Qt::LeftButton))return false;
            chart->setFocus();
            int w=chart->width(),side=qMin(chart->height()-4,w/7),left=side*3+61;
            double xx=me->position().x();
            if(xx<left){
                if(e->type()==QEvent::MouseButtonPress&&xx<side*3)showRow(row+int(xx)/side-1);
                return true;
            }
            double t=(xx-left)/qMax(1,w-left-10);
            int i=int(std::lower_bound(positions.begin(),positions.end(),t)-positions.begin());
            if(i>0&&(i==positions.size()||t-positions[i-1]<positions[i]-t))--i;
            showRow(i);return true;
        }
        if(e->type()!=QEvent::KeyPress)return false;
        auto* key=static_cast<QKeyEvent*>(e);
        if(key->matches(QKeySequence::Undo)||key->matches(QKeySequence::Redo)){
            list->undoReview(key->matches(QKeySequence::Redo));chart->setFocus();return true;
        }
        if(key->modifiers()!=Qt::NoModifier)return false;
        switch(key->key()){
        case Qt::Key_Left:showRow(row-1);break;
        case Qt::Key_Right:showRow(row+1);break;
        case Qt::Key_X:mark(true);break;
        case Qt::Key_P:mark(false);break;
        case Qt::Key_R:change({{"reference",row+1}});showRow(row);break;
        case Qt::Key_I:first=row;last=qMax(row,last);showRow(row);break;
        case Qt::Key_O:last=row;first=qMin(first,row);showRow(row);break;
        case Qt::Key_M:marks.toggleBit(row);if(!marks[row])notes[row].clear();showRow(row);break;
        case Qt::Key_BracketLeft:seek(-1,true);break;
        case Qt::Key_BracketRight:seek(1,true);break;
        case Qt::Key_Space:play->click();break;
        default:return false;
        }
        return true;
    }
public:
    Timeline(SolarFrameList* frames,QString path,std::function<QVariantMap()> get,
             std::function<void(QVariantMap)> put,std::function<void(QVariantMap)> render)
        :list(frames),source(path),values(get),change(put),preview(render){
        setObjectName("solarTimeline");
        list->setProperty("timelineSource",source);
        auto* layout=new QVBoxLayout(this);layout->setContentsMargins(2,2,2,2);layout->setSpacing(3);
        auto* strip=new QWidget;auto* tools=new QHBoxLayout(strip);tools->setSpacing(3);tools->setContentsMargins(0,0,0,0);
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setWidget(strip);
        scroll->setFrameShape(QFrame::NoFrame);scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        layout->addWidget(scroll);
        axis->addItems({"按帧","按拍摄时间"});tools->addWidget(axis);
        cursor->setObjectName("timelineFrame");cursor->setPrefix("帧 ");tools->addWidget(cursor);
        auto button=[&](QString name,auto action){
            auto* b=new QPushButton(name);tools->addWidget(b);b->setFocusPolicy(Qt::NoFocus);
            connect(b,&QPushButton::clicked,this,[this,action]{if(ready()){chart->setFocus();action();}});return b;
        };
        auto key=[this](int k){return [this,k]{QKeyEvent e(QEvent::KeyPress,k,Qt::NoModifier);eventFilter(chart,&e);};};
        button("‹ 标记",[this]{seek(-1);});button("标记 ›",[this]{seek(1);});
        button("排除 X",key(Qt::Key_X));button("保留 P",key(Qt::Key_P));button("参考 R",key(Qt::Key_R));
        auto* recommend=button("找参考帧",[this]{findReference();});
        recommend->setObjectName("suggestSolarReference");
        recommend->setToolTip("在入点至出点之间跳过手动排除和待复核帧，从亮度稳定、细节较清晰的原片中优先推荐靠近中间的帧。按 R 采用。");
        button("标星 M",key(Qt::Key_M));button("入 I",key(Qt::Key_I));button("出 O",key(Qt::Key_O));
        play=button("原片循环",[this]{
            if(playback.isActive()){playback.stop();play->setText("原片循环");return;}
            play->setText("暂停");playback.start(qMax(10,qRound(1000/qMax(1.,values().value("export-fps",15).toDouble()))));
        });
        connect(&playback,&QTimer::timeout,this,[this]{
            if(!ready()||note->hasFocus()||!isVisible()){playback.stop();play->setText("原片循环");return;}
            int next=row;
            for(int j=first;j<=last;++j){
                next=next>=last||next<first?first:next+1;
                if(!excluded[next]){showRow(next);return;}
            }
            playback.stop();play->setText("原片循环");
        });
        if(preview){
            button("平场选区",[this]{
                auto p=values();const int ref=qBound(0,p["reference"].toInt()-1,int(data.frames.size())-1);
                if(data.frames[ref].thumbnail.isNull()){
                    focus->store(ref);status->setText(data.part==Scan::Complete?"参考帧不可读，请更换参考帧。":"正在优先读取参考帧，稍后再试。");return;
                }
                auto selected=solarRegions(this,data.frames[ref],p);
                if(selected.isEmpty()||!ready())return;
                if(p["temporal-flat"].toDouble()<=0)selected["temporal-flat"]=.8;
                selected["enable-photometry"]="1";change(selected);trace.clear();
                status->setText("已更新第 2 步的平场区域。框选了活动区后可点击「跟踪」检查漂移。");
            });
            button("跟踪",[this]{
                if(data.part!=Scan::Complete){status->setText("待原片缩略图全部载入后即可跟踪。");return;}
                const auto p=values();int ref=qBound(0,p["reference"].toInt()-1,int(data.frames.size()-1));
                if(p["flat-protect"].toString().isEmpty()){status->setText("请先在「平场选区」框出橙色活动区。");return;}
                auto* worker=new QFutureWatcher<QList<QPointF>>(this);
                connect(worker,&QFutureWatcherBase::finished,this,[this,worker]{
                    trace=worker->result();worker->deleteLater();showRow(row);
                    if(trace.isEmpty())status->setText("请框选离边缘稍远的活动区。");
                });
                worker->setFuture(QtConcurrent::run(trackRegion,data.frames,ref,p["flat-protect"].toString()));
                status->setText("按原片缩略图跟踪活动区 · 遇到缺口或低相关时停止 · 仅用于复核");
            })->setToolTip("仅检查活动区位置，不改变稳像或保护区。");
        }
        if(preview)button("效果预览",[this]{runRange();})->setObjectName("timelinePreview");
        tools->addStretch();
        scroll->setFixedHeight(strip->sizeHint().height()+2);
        connect(scroll->horizontalScrollBar(),&QScrollBar::rangeChanged,this,[=](int a,int b){
            scroll->setFixedHeight(strip->sizeHint().height()+2+(b>a?scroll->horizontalScrollBar()->sizeHint().height():0));
        });
        chart->setMinimumSize(270,85);chart->installEventFilter(this);chart->setFocusPolicy(Qt::StrongFocus);
        chart->setObjectName("timelineTracks");chart->setToolTip("拖动定位 · 滚轮逐帧 · 空格循环 · [ ] 跳到已排除帧 · Ctrl+Z / Y 撤销与重做筛选");
        layout->addWidget(chart,1);
        auto* footer=new QHBoxLayout;layout->addLayout(footer);
        auto* progress=scanProgress(scan,this);progress->setMaximumWidth(285);footer->addWidget(progress);
        status->setObjectName("timelineStatus");status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        footer->addWidget(status,1);note->setMaximumWidth(160);note->setPlaceholderText("标记备注");footer->addWidget(note);
        connect(note,&QLineEdit::textEdited,this,[this](QString text){if(ready()){notes[row]=text;marks.setBit(row,true);persist();chart->update();}});
        connect(cursor,&QSpinBox::valueChanged,this,[this](int i){showRow(i-1);});
        connect(axis,&QComboBox::currentIndexChanged,this,[this]{axisChanged();});
        connect(list,&SolarFrameList::selectionChanged,this,[this]{sync();});
        connect(list,&SolarFrameList::cursorMoved,this,[this](int i){
            if(ready()&&isVisible()&&i!=row&&!playback.isActive())showRow(i);
        });
        connect(list,&QObject::destroyed,this,[this]{playback.stop();scan.cancel();status->setText("来源已关闭，请从脚本重新打开时间轴。");setEnabled(false);});
        connect(&scan,&QFutureWatcher<Scan>::resultReadyAt,this,[this,progress](int index){
            if(scan.isCanceled()||!list)return;
            auto update=scan.resultAt(index);
            if(update.part==Scan::Batch){
                for(int j=0;j<update.frames.size();++j)data.frames[update.offset+j]=update.frames[j];
                if(ready()&&row>=update.offset&&row<update.offset+update.frames.size())updateStatus();
                chart->update();return;
            }
            if(update.part==Scan::Complete){
                progress->hide();
                setProperty("scanComplete",true);setProperty("scanCached",update.cached);
                setProperty("scanReaders",update.cached?0:update.readers);
            }
            if(update.frames.isEmpty()){status->setText(update.problem);return;}
            const bool initializing=data.frames.isEmpty();
            data=std::move(update);
            if(!initializing){if(ready())updateStatus();chart->update();return;}
            last=int(data.frames.size())-1;
            marks.resize(last+1);notes.resize(last+1);
            auto saved=list->property("timelineState").toMap();
            cursor->blockSignals(true);cursor->setRange(1,last+1);cursor->blockSignals(false);
            row=qBound(0,values()["reference"].toInt()-1,last);
            measures=data.measures;
            if(!measures.isEmpty())chart->setToolTip("上次成片的测光记录 · 黄为原片，绿为校正后亮度，蓝为局部对数补偿均方根。修改参数不会更改此记录。");
            bool stale=saved["source"]==source&&saved["stamp"]!=data.stamp;
            if(saved["stamp"]==data.stamp&&saved["version"]==1){
                first=qBound(0,saved["in"].toInt(),last);last=qBound(first,saved["out"].toInt(),last);
                row=saved["row"].toInt();
                const auto labels=saved["labels"].toMap();
                for(auto it=labels.begin();it!=labels.end();++it){
                    int index=it.key().toInt();
                    if(index>=0&&index<marks.size()){marks.setBit(index,true);notes[index]=it.value().toString();}
                }
                QSignalBlocker block(axis);axis->setCurrentIndex(saved["axis"].toInt());
            }
            if(stale&&!list->selection().isEmpty())list->setSelection({});
            sync();axisChanged();chart->setFocus();setProperty("ready",true);
            if(stale)status->setText("素材顺序或内容已变化，请重新确认手选帧和区间。");
        });
        focus->store(values()["reference"].toInt()-1);
        scan.setFuture(QtConcurrent::run(inspectFrames,source,focus,list->property("solarReport").toString()));
    }
    ~Timeline()override{scan.cancel();}
};
}
void openSolarTimeline(QWidget* host,SolarFrameList* list,QString source,
                       std::function<QVariantMap()> values,std::function<void(QVariantMap)> change,
                       std::function<void(QVariantMap)> preview){
    if(!host)return;
    auto* area=host->layout();
    while(auto* item=area->takeAt(0)){delete item->widget();delete item;}
    area->addWidget(new Timeline(list,source,values,change,preview));
}
