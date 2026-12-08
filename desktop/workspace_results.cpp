#include "workspace.h"
#include "native_paths.h"
#include "workspace_state.h"
#include "process_job.h"
#include "workspace_support.h"
#include "image_view.h"
#include "core.h"
#include <QJsonObject>
#include <QJsonDocument>
#include <QtWidgets>

void Workspace::updateHistoryActions(){
    auto* doc=dynamic_cast<AssetWindow*>(lastAsset.data());
    renameImage->setEnabled(doc);
    undoImage->setEnabled(doc && doc->revision>0);
    redoImage->setEnabled(doc && doc->revision+1<doc->history.size());
    historyMenu->setEnabled(doc && !doc->history.isEmpty());
}
void Workspace::renameAsset(QMdiSubWindow* target){
    auto* doc=dynamic_cast<AssetWindow*>(target);if(!doc)return;
    QPointer<AssetWindow> safe(doc);bool accepted=false;
    const auto name=QInputDialog::getText(this,"重命名素材窗口","窗口名称",QLineEdit::Normal,doc->windowTitle(),&accepted).trimmed();
    if(!safe||!accepted||name.isEmpty())return;
    safe->setProperty("assetAlias",name);safe->setWindowTitle(name);syncAssets();
}
void Workspace::showRevision(QMdiSubWindow* target,int index){
    auto* doc=dynamic_cast<AssetWindow*>(target);
    if(!doc||index<0||index>=doc->history.size()||index==doc->revision)return;
    const auto next=doc->history.at(index);
    if(!QFileInfo::exists(next.path)){note("历史版本文件已移动或删除  "+next.path);return;}
    if(auto* frame=doc->findChild<QSpinBox*>("frameNumber"))doc->history[doc->revision].frame=frame->value();
    doc->revision=index;doc->display(next.path,next.frame);doc->setWindowTitle(doc->property("assetAlias").isValid()?doc->property("assetAlias").toString():next.title);
    area->setActiveSubWindow(doc);lastAsset=doc;syncAssets();
}
void Workspace::addResult(const Tool& tool,const QString& output,const QByteArray& bytes,
                          QMdiSubWindow* target,const QString& input,bool copy,bool openAnalysis){
    auto* replace=copy?nullptr:dynamic_cast<AssetWindow*>(target);
    // Another process may have advanced or closed the target during this job.
    // Publish that branch separately instead of replacing the newer revision.
    if(replace && QFileInfo(replace->property("asset").toString())!=QFileInfo(input))replace=nullptr;
    auto present=[&](const QString& file){
        if(file.isEmpty()||!QFileInfo::exists(file))return;
        const auto path=QFileInfo(file).absoluteFilePath();
        if(!replace){openAsset(path,false);return;}
        const auto name=replace->property("originalName").toString();
        replace->history.resize(replace->revision+1);
        replace->history.push_back({path,name+" · "+tool.name});
        showRevision(replace,int(replace->history.size())-1);
        replace=nullptr;
    };
    const auto paths=productPaths(tool,output,bytes);
    for(const auto& path:paths)present(path);
    if(tool.engine==Engine::Stack&&tool.command=="stack"&&paths.size()>1)showStackResults(paths);
    if(tool.id=="analyze"&&openAnalysis)analysisPlot(QDir(output).filePath("analysis.json"));
    if(tool.id=="segment-plan"&&copy)segmentTable(output);
    if(tool.id=="solar-transit-search")solarTransitReview(output);
    if(tool.id=="disk-calibration"&&QFileInfo::exists(output+".geometry.json"))showMeasurementTable(output+".geometry.json");
    auto data=QJsonDocument::fromJson(bytes).object();
    if(tool.id=="disk-atlas")note(QString("地图覆盖 %1% · 覆盖图  %2").arg(100*data["covered_fraction"].toDouble(),0,'f',1).arg(data["coverage"].toString()));
    if(tool.id=="animate"||tool.id=="as3"||(tool.id=="segment-export"&&data["segments"].toInt()>1)){
        if(!copy)return;
        const QString path=tool.id=="as3"?QFileInfo(output).absolutePath():(tool.id=="segment-export"?data["directory"]:data["output"]).toString();
        auto* pane=new QWidget;auto* box=new QVBoxLayout(pane);auto* label=new QLabel(path);label->setTextFormat(Qt::PlainText);label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);box->addWidget(label);
        auto* go=new QPushButton("打开输出目录");box->addWidget(go);connect(go,&QPushButton::clicked,pane,[path]{QDesktopServices::openUrl(QUrl::fromLocalFile(path));});
        if(tool.id=="segment-export"){
            auto* batch=new QPushButton("将分段加入图像容器");batch->setObjectName("segmentsToContainer");box->addWidget(batch);
            const auto files=exportedSegments(output,bytes);batch->setEnabled(!files.isEmpty());
            connect(batch,&QPushButton::clicked,pane,[this,files]{openSegmentContainer(files);});
        }
        openSubWindow(pane,tool.name+" · 结果",{400,145});
    }
}
void Workspace::openSegmentContainer(const QStringList& files){
    if(files.isEmpty())return;
    QVariantList items;for(const auto& file:files)items<<QVariantMap{{"path",file},{"label",QFileInfo(file).fileName()}};
    openTool(*findTool("image-container"),{{"images",items}});
}

namespace {
QJsonObject stackReport(const QString& path){
    const QFileInfo file(path);
    QFile report(file.dir().filePath(file.completeBaseName()+".json"));
    return report.open(QIODevice::ReadOnly)&&report.size()<1024*1024?QJsonDocument::fromJson(report.readAll()).object():QJsonObject{};
}
}
QString stackFramesSummary(const QString& result,bool globallyRanked){
    if(result.isEmpty())return {};
    const auto report=stackReport(result);
    const int count=report["frames"].toInt(),input=report["evaluated_frames"].toInt();
    if(count<=0||input<=0)return {};
    const auto inputLabel=globallyRanked?"全局择优后进入叠加 %1 帧":"候选帧 %1 帧";
    const auto pickedLabel=report["alignment_points"].toInt()>0?"每点选 %1 帧":"入选 %1 帧";
    return "\n"+QString(inputLabel).arg(input)+" · "+QString(pickedLabel).arg(count)+
        QString(" · 全图处理 %1 帧").arg(report["contributing_frames"].toInt());
}
QString drizzleSummary(const QString& result){
    if(result.isEmpty())return {};
    const auto report=stackReport(result);
    const auto drizzle=report["drizzle"].toObject();
    if(drizzle.isEmpty())return {};
    const auto mode=drizzle["raw_bayer"].toBool()?"Bayer Drizzle":report["channels"].toInt()==1?"单通道 Drizzle":"RGB Drizzle";
    auto summary=QString("\n%1 · %2 = %3 · 相位权重 CV %4")
        .arg(mode)
        .arg(drizzle["kernel"]=="gaussian"?"高斯 σ":"方形 pixfrac")
        .arg(drizzle["parameter"].toDouble(),0,'f',2)
        .arg(drizzle["phase_weight_cv"].toDouble(),0,'f',2);
    const auto alignment=report["cfa_rgb_alignment"].toObject();
    if(alignment.isEmpty())return summary;
    QStringList corrected;
    for(const auto* channel:{"R","B"}){
        const auto measure=alignment[channel].toObject();
        const auto scale=measure["scale_relative_to_green"].toDouble(1);
        const auto x=measure["offset_x"].toDouble(),y=measure["offset_y"].toDouble();
        if(scale!=1||x!=0||y!=0)
            corrected<<QString("%1 %2×  (%3, %4) px").arg(channel).arg(scale,0,'f',5).arg(x,0,'f',2).arg(y,0,'f',2);
    }
    summary+="\n"+(corrected.isEmpty()?QString("Bayer 色差校正 · 保留原始通道几何"):
        QString("相对 G 的色差测量 · ")+corrected.join("  ·  "));
    return summary;
}
namespace {
QString resultTime(const QString& path,const QJsonObject& report){
    const auto utc=report["utc_midpoint"].toString();
    if(utc.isEmpty())return "无逐帧 UTC";
    auto basis=report["time_basis"].toString();
    if(basis=="midpoint of contributing frame timestamps")basis="实际贡献帧的时间中点";
    return utc+" UTC"+(basis.isEmpty()?QString():" · "+basis)+
        (sms::isFitsPath(path.toStdWString())?QString():" · 仅记录，未写入图像");
}
}
void Workspace::showStackResults(const QStringList& paths){
    auto* pane=new QWidget;pane->setObjectName("stackResults");auto* box=new QVBoxLayout(pane);
    auto* tip=new QLabel("选择两档进行同步缩放对照。双击一行可打开对应图像。");box->addWidget(tip);
    auto* table=new QTableWidget(paths.size(),5,pane);table->setObjectName("stackResultTable");box->addWidget(table,1);
    table->setHorizontalHeaderLabels({"档位","每点选帧数","全图贡献帧数","拍摄中点与来源","覆盖图"});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3,QHeaderView::Stretch);
    QStringList coverage;
    for(int row=0;row<paths.size();++row){
        const auto& path=paths[row];const QFileInfo info(path);
        const auto report=stackReport(path);const auto percent=report["requested_percent"].toDouble();
        const auto cover=info.dir().filePath(info.completeBaseName()+"_coverage.tif");
        coverage<<(QFileInfo::exists(cover)?cover:QString());
        const QStringList columns{percent>0?QString::number(percent,'g',6)+"%":QString("指定帧数"),
            QString::number(report["frames"].toInt()),QString::number(report["contributing_frames"].toInt()),
            resultTime(path,report),coverage.back().isEmpty()?"无":"可查看"};
        for(int col=0;col<columns.size();++col){
            auto* cell=new QTableWidgetItem(columns[col]);cell->setToolTip(col==3?columns[col]:info.fileName());table->setItem(row,col,cell);
        }
    }
    auto* actions=new QHBoxLayout;box->addLayout(actions);
    auto* compare=new QPushButton("对照所选两档");compare->setObjectName("compareStackResults");actions->addWidget(compare);
    auto* cover=new QPushButton("查看所选覆盖图");actions->addWidget(cover);actions->addStretch();
    auto selection=[=]{auto rows=table->selectionModel()->selectedRows();std::sort(rows.begin(),rows.end(),[](auto a,auto b){return a.row()<b.row();});return rows;};
    connect(table,&QTableWidget::itemSelectionChanged,pane,[=]{
        auto rows=selection();compare->setEnabled(rows.size()==2);
        cover->setEnabled(rows.size()==1&&!coverage[rows.first().row()].isEmpty());
    });
    connect(compare,&QPushButton::clicked,pane,[=,this]{auto rows=selection();if(rows.size()==2)compareStackResults(paths[rows[0].row()],paths[rows[1].row()]);});
    connect(cover,&QPushButton::clicked,pane,[=,this]{auto rows=selection();if(rows.size()==1&&!coverage[rows.first().row()].isEmpty())openAsset(coverage[rows.first().row()]);});
    connect(table,&QTableWidget::cellDoubleClicked,pane,[=,this](int row,int){openAsset(paths[row]);});
    table->selectRow(0);
    openSubWindow(pane,"多档叠加结果",{760,265});
}
void Workspace::compareStackResults(const QString& left,const QString& right){
    auto* pane=new QWidget;pane->setObjectName("stackComparison");
    auto* box=new QVBoxLayout(pane);auto* columns=new QHBoxLayout;box->addLayout(columns,1);
    auto* controls=new QHBoxLayout;box->addLayout(controls);
    auto* fit=new QPushButton("适应");auto* actual=new QPushButton("1:1");
    controls->addWidget(fit);controls->addWidget(actual);controls->addWidget(new QLabel("滚轮缩放、左键平移，两档同步"));controls->addStretch();
    const auto files=std::make_shared<QTemporaryDir>(previews.filePath("stack-compare-XXXXXX"));
    ImageView* views[2];
    const QStringList paths{left,right};
    for(int i=0;i<2;++i){
        auto* column=new QVBoxLayout;columns->addLayout(column,1);
        const auto path=paths[i];const auto report=stackReport(path);
        const auto percent=report["requested_percent"].toDouble();
        auto* label=new QLabel((percent>0?QString::number(percent,'g',6)+"%":QFileInfo(path).fileName())+" · "+resultTime(path,report));
        label->setTextFormat(Qt::PlainText);label->setWordWrap(true);column->addWidget(label);
        auto* view=views[i]=new ImageView;view->setObjectName(i?"stackCompareRight":"stackCompareLeft");column->addWidget(view,1);
        const auto target=files->filePath(QString::number(i)+".bmp");
        auto* status=new QLabel("读取中…");column->addWidget(status);
        if(!files->isValid()){status->setText("无法创建对照临时目录");continue;}
        auto* job=worker(pane);
        connect(job,&QProcess::finished,pane,[=,lease=files](int code,QProcess::ExitStatus exit){
            const QImage frame(target);const auto meta=QJsonDocument::fromJson(job->readAllStandardOutput()).object();
            if(code||exit!=QProcess::NormalExit||frame.isNull()||meta.isEmpty()){
                status->setText("无法读取此结果");
                status->setToolTip(QString::fromUtf8(job->readAllStandardError()).trimmed());
            }
            else{view->setFrame(frame,{meta["width"].toInt(),meta["height"].toInt()});view->setProperty("loaded",true);status->hide();}
            job->deleteLater();
        });
        connect(job,&QProcess::errorOccurred,pane,[job,status](QProcess::ProcessError error){if(error==QProcess::FailedToStart){status->setText(job->errorString());job->deleteLater();}});
        job->start(pp::workerPath("pp_image"),{"preview",path,target,"native","1"});
    }
    auto syncing=std::make_shared<bool>(false);
    for(int i=0;i<2;++i){
        auto* view=views[i];auto* other=views[1-i];
        view->viewChanged=[=]{
            if(*syncing||!view->property("loaded").toBool()||!other->property("loaded").toBool())return;
            *syncing=true;other->restoreView(view->viewState());*syncing=false;
        };
    }
    connect(fit,&QPushButton::clicked,pane,[view=views[0]]{view->fit();});
    connect(actual,&QPushButton::clicked,pane,[view=views[0]]{view->actualSize();});
    openSubWindow(pane,"叠加档位对照",{850,480});
}
