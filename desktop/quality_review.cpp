#include "workspace.h"
#include "quality_review.h"
#include "quality_ranking.h"
#include "parameter_control.h"
#include <QtWidgets>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <cmath>

class QualityPlot final : public QWidget {
public:
    std::shared_ptr<const QualityRanking> data;
    std::function<void(int)> selected;
    QString emptyMessage;
    int position=0,keep=0;
    bool chronological=false,localReference=false;
    QualityPlot(){setMinimumSize(320,145);setObjectName("qualityPlot");setAccessibleName("帧质量曲线");}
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
        if(!data){
            p.setPen(QColor("#e1e7f1"));p.drawText(rect().adjusted(18,10,-18,-10),Qt::AlignCenter|Qt::TextWordWrap,emptyMessage);
            return;
        }
        const QRect g=graph();if(g.width()<2||g.height()<2)return;
        const auto n=data->ranked.size();
        auto heightAt=[&](float v){return g.bottom()-g.height()*(v-lo)/std::max(1e-20f,hi-lo);};
        p.setPen(QColor("#526272"));p.drawLine(g.bottomLeft(),g.bottomRight());p.drawLine(g.bottomLeft(),g.topLeft());
        p.setPen(QColor("#e1e7f1"));p.drawText(4,g.top()+10,QString::number(hi,'g',3));p.drawText(4,g.bottom(),QString::number(lo,'g',3));
        p.drawText(QRect(g.left(),g.bottom()+4,g.width(),24),Qt::AlignCenter,chronological?"有效帧拍摄顺序":"质量从高到低");
        if(!chronological){
            const auto span=g.width()*double(keep)/n;
            if(!localReference)p.fillRect(QRectF(g.left(),g.top(),span,g.height()),QColor(61,138,103,60));
            if(keep>0&&keep<n){
                const auto cutoff=g.left()+span;
                p.setPen(QPen(QColor("#e1e7f1"),1,Qt::DashLine));
                p.drawLine(QPointF(cutoff,g.top()),QPointF(cutoff,g.bottom()));
            }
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
        if(position>=0){
            const auto x=g.left()+double(position)*g.width()/std::max<qsizetype>(1,n-1);
            p.setPen(QPen(QColor("#ffca77"),1));p.drawLine(QPointF(x,g.top()),QPointF(x,g.bottom()));
        }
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

class QualityFrameTable final : public QAbstractTableModel {
public:
    QualityFrameTable(const QSet<int>& excluded,QObject* parent):QAbstractTableModel(parent),excluded(excluded){}
    void reset(std::shared_ptr<const QualityRanking> value,bool byTime){
        beginResetModel();ranking=std::move(value);chronological=byTime;endResetModel();
    }
    void updateStatus(){
        if(rowCount()>0)emit dataChanged(index(0,2),index(rowCount()-1,2));
    }
    int rowCount(const QModelIndex& parent={}) const override{return !parent.isValid()&&ranking?int(ranking->ranked.size()):0;}
    int columnCount(const QModelIndex& parent={}) const override{return parent.isValid()?0:3;}
    QVariant headerData(int section,Qt::Orientation orientation,int role) const override{
        if(orientation!=Qt::Horizontal||role!=Qt::DisplayRole)return {};
        return QStringList{"原片帧号","质量分数","状态"}.value(section);
    }
    QVariant data(const QModelIndex& cell,int role) const override{
        if(!cell.isValid()||role!=Qt::DisplayRole)return {};
        const auto point=ranking->ranked[chronological?ranking->chronological[cell.row()]:cell.row()];
        if(cell.column()==0)return point.frame+1;
        if(cell.column()==1)return QString::number(point.value,'g',5);
        return excluded.contains(point.frame)?QString("已剔除"):QString("候选");
    }
private:
    const QSet<int>& excluded;
    std::shared_ptr<const QualityRanking> ranking;
    bool chronological=false;
};

QualityReview::QualityReview(const QVariantMap& preset,QWidget* parent,bool inStackWorkspace)
    :QWidget(parent),stackWorkspace(inStackWorkspace){
    setObjectName("qualityReview");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    state=new QLabel;state->setTextFormat(Qt::PlainText);state->setWordWrap(true);layout->addWidget(state);
    plot=new QualityPlot;
    if(stackWorkspace){
        stackCounts=new QLabel;stackCounts->setObjectName("stackFrameCounts");stackCounts->setWordWrap(true);
        layout->addWidget(stackCounts);
        plot->setToolTip("点击曲线查看对应帧。排名视图中的虚线随保留比例移动。");
    }else layout->addWidget(plot,1);
    controls=new QWidget;auto* form=new QVBoxLayout(controls);form->setContentsMargins(0,0,0,0);layout->addWidget(controls);
    auto* posRow=new QHBoxLayout;form->addLayout(posRow);
    order=new QComboBox;order->setObjectName("qualityOrder");order->addItems({"质量排名","拍摄顺序"});posRow->addWidget(order);
    slider=new QSlider(Qt::Horizontal);slider->setObjectName("qualityPosition");slider->setAccessibleName("选中位置");posRow->addWidget(slider,1);
    number=new QSpinBox;number->setKeyboardTracking(false);posRow->addWidget(number);
    if(stackWorkspace){
        slider->hide();number->hide();posRow->addStretch();
        excludeFrame=new QPushButton("剔除当前帧");excludeFrame->setObjectName("stackExcludeFrame");posRow->addWidget(excludeFrame);
        restoreFrames=new QPushButton("恢复全部");restoreFrames->setObjectName("stackRestoreFrames");posRow->addWidget(restoreFrames);
        reviewTabs=new QTabWidget;reviewTabs->setObjectName("stackFrameReview");
        reviewTabs->addTab(plot,"质量曲线");
        frames=new QTableView;frames->setObjectName("stackFrameList");frames->setMinimumHeight(145);
        frameTable=new QualityFrameTable(excluded,frames);frames->setModel(frameTable);
        frames->setSelectionBehavior(QAbstractItemView::SelectRows);frames->setSelectionMode(QAbstractItemView::SingleSelection);
        frames->verticalHeader()->hide();frames->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        reviewTabs->addTab(frames,"帧列表");
        layout->addWidget(reviewTabs);
        connect(reviewTabs,&QTabWidget::currentChanged,frames,[this]{
            if(frames->isVisible())frames->scrollTo(frames->currentIndex());
        });
        connect(excludeFrame,&QPushButton::clicked,this,[this]{
            if(!ranking||sourceFrame<0)return;
            if(!excluded.remove(sourceFrame))excluded.insert(sourceFrame);
            updateStackCounts();
            if(exclusionsChanged)exclusionsChanged();
        });
        connect(restoreFrames,&QPushButton::clicked,this,[this]{
            setExcludedFrames({});
            if(exclusionsChanged)exclusionsChanged();
        });
        connect(frames->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this](const QModelIndex& row){
            if(row.isValid())reviewPosition(row.row());
        });
    }else{
        auto* previewButton=new QPushButton("预览此帧");previewButton->setObjectName("qualityPreview");posRow->addWidget(previewButton);
        auto* options=new QFormLayout;form->addLayout(options);
        const auto& fields=findTool("ranked-export")->fields;
        percent=new ParameterControl(fields[1],preset.value("percent",fields[1].initial),this);
        count=new ParameterControl(fields[2],preset.value("top",fields[2].initial),this);
        options->addRow(fields[1].label,percent);options->addRow(fields[2].label,count);
        for(auto* control:{percent,count})connect(control,&ParameterControl::valueChanged,this,&QualityReview::redraw);
        connect(previewButton,&QPushButton::clicked,this,&QualityReview::previewFrame);
    }
    delay=new QTimer(this);delay->setSingleShot(true);delay->setInterval(90);
    connect(delay,&QTimer::timeout,this,&QualityReview::previewFrame);
    connect(order,&QComboBox::currentIndexChanged,this,[this](int index){
        if(!ranking)return;
        const int rank=plot->position<0?-1:plot->rankAt(plot->position);plot->chronological=index==1;
        if(frameTable)frameTable->reset(ranking,plot->chronological);
        syncPosition(plot->chronological?chronologicalPosition(sourceFrame):rank);
        if(stackWorkspace)updateStackCounts();
    });
    connect(number,&QSpinBox::valueChanged,slider,&QSlider::setValue);
    connect(slider,&QSlider::valueChanged,this,[this](int pos){reviewPosition(pos-1);});
    plot->selected=[this](int pos){reviewPosition(pos);};
    clear();
}
void QualityReview::clear(){
    ++loadVersion;delay->stop();ranking.reset();requestedPath.clear();plot->setData({});sourceFrame=-1;
    if(frameTable)frameTable->reset({},false);
    if(stackCounts)stackCounts->hide();
    controls->hide();
    if(stackWorkspace){
        state->hide();showQualityCurve();reviewTabs->setTabEnabled(1,false);
        setAnalysisStatus("选择录像或图像序列后分析帧质量");
    }else{
        plot->hide();setAnalysisStatus("先分析素材，或打开已有质量记录。");
    }
}
void QualityReview::showQualityCurve(){if(reviewTabs)reviewTabs->setCurrentWidget(plot);}
void QualityReview::setAnalysisStatus(const QString& message){
    if(ranking)return;
    if(stackWorkspace){plot->emptyMessage=message;plot->setAccessibleDescription(message);plot->update();}
    else state->setText(message);
}
void QualityReview::load(const QString& path){
    clear();requestedPath=QFileInfo(path).absoluteFilePath();
    show();
    setAnalysisStatus("正在读取质量分析…");
    auto* watcher=new QFutureWatcher<std::shared_ptr<QualityRanking>>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,version=loadVersion]{
        const auto data=watcher->result();watcher->deleteLater();
        if(version!=loadVersion)return;
        if(!data->error.isEmpty()){setAnalysisStatus(data->error);return;}
        const QSignalBlocker blockSlider(slider),blockNumber(number);
        ranking=data;plot->setData(data);plot->chronological=order->currentIndex()==1;
        slider->setRange(1,int(data->ranked.size()));number->setRange(1,int(data->ranked.size()));
        slider->setValue(1);number->setValue(1);plot->show();controls->show();
        sourceFrame=data->ranked[plot->rankAt(0)].frame;
        if(frameTable){
            frameTable->reset(data,plot->chronological);reviewTabs->setTabEnabled(1,true);
            state->show();stackCounts->show();plot->setAccessibleDescription({});updateStackCounts();
        }
        syncPosition(0);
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
    if(ranking&&preview&&isVisible()&&sourceFrame>=0)preview(*ranking,sourceFrame);
}
void QualityReview::redraw(){
    if(!ranking)return;
    const int n=int(ranking->ranked.size()),rank=plot->position<0?-1:plot->rankAt(plot->position);
    if(stackWorkspace){
        const auto detail=rank<0?QString("未进入质量排名"):
            QString("质量排名 %1 / %2").arg(rank+1).arg(n);
        const bool omitted=excluded.contains(sourceFrame);
        state->setText(QString("原片第 %1 帧  ·  %2%3").arg(sourceFrame+1).arg(detail,omitted?QString("  ·  已剔除"):QString()));
        excludeFrame->setText(omitted?"恢复当前帧":"剔除当前帧");
        excludeFrame->setEnabled(sourceFrame>=0&&(omitted||rank>=0));
        restoreFrames->setEnabled(!excluded.isEmpty());
        plot->update();return;
    }
    const auto point=ranking->ranked[rank];
    const int exact=count->value().toInt();
    if(exact>n){count->setValue(n);return;}
    plot->keep=exact?exact:std::max(1,int(std::lround(n*percent->value().toDouble()*.01)));
    state->setText(QString("%1   ·   原片第 %2 帧   ·   排名 %3 / %4   ·   质量 %5   ·   导出 %6 帧")
        .arg(QFileInfo(ranking->source).fileName()).arg(point.frame+1).arg(rank+1).arg(n).arg(point.value,0,'g',5).arg(plot->keep));
    plot->update();
}
int QualityReview::chronologicalPosition(int frame) const{
    const auto& ordered=ranking->chronological;
    const auto where=std::lower_bound(ordered.cbegin(),ordered.cend(),frame,
        [this](int row,int value){return ranking->ranked[row].frame<value;});
    return where!=ordered.cend()&&ranking->ranked[*where].frame==frame?int(where-ordered.cbegin()):-1;
}
void QualityReview::reviewPosition(int position){
    if(!ranking)return;
    sourceFrame=ranking->ranked[plot->rankAt(position)].frame;
    syncPosition(position);
    if(stackWorkspace)previewFrame();else delay->start();
}
void QualityReview::syncPosition(int position){
    plot->position=position;
    const QSignalBlocker blockSlider(slider),blockNumber(number);
    if(position>=0){slider->setValue(position+1);number->setValue(position+1);}
    if(frames){
        const QSignalBlocker blockSelection(frames->selectionModel());
        frames->setCurrentIndex(position<0?QModelIndex():frameTable->index(position,0));
    }
    redraw();
}
void QualityReview::selectSourceFrame(int frame){
    if(!ranking||frame<0||frame>=ranking->sourceFrames)return;
    delay->stop();sourceFrame=frame;
    const int position=chronologicalPosition(frame);
    syncPosition(plot->chronological||position<0?position:ranking->chronological[position]);
}
void QualityReview::updateStackCounts(){
    if(!ranking)return;
    QVector<int> removedRanks;
    for(int index:excluded)if(const auto position=chronologicalPosition(index);position>=0)
        removedRanks.append(ranking->chronological[position]);
    const int eligible=int(ranking->ranked.size()-removedRanks.size());
    const int keep=stackFixedCount>0?stackFixedCount:eligible>0?qMax(1,qRound(eligible*stackPercent*.01)):0;
    QString plan;
    plot->keep=0;plot->localReference=localRetention;
    if(keep>0&&keep<=eligible){
        std::sort(removedRanks.begin(),removedRanks.end());
        plot->keep=keep;
        for(int rank:removedRanks)if(rank<plot->keep)++plot->keep;
    }
    if(localRetention){
        plan=QString("每个对齐点保留 %1%").arg(stackPercent,0,'g',6);
        if(!plot->chronological&&plot->keep>0&&plot->keep<ranking->ranked.size())plan+=" · 虚线为整帧评分参考";
    }else plan=keep>eligible?QString("指定帧数超过候选帧数"):QString("预计叠加 %1 帧").arg(keep);
    stackCounts->setText(QString("已分析 %1 帧  ·  候选 %2 帧  ·  手动剔除 %3 帧\n%4")
        .arg(ranking->evaluated).arg(eligible).arg(excluded.size()).arg(plan));
    frameTable->updateStatus();redraw();
}
void QualityReview::setStackRetention(double value,int exact,bool local){
    stackPercent=value;stackFixedCount=exact;localRetention=local;updateStackCounts();
}
void QualityReview::setExcludedFrames(const QVariantList& values){
    excluded.clear();
    for(const auto& value:values)if(const int index=value.toInt();index>=0)excluded.insert(index);
    updateStackCounts();
}
QVariantList QualityReview::excludedFrames() const{
    auto indices=excluded.values();std::sort(indices.begin(),indices.end());
    QVariantList values;values.reserve(indices.size());
    for(int index:indices)values.append(index);
    return values;
}
void Workspace::analysisPlot(const QString& path){
    const auto absolute=QFileInfo(path).absoluteFilePath();
    for(auto* window:area->subWindowList()){
        if(window->property("rankingReport")==absolute||window->property("rankingFile")==absolute){
            area->setActiveSubWindow(window);return;
        }
    }
    openTool(*findTool("analyze"),{{"ranking",absolute}});
}
