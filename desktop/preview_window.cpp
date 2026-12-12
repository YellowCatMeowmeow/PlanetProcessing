#include "preview_window.h"
#include "display_stf.h"
#include "core.h"
#include "image_view.h"
#include "preview_client.h"
#include "preview_playback.h"
#include "preview_pixels.h"
#include "process_job.h"
#include "segment_plan.h"
#include "statistics_panel.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QtConcurrentRun>
#include <QtWidgets>

namespace {
QPoint apCenter(const QRect& box){return box.topLeft()+QPoint(box.width()/2,box.height()/2);}
}

PreviewWindow::PreviewWindow(PreviewClient* client):service(client){
    setObjectName("sharedPreview");
    auto* pane=new QWidget;auto* layout=new QVBoxLayout(pane);layout->setContentsMargins(5,5,5,5);
    pages=new QStackedWidget;view=new ImageView;view->setObjectName("previewPicture");
    pane->setFocusProxy(view);
    message=new QLabel("等待预览…");message->setAlignment(Qt::AlignCenter);message->setTextFormat(Qt::PlainText);message->setWordWrap(true);
    message->setObjectName("previewMessage");
    pages->addWidget(view);pages->addWidget(message);pages->setCurrentWidget(message);layout->addWidget(pages,1);
    jobProgress=new ProgressPanel(pane);
    layout->addWidget(jobProgress);
    caption=new QLabel;caption->setTextFormat(Qt::PlainText);caption->setWordWrap(true);layout->addWidget(caption);
    frameProblem=new QWidget;
    auto* problemRow=new QHBoxLayout(frameProblem);problemRow->setContentsMargins(0,0,0,0);
    frameProblemText=new QLabel;frameProblemText->setObjectName("previewFrameProblem");
    frameProblemText->setTextFormat(Qt::PlainText);frameProblemText->setWordWrap(true);problemRow->addWidget(frameProblemText,1);
    frameProblemDetails=new QPushButton("详情…");problemRow->addWidget(frameProblemDetails);
    layout->addWidget(frameProblem);frameProblem->hide();
    connect(frameProblemDetails,&QPushButton::clicked,this,[this]{
        QMessageBox dialog(QMessageBox::Information,"预览详情",frameProblemText->text(),QMessageBox::Ok,this);
        dialog.setTextFormat(Qt::PlainText);
        dialog.setDetailedText(property("source").toString()+"\n"+frameError);
        dialog.exec();
    });
    alignmentControls=new QWidget;
    auto* alignmentLayout=new QVBoxLayout(alignmentControls);alignmentLayout->setContentsMargins(0,0,0,0);
    auto* alignmentRow=new QHBoxLayout;alignmentLayout->addLayout(alignmentRow);
    alignmentCount=new QLabel;alignmentCount->setObjectName("automaticApCount");
    alignmentOutlines=new QCheckBox("显示对齐框");alignmentOutlines->setObjectName("automaticApOutlines");
    alignmentReset=new QPushButton("恢复自动打点");alignmentReset->setObjectName("resetAutomaticAp");
    alignmentRow->addWidget(alignmentCount,1);alignmentRow->addWidget(alignmentOutlines);alignmentRow->addWidget(alignmentReset);
    alignmentGaps=new QCheckBox("显示盲区");alignmentGaps->setObjectName("apGaps");
    alignmentDensity=new QCheckBox("Shift 框选加密");alignmentDensity->setObjectName("apDensify");
    alignmentRow->addWidget(alignmentGaps);alignmentRow->addWidget(alignmentDensity);
    connect(alignmentGaps,&QCheckBox::toggled,this,&PreviewWindow::showAlignmentMarkers);
    alignmentHint=new QLabel;alignmentHint->setWordWrap(true);alignmentHint->setTextFormat(Qt::PlainText);
    alignmentLayout->addWidget(alignmentHint);
    layout->addWidget(alignmentControls);alignmentControls->hide();
    connect(alignmentOutlines,&QCheckBox::toggled,this,&PreviewWindow::showAlignmentMarkers);
    connect(alignmentReset,&QPushButton::clicked,this,[this]{
        const auto save=saveAlignment;
        if(save)save(nullptr);
    });
    alignmentRefresh.setSingleShot(true);alignmentRefresh.setInterval(45);
    connect(&alignmentRefresh,&QTimer::timeout,this,&PreviewWindow::scanAlignmentPoints);
    connect(&alignmentScan,&QFutureWatcher<AlignmentScan>::finished,this,[this]{
        alignmentBusy=false;
        auto future=alignmentScan.future();
        const auto result=future.takeResult();
        if(alignmentPreview&&result.path==alignmentPath){
            alignmentReference=result.reference;
            if(!result.raster.isNull()){
                const QSize size(alignmentReference->w,alignmentReference->h);
                view->setFrame(result.raster,size);
                setProperty("rasterSize",size);setProperty("loaded",true);
                pages->setCurrentWidget(view);
            }
            if(!alignmentDragged.isEmpty())alignmentPending=true;
            else if(result.pointsFile==alignmentParameters.value("aps").toString()){
                alignmentBoxes=result.boxes;
                showAlignmentMarkers();
                if(!result.error.isEmpty()){
                    if(alignmentReference)alignmentHint->setText("无法载入 AP · "+result.error);
                    else{
                        message->setText("无法读取参考图 · "+result.error);
                        alignmentCount->setText("参考图读取失败");
                        pages->setCurrentWidget(message);
                    }
                }
            }
        }
        scanAlignmentPoints();
    });
    outputControls=new QWidget;auto* outputRow=new QHBoxLayout(outputControls);outputRow->setContentsMargins(0,0,0,0);
    outputRow->addWidget(new QLabel("预览结果"));previewOutputs=new QComboBox;previewOutputs->setObjectName("previewOutputs");
    previewOutputs->setAccessibleName("预览结果");outputRow->addWidget(previewOutputs,1);
    layout->addWidget(outputControls);outputControls->hide();
    connect(previewOutputs,&QComboBox::currentIndexChanged,this,&PreviewWindow::selectJobOutput);
    playback=std::make_unique<PreviewPlayback>(pane);layout->addWidget(playback->controls());
    jointControls=new QWidget;auto* stepsRow=new QHBoxLayout(jointControls);stepsRow->setContentsMargins(0,0,0,0);
    stepsRow->addWidget(new QLabel("预览顺序"));jointSteps=new QComboBox;jointSteps->setObjectName("jointSteps");
    stepsRow->addWidget(jointSteps,1);
    auto* enabled=new QCheckBox("显示效果");enabled->setObjectName("jointEffectVisible");
    enabled->setToolTip("仅影响联合预览，保留当前位置与参数");stepsRow->addWidget(enabled);
    connect(jointSteps,&QComboBox::currentIndexChanged,this,[=,this](int i){
        enabled->setChecked(i>=0&&!jointSteps->itemText(i).endsWith("（隐藏）"));
    });
    auto* earlier=new QPushButton("上移");auto* later=new QPushButton("下移");auto* remove=new QPushButton("移除");
    earlier->setObjectName("jointEarlier");later->setObjectName("jointLater");remove->setObjectName("jointRemove");
    for(auto* action:{earlier,later,remove})stepsRow->addWidget(action);
    connect(earlier,&QPushButton::clicked,this,[this]{if(moveStep)moveStep(jointSteps->currentIndex(),-1);});
    connect(later,&QPushButton::clicked,this,[this]{if(moveStep)moveStep(jointSteps->currentIndex(),1);});
    connect(remove,&QPushButton::clicked,this,[this]{if(removeStep)removeStep(jointSteps->currentIndex());});
    connect(jointSteps,&QComboBox::currentIndexChanged,this,[=,this](int i){
        earlier->setEnabled(i>0);later->setEnabled(i>=0&&i+1<jointSteps->count());
    });
    layout->addWidget(jointControls);jointControls->hide();
    auto* compareRow=new QHBoxLayout;layout->addLayout(compareRow);
    compare=new QCheckBox("原图对照");compare->setObjectName("compareOriginal");compareRow->addWidget(compare);
    compare->setToolTip("拖动分界线对照前后。点击画面后，按住空格临时查看整幅原图，松开回到当前对照。");
    divider=new QSlider(Qt::Horizontal);divider->setRange(0,100);divider->setValue(50);divider->setObjectName("compareDivider");
    divider->setAccessibleName("左侧原图所占比例");divider->setToolTip("移动分界线，左侧是原图，右侧是处理结果");compareRow->addWidget(divider,1);
    stats=new QCheckBox("像素统计");stats->setObjectName("showStatistics");compareRow->addWidget(stats);
    roiOnly=new QCheckBox("仅预览选区");roiOnly->setObjectName("previewRoi");
    roiOnly->setToolTip("按住 Shift 在画面拖选局部区域后勾选，仅实时计算选区预览（大幅加速大图反卷积与小波）");
    roiOnly->setEnabled(false);compareRow->addWidget(roiOnly);
    stfToggle=new QCheckBox("STF 拉伸");stfToggle->setObjectName("previewStf");
    stfToggle->setToolTip("非破坏性屏幕显示拉伸（Ctrl+A），仅影响显示亮度，不修改浮点像素");
    compareRow->addWidget(stfToggle);
    compareRow->addStretch();
    cropSelection=new QPushButton("用选区裁切…");cropSelection->setObjectName("cropSelection");compareRow->addWidget(cropSelection);cropSelection->hide();
    connect(cropSelection,&QPushButton::clicked,this,[this]{
        if(cropRequested&&!cropSelection->isHidden()&&!statsRegion.isEmpty()&&property("loaded").toBool())
            cropRequested(property("source").toString(),statsRegion,owner);
    });
    stfBar=new QWidget;auto* stfRow=new QHBoxLayout(stfBar);stfRow->setContentsMargins(0,0,0,0);stfRow->setSpacing(6);
    auto makeStfSlider=[&](const QString& label,const QString& name,int lo,int hi,int initial){
        stfRow->addWidget(new QLabel(label));
        auto* s=new QSlider(Qt::Horizontal);s->setObjectName(name);s->setRange(lo,hi);s->setValue(initial);
        stfRow->addWidget(s,1);return s;
    };
    stfShadows=makeStfSlider("暗部","previewStfShadows",0,999,0);
    stfMidtones=makeStfSlider("中间调","previewStfMidtones",1,999,250);
    stfHighlights=makeStfSlider("高光","previewStfHighlights",1,1000,1000);
    stfReadout=new QLabel("M 0.25");stfReadout->setMinimumWidth(52);stfRow->addWidget(stfReadout);
    auto* stfReset=new QPushButton("复位");stfReset->setObjectName("previewStfReset");stfRow->addWidget(stfReset);
    auto* stfAuto=new QPushButton("自动");stfAuto->setObjectName("previewStfAuto");stfRow->addWidget(stfAuto);
    layout->addWidget(stfBar);stfBar->hide();
    auto syncStf=[this]{
        DisplayStfSliders{stfShadows,stfMidtones,stfHighlights}.guardRange();
        stfAutomatic=false;
        stfReadout->setText(QString("M %1").arg(stfMidtones->value()*.001,0,'f',2));
        if(stfToggle->isChecked()){original={};originalRenderKey.clear();rerender();}
    };
    connect(stfShadows,&QSlider::valueChanged,this,syncStf);
    connect(stfMidtones,&QSlider::valueChanged,this,syncStf);
    connect(stfHighlights,&QSlider::valueChanged,this,syncStf);
    connect(stfReset,&QPushButton::clicked,this,[this]{
        stfAutomatic=false;
        const QSignalBlocker b1(stfShadows),b2(stfMidtones),b3(stfHighlights);
        stfShadows->setValue(0);stfMidtones->setValue(500);stfHighlights->setValue(1000);
        stfReadout->setText("M 0.50");
        if(stfToggle->isChecked()){original={};originalRenderKey.clear();rerender();}
    });
    auto automaticStf=[this]{
        stfAutomatic=true;
        if(!stfToggle->isChecked()){
            stfToggle->setChecked(true);
            return;
        }
        original={};originalRenderKey.clear();rerender();
    };
    connect(stfAuto,&QPushButton::clicked,this,automaticStf);
    connect(stfToggle,&QCheckBox::toggled,this,[this](bool on){
        if(!on)stfAutomatic=false;
        stfBar->setVisible(on);original={};originalRenderKey.clear();rerender();
    });
    auto* stfShortcut=new QShortcut(QKeySequence(Qt::CTRL|Qt::Key_A),pane);
    stfShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    stfShortcut->setAutoRepeat(false);
    connect(stfShortcut,&QShortcut::activated,this,[this,automaticStf]{
        if(!stfToggle->isVisible()||arguments.isEmpty())return;
        if(stfToggle->isChecked())stfToggle->setChecked(false);
        else automaticStf();
    });
    connect(roiOnly,&QCheckBox::toggled,this,[this](bool on){
        original={};originalRenderKey.clear();
        view->setInspectionRegion(on?QRect{}:statsRegion);
        rerender();
    });
    statistics=new StatisticsPanel;statistics->hide();layout->addWidget(statistics);
    playback->frameReady=[this](QImage raster,QSize sourceSize,int frame,const QJsonObject& record){
        const auto size=raster.size();
        const auto region=statsRegion.intersected(QRect(QPoint(),sourceSize));
        if(region!=statsRegion){statsRegion=region;view->setInspectionRegion(region);}
        displayedSource=property("source").toString();frameProblem->hide();
        setProperty("sequenceFrame",frame);setProperty("rasterSize",size);setProperty("loaded",true);
        view->setFrame(std::move(raster),sourceSize);pages->setCurrentWidget(view);
        if(stats->isChecked()){
            if(!record.isEmpty())statistics->setRecord(record);
            statistics->setEnabled(!record.isEmpty());
        }
        updateComparison();
    };
    playback->failed=[this](const QString& error){reportFrameFailure(error);};
    view->viewChanged=[this]{
        if(playback->active())playback->configure(stats->isChecked(),statsRegion,view->needsDetail());
    };
    view->splitChanged=[this](double fraction){
        const QSignalBlocker guard(divider);
        divider->setValue(qRound(std::clamp(fraction,0.,1.)*100));
    };
    statistics->resetRegion=[this]{
        if(!statsRegion.isEmpty()){
            statsRegion={};
            if(roiOnly->isChecked()){const QSignalBlocker b(roiOnly);roiOnly->setChecked(false);}
            view->setInspectionRegion({});updateRoiControls();rerender();
        }
    };
    view->regionSelected=[this](QRect r){
        if(alignmentPreview&&alignmentDensity->isChecked()&&alignmentReference&&saveAlignment){
            int side=alignmentParameters.value("ap-size").toInt(),half=side/2;
            if(side<2)return;
            auto area=r.intersected(QRect(0,0,alignmentReference->w,alignmentReference->h));
            if(alignmentParameters.value("edge-aps")!="启用")
                area=area.intersected(QRect(half,half,alignmentReference->w-2*half,alignmentReference->h-2*half));
            if(area.isEmpty())return;
            auto before=alignmentBoxes;
            const auto step=qMax(1,side/3);
            QSet<QPair<int,int>> occupied;
            for(auto box:before)occupied.insert(qMakePair((box.x()+box.width()/2)/step,(box.y()+box.height()/2)/step));
            for(int y=area.top();y<=area.bottom();y+=step)for(int x=area.left();x<=area.right();x+=step){
                if(occupied.contains(qMakePair(x/step,y/step)))continue;
                alignmentBoxes.push_back(QRect(x-half,y-half,side,side));
            }
            saveAlignmentEdit(before);return;
        }
        if(alignmentPreview||pointOwner)return;
        statsRegion=r;updateRoiControls();
        if(stats->isChecked()||roiOnly->isChecked())rerender();
        else updateComparison();
    };
    connect(stats,&QCheckBox::toggled,this,[this](bool on){
        statistics->setVisible(on);
        if(on){
            if(roiOnly->isChecked()){const QSignalBlocker b(roiOnly);roiOnly->setChecked(false);}
            view->setInspectionRegion(statsRegion);
            rerender();
        }else{view->setInspectionRegion(roiOnly->isChecked()?QRect{}:statsRegion);}
        updateComparison();
    });
    connect(divider,&QSlider::valueChanged,this,[this]{updateComparison();});
    connect(compare,&QCheckBox::toggled,this,[this](bool on){
        updateComparison();
        if(on && comparable && (original.isNull()||originalRenderKey!=currentRenderKey()) && !pending)rerender();
    });
    setWidget(pane);resize(540,390);setAttribute(Qt::WA_DeleteOnClose,false);
    delay.setSingleShot(true);
    connect(&delay,&QTimer::timeout,this,&PreviewWindow::startPending);
    connect(&process,&QProcess::started,this,[this]{if(running!=requested)process.kill();});
    connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if(error!=QProcess::FailedToStart)return;
        if (running==requested) {
            if(!jobRunner)jobProgress->finish(false);
            reportFrameFailure(process.errorString());
        }
        startPending();
    });
    connect(&process,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        auto errors=QString::fromUtf8(process.readAllStandardError()).trimmed();
        const auto metadata=QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        // A valid render still belongs to this preview when the workspace is hidden.
        // Closing the preview or replacing its input invalidates the request number.
        if(running==requested){
            QImage raster;
            if(!code && status==QProcess::NormalExit)raster.load(directory.filePath("frame.bmp"));
            if(!jobRunner)jobProgress->finish(!raster.isNull());
            if(raster.isNull())reportFrameFailure(errors);
            else{
                if(stfAutomatic&&stfToggle->isChecked())acceptAutoStf(metadata);
                const auto before=directory.filePath("original.bmp");
                if(QFileInfo::exists(before))original.load(before);
                if(!original.isNull()&&original.size()!=raster.size()){original={};comparable=false;}
                displayedSource=property("source").toString();frameProblem->hide();
                const auto size=raster.size();setProperty("rasterSize",size);view->setFrame(std::move(raster),size);pages->setCurrentWidget(view);
                if(stats->isChecked()){statistics->setRecord(metadata["statistics"].toObject());statistics->setEnabled(true);}
                setProperty("loaded",true);updateComparison();
            }
        }
        QFile::remove(directory.filePath("frame.bmp"));
        QFile::remove(directory.filePath("original.bmp"));
        startPending();
    });
}
PreviewWindow::~PreviewWindow(){
    cancelService();
    process.blockSignals(true);
    if(process.state()!=QProcess::NotRunning){process.kill();process.waitForFinished();}
    view->viewChanged={};
    playback.reset();
}
void PreviewWindow::cancelService(){
    if(!service)return;
    if(!serviceRequestId.isEmpty()){service->cancel(serviceRequestId);serviceRequestId.clear();}
    if(!serviceBeforeId.isEmpty()){service->cancel(serviceBeforeId);serviceBeforeId.clear();}
}
QString PreviewWindow::currentRenderKey() const{
    const QString stfKey=stfToggle->isChecked()?
        QString("stf:%1/%2/%3").arg(stfShadows->value()).arg(stfMidtones->value()).arg(stfHighlights->value()):QString("linear");
    const QString roiKey=(roiOnly->isChecked()&&comparable&&!statsRegion.isEmpty())?
        QString("|roi:%1,%2,%3,%4").arg(statsRegion.x()).arg(statsRegion.y()).arg(statsRegion.width()).arg(statsRegion.height()):QString();
    return QString::number(serviceFrame)+'|'+stfKey+roiKey+QString::fromUtf8(QJsonDocument::fromVariant(property("layerManifest")).toJson(QJsonDocument::Compact));
}
void PreviewWindow::applyStfToRequest(QJsonObject& req) const{
    if(!stfToggle->isChecked())return;
    DisplayStfSliders{stfShadows,stfMidtones,stfHighlights}.addTo(req,stfAutomatic);
}
void PreviewWindow::acceptAutoStf(const QJsonObject& reply){
    DisplayStfSliders{stfShadows,stfMidtones,stfHighlights}.sync(reply);
    stfAutomatic=false;
    stfReadout->setText(QString("M %1").arg(stfMidtones->value()*.001,0,'f',2));
}
void PreviewWindow::updateRoiControls(){
    const bool allow=comparable&&!alignmentPreview&&!playback->active()&&!stats->isChecked()&&!statsRegion.isEmpty();
    roiOnly->setVisible(comparable&&!alignmentPreview);
    roiOnly->setEnabled(allow);
    if(!allow&&roiOnly->isChecked()){const QSignalBlocker b(roiOnly);roiOnly->setChecked(false);}
    stfToggle->setVisible(!alignmentPreview&&!playback->active());
    if(!stfToggle->isVisible()){stfBar->hide();}
}
void PreviewWindow::request(const QString& path,const Tool* tool,const QVariantMap& params,QWidget* source,bool debounce,int sequenceFrame){
    const auto stamp=params.value("source-stamp").toULongLong();
    const bool sameFrame=debounce&&owner==source&&property("sequenceFrame").toInt()==sequenceFrame;
    documentPreview=!tool&&source&&source->property("documentPreview").toBool();
    containerPreview=!tool&&source&&source->property("containerPreview").toBool();
    const bool media=(documentPreview||containerPreview)&&sequenceFrame>=0&&isSequence(path);
    clearPoints();
    if(media&&owner==source&&jobSteps.isEmpty()&&playback->matches(path)){
        playback->seek(sequenceFrame);return;
    }
    owner=source;++requested;pending=false;delay.stop();cancelService();
    clearJob();stats->show();
    frameProblem->hide();
    solarSequence=params.value("solar-sequence").toBool();
    const QFileInfo file(path);
    const auto key=file.absoluteFilePath()+'|'+QString::number(file.size())+'|'+QString::number(file.lastModified().toMSecsSinceEpoch());
    if(key!=originalKey){original={};originalKey=key;originalRenderKey.clear();view->setComparison({},.5);}
    QString context=key+"|"+(tool?tool->id:QString())+"|"+params.value("map-width").toString();
    if(sequenceFrame>=0)context+="|frame/"+QString::number(sequenceFrame);
    auto cropKey=[](const QVariantMap& v){return QString("|crop/%1/%2/%3/%4").arg(v.value("crop-x").toInt()).arg(v.value("crop-y").toInt()).arg(v.value("crop-width").toInt()).arg(v.value("crop-height").toInt());};
    rawStatic=!tool&&sequenceFrame<0;
    auto sameCoordinates=[](const QString& id){return id!="diskmap"&&id!="crop"&&id!="panel-spectrum"&&id!="panel-psf"&&id!="panel-perspective"&&id!="panel-resample"&&id!="panel-dimensions"&&id!="resize"&&id!="panel-canvas"&&id!="drift-chart"&&id!="drift-track";};
    pipeline.clear();serviceSteps=QJsonArray{};comparable=tool&&sameCoordinates(tool->id);
    if(tool&&tool->id=="crop")context+=cropKey(params);
    if(tool&&tool->id=="process-container"){
        const auto steps=params.value("steps").toList();
        const auto doc=QJsonDocument::fromVariant(steps);
        pipeline=doc.toJson(QJsonDocument::Compact);
        serviceSteps=doc.array();
        for(const auto& item:steps){const auto step=item.toMap();
            if(!sameCoordinates(step["id"].toString()))comparable=false;
            if(step["id"]=="diskmap"){comparable=false;context+="|map"+step["values"].toMap().value("map-width",720).toString();}
            if(step["id"]=="crop"){comparable=false;context+=cropKey(step["values"].toMap());}
        }
    }else if(tool){
        QJsonObject values;
        for(const auto& field:tool->fields)values.insert(field.key,params.value(field.key,field.initial).toString());
        serviceSteps.append(QJsonObject{{"id",tool->command},{"name",tool->name},{"values",values}});
    }
    const bool same=context==regionContext;
    if(!same){
        regionContext=context;statsRegion={};view->setInspectionRegion({});
        if(roiOnly->isChecked()){const QSignalBlocker b(roiOnly);roiOnly->setChecked(false);}
    }
    setProperty("loaded",false);setProperty("source",path);
    setWindowTitle(solarSequence?"预览 · 太阳代表帧":"预览 · "+(tool?tool->name:QString("原图")));
    const auto name=assetName?assetName(path):QFileInfo(path).fileName();
    caption->setText(name);caption->setToolTip(path);
    if((!same||(sequenceFrame>=0&&!sameFrame))&&displayedSource!=path)pages->setCurrentWidget(message);
    statistics->setEnabled(false);
    arguments.clear();servicePath=path;serviceFrame=qMax(0,sequenceFrame);serviceStamp=stamp;
    if(process.state()==QProcess::Running)process.kill();
    if(sequenceFrame<0 && !isImage(path)){message->setText("请选择一幅静态图像");return;}
    if(!directory.isValid()){message->setText("无法创建预览临时目录");return;}
    if(media){presentMedia(path,sequenceFrame);return;}
    arguments={"preview",path,directory.filePath("frame.bmp"),"native","1"};
    if(sequenceFrame>=0){
        arguments<<"frame"<<QString::number(sequenceFrame);
        if(stamp)arguments<<"source-stamp"<<QString::number(stamp);
        if(solarSequence)arguments<<"solar-sequence"<<"1";
        caption->setText(name+QString("   ·   第 %1 帧").arg(sequenceFrame+1));
    }
    setProperty("sequenceFrame",sequenceFrame);
    updateRoiControls();
    updateComparison();
    if(!pipeline.isEmpty())arguments<<"pipeline"<<directory.filePath("steps.json");
    else if(tool){
        arguments<<"effect"<<tool->command;
        for(const auto& field:tool->fields)arguments<<field.key<<params.value(field.key,field.initial).toString();
    }
    message->setText("正在计算预览…");caption->setText(caption->text()+"   ·   正在更新…");pending=true;
    const bool fastDaemon=service&&stamp==0;
    if(debounce)delay.start(fastDaemon?45:200);else startPending();
}
void PreviewWindow::showStatistics(){stats->setChecked(true);}
void PreviewWindow::clearJob(){
    resetAlignment();
    solarSequence=false;
    disconnect(animationOwner);
    animationFps=0;
    playback->close();
    jobRunner.reset();
    jobProgress->reset();
    if(jobDirectory&&process.state()!=QProcess::NotRunning){
        process.kill();process.waitForFinished();
    }
    jobDirectory.reset();jobSteps.clear();jobCaption.clear();jobResultName.clear();jobSampling.clear();
    const QSignalBlocker block(previewOutputs);previewOutputs->clear();outputControls->hide();
}
void PreviewWindow::requestJob(const QString& path,const QVector<ProcessStep>& steps,QWidget* source,bool debounce,bool alignment,
                               double fps,const QString& animationRange){
    clearPoints();owner=source;++requested;pending=false;delay.stop();cancelService();
    clearJob();pipeline.clear();arguments.clear();servicePath.clear();serviceSteps=QJsonArray{};jobSteps=steps;
    frameProblem->hide();
    alignmentPreview=alignment;
    documentPreview=containerPreview=rawStatic=comparable=false;
    statsRegion={};regionContext.clear();view->setInspectionRegion({});statistics->setEnabled(false);
    if(alignment){const QSignalBlocker block(stats);stats->setChecked(false);statistics->hide();}
    stats->setVisible(!alignment);setProperty("loaded",false);setProperty("source",path);setProperty("sequenceFrame",-1);
    caption->setToolTip(path);updateComparison();
    pages->setCurrentWidget(message);
    if(process.state()==QProcess::Running)process.kill();
    if(fps>0){
        animationFps=fps;
        jobSampling=animationRange+QString(" · %1 fps").arg(fps,0,'g',6);
        setWindowTitle("预览 · 动态效果");
        animationOwner=connect(source,&QObject::destroyed,this,[this]{
            if(animationFps>0&&!owner)close();
        },Qt::QueuedConnection);
        if(steps.isEmpty()&&isSequence(path)){presentMedia(path,0);return;}
    }
    if(steps.isEmpty()||!accepts(*steps.front().tool,path)){message->setText("请选择与处理流程兼容的素材");return;}
    if(!directory.isValid()){message->setText("无法创建预览临时目录");return;}
    message->setText(alignment?"正在准备 AP 参考图…":animationFps>0?"正在处理动态预览帧…":"正在试运行预览…");pending=true;
    if(debounce)delay.start(350);else startPending();
}
void PreviewWindow::markAnimationStale(QWidget* source){
    if(animationFps>0&&follows(source))setWindowTitle("预览 · 动态效果（参数已更改）");
}
void PreviewWindow::requestAlignmentPoints(const QString& path,const ProcessStep& step,QWidget* source,
                                           std::function<QString(const QVector<QRect>*)> save){
    auto referenceStep=step;
    QVariantMap parameters;
    for(const auto* key:{"ap-size","ap-brightness","ap-contrast","ap-center-brightness","edge-aps","aps"})
        parameters[key]=referenceStep.values.take(key);
    const auto file=QFileInfo(path);
    auto settings=referenceStep.values;
    settings.insert("preview-source",file.absoluteFilePath());
    settings.insert("preview-source-size",file.size());
    settings.insert("preview-source-time",file.lastModified());
    settings.insert("preview-tool",step.tool->id);
    const bool waiting=pending||(jobRunner&&jobRunner->busy())||alignmentPending||alignmentBusy;
    if(!followsAlignment(source)||settings!=alignmentSettings||(!waiting&&!property("loaded").toBool())){
        requestJob(path,{referenceStep},source,true,true);
        alignmentSettings=std::move(settings);
        alignmentControls->show();
        alignmentCount->setText("正在准备参考图…");
        alignmentHint->clear();
        setWindowTitle("预览 · AP 打点");
        bindAlignmentEditing();
        alignmentOwner=connect(source,&QObject::destroyed,this,[this]{
            if(alignmentPreview&&!owner)close();
        },Qt::QueuedConnection);
    }
    saveAlignment=std::move(save);
    if(parameters!=alignmentParameters){
        alignmentParameters=std::move(parameters);
        alignmentReset->setEnabled(!alignmentParameters.value("aps").toString().isEmpty());
        queueAlignmentScan();
    }
}
void PreviewWindow::resetAlignment(){
    disconnect(alignmentOwner);
    alignmentPreview=alignmentPending=false;
    alignmentRefresh.stop();
    alignmentPath.clear();
    alignmentSettings.clear();alignmentParameters.clear();alignmentBoxes.clear();
    alignmentBeforeDrag.clear();alignmentDragged.clear();saveAlignment={};
    alignmentReference.reset();view->setUncoveredRegion({});setProperty("apCoverage",QVariant());
    alignmentControls->hide();
    setProperty("apCount",QVariant());setProperty("apReference",QVariant());
}
void PreviewWindow::presentAlignmentReference(const QString& path,const QJsonObject& metadata){
    alignmentPath=path;
    if(path.isEmpty()){
        message->setText("处理引擎没有生成参考图");
        return;
    }
    setProperty("apReference",path);
    if(jobSampling.isEmpty())
        jobSampling=QString("估质 %1 帧").arg(metadata["evaluated_frames"].toInt());
    jobCaption=QString("%1 帧合成参考图").arg(metadata["reference_frames"].toInt());
    if(metadata["initial_reference_only"].toBool())jobCaption+=" · 预览初次参考图";
    updateComparison();
    queueAlignmentScan();
}
void PreviewWindow::queueAlignmentScan(){
    if(alignmentPath.isEmpty())return;
    alignmentPending=true;
    if(!alignmentRefresh.isActive())alignmentRefresh.start();
}
void PreviewWindow::scanAlignmentPoints(){
    if(alignmentBusy||!alignmentPending||alignmentRefresh.isActive()||alignmentPath.isEmpty()||!alignmentDragged.isEmpty())return;
    alignmentBusy=true;alignmentPending=false;
    sms::Options options;
    options.apSize=alignmentParameters.value("ap-size",48).toInt();
    options.apMinBrightness=alignmentParameters.value("ap-brightness",.04).toFloat();
    options.apMinContrast=alignmentParameters.value("ap-contrast",.002).toFloat();
    options.apMinCenterBrightness=alignmentParameters.value("ap-center-brightness",.04).toFloat();
    options.apCloseToEdge=alignmentParameters.value("edge-aps")=="启用";
    alignmentScan.setFuture(QtConcurrent::run([path=alignmentPath,reference=alignmentReference,lease=jobDirectory,options,
                                               pointsFile=alignmentParameters.value("aps").toString()]() mutable {
        AlignmentScan result;
        result.path=path;result.reference=reference;result.pointsFile=pointsFile;
        try{
            if(!reference){
                auto image=sms::readImage(path.toStdWString());
                const auto size=sms::RasterSize{image.w,image.h}.fit({2400,1800});
                result.raster=previewPixels(image,{size.w,size.h});
                result.reference=std::make_shared<sms::Image>(sms::gray(std::move(image)));
            }
            if(!pointsFile.isEmpty()){
                options.manualAPMode=true;
                options.manualAPs=sms::readAPs(pointsFile.toStdWString());
            }
            const auto points=sms::makeAPs(*result.reference,options);
            result.boxes.reserve(qsizetype(points.size()));
            for(const auto& p:points)result.boxes.push_back({p.x-p.size/2,p.y-p.size/2,p.size,p.size});
        }catch(const std::exception& error){result.error=QString::fromUtf8(error.what());}
        return result;
    }));
}
void PreviewWindow::showAlignmentMarkers(){
    const auto count=alignmentBoxes.size();
    const bool custom=!alignmentParameters.value("aps").toString().isEmpty();
    alignmentCount->setText(QString(custom?"自定义 AP %1 个 · 叠加将使用":"自动 AP %1 个").arg(count));
    if(alignmentReference){
        const QRect bounds(0,0,alignmentReference->w,alignmentReference->h);
        QRegion footprint;
        for(const auto& box:alignmentBoxes)footprint+=box.intersected(bounds);
        view->setUncoveredRegion(alignmentGaps->isChecked()?QRegion(bounds).subtracted(footprint):QRegion());
        qint64 area=0;
        for(const auto& box:footprint)area+=qint64(box.width())*box.height();
        double ratio=double(area)/(qint64(bounds.width())*bounds.height());
        alignmentCount->setText(alignmentCount->text()+QString(" · 画幅覆盖 %1%").arg(ratio*100,0,'f',1));
        alignmentCount->setToolTip("对齐框在参考画幅中的并集占比，不代表最终有效权重或叠加质量。");
        setProperty("apCoverage",ratio);
    }
    alignmentHint->setText("左击空白处加点 · 右击中心删点 · 拖动中心移动");
    setProperty("apCount",int(count));
    if(alignmentOutlines->isChecked())view->setLandmarks(alignmentBoxes,true);
    else{
        QVector<QRect> centers;
        centers.reserve(count);
        for(const auto& box:alignmentBoxes)centers.push_back({box.x()+box.width()/2,box.y()+box.height()/2,1,1});
        view->setLandmarks(std::move(centers),true);
    }
}
int PreviewWindow::alignmentPointAt(QPoint position) const{
    const auto width=view->imageRect().width();
    if(width<=0)return -1;
    double distance=6.*imageSize().width()/width;
    int closest=-1;
    for(int i=0;i<alignmentBoxes.size();++i){
        const auto delta=apCenter(alignmentBoxes[i])-position;
        const double length=std::hypot(delta.x(),delta.y());
        if(length<distance){closest=i;distance=length;}
    }
    return closest;
}
void PreviewWindow::saveAlignmentEdit(const QVector<QRect>& before){
    if(alignmentBoxes==before)return;
    const auto save=saveAlignment;
    const auto problem=save?save(&alignmentBoxes):QString("处理窗口已关闭");
    if(!problem.isEmpty())alignmentBoxes=before;
    showAlignmentMarkers();
    if(!problem.isEmpty())alignmentHint->setText("无法保存 AP · "+problem);
}
void PreviewWindow::bindAlignmentEditing(){
    view->pointPicked=[this](QPoint position,Qt::MouseButton button){
        if(!property("loaded").toBool()||!saveAlignment)return;
        const int hit=alignmentPointAt(position);
        const auto before=alignmentBoxes;
        if(button==Qt::RightButton){
            if(hit<0)return;
            const auto center=apCenter(alignmentBoxes[hit]);
            alignmentBoxes.removeIf([center](const QRect& box){return apCenter(box)==center;});
        }else{
            if(hit>=0)return;
            const int side=alignmentParameters.value("ap-size").toInt(),half=side/2;
            const auto size=imageSize();
            if(alignmentParameters.value("edge-aps")!="启用"&&
               (position.x()<half||position.y()<half||position.x()+half>=size.width()||position.y()+half>=size.height())){
                alignmentHint->setText("对齐框超出画面边缘。可缩小尺寸或启用边缘对齐点。");return;
            }
            alignmentBoxes.push_back({position-QPoint(half,half),QSize(side,side)});
        }
        saveAlignmentEdit(before);
    };
    view->beginPointDrag=[this](QPoint position){
        if(!property("loaded").toBool()||!saveAlignment)return false;
        const int hit=alignmentPointAt(position);
        if(hit<0)return false;
        alignmentDragStart=position;alignmentBeforeDrag=alignmentBoxes;alignmentDragged.clear();
        const auto center=apCenter(alignmentBoxes[hit]);
        for(int i=0;i<alignmentBoxes.size();++i)if(apCenter(alignmentBoxes[i])==center)alignmentDragged<<i;
        return true;
    };
    view->movePointDrag=[this](QPoint position,bool finished){
        if(alignmentDragged.isEmpty())return;
        const auto center=apCenter(alignmentBeforeDrag[alignmentDragged.front()]);
        auto destination=center+position-alignmentDragStart;
        int margin=0;
        if(alignmentParameters.value("edge-aps")!="启用")
            for(int i:alignmentDragged)margin=qMax(margin,alignmentBeforeDrag[i].width()/2);
        const auto size=imageSize();
        if(size.width()>2*margin&&size.height()>2*margin){
            destination.setX(std::clamp(destination.x(),margin,size.width()-1-margin));
            destination.setY(std::clamp(destination.y(),margin,size.height()-1-margin));
            if(destination==center||std::none_of(alignmentBeforeDrag.cbegin(),alignmentBeforeDrag.cend(),
                                                [destination](const QRect& box){return apCenter(box)==destination;})){
                for(int i:alignmentDragged)alignmentBoxes[i]=alignmentBeforeDrag[i].translated(destination-center);
            }
        }
        if(!finished){showAlignmentMarkers();return;}
        alignmentDragged.clear();
        saveAlignmentEdit(alignmentBeforeDrag);
        alignmentBeforeDrag.clear();
        scanAlignmentPoints();
    };
}
void PreviewWindow::startJob(){
    jobDirectory=std::make_shared<QTemporaryDir>(directory.filePath("job-XXXXXX"));
    if(!jobDirectory->isValid()){message->setText("无法创建预览临时目录");return;}
    jobPublished=false;
    const auto source=property("source").toString();
    auto recipe=jobSteps;
    setProperty("sampledFrames",0);
    auto& first=recipe.front();
    const auto& tool=*first.tool;
    const bool script=tool.id=="script-as4";
    const bool global=script&&first.values.value("selection","全局排名选帧")=="全局排名选帧";
    const bool reuse=global&&!first.values.value("ranking").toString().isEmpty();
    const bool exactCount=alignmentPreview&&global&&first.values.value("top").toInt()>0;
    const bool full=first.values.value("preview-range")=="完整帧范围"||reuse||exactCount;
    const bool canSample=script||((tool.engine==Engine::Stack&&tool.command=="stack"&&tool.id!="as3-stack")&&
        std::any_of(tool.fields.cbegin(),tool.fields.cend(),[](const auto& field){return field.key=="step";}));
    if(tool.id=="solar-transit-search"&&!full){
        try{
            const sms::SerReader reader(source.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
            const auto from=first.values.value("first",0).toInt(),to=first.values.value("last",-1).toInt();
            const qint64 finish=to<0?qint64(reader.info.frames)-1:to;
            if(from>=0&&finish>=from&&finish<reader.info.frames&&finish-from>=240){
                first.values["last"]=from+239;
                jobSampling=QString("预览连续帧 %1–%2").arg(from+1).arg(from+240);
            }
        }catch(const std::exception&){}
    }
    if(canSample||alignmentPreview){
        if(reuse)jobSampling="完整预览 · 按已有质量记录";
        else if(full)jobSampling="完整帧范围预览";
        else try{
            const sms::SerReader reader(source.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
            const qint64 start=first.values.value("first",0).toInt(),stop=first.values.value("last",-1).toInt();
            const qint64 finish=stop==-1?qint64(reader.info.frames)-1:stop;
            const qint64 step=first.values.value("step",1).toInt();
            // Just count this arithmetic progression; do not create the full
            // frame-index vector on the UI thread for a very long recording.
            if(step>0&&start>=0&&finish>=start&&finish<reader.info.frames){
                const auto count=(finish-start)/step+1;
                constexpr qint64 budget=240;
                const auto multiple=(count+budget-1)/budget;
                if(multiple>1&&(alignmentPreview||step*multiple<=100000)){
                    const bool stride=canSample&&step*multiple<=100000;
                    if(stride)first.values["step"]=step*multiple;
                    const auto used=stride?(count+multiple-1)/multiple:budget;
                    setProperty("sampledFrames",int(used));
                    jobSampling=QString("抽样 %1 / %2 帧 · 范围 %3–%4 · 正式运行不受影响")
                        .arg(used).arg(count).arg(start+1).arg(finish+1);
                }
                if(jobSampling.isEmpty())jobSampling=QString("完整预览 · %1 帧").arg(count);
            }
        }catch(const std::exception&){}
    }
    setProperty("samplingDescription",jobSampling);
    jobRunner=std::make_unique<ContainerRun>(this);
    jobRunner->setProgressPanel(jobProgress);
    jobRunner->progress=[this](const QString& text){message->setText(jobSampling.isEmpty()?text:jobSampling+"\n"+text);};
    jobRunner->publish=[this](const JobTarget&,const Tool& tool,const QString& output,const QByteArray& reply,bool){
        presentJob(tool,output,reply);jobPublished=true;
    };
    jobRunner->finished=[this](int,int failures,bool){
        if(failures){
            if(alignmentPreview)message->setText("预览未完成\n"+message->text());
            else reportFrameFailure(message->text());
            if(alignmentPreview)alignmentCount->setText("参考图生成失败");
        }
        else if(previewOutputs->count()>0){
            outputControls->setVisible(previewOutputs->count()>1);
            selectJobOutput(previewOutputs->currentIndex());
        }
    };
    jobRunner->start({{source,{}}},recipe,true,jobDirectory->path(),alignmentPreview?(full?0:240):-1,true);
}
void PreviewWindow::presentText(const QString& text){
    stats->setChecked(false);stats->hide();message->setText(text);pages->setCurrentWidget(message);
    setProperty("rasterSize",QSize{});setProperty("loaded",true);
}
void PreviewWindow::presentMedia(const QString& path,int frame,std::shared_ptr<QTemporaryDir> lease){
    if(path.endsWith(".gif",Qt::CaseInsensitive)){stats->setChecked(false);stats->hide();}
    setProperty("sequenceFrame",-1);setProperty("loaded",false);
    message->setText("正在准备播放…");pages->setCurrentWidget(message);updateComparison();
    playback->configure(stats->isChecked(),statsRegion,false);
    playback->open(path,frame,std::move(lease),animationFps);
}
void PreviewWindow::presentJob(const Tool& tool,const QString& output,const QByteArray& reply){
    if(alignmentPreview){
        presentAlignmentReference(productPaths(tool,output,reply).value(0),QJsonDocument::fromJson(reply).object());
        return;
    }
    if(tool.id=="segment-plan"){
        if(jobPublished)return;
        const auto plan=readSegmentPlan(output);
        QStringList lines{QString("共 %1 段 · %2 秒/段").arg(plan.rows.size()).arg(plan.seconds)};
        for(int i=0;i<qMin<qsizetype>(6,plan.rows.size());++i){
            const auto& row=plan.rows[i];
            lines<<QString("第 %1 段   帧 %2–%3").arg(i+1).arg(quint64(row.first)+1).arg(quint64(row.last)+1);
        }
        if(plan.rows.size()>6)lines<<"…";
        presentText(plan.error.isEmpty()?lines.join('\n'):plan.error);
        return;
    }
    if(tool.id=="as3"){
        if(jobPublished)return;
        QFile session(output);QStringList lines;
        if(session.open(QIODevice::ReadOnly)){
            while(!session.atEnd()&&lines.size()<9){
                const auto line=QString::fromUtf8(session.readLine(2048)).trimmed();
                if(!line.isEmpty())lines<<line;
            }
        }
        presentText(lines.isEmpty()?QString("已生成 .as3 叠加会话"):lines.join('\n'));
        return;
    }
    const auto data=QJsonDocument::fromJson(reply).object();
    if(tool.id=="solar-transit-search"){
        QFile file(output);
        if(!file.open(QIODevice::ReadOnly))return;
        const auto record=QJsonDocument::fromJson(file.readAll()).object();
        const auto events=record["events"].toArray();
        const auto path=record["source"].toString();
        if(isSequence(path)){
            const int frame=events.isEmpty()?record["first"].toInt():events.first().toObject()["peak"].toInt();
            jobSampling=QString("凌日候选 %1 · 搜索帧 %2–%3")
                .arg(events.size()).arg(record["first"].toInt()+1).arg(record["last"].toInt()+1);
            presentMedia(path,frame);
        }else if(!jobPublished)presentText("无法打开凌日候选的原素材");
        return;
    }
    if(tool.id=="latitude-convert"||tool.id=="surface-distance"||tool.id=="longitude-rate"||tool.id=="wj-measurement-time"){
        if(jobPublished)return;
        const auto record=data[tool.id=="wj-measurement-time"?"measurement":"coordinates"].toObject();
        const QMap<QString,QString> labels{{"planetographic_deg","行星地理纬度（°）"},{"planetocentric_deg","行星地心纬度（°）"},
            {"angular_distance_deg","角距离（°）"},{"arc_km","弧长（km）"},{"degrees_per_day","经度漂移（°/日）"},
            {"prograde_m_s","相对风速（m/s）"},{"sidereal_hours","特征恒星周期（小时）"}};
        QStringList lines;
        for(auto it=labels.cbegin();it!=labels.cend();++it)if(record[it.key()].isDouble())
            lines<<it.value()+"  "+QString::number(record[it.key()].toDouble(),'g',8);
        presentText(lines.isEmpty()?QString::fromUtf8(QJsonDocument(record).toJson(QJsonDocument::Indented)).trimmed():lines.join('\n'));
        return;
    }
    auto paths=tool.id=="segment-export"?exportedSegments(output,reply):productPaths(tool,output,reply);
    if(paths.isEmpty())paths<<data.value("output").toString()<<output;
    QMap<QString,QString> names;
    if(tool.id=="extract-channel")for(const auto& item:data["outputs"].toArray()){
        const auto entry=item.toObject();names.insert(entry["file"].toString(),entry["channel"].toString());
    }
    auto canRead=[](const QString& path){
        return QFileInfo(path).isFile()&&(isImage(path)||accepts(*findTool("extract-frame"),path)||path.endsWith(".gif",Qt::CaseInsensitive));
    };
    const QSignalBlocker block(previewOutputs);
    for(const auto& path:paths){
        QString media;
        if(canRead(path))media=path;
        else if(QFileInfo(path).isDir()){
            QDirIterator outputs(path,{"*.fit","*.fts","*.fits","*.tif","*.tiff","*.png","*.ser","*.avi","*.mp4","*.gif"},
                                 QDir::Files,QDirIterator::Subdirectories);
            while(outputs.hasNext()&&media.isEmpty()){
                const auto file=outputs.next();
                if(canRead(file))media=isImage(file)?QFileInfo(file).absolutePath():file;
            }
        }
        if(media.isEmpty()||previewOutputs->findData(media)>=0)continue;
        const auto label=names.value(media,QFileInfo(media).fileName());
        previewOutputs->addItem(QString("%1. %2").arg(previewOutputs->count()+1).arg(label),media);
    }
    if(previewOutputs->count()==0&&!jobPublished){
        presentText("已生成预览结果\n"+QFileInfo(output).fileName());return;
    }
    jobResultName=tool.id=="analyze"?"质量分析参考图":QString();
}
void PreviewWindow::selectJobOutput(int row){
    const auto media=previewOutputs->itemData(row).toString();
    if(media.isEmpty())return;
    const int frame=qMax(0,property("sequenceFrame").toInt());
    ++requested;pending=false;delay.stop();cancelService();arguments.clear();playback->close();
    if(process.state()==QProcess::Running)process.kill();
    setProperty("loaded",false);statistics->setEnabled(false);stats->show();
    frameProblem->hide();
    const bool still=isImage(media);
    jobCaption=previewOutputs->count()>1?previewOutputs->itemText(row):jobResultName;
    if(jobCaption.isEmpty())jobCaption=still?"处理结果":"处理后序列";
    updateRoiControls();
    updateComparison();
    if(!still){presentMedia(media,frame,jobDirectory);return;}
    setProperty("sequenceFrame",-1);pages->setCurrentWidget(message);message->setText("正在读取预览结果…");
    servicePath=media;serviceFrame=0;serviceStamp=0;serviceSteps=QJsonArray{};
    arguments={"preview",media,directory.filePath("frame.bmp"),"native","1"};
    pending=true;startPending();
}
void PreviewWindow::setJointSteps(const QStringList& names,int selected){
    jointControls->setVisible(!names.isEmpty());
    if(names.isEmpty()){jointSteps->clear();return;}
    QStringList labels;for(int i=0;i<names.size();++i)labels<<QString("%1. %2").arg(i+1).arg(names[i]);
    QStringList previous;for(int i=0;i<jointSteps->count();++i)previous<<jointSteps->itemText(i);
    if(previous!=labels){
        const int row=jointSteps->currentIndex();jointSteps->clear();jointSteps->addItems(labels);
        jointSteps->setCurrentIndex(-1);jointSteps->setCurrentIndex(qBound(0,selected<0?row:selected,int(labels.size())-1));
    }else if(selected>=0)jointSteps->setCurrentIndex(selected);
    setWindowTitle(names.size()==1?"预览 · "+names.first():QString("联合预览"));
}
void PreviewWindow::rerender(){
    if(playback->active()){
        statistics->setEnabled(false);
        playback->configure(stats->isChecked(),statsRegion,view->needsDetail());
        return;
    }
    if(arguments.isEmpty())return;
    ++requested;pending=true;delay.stop();cancelService();setProperty("loaded",false);statistics->setEnabled(false);
    const auto path=property("source").toString();
    caption->setText((assetName?assetName(path):QFileInfo(path).fileName())+"   ·   正在更新…");
    if(process.state()==QProcess::Running)process.kill();
    startPending();
}
void PreviewWindow::updateComparison(){
    updateRoiControls();
    const bool cropTarget=rawStatic||(owner&&owner->property("cropForm").toBool());
    const auto sample=owner?owner->property("sampleRegionKind").toString():QString();
    cropSelection->setText(sample=="white"?"带入白点选区":sample=="background"?"带入背景选区":"用选区裁切…");
    cropSelection->setVisible(cropTarget&&!statsRegion.isEmpty());
    compare->setVisible(comparable);
    const bool on=comparable&&compare->isChecked();
    divider->setVisible(on);view->setComparison(on?original:QImage{},divider->value()*.01);
    const auto path=property("source").toString();
    const auto file=assetName?assetName(path):QFileInfo(path).fileName();
    const int frame=property("sequenceFrame").toInt();
    const bool roiActive=roiOnly->isChecked()&&comparable&&!statsRegion.isEmpty();
    caption->setText(file+(jobCaption.isEmpty()?QString():("   ·   "+jobCaption))+
        (jobSampling.isEmpty()?QString():("   ·   "+jobSampling))+
        (frame>=0?QString("   ·   第 %1 帧").arg(frame+1):QString())+
        (roiActive?QString("   ·   ROI (%1,%2) %3×%4").arg(statsRegion.x()).arg(statsRegion.y()).arg(statsRegion.width()).arg(statsRegion.height()):QString())+
        (stfToggle->isChecked()?QString("   ·   STF"):QString())+
        (on&&!original.isNull()?QString("   ·   左：原图    右：处理结果"):QString()));
}
void PreviewWindow::reportFrameFailure(const QString& details){
    frameError=details;
    const bool sameSource=displayedSource==property("source").toString()&&!view->currentFrame().isNull();
    const bool sequence=property("sequenceFrame").toInt()>=0||playback->active();
    const auto action=sequence?QString("当前帧暂时无法预览，可切换到其他帧。"):QString("暂时无法生成预览，请检查素材和参数后重试。");
    frameProblemText->setText(sameSource?action+" 当前显示上一张可用画面。":action);
    frameProblemDetails->setVisible(!details.isEmpty());frameProblem->show();
    setProperty("loaded",false);statistics->setEnabled(false);
    if(sameSource)pages->setCurrentWidget(view);
    else {message->setText("暂无可用预览画面");pages->setCurrentWidget(message);}
    updateComparison();
}
void PreviewWindow::startPending(){
    if(!pending || delay.isActive() || process.state()!=QProcess::NotRunning)return;
    pending=false;running=requested;QFile::remove(directory.filePath("frame.bmp"));
    if(!jobSteps.isEmpty()&&arguments.isEmpty()){startJob();return;}
    const bool useDaemon=service&&serviceStamp==0&&!servicePath.isEmpty();
    if(useDaemon){
        cancelService();
        const quint64 ticket=running;
        const bool automatic=stfAutomatic&&stfToggle->isChecked();
        const bool needBefore=comparable&&compare->isChecked()&&(automatic||original.isNull()||originalRenderKey!=currentRenderKey());
        const bool useRoi=roiOnly->isChecked()&&comparable&&!statsRegion.isEmpty();
        QJsonObject req{{"op","preview"},{"path",servicePath},{"frame",serviceFrame},{"native",true}};
        if(property("layerSource")==servicePath&&property("layerManifest").isValid())req["manifest"]=QJsonObject::fromVariantMap(property("layerManifest").toMap());
        if(solarSequence)req["solar_sequence"]=true;
        if(!serviceSteps.isEmpty())req["steps"]=serviceSteps;
        if(stats->isChecked()){
            req["statistics"]=true;
            if(!statsRegion.isEmpty())req["stats_roi"]=QJsonArray{statsRegion.x(),statsRegion.y(),statsRegion.width(),statsRegion.height()};
        }
        if(useRoi){
            req["roi"]=QJsonArray{statsRegion.x(),statsRegion.y(),statsRegion.width(),statsRegion.height()};
            req["padding"]=64;
        }
        applyStfToRequest(req);
        auto state=std::make_shared<QPair<QImage,bool>>(QImage{},!needBefore);
        auto finishDaemon=[this,ticket,state]{
            if(ticket!=requested||!state->second||state->first.isNull())return;
            QImage raster=state->first;
            if(!original.isNull()&&original.size()!=raster.size()){original={};originalRenderKey.clear();comparable=false;}
            displayedSource=property("source").toString();frameProblem->hide();
            const auto size=raster.size();setProperty("rasterSize",size);view->setFrame(std::move(raster),size);
            pages->setCurrentWidget(view);setProperty("loaded",true);updateComparison();
        };
        auto startBefore=[this,ticket,state,useRoi,finishDaemon]{
            const auto renderKey=currentRenderKey();
            QJsonObject beforeReq{{"op","preview"},{"path",servicePath},{"frame",serviceFrame},{"native",true}};
            if(property("layerSource")==servicePath&&property("layerManifest").isValid())beforeReq["manifest"]=QJsonObject::fromVariantMap(property("layerManifest").toMap());
            if(solarSequence)beforeReq["solar_sequence"]=true;
            if(useRoi){
                beforeReq["roi"]=QJsonArray{statsRegion.x(),statsRegion.y(),statsRegion.width(),statsRegion.height()};
                beforeReq["padding"]=64;
            }
            applyStfToRequest(beforeReq);
            serviceBeforeId=service->send(beforeReq,[this,ticket,state,renderKey,finishDaemon](const QJsonObject& reply){
                serviceBeforeId.clear();
                if(ticket!=requested)return;
                if(reply.value("ok").toBool()){
                    original=PreviewClient::decodeImage(reply);
                    originalRenderKey=renderKey;
                }
                state->second=true;
                finishDaemon();
            });
        };
        if(needBefore&&!automatic)startBefore();
        serviceRequestId=service->send(req,[this,ticket,state,automatic,needBefore,startBefore,finishDaemon](const QJsonObject& reply){
            serviceRequestId.clear();
            if(ticket!=requested)return;
            if(!reply.value("ok").toBool()){
                if(reply.value("cancelled").toBool())return;
                reportFrameFailure(reply.value("error").toString());
                return;
            }
            QImage raster=PreviewClient::decodeImage(reply);
            if(raster.isNull()){
                reportFrameFailure("无法解码预览图像");
                return;
            }
            if(automatic)acceptAutoStf(reply);
            if(stats->isChecked()){
                const auto record=reply["statistics"].toObject();
                statistics->setRecord(record);statistics->setEnabled(!record.isEmpty());
            }
            state->first=std::move(raster);
            if(automatic&&needBefore)startBefore();
            finishDaemon();
        });
        return;
    }
    auto job=arguments;
    if(!pipeline.isEmpty()){
        QSaveFile file(directory.filePath("steps.json"));
        if(!file.open(QIODevice::WriteOnly)||file.write(pipeline)!=pipeline.size()||!file.commit()){
            message->setText("无法保存临时流程预览参数");pages->setCurrentWidget(message);return;
        }
    }
    if(comparable&&compare->isChecked()&&original.isNull())job<<"before"<<directory.filePath("original.bmp");
    if(stats->isChecked()){
        job<<"stats"<<"1";
        if(!statsRegion.isEmpty())job<<"stats-x"<<QString::number(statsRegion.x())<<"stats-y"<<QString::number(statsRegion.y())
            <<"stats-width"<<QString::number(statsRegion.width())<<"stats-height"<<QString::number(statsRegion.height());
    }
    QJsonObject transfer;
    applyStfToRequest(transfer);
    for(auto it=transfer.begin();it!=transfer.end();++it)
        job<<it.key()<<(it.value().isBool()?QString("1"):QString::number(it.value().toDouble(),'g',12));
    if(!jobRunner&&(comparable||!pipeline.isEmpty())){
        jobProgress->start();
        jobProgress->updateProgress({"正在计算预览"});
    }
    process.start(QDir(QCoreApplication::applicationDirPath()).filePath("pp_image.exe"),job);
}
void PreviewWindow::closeEvent(QCloseEvent* event){
    clearPoints();
    ++requested;pending=false;delay.stop();cancelService();owner.clear();original={};originalKey.clear();originalRenderKey.clear();view->setComparison({},.5);
    clearJob();
    displayedSource.clear();frameProblem->hide();
    if(process.state()==QProcess::Running)process.kill();
    QMdiSubWindow::closeEvent(event);
    if(event->isAccepted()&&dismissed)dismissed();
}
void PreviewWindow::clearPoints(){
    disconnect(pointOwner);view->clearPointInteraction();view->setLandmarks({});
}
QSize PreviewWindow::imageSize() const{return property("loaded").toBool()?property("rasterSize").toSize():QSize{};}
void PreviewWindow::setPointMarkers(QWidget* source,const QVector<QRect>& boxes){if(owner==source)view->setLandmarks(boxes);}
void PreviewWindow::editPoints(QWidget* source,const QVector<QRect>& boxes,std::function<void(QPoint,Qt::MouseButton)> picked){
    if(owner!=source)return;
    disconnect(pointOwner);view->setLandmarks(boxes);
    view->pointPicked=[this,picked=std::move(picked)](QPoint pt,Qt::MouseButton button){
        if(property("loaded").toBool()&&picked)picked(pt,button);
    };
    pointOwner=connect(source,&QObject::destroyed,this,[this]{clearPoints();});
}
