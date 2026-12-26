#include "workspace.h"
#include "segment_plan.h"
#include "process_drag.h"
#include "process_job.h"
#include <QtWidgets>
#include <QtConcurrent/QtConcurrentRun>

namespace {
class SegmentModel final : public QAbstractTableModel {
    std::shared_ptr<const SegmentPlan> plan;
public:
    explicit SegmentModel(std::shared_ptr<const SegmentPlan> value,QObject* parent):QAbstractTableModel(parent),plan(std::move(value)){}
    int rowCount(const QModelIndex& parent={})const override{return parent.isValid()?0:int(plan->rows.size());}
    int columnCount(const QModelIndex& parent={})const override{return parent.isValid()?0:5;}
    QVariant headerData(int section,Qt::Orientation direction,int role) const override{
        if(direction!=Qt::Horizontal||role!=Qt::DisplayRole)return {};
        const QStringList columns{"片段","原片帧号","帧数",plan->utc?"开始 UTC":"开始（相对）",plan->utc?"结束 UTC":"结束（相对）"};
        return columns.value(section);
    }
    QVariant data(const QModelIndex& index,int role) const override{
        if(!index.isValid())return {};
        const auto& row=plan->rows[index.row()];
        const bool reset=index.row()>0&&row.begin<plan->rows[index.row()-1].end;
        if(role==Qt::ToolTipRole&&reset)return "此段起点的 UTC 早于上一段末帧，已在时钟回退处分开";
        if(role!=Qt::DisplayRole)return {};
        switch(index.column()){
        case 0:return reset?QVariant(QString("%1 *").arg(index.row()+1)):QVariant(index.row()+1);
        case 1:return QString("%1 – %2").arg(quint64(row.first)+1).arg(quint64(row.last)+1);
        case 2:return qint64(row.last)-row.first+1;
        case 3:return segmentTime(row.begin,plan->utc);
        case 4:return segmentTime(row.end,plan->utc);
        }
        return {};
    }
};
}
void Workspace::segmentTable(const QString& path){
    const QString absolute=QFileInfo(path).absoluteFilePath();
    for(auto* doc:workspaceWindows())if(doc->property("segmentPlan")==absolute){activateDocument(doc);return;}
    auto* pane=new QWidget;auto* layout=new QVBoxLayout(pane);
    auto* summary=new QLabel("正在读取分段表…");summary->setTextFormat(Qt::PlainText);summary->setWordWrap(true);layout->addWidget(summary);
    auto* table=new QTableView;table->setObjectName("segmentTable");table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::ContiguousSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->verticalHeader()->hide();layout->addWidget(table,1);
    auto* actions=new QHBoxLayout;layout->addLayout(actions);
    auto* handle=new ProcessHandle(pane);actions->addWidget(handle);actions->addStretch();handle->setEnabled(false);
    handle->setToolTip("拖到“导出 SER 片段”窗口，带入录像、分段表和选中范围");
    auto* previewButton=new QPushButton("预览所选片段中帧");previewButton->setObjectName("segmentPreview");actions->addWidget(previewButton);
    auto* ephemerisButton=new QPushButton("时段中点星历");ephemerisButton->setObjectName("segmentEphemeris");actions->addWidget(ephemerisButton);
    auto* rotationButton=new QPushButton("当前段自转叠加…");rotationButton->setObjectName("segmentRotation");actions->addWidget(rotationButton);
    auto* delivery=new QHBoxLayout;layout->addLayout(delivery);delivery->addStretch();
    auto* folder=new QPushButton("打开输出目录");folder->hide();delivery->addWidget(folder);
    auto* intoContainer=new QPushButton("加入图像容器");intoContainer->setObjectName("segmentTableToContainer");
    intoContainer->hide();delivery->addWidget(intoContainer);
    auto* copy=new QCheckBox("生成副本");copy->setChecked(true);delivery->addWidget(copy);
    auto* stop=new QPushButton("停止");stop->setObjectName("stop");stop->setEnabled(false);delivery->addWidget(stop);
    auto* exportButton=new QPushButton("导出所选片段");exportButton->setObjectName("segmentExport");delivery->addWidget(exportButton);
    auto* runner=new ContainerRun(pane);
    auto* jobProgress=new ProgressPanel(pane);
    layout->insertWidget(layout->indexOf(table)+1,jobProgress);
    runner->setProgressPanel(jobProgress);
    connect(stop,&QPushButton::clicked,runner,&ContainerRun::cancel);
    connect(folder,&QPushButton::clicked,pane,[folder]{QDesktopServices::openUrl(QUrl::fromLocalFile(folder->property("path").toString()));});
    connect(intoContainer,&QPushButton::clicked,pane,[this,intoContainer]{openSegmentContainer(intoContainer->property("paths").toStringList());});
    for(auto* button:{previewButton,ephemerisButton,rotationButton,exportButton})button->setEnabled(false);
    auto* doc=addWorkspaceWindow(pane);doc->setAttribute(Qt::WA_DeleteOnClose);doc->setProperty("segmentPlan",absolute);
    doc->setWindowTitle("录像分段表");doc->resize(770,350);doc->show();
    auto* watcher=new QFutureWatcher<std::shared_ptr<SegmentPlan>>(pane);
    connect(watcher,&QFutureWatcherBase::finished,pane,[=,this]{
        const auto plan=watcher->result();watcher->deleteLater();
        if(!plan->error.isEmpty()){summary->setText(plan->error);return;}
        recordSources.insert(absolute,plan->source);
        summary->setText(QString("%1    ·    %2 段    ·    每段 %3 秒    ·    %4")
            .arg(QFileInfo(plan->source).fileName()).arg(plan->rows.size()).arg(plan->seconds)
            .arg(plan->utc?QString("SER 逐帧 UTC"):QString("手工帧率 %1 fps").arg(plan->fps)));
        if(plan->clockResets)summary->setText(summary->text()+QString("   ·   * 时钟回退 %1 处").arg(plan->clockResets));
        doc->setWindowTitle("录像分段 · "+QFileInfo(plan->source).fileName());
        table->setModel(new SegmentModel(plan,table));
        table->setColumnWidth(0,52);table->setColumnWidth(1,145);table->setColumnWidth(2,75);
        const int timeWidth=table->fontMetrics().horizontalAdvance("2026-12-01 23:59:59.9999999")+25;
        table->setColumnWidth(3,plan->utc?timeWidth:120);table->setColumnWidth(4,plan->utc?timeWidth:120);
        auto show=[=,this](int index){
            if(index<0||index>=plan->rows.size())return;
            const auto& row=plan->rows[index];const auto frame=row.first+(row.last-row.first)/2;
            if(frame>INT_MAX){summary->setText("此帧超出图像浏览器支持的帧号范围");return;}
            showPreview(plan->source,nullptr,{{"source-stamp",QString::number(plan->stamp)}},pane,false,int(frame));
        };
        connect(table,&QTableView::clicked,pane,[show](const QModelIndex& index){show(index.row());});
        connect(previewButton,&QPushButton::clicked,pane,[=]{show(table->currentIndex().row());});
        const auto body=observationBody(plan->source);
        const QMap<QString,QString> rotationModels{{"Jupiter","木星 III"},{"Saturn","土星近似"},{"Mars","火星"},{"Uranus","天王星"},{"Neptune","海王星"}};
        connect(ephemerisButton,&QPushButton::clicked,pane,[=,this]{
            const auto row=plan->rows[table->currentIndex().row()];
            const auto utc=segmentTime(row.begin+(row.end-row.begin)/2,true).replace(' ','T');
            QVariantMap preset{{"utc",utc}};if(!body.isEmpty())preset["body"]=body;openEphemeris(preset);
        });
        connect(rotationButton,&QPushButton::clicked,pane,[=,this]{
            const auto row=plan->rows[table->currentIndex().row()];
            QVariantMap preset{{"first",qint64(row.first)},{"last",qint64(row.last)},{"interval",plan->utc?0.:1./plan->fps}};
            if(rotationModels.contains(body))preset["body"]=rotationModels[body];
            openTool(*findTool("derotate-stack"),preset,plan->source);
        });
        auto parameters=[=]{
            const auto selected=table->selectionModel()->selection();
            int first=int(plan->rows.size()),last=-1;
            for(const auto& range:selected){first=std::min(first,range.top());last=std::max(last,range.bottom());}
            return QVariantMap{{"plan",absolute},{"segment-first",first+1},{"segment-last",last+1}};
        };
        handle->snapshot=[=]{return new ParameterDrop(handle,{"segment-export"},parameters(),plan->source);};
        auto refreshActions=[=]{
            const bool any=table->selectionModel()->hasSelection();previewButton->setEnabled(any);
            exportButton->setEnabled(any&&!runner->busy());handle->setEnabled(any);
            ephemerisButton->setEnabled(any&&plan->utc);
            rotationButton->setEnabled(any&&(body.isEmpty()||rotationModels.contains(body)));
        };
        connect(table->selectionModel(),&QItemSelectionModel::selectionChanged,pane,refreshActions);
        runner->progress=[this](const QString& message){note(message);};
        runner->publish=[=,this](const JobTarget& target,const Tool& tool,const QString& output,const QByteArray& reply,bool makeCopy){
            addResult(tool,output,reply,target.destination(),target.path,makeCopy);
            folder->setProperty("path",output);folder->show();
            const auto files=exportedSegments(output,reply);
            intoContainer->setProperty("paths",files);intoContainer->setVisible(!files.isEmpty());
        };
        runner->finished=[=,this](int,int errors,bool stopped){
            stop->setEnabled(false);refreshActions();
            if(stopped)note("已停止导出片段");else if(!errors)note("已导出所选片段");
            doc->setProperty("completed",!errors&&!stopped);
        };
        connect(exportButton,&QPushButton::clicked,pane,[=,this]{
            doc->setProperty("completed",false);stop->setEnabled(true);folder->hide();intoContainer->hide();
            runner->start({{plan->source,assetWindow(plan->source)}},{{findTool("segment-export"),parameters()}},copy->isChecked(),resultsDir);
            refreshActions();
        });
        table->selectRow(0);doc->setProperty("loaded",true);
    });
    watcher->setFuture(QtConcurrent::run([absolute]{return std::make_shared<SegmentPlan>(readSegmentPlan(absolute));}));
}
