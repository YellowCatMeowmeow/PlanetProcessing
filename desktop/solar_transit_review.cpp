#include "workspace.h"
#include "native_paths.h"
#include "processing_queue.h"
#include "job_progress.h"
#include <QtWidgets>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

void Workspace::solarTransitReview(const QString& path){
    const QString absolute=QFileInfo(path).absoluteFilePath();
    for(auto* window:workspaceWindows())if(window->property("solarTransitRecord")==absolute){
        activateDocument(window);return;
    }
    QFile file(absolute);
    if(!file.open(QIODevice::ReadOnly)||file.size()>64*1024*1024){note("无法打开凌日记录");return;}
    const auto record=QJsonDocument::fromJson(file.readAll()).object();
    const auto source=record["source"].toString(),stamp=record["source_stamp"].toString();
    const int frames=record["frames"].toInt();
    if(record["format"]!="planetprocessing.solar-transits/1"||source.isEmpty()||stamp.isEmpty()||frames<3||!record["events"].isArray()){
        note("凌日记录格式无效");return;
    }
    const auto events=record["events"].toArray();
    for(const auto& value:events){
        const auto ev=value.toObject();
        if(ev["clip_first"].toInt(-1)<0||ev["first"].toInt(-1)<ev["clip_first"].toInt()||
           ev["peak"].toInt(-1)<ev["first"].toInt()||ev["last"].toInt(-1)<ev["peak"].toInt()||
           ev["clip_last"].toInt(-1)<ev["last"].toInt()||ev["clip_last"].toInt()>=frames){
            note("凌日记录仍包含无效帧号");return;
        }
    }
    auto* pane=new QWidget;auto* layout=new QVBoxLayout(pane);
    auto* summary=new QLabel(QString("%1 · %2 个候选 · 已搜索原片帧 %3–%4")
        .arg(QFileInfo(source).fileName()).arg(events.size()).arg(record["first"].toInt()+1).arg(record["last"].toInt()+1));
    summary->setTextFormat(Qt::PlainText);summary->setWordWrap(true);layout->addWidget(summary);
    auto* table=new QTableWidget(int(events.size()),6,pane);table->setObjectName("solarTransitEvents");
    table->setHorizontalHeaderLabels({"起始帧","峰值帧","结束帧","峰值 UTC","峰值暗化","检出帧数"});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);table->horizontalHeader()->setStretchLastSection(true);
    for(int i=0;i<events.size();++i){
        const auto e=events[i].toObject();
        const QStringList cells{QString::number(e["first"].toInt()+1),QString::number(e["peak"].toInt()+1),
            QString::number(e["last"].toInt()+1),e["peak_utc"].toString(),QString::number(e["contrast"].toDouble()*100,'f',1)+"%",
            QString::number(e["detections"].toInt())};
        for(int j=0;j<cells.size();++j)table->setItem(i,j,new QTableWidgetItem(cells[j]));
    }
    layout->addWidget(table,1);
    auto* progress=new ProgressPanel(pane);layout->addWidget(progress);
    auto* status=new QLabel;status->setTextFormat(Qt::PlainText);status->setWordWrap(true);layout->addWidget(status);
    auto* actions=new QHBoxLayout;layout->addLayout(actions);
    auto* start=new QPushButton("预览起始");auto* peak=new QPushButton("预览峰值");auto* end=new QPushButton("预览结束");
    auto* original=new QPushButton("打开原录像");auto* csv=new QPushButton("导出 CSV…");auto* save=new QPushButton("导出所选 SER…");
    auto* stop=new QPushButton("停止导出");stop->setEnabled(false);
    for(auto* button:{start,peak,end,original,csv,stop,save})actions->addWidget(button);
    const bool sourceAvailable=isSequence(source);
    original->setEnabled(sourceAvailable);csv->setEnabled(!events.isEmpty());
    if(!sourceAvailable)status->setText("找不到该记录的原始素材");
    auto* process=new QProcess(pane);ProgressStream::enable(*process);
    auto stream=std::make_shared<ProgressStream>();
    auto canceled=std::make_shared<bool>(false);
    auto saving=std::make_shared<bool>(false);
    auto current=[=]{return events.at(table->currentRow()).toObject();};
    auto update=[=]{
        const bool selected=sourceAvailable&&table->currentRow()>=0;
        for(auto* button:{start,peak,end})button->setEnabled(selected);
        const bool busy=*saving;
        save->setEnabled(selected&&!busy);stop->setEnabled(busy);
    };
    auto view=[=,this](const char* key){
        if(!sourceAvailable||table->currentRow()<0)return;
        showPreview(source,nullptr,{{"source-stamp",stamp}},pane,false,current()[key].toInt());
    };
    connect(start,&QPushButton::clicked,pane,[=]{view("first");});
    connect(peak,&QPushButton::clicked,pane,[=]{view("peak");});
    connect(end,&QPushButton::clicked,pane,[=]{view("last");});
    connect(table,&QTableWidget::cellDoubleClicked,pane,[=](int,int){view("peak");});
    connect(table,&QTableWidget::itemSelectionChanged,pane,update);
    connect(original,&QPushButton::clicked,pane,[=,this]{openAsset(source);});
    connect(csv,&QPushButton::clicked,pane,[=]{
        const auto destination=QFileDialog::getSaveFileName(pane,"导出凌日候选 CSV",QFileInfo(absolute).completeBaseName()+".csv","CSV (*.csv)");
        if(destination.isEmpty())return;
        QByteArray bytes="first_frame,peak_frame,last_frame,first_utc,peak_utc,last_utc,detections,contrast,motion_px\r\n";
        for(const auto& value:events){
            const auto e=value.toObject();
            QStringList cells;
            for(const auto* k:{"first","peak","last"})cells<<QString::number(e[k].toInt()+1);
            for(const auto* k:{"first_utc","peak_utc","last_utc"})cells<<e[k].toString();
            for(const auto* k:{"detections","contrast","motion"})cells<<QString::number(e[k].toDouble(),'g',10);
            bytes+=cells.join(',').toLatin1()+"\r\n";
        }
        QSaveFile output(destination);
        if(!output.open(QIODevice::WriteOnly)||output.write(bytes)!=bytes.size()||!output.commit())status->setText(output.errorString());
        else status->setText("已导出 "+QFileInfo(destination).fileName());
    });
    auto pending=std::make_shared<QString>();
    connect(save,&QPushButton::clicked,pane,[=,this]{
        if(table->currentRow()<0)return;
        const auto suggested=QFileInfo(source).completeBaseName()+QString("_transit_%1.ser").arg(table->currentRow()+1);
        const auto folder=session.contains(source)?QDir::home():QFileInfo(source).absoluteDir();
        const auto destination=QFileDialog::getSaveFileName(pane,"导出凌日片段",folder.filePath(suggested),
                                                            "SER (*.ser)",nullptr,QFileDialog::DontConfirmOverwrite);
        if(destination.isEmpty())return;
        if(session.contains(destination)){status->setText("请选择临时目录以外的位置导出片段");return;}
        if(QFileInfo::exists(destination)){status->setText("导出文件已存在，请选择新文件名");return;}
        *pending=destination;*canceled=false;*saving=true;stream->clear();progress->start();
        const auto event=current();
        const auto cancel=[stop]{stop->click();};
        const bool delayed=queueProcessing(*process,pp::workerPath("pp_image"),{"solar-transit-clip",source,destination,
            "source-stamp",stamp,"first",QString::number(event["clip_first"].toInt()),"last",QString::number(event["clip_last"].toInt())},
            {"导出凌日片段",destination,cancel,cancel});
        status->setText(delayed?"正在排队…":"正在导出凌日片段…");update();
    });
    connect(process,&QProcess::readyReadStandardError,pane,[=]{
        stream->append(process->readAllStandardError(),[=](const JobProgress& p){progress->updateProgress(p);});
    });
    connect(process,&QProcess::errorOccurred,pane,[=](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart){*saving=false;status->setText(process->errorString());progress->finish(false);update();}
    });
    connect(process,&QProcess::started,pane,[=]{if(*canceled)process->kill();else status->setText("正在导出凌日片段…");});
    connect(stop,&QPushButton::clicked,pane,[=]{
        *canceled=true;
        if(cancelQueuedProcessing(*process)){
            *saving=false;status->setText("已取消排队。");progress->finish(false,true);update();
        }else process->kill();
    });
    connect(process,&QProcess::finished,pane,[=,this](int code,QProcess::ExitStatus exit){
        stream->append(process->readAllStandardError(),[=](const JobProgress& p){progress->updateProgress(p);},true);
        const bool ok=exit==QProcess::NormalExit&&code==0&&!*canceled;
        *saving=false;progress->finish(ok,*canceled);update();
        if(ok){status->setText("已导出 "+QFileInfo(*pending).fileName());openAsset(*pending);}
        else status->setText(*canceled?QString("已停止导出"):stream->lastMessage());
    });
    if(!events.isEmpty())table->selectRow(0);
    update();
    auto* doc=openSubWindow(pane,"凌日候选 · "+QFileInfo(source).fileName(),{780,390});
    doc->setProperty("solarTransitRecord",absolute);
}
