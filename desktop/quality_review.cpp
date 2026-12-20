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
    int position=0,keep=0;
    bool chronological=false,showCut=true;

    QualityPlot(){
        setMinimumSize(320,145);setObjectName("qualityPlot");
        setMouseTracking(true);setFocusPolicy(Qt::StrongFocus);setCursor(Qt::CrossCursor);
        setAccessibleName("帧质量曲线");
        setAccessibleDescription("悬停查看帧数据，单击或拖动选帧。左右键逐帧，Home 和 End 跳到首尾。");
    }
    int rankAt(int i) const {return chronological?data->chronological[i]:i;}
    int positionForRank(int rank) const {
        if(!chronological)return rank;
        const auto& indices=data->chronological;
        const auto it=std::lower_bound(indices.cbegin(),indices.cend(),data->ranked[rank].frame,
            [this](int index,int frame){return data->ranked[index].frame<frame;});
        return int(it-indices.cbegin());
    }
    void setData(std::shared_ptr<const QualityRanking> value){
        hover(-1);
        data=std::move(value);position=keep=0;
        if(!data){envelope.clear();update();return;}
        const auto n=data->ranked.size();
        hi=data->ranked.front().value;lo=data->ranked.back().value;
        highLabel=QString::number(hi,'g',4);lowLabel=QString::number(lo,'g',4);
        if(hi!=lo&&highLabel==lowLabel){
            highLabel=QString::number(hi,'g',7);lowLabel=QString::number(lo,'g',7);
        }
        const int buckets=std::min<int>(int(n),1024);envelope.resize(buckets);
        for(int j=0;j<buckets;++j){
            const auto start=qsizetype(j)*n/buckets,end=qsizetype(j+1)*n/buckets;
            float low=data->ranked[data->chronological[start]].value,high=low;
            for(auto i=start;i<end;++i){
                const auto v=data->ranked[data->chronological[i]].value;low=std::min(low,v);high=std::max(high,v);
            }
            envelope[j]={low,high};
        }
        update();
    }
    void hover(int index){
        if(index==hovered)return;
        hovered=index;
        const int rank=hovered>=0?rankAt(hovered):-1;
        setProperty("hoverRank",rank<0?QVariant():QVariant(rank+1));
        setProperty("hoverFrame",rank<0?QVariant():QVariant(data->ranked[rank].frame+1));
        setProperty("hoverQuality",rank<0?QVariant():QVariant(data->ranked[rank].value));
        update();
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.fillRect(rect(),QColor("#18212d"));
        if(!data)return;
        const QRectF g=graph();if(g.width()<2||g.height()<2)return;
        const int n=int(data->ranked.size());
        auto xAt=[&](int i,int total){return total>1?g.left()+double(i)*g.width()/(total-1):g.center().x();};
        auto yAt=[&](double value){return hi==lo?g.center().y():g.bottom()-g.height()*(value-lo)/(double(hi)-lo);};
        auto point=[&](int i){return QPointF(xAt(i,n),yAt(data->ranked[rankAt(i)].value));};
        const auto cut=keep>=n?g.right():(xAt(keep-1,n)+xAt(keep,n))*.5;
        if(showCut&&!chronological)
            p.fillRect(QRectF(g.topLeft(),QPointF(cut,g.bottom())),QColor(61,138,103,75));
        p.setPen(QPen(QColor("#445566"),1,Qt::DotLine));
        for(int i=0;i<4;++i){
            const auto y=g.top()+g.height()*i/4;
            p.drawLine(QPointF(g.left(),y),QPointF(g.right(),y));
        }
        p.setPen(QColor("#64758a"));p.drawLine(g.bottomLeft(),g.bottomRight());p.drawLine(g.bottomLeft(),g.topLeft());
        p.setPen(QColor("#e1e7f1"));
        auto axis=[&](double y,const QString& text){
            p.drawText(QRectF(2,y-11,g.left()-9,22),Qt::AlignRight|Qt::AlignVCenter,text);
        };
        axis(yAt(hi),highLabel);if(hi!=lo)axis(yAt(lo),lowLabel);
        if(showCut&&keep>0&&keep<n){
            p.setPen(QPen(QColor("#81dbaa"),1,Qt::DashLine));
            if(chronological){
                const auto y=yAt(data->ranked[keep-1].value);
                p.drawLine(QPointF(g.left(),y),QPointF(g.right(),y));
            }else p.drawLine(QPointF(cut,g.top()),QPointF(cut,g.bottom()));
        }
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor("#83d3be"),1.5));
        QPolygonF line;
        if(chronological){
            for(int i=0;i<envelope.size();++i){
                const auto x=xAt(i,int(envelope.size()));
                const auto [low,high]=envelope[i];
                p.drawLine(QPointF(x,yAt(low)),QPointF(x,yAt(high)));
                line<<QPointF(x,yAt((double(low)+high)*.5));
            }
        }else{
            // A short recording has one vertex per frame. Decimate long ranked
            // curves by screen column while keeping both endpoints exact.
            const int vertices=std::min(n,int(g.width())+1);
            for(int i=0;i<vertices;++i)line<<point(int(qint64(i)*(n-1)/std::max(1,vertices-1)));
        }
        p.drawPolyline(line);
        if(n*14.<=g.width()){p.setPen(QPen(QColor("#96e7d1"),3.5,Qt::SolidLine,Qt::RoundCap));p.drawPoints(line);}
        auto cursor=[&](int index,QColor color,Qt::PenStyle style){
            const auto pt=point(index);
            p.setPen(QPen(color,1,style));p.drawLine(QPointF(pt.x(),g.top()),QPointF(pt.x(),g.bottom()));
            p.setPen(QPen(QColor("#18212d"),1.25));p.setBrush(color);p.drawEllipse(pt,3.8,3.8);
        };
        cursor(position,QColor("#ffca77"),Qt::SolidLine);
        if(hovered>=0&&hovered!=position)cursor(hovered,QColor("#f4f7fa"),Qt::DashLine);
        p.setPen(QColor("#e1e7f1"));
        const QRectF footer(5,g.bottom()+2,width()-10,height()-g.bottom()-3);
        if(hovered>=0){
            const int r=rankAt(hovered);
            const auto item=data->ranked[r];
            QString info=QString("第 %1 帧  ·  排名 %2  ·  质量 %3").arg(item.frame+1).arg(r+1).arg(item.value,0,'g',6);
            if(showCut)info+=r<keep?"  ·  入选":"  ·  未入选";
            if(fontMetrics().horizontalAdvance(info)>footer.width())
                info=QString("帧 %1   排名 %2   %3").arg(item.frame+1).arg(r+1).arg(item.value,0,'g',5);
            p.drawText(footer,Qt::AlignCenter,info);
        }else{
            QRectF labels=footer;labels.setLeft(g.left()-4);
            p.drawText(labels,Qt::AlignLeft|Qt::AlignVCenter,QString::number(chronological?data->ranked[rankAt(0)].frame+1:1));
            if(n>1)p.drawText(labels,Qt::AlignRight|Qt::AlignVCenter,QString::number(chronological?data->ranked[rankAt(n-1)].frame+1:n));
            p.drawText(labels,Qt::AlignCenter,chronological?"有效帧拍摄顺序":"质量排名");
        }
        if(hasFocus()){p.setBrush(Qt::NoBrush);p.setPen(QColor("#7298bf"));p.drawRect(rect().adjusted(0,0,-1,-1));}
    }
    void mousePressEvent(QMouseEvent* e) override {
        if(e->button()!=Qt::LeftButton||!data)return;
        hover(-1);pick(e->position().x());
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if(!data)return;
        if(e->buttons()&Qt::LeftButton)pick(e->position().x());
        else hover(graph().contains(e->position())?indexAt(e->position().x()):-1);
    }
    void leaveEvent(QEvent* e) override {hover(-1);QWidget::leaveEvent(e);}
    void keyPressEvent(QKeyEvent* e) override {
        if(!data||!selected||e->modifiers()!=Qt::NoModifier){QWidget::keyPressEvent(e);return;}
        int next=position;
        switch(e->key()){
        case Qt::Key_Left:--next;break;
        case Qt::Key_Right:++next;break;
        case Qt::Key_Home:next=0;break;
        case Qt::Key_End:next=int(data->ranked.size())-1;break;
        default:QWidget::keyPressEvent(e);return;
        }
        hover(-1);
        selected(qBound(0,next,int(data->ranked.size())-1));
        e->accept();
    }
private:
    QRectF graph() const{
        const auto fm=fontMetrics();
        const auto left=std::max(fm.horizontalAdvance(lowLabel),fm.horizontalAdvance(highLabel))+12;
        return QRectF(rect()).adjusted(left,13,-14,-std::max(28,fm.height()+7));
    }
    int indexAt(double x) const{
        const auto g=graph();
        return int(std::lround(std::clamp((x-g.left())/std::max(1.,g.width()),0.,1.)*(data->ranked.size()-1)));
    }
    void pick(double x){if(selected)selected(indexAt(x));}
    QVector<QPair<float,float>> envelope;
    QString highLabel,lowLabel;
    int hovered=-1;
    float lo=0,hi=0;
};
QualityReview::QualityReview(const QVariantMap& preset,QWidget* parent,bool compact):QWidget(parent),embedded(compact){
    setObjectName("qualityReview");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    state=new QLabel;state->setObjectName("qualitySummary");state->setTextFormat(Qt::PlainText);
    state->setWordWrap(true);layout->addWidget(state);
    plot=new QualityPlot;layout->addWidget(plot,1);
    controls=new QWidget;auto* form=new QVBoxLayout(controls);form->setContentsMargins(0,0,0,0);layout->addWidget(controls);
    auto* posRow=new QHBoxLayout;form->addLayout(posRow);
    order=new QComboBox;order->setObjectName("qualityOrder");order->addItems({"质量排名","拍摄顺序"});posRow->addWidget(order);
    slider=new QSlider(Qt::Horizontal);slider->setObjectName("qualityPosition");slider->setAccessibleName("选中位置");posRow->addWidget(slider,1);
    number=new QSpinBox;number->setObjectName("qualityPositionNumber");number->setKeyboardTracking(false);posRow->addWidget(number);
    auto* previewButton=new QPushButton("预览此帧");previewButton->setObjectName("qualityPreview");posRow->addWidget(previewButton);
    percent=count=nullptr;
    if(embedded){
        auto* cuts=new QHBoxLayout;cuts->setSpacing(5);form->addLayout(cuts);
        auto* presets=new QToolButton;presets->setObjectName("qualityPresets");
        presets->setText("保留比例");presets->setPopupMode(QToolButton::InstantPopup);
        presets->setToolTip("按比例择优，清除指定帧数并保留当前择优方式");
        auto* menu=new QMenu(presets);presets->setMenu(menu);
        for(int pct:{5,10,20,25,30,50,75,100}){
            auto* action=menu->addAction(QString("%1%").arg(pct),this,[this,pct]{
                if(ranking&&choosePercent)choosePercent(pct);
            });
            action->setObjectName(QString("qualityKeep%1").arg(pct));
        }
        cuts->addWidget(presets);
        jumpCut=new QPushButton("定位界限");jumpCut->setObjectName("qualityJumpCut");cuts->addWidget(jumpCut);
        connect(jumpCut,&QPushButton::clicked,this,[this]{
            if(!ranking||!global||plot->keep<1)return;
            plot->hover(-1);
            slider->setValue(plot->positionForRank(plot->keep-1)+1);
            plot->setFocus();
        });
        useRank=new QPushButton("按排名保留");useRank->setObjectName("useQualityRank");cuts->addWidget(useRank,1);
        connect(useRank,&QPushButton::clicked,this,[this]{
            if(ranking&&chooseLimit)chooseLimit(plot->rankAt(plot->position)+1);
        });
    }else{
        auto* options=new QFormLayout;form->addLayout(options);
        const auto& fields=findTool("ranked-export")->fields;
        percent=new ParameterControl(fields[1],preset.value("percent",fields[1].initial),this);
        count=new ParameterControl(fields[2],preset.value("top",fields[2].initial),this);
        options->addRow(fields[1].label,percent);options->addRow(fields[2].label,count);
        for(auto* control:{percent,count})connect(control,&ParameterControl::valueChanged,this,&QualityReview::redraw);
    }
    delay=new QTimer(this);delay->setSingleShot(true);delay->setInterval(90);
    connect(delay,&QTimer::timeout,this,&QualityReview::previewFrame);
    connect(order,&QComboBox::currentIndexChanged,this,[this](int index){
        if(!ranking)return;
        const int rank=plot->rankAt(plot->position);plot->hover(-1);plot->chronological=index==1;
        plot->position=plot->positionForRank(rank);
        const QSignalBlocker blockSlider(slider),blockNumber(number);
        slider->setValue(plot->position+1);number->setValue(plot->position+1);redraw();
    });
    connect(number,&QSpinBox::valueChanged,slider,&QSlider::setValue);
    connect(slider,&QSlider::valueChanged,this,[this](int pos){
        if(!ranking)return;
        number->setValue(pos);plot->position=pos-1;redraw();if(!embedded)delay->start();
    });
    plot->selected=[this](int pos){slider->setValue(pos+1);};
    connect(previewButton,&QPushButton::clicked,this,&QualityReview::previewFrame);
    clear();
}
void QualityReview::clear(){
    ++loadVersion;delay->stop();ranking.reset();requestedPath.clear();plot->setData({});
    for(const auto* key:{"selectedFrame","selectedRank","retainedFrames","cutoffQuality"})setProperty(key,{});
    state->setToolTip({});
    controls->hide();plot->hide();state->setText(embedded?"点击「分析帧质量」生成质量曲线，或载入已有质量记录。":"先分析素材，或打开已有质量记录。");
}
void QualityReview::load(const QString& path){
    clear();requestedPath=QFileInfo(path).absoluteFilePath();
    show();
    state->setText("正在读取质量分析…");
    auto* watcher=new QFutureWatcher<std::shared_ptr<QualityRanking>>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,version=loadVersion]{
        const auto data=watcher->result();watcher->deleteLater();
        if(version!=loadVersion)return;
        if(!data->error.isEmpty()){state->setText(data->error);return;}
        const QSignalBlocker blockSlider(slider),blockNumber(number);
        ranking=data;plot->setData(data);plot->chronological=order->currentIndex()==1;
        slider->setRange(1,int(data->ranked.size()));number->setRange(1,int(data->ranked.size()));
        slider->setValue(1);number->setValue(1);plot->show();controls->show();redraw();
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
    if(embedded)return {{"ranking",requestedPath},{"percent",ratio},{"top",fixed}};
    return {{"ranking",ranking?ranking->path:requestedPath},{"percent",percent->value()},{"top",count->value()}};
}
void QualityReview::setExportParameters(const QVariantMap& params){
    if(embedded){setSelection(params.value("percent",ratio).toDouble(),params.value("top",fixed).toInt(),global);return;}
    if(params.contains("percent"))percent->setValue(params.value("percent"));
    if(params.contains("top"))count->setValue(params.value("top"));
}
void QualityReview::previewFrame(){
    if(ranking&&isVisible()&&preview)preview(*ranking,ranking->ranked[plot->rankAt(plot->position)].frame);
}
void QualityReview::setSelection(double pct,int n,bool byRank){
    if(!embedded)return;
    ratio=pct;fixed=n;global=byRank;redraw();
}
void QualityReview::redraw(){
    if(!ranking)return;
    const int n=int(ranking->ranked.size()),rank=plot->rankAt(plot->position);
    const auto point=ranking->ranked[rank];
    const int exact=embedded?fixed:count->value().toInt();
    if(!embedded&&exact>n){count->setValue(n);return;}
    plot->showCut=global;
    const double pct=embedded?ratio:percent->value().toDouble();
    plot->keep=qBound(1,exact?exact:int(std::lround(n*pct*.01)),n);
    const auto threshold=ranking->ranked[plot->keep-1].value;
    const auto atLimit=QString("保留前 %1 / %2 帧（%3%），入选末帧质量 %4。")
        .arg(plot->keep).arg(n).arg(100.*plot->keep/n,0,'f',1).arg(threshold,0,'g',7);
    const auto localHint=QString("每个 AP 独立保留 %1%，全局曲线仅供参考。").arg(pct);
    state->setToolTip(global?atLimit:localHint);
    if(embedded){
        jumpCut->setEnabled(global);
        jumpCut->setToolTip(global?atLimit+"点击定位入选帧中排名最靠后的一帧，左右键逐帧比较。":localHint);
        useRank->setText(global?"按当前排名保留":"切换全局择优");
        useRank->setToolTip(QString("按全局排名保留前 %1 帧（%2%），更新指定帧数。").arg(rank+1).arg(100.*(rank+1)/n,0,'f',1));
    }
    const auto inputHint=plot->chronological?"有效帧的拍摄顺序（从 1 开始）":"质量排名（第 1 名最好）";
    number->setToolTip(inputHint);number->setAccessibleName(inputHint);
    const auto suffix=global?QString(embedded?"全局保留 %1 帧":"导出 %1 帧").arg(plot->keep):
        QString("每个 AP 独立保留 %1% · 此曲线仅供参考").arg(pct);
    state->setText(QString("%1原片第 %2 帧   ·   排名 %3 / %4   ·   质量 %5   ·   %6")
        .arg(embedded?QString():QFileInfo(ranking->source).fileName()+"   ·   ").arg(point.frame+1).arg(rank+1).arg(n).arg(point.value,0,'g',5).arg(suffix));
    setProperty("selectedFrame",point.frame+1);setProperty("selectedRank",rank+1);
    setProperty("retainedFrames",global?plot->keep:0);
    setProperty("cutoffQuality",global?QVariant(threshold):QVariant{});
    if(frameChanged)frameChanged(point.frame);
    plot->update();
}
void Workspace::analysisPlot(const QString& path){
    const auto absolute=QFileInfo(path).absoluteFilePath();
    for(auto* window:workspaceWindows()){
        if(window->property("rankingReport")==absolute||window->property("rankingFile")==absolute){
            activateDocument(window);return;
        }
    }
    openTool(*findTool("analyze"),{{"ranking",absolute}});
}
