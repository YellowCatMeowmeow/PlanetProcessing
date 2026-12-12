#include "job_progress.h"
#include <QtWidgets>
#include <QProcess>
#include <QRegularExpression>
#include <cmath>

void ProgressStream::enable(QProcess& process){
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.insert("PP_PROGRESS_PROTOCOL","1");
    process.setProcessEnvironment(environment);
}
void ProgressStream::clear(){pending.clear();diagnostic.clear();}
void ProgressStream::append(const QByteArray& bytes,const std::function<void(const JobProgress&)>& event,bool end){
    pending+=bytes;
    if(end&&!pending.endsWith('\n'))pending+='\n';
    qsizetype start=0;
    for(qsizetype stop;(stop=pending.indexOf('\n',start))>=0;start=stop+1){
        const auto line=pending.sliced(start,stop-start).trimmed();
        if(line.isEmpty())continue;
        if(line.startsWith("@pp-progress\t")){
            const auto parts=line.split('\t');
            if(parts.size()!=4||parts[3].isEmpty())continue;
            bool validDone=false,validTotal=false;
            const auto done=parts[1].toULongLong(&validDone),total=parts[2].toULongLong(&validTotal);
            if(validDone&&validTotal&&done<=total&&event)event({QString::fromUtf8(parts[3]),done,total});
        }else diagnostic=QString::fromUtf8(line.right(2000));
    }
    pending.remove(0,start);
    if(pending.size()>65536)pending= pending.right(4000);
}

namespace {
QString duration(qint64 seconds){
    const auto s=qMax<qint64>(0,seconds);
    return QString("%1:%2:%3").arg(s/3600,2,10,QChar('0')).arg(s/60%60,2,10,QChar('0')).arg(s%60,2,10,QChar('0'));
}
struct StageLabel {QString title, counter;};
StageLabel translatedStage(QString name){
    static const QHash<QString,QString> labels{
        {"Preparing source","读取素材"},{"Quality analysis","帧质量分析"},
        {"Building reference","生成参考图"},{"First pass reference stack","初次叠加参考图"},
        {"Stabilization and local quality","稳像与对齐点质量分析"},
        {"Local alignment and stacking","对齐点配准与叠加"},{"Sigma clipping and stacking","异常值剔除与叠加"},
        {"Measuring raw Bayer RGB alignment","测量原始 Bayer 通道位移与倍率"},
        {"Drizzle phase coverage","分析 Drizzle 亚像素覆盖"},{"Local Fourier accumulation tiles","局部傅里叶叠加"},
        {"Knox-Thompson speckle reconstruction","散斑重建"},{"Knox-Thompson tiles","散斑分块重建"},
        {"Writing analysis","写入分析记录"},{"Writing stack results","写入叠加结果"},
        {"Building calibration master","合成标定主帧"},{"Exporting frames","导出图像帧"},
        {"Exporting SER","写入 SER"},{"Stacking recording clips","分段叠加"}
    };
    static const QRegularExpression prefix("^Stack (\\d+/\\d+): (.+)$");
    const auto match=prefix.match(name);
    const QString pass=match.hasMatch()?"叠加 "+match.captured(1)+" · ":QString();
    if(match.hasMatch())name=match.captured(2);

    static const QRegularExpression selection(" \\[(per-ap|selected)=(\\d+)\\]$");
    const auto chosen=selection.match(name);
    if(chosen.hasMatch()){
        name.truncate(chosen.capturedStart());
        const auto quota=chosen.captured(1)=="per-ap"?"每点 %1 帧":"入选 %1 帧";
        return {pass+labels.value(name,name)+" · "+QString(quota).arg(chosen.captured(2)),"全图处理 "};
    }
    const auto counter=(name=="Quality analysis"||name=="Stabilization and local quality")?"候选帧 ":QString();
    return {pass+labels.value(name,name),counter};
}
}

ProgressPanel::ProgressPanel(QWidget* parent):QWidget(parent){
    setObjectName("jobProgress");
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(3);
    auto* header=new QHBoxLayout;
    layout->addLayout(header);
    stageLabel=new QLabel;
    stageLabel->setObjectName("progressStage");
    stageLabel->setTextFormat(Qt::PlainText);
    stageLabel->setWordWrap(true);
    header->addWidget(stageLabel,1);
    auto* history=new QToolButton;
    history->setText("阶段明细");
    history->setObjectName("progressDetailsToggle");
    history->setCheckable(true);
    header->addWidget(history);
    bar=new QProgressBar;
    bar->setObjectName("progressPercent");
    bar->setAccessibleName("当前阶段进度");
    bar->setTextVisible(true);
    bar->setFormat("%p%");
    layout->addWidget(bar);
    timeLabel=new QLabel;
    timeLabel->setObjectName("progressTime");
    timeLabel->setWordWrap(true);
    layout->addWidget(timeLabel);
    details=new QTreeWidget;
    details->setObjectName("progressDetails");
    details->setRootIsDecorated(false);
    details->setHeaderLabels({"阶段","进度","耗时"});
    details->header()->setSectionResizeMode(0,QHeaderView::Stretch);
    details->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
    details->header()->setSectionResizeMode(2,QHeaderView::ResizeToContents);
    details->setMaximumHeight(128);
    details->hide();
    layout->addWidget(details);
    connect(history,&QToolButton::toggled,details,&QTreeWidget::setVisible);
    timer=new QTimer(this);
    timer->setInterval(500);
    connect(timer,&QTimer::timeout,this,&ProgressPanel::refresh);
    hide();
}
void ProgressPanel::reset(){
    timer->stop();
    running=false;
    row=nullptr;
    details->clear();
    hide();
}
void ProgressPanel::start(){
    reset();
    elapsed.start();
    bar->setFormat("%p%");
    running=true;
    step.clear();
    beginStage({"正在启动"});
    timer->start();
}
void ProgressPanel::nextStep(const QString& label){
    closeStage("完成");
    step=label;
    beginStage({"正在准备"});
}
void ProgressPanel::beginStage(const JobProgress& event){
    current=event;
    samples=event.done?1:0;
    stageElapsed.start();
    row=new QTreeWidgetItem(details);
    if(details->topLevelItemCount()>128)delete details->takeTopLevelItem(0);
    const auto label=translatedStage(event.stage).title;
    row->setText(0,step.isEmpty()?label:step+" · "+label);
    row->setToolTip(0,row->text(0));
    details->scrollToItem(row);
    refresh();
}
void ProgressPanel::updateProgress(const JobProgress& event){
    if(!running)return;
    if(!row||event.stage!=current.stage||event.total!=current.total||event.done<current.done){
        closeStage("完成");
        beginStage(event);
    }else{
        if(event.done>current.done)++samples;
        current=event;
        refresh();
    }
}
void ProgressPanel::closeStage(const QString& status){
    if(!row)return;
    row->setText(1,status=="完成"&&current.total?"100%":status);
    row->setText(2,duration(stageElapsed.elapsed()/1000));
    row=nullptr;
}
void ProgressPanel::refresh(){
    const auto now=QDateTime::currentDateTime();
    if(running&&(current.total||elapsed.elapsed()>=500))show();
    const int percent=current.total?int(100.*current.done/current.total):0;
    bar->setRange(0,current.total?100:0);
    if(current.total)bar->setValue(percent);
    const auto label=translatedStage(current.stage);
    const auto units=current.total?label.counter+QString("%1 / %2").arg(current.done).arg(current.total):QString();
    stageLabel->setText(units.isEmpty()?label.title:label.title+"  ·  "+units);
    const auto ms=stageElapsed.elapsed();
    qint64 remaining=-1;
    if(current.total&&current.done==current.total)remaining=0;
    else if(current.done&&samples>=2&&ms>=750)
        remaining=qint64(std::ceil((ms/1000.)*(current.total-current.done)/current.done));
    const auto estimate=remaining<0?QString("—"):duration(remaining);
    const auto end=now.addSecs(remaining);
    const auto expected=remaining<0?QString("—"):end.toString(end.date()==now.date()?"HH:mm:ss":"MM-dd HH:mm:ss");
    timeLabel->setText(QString("当前 %1　已耗时 %2\n本阶段预计剩余 %3　预计完成 %4")
        .arg(now.toString("HH:mm:ss"),duration(elapsed.elapsed()/1000),estimate,expected));
    if(row){
        row->setText(1,current.total?QString::number(percent)+"%":QString("进行中"));
        row->setToolTip(1,units);
        row->setText(2,duration(ms/1000));
    }
}
void ProgressPanel::finish(bool success,bool stopped){
    if(!running)return;
    timer->stop();
    running=false;
    const QString status=success?"完成":stopped?"已停止":"失败";
    closeStage(status);
    const int last=current.total?int(100.*current.done/current.total):0;
    bar->setRange(0,100);
    bar->setValue(success?100:last);
    bar->setFormat(success||current.total?"%p%":QString("—"));
    stageLabel->setText(status);
    timeLabel->setText(QString("%1 %2　总耗时 %3").arg(success?"完成于":"结束于",QTime::currentTime().toString("HH:mm:ss"),duration(elapsed.elapsed()/1000)));
}
