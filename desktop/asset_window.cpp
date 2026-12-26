#include "workspace.h"
#include "native_paths.h"
#include "document_manager.h"
#include "workspace_state.h"
#include "workspace_support.h"
#include "process_drag.h"
#include "asset_input.h"
#include "image_view.h"
#include "preview_client.h"
#include "preview_window.h"
#include "display_stf.h"
#include "process_job.h"
#include "processing_queue.h"
#include "core.h"
#include <QtWidgets>
#include <QJsonDocument>
#include <QJsonObject>

AssetWindow::AssetWindow(){
    renameDelay.setSingleShot(true);
    renameDelay.setTimerType(Qt::PreciseTimer);
    connect(&renameDelay,&QTimer::timeout,this,[this]{
        if(isVisible()&&mdiArea()&&mdiArea()->activeSubWindow()==this&&!QApplication::activeModalWidget()&&renameRequested)
            renameRequested();
    });
}
bool AssetWindow::onTitle(QPoint position) const{
    if(!widget()||isMinimized()||!windowFlags().testFlag(Qt::WindowTitleHint))return false;
    const auto content=widget()->geometry();
    QStyleOptionTitleBar option;
    option.initFrom(this);option.titleBarFlags=windowFlags();option.titleBarState=windowState();
    option.text=windowTitle();
    option.rect={content.left(),0,content.width(),content.top()};
    const auto title=style()->subControlRect(QStyle::CC_TitleBar,&option,QStyle::SC_TitleBarLabel,this);
    return title.contains(position)&&position.y()>=style()->pixelMetric(QStyle::PM_MdiSubWindowFrameWidth,nullptr,this);
}
void AssetWindow::mousePressEvent(QMouseEvent* event){
    renameDelay.stop();
    const bool alreadyActive=!mdiArea()||mdiArea()->activeSubWindow()==this;
    titlePressed=alreadyActive&&event->button()==Qt::LeftButton&&onTitle(event->position().toPoint());
    titlePress=event->globalPosition().toPoint();
    QMdiSubWindow::mousePressEvent(event);
}
void AssetWindow::mouseMoveEvent(QMouseEvent* event){
    if((event->globalPosition().toPoint()-titlePress).manhattanLength()>=QApplication::startDragDistance())titlePressed=false;
    QMdiSubWindow::mouseMoveEvent(event);
}
void AssetWindow::mouseReleaseEvent(QMouseEvent* event){
    const bool click=event->button()==Qt::LeftButton&&titlePressed&&onTitle(event->position().toPoint())&&
                     (event->globalPosition().toPoint()-titlePress).manhattanLength()<QApplication::startDragDistance();
    titlePressed=false;
    QMdiSubWindow::mouseReleaseEvent(event);
    if(click)renameDelay.start(QApplication::doubleClickInterval());
}
void AssetWindow::mouseDoubleClickEvent(QMouseEvent* event){
    renameDelay.stop();titlePressed=false;
    QMdiSubWindow::mouseDoubleClickEvent(event);
}
void AssetWindow::contextMenuEvent(QContextMenuEvent* event){
    renameDelay.stop();
    if(auto* menu=systemMenu()){
        menu->popup(event->globalPos());event->accept();
    }else QMdiSubWindow::contextMenuEvent(event);
}

static void dragAsset(QWidget* source,const QString& path){
    if(!isImage(path)&&!isSequence(path))return;
    auto* mime=new QMimeData;mime->setUrls({QUrl::fromLocalFile(path)});
    mime->setData(assetDragMime,"1");
    QDrag drag(source);drag.setMimeData(mime);drag.exec(Qt::CopyAction);
}
class AssetDragButton final : public QToolButton {
    QPoint press;
public:
    std::function<QString()> path;
    explicit AssetDragButton(QWidget* parent):QToolButton(parent){
        setObjectName("assetDrag");setText("拖拽素材");setCursor(Qt::OpenHandCursor);
        setToolTip("按住拖到处理程序的输入框或兼容的文件参数");
    }
protected:
    void mousePressEvent(QMouseEvent* event) override{
        press=event->position().toPoint();QToolButton::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent* event) override{
        if(!isDown()||!(event->buttons()&Qt::LeftButton)||(event->position().toPoint()-press).manhattanLength()<QApplication::startDragDistance())return;
        setDown(false);if(path)dragAsset(this,path());
    }
};
class AssetLabel final : public QLabel {
    QPoint press;
public:
    using QLabel::QLabel;
    std::function<QString()> path;
protected:
    void mousePressEvent(QMouseEvent* event) override {
        if(event->button()==Qt::LeftButton){press=event->position().toPoint();event->accept();return;}
        QLabel::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        if(!(event->buttons()&Qt::LeftButton)||(event->position().toPoint()-press).manhattanLength()<QApplication::startDragDistance()||!path)return;
        dragAsset(this,path());
    }
};
class Picture final : public ImageView {
    bool dropHighlight=false;
public:
    std::function<void(QString,bool)> applyPin;
    std::function<bool(const ApplyDrop&,bool)> processDrop;
    Picture() {setAcceptDrops(true);}
protected:
    void paintEvent(QPaintEvent* e) override {
        ImageView::paintEvent(e);
        if(dropHighlight){
            QPainter p(this);
            p.setPen(QPen(QColor("#7bcafa"),3));
            p.setBrush(Qt::NoBrush);p.drawRect(rect().adjusted(2,2,-2,-2));
        }
    }
    void checkDrag(QDragMoveEvent* e) {
        if(auto* request=ApplyDrop::from(e->mimeData())){
            dropHighlight=processDrop(*request,false);
            if(dropHighlight)e->acceptProposedAction();
            else e->ignore();
            update();
        }else if(e->mimeData()->hasFormat(mimePin))e->acceptProposedAction();else e->ignore();
    }
    void dragEnterEvent(QDragEnterEvent* e) override {checkDrag(e);}
    void dragMoveEvent(QDragMoveEvent* e) override {checkDrag(e);}
    void dragLeaveEvent(QDragLeaveEvent* e) override {dropHighlight=false;update();e->accept();}
    void dropEvent(QDropEvent* e) override {
        dropHighlight=false;update();
        if(auto* request=ApplyDrop::from(e->mimeData())){
            if(processDrop(*request,true))e->acceptProposedAction();
        }else if(e->mimeData()->hasFormat(mimePin)){
            applyPin(QString::fromUtf8(e->mimeData()->data(mimePin)),e->modifiers().testFlag(Qt::ControlModifier));e->acceptProposedAction();
        }
    }
};
QString Workspace::selectedAsset() const {return lastAsset?lastAsset->property("asset").toString():QString();}
QString Workspace::assetName(const QString& path) const{
    if(path.isEmpty())return {};
    if(auto* document=assetWindow(path))return document->windowTitle();
    return QFileInfo(QDir::cleanPath(path)).fileName();
}
void Workspace::syncAssets(){
    if(restoringProject)return;
    if(!lastAsset||lastAsset->property("closingDocument").toBool())lastAsset=documents->currentAsset();
    emit assetSelectionChanged(assets(),selectedAsset());
    if(auto* joined=preview.data();!previewSteps.isEmpty()&&joined&&joined->property("source")!=selectedAsset())refreshJointPreview();
    if(preview&&preview->standaloneView()){
        const auto path=selectedAsset();
        auto* frame=lastAsset?lastAsset->findChild<QSpinBox*>("frameNumber"):nullptr;
        const int index=frame&&!isImage(path)?frame->value()-1:-1;
        if(lastAsset&&(preview->property("source")!=path||preview->property("sequenceFrame")!=index))
            preview->request(path,nullptr,{},lastAsset->widget(),true,index);
        else if(!lastAsset)preview->close();
    }
    updateHistoryActions();
}
QMdiSubWindow* Workspace::assetWindow(const QString& path) const{
    if(lastAsset&&!lastAsset->property("closingDocument").toBool()&&!path.isEmpty()&&lastAsset->property("asset").toString()==path)return lastAsset;
    if(!path.isEmpty())for(auto* w:workspaceWindows())if(w->property("asset").toString()==path)return w;
    return nullptr;
}
int Workspace::frameForPreview(const QString& path) const{
    if(!isSequence(path))return -1;
    if(auto* doc=assetWindow(path))return doc->findChild<QSpinBox*>("frameNumber")->value()-1;
    return 0;
}
QStringList Workspace::assets() const {
    QStringList list;
    for(auto* w:workspaceWindows()){auto p=w->property("asset").toString();if(!p.isEmpty()&&!list.contains(p))list<<p;}
    return list;
}
void Workspace::openAsset(const QString& path,bool recordRecent,bool asCopy){
    if(path.endsWith(".ppworkspace",Qt::CaseInsensitive)){
        QString message;if(loadWorkspace(path,message))settings.setValue("sessionDirectory",QFileInfo(path).absolutePath());
        note(message);return;
    }
    if(recordRecent&&!session.contains(path)&&QFileInfo::exists(path))
        rememberRecent("recentAssetFiles",QFileInfo(path).absoluteFilePath());
    if(path.endsWith(".ppsegments",Qt::CaseInsensitive)){segmentTable(path);return;}
    if(path.endsWith(".pptransits",Qt::CaseInsensitive)){solarTransitReview(path);return;}
    if(path.endsWith(".pprank",Qt::CaseInsensitive)||QFileInfo(path).fileName().compare("analysis.json",Qt::CaseInsensitive)==0){
        analysisPlot(path);return;
    }
    const QString source=QFileInfo(path).absoluteFilePath();
    if(!asCopy)if(auto* child=assetWindow(source)){activateDocument(child);return;}
    auto* pane=new QWidget;pane->setObjectName("assetPane");auto* box=new QVBoxLayout(pane);box->setContentsMargins(4,4,4,4);
    pane->setProperty("documentPreview",true);
    auto* picture=new Picture;box->addWidget(picture,1);pane->setFocusProxy(picture);
    picture->setToolTip("滚轮缩放，按住左键平移，双击适应窗口");
    auto* frameNav=new QWidget;auto* nav=new QHBoxLayout(frameNav);nav->setContentsMargins(0,0,0,0);
    auto* slider=new QSlider(Qt::Horizontal);slider->setObjectName("frameSlider");slider->setAccessibleName("浏览帧");
    slider->setTracking(true);slider->setRange(1,1);nav->addWidget(slider,1);
    auto* frameNumber=new QSpinBox;frameNumber->setObjectName("frameNumber");frameNumber->setRange(1,1);
    frameNumber->setPrefix("帧 ");frameNumber->setKeyboardTracking(false);nav->addWidget(frameNumber);
    auto* playRecording=new QPushButton("播放…");playRecording->setObjectName("openRecordingPreview");nav->addWidget(playRecording);
    auto* extract=new QPushButton("提取此帧");extract->setObjectName("extractCurrentFrame");nav->addWidget(extract);
    auto* stackRecording=new QPushButton("对齐与叠加…");stackRecording->setObjectName("openStackWorkspace");nav->addWidget(stackRecording);
    auto* ephemeris=new QPushButton("此帧星历");ephemeris->setObjectName("currentFrameEphemeris");nav->addWidget(ephemeris);
    auto* coverage=new QPushButton("查看覆盖图");coverage->setObjectName("openCoverage");nav->addWidget(coverage);
    auto* handoff=new QPushButton("用于科学序列…");handoff->setObjectName("useCalibrationProduct");nav->addWidget(handoff);
    auto* measurement=new QPushButton("查看测量表");measurement->setObjectName("openMeasurements");nav->addWidget(measurement);
    connect(measurement,&QPushButton::clicked,pane,[this,measurement]{showMeasurementTable(measurement->property("path").toString());});
    connect(coverage,&QPushButton::clicked,pane,[this,coverage]{const auto path=coverage->property("path").toString();if(QFileInfo::exists(path))openAsset(path);});
    box->addWidget(frameNav);frameNav->hide();
    auto* frameTime=new QLabel;frameTime->setTextFormat(Qt::PlainText);frameTime->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* timeBar=new QWidget;auto* timeLayout=new QHBoxLayout(timeBar);timeLayout->setContentsMargins(0,0,0,0);
    timeLayout->addWidget(frameTime,1);
    auto* locate=new QPushButton("按 UTC 跳帧…");locate->setObjectName("locateUtc");timeLayout->addWidget(locate);
    box->addWidget(timeBar);timeBar->hide();
    auto* stfBar=new QWidget;auto* stfRow=new QHBoxLayout(stfBar);stfRow->setContentsMargins(0,0,0,0);stfRow->setSpacing(6);
    auto makeStfSlider=[&](const QString& label,const QString& name,int lo,int hi,int initial){
        stfRow->addWidget(new QLabel(label));
        auto* s=new QSlider(Qt::Horizontal);s->setObjectName(name);s->setRange(lo,hi);s->setValue(initial);
        stfRow->addWidget(s,1);return s;
    };
    auto* stfShadows=makeStfSlider("暗部","assetStfShadows",0,999,0);
    auto* stfMidtones=makeStfSlider("中间调","assetStfMidtones",1,999,500);
    auto* stfHighlights=makeStfSlider("高光","assetStfHighlights",1,1000,1000);
    auto* stfAuto=new QPushButton("自动");stfAuto->setObjectName("assetStfAuto");stfRow->addWidget(stfAuto);
    auto* stfReset=new QPushButton("复位");stfReset->setObjectName("assetStfReset");stfRow->addWidget(stfReset);
    box->addWidget(stfBar);stfBar->hide();
    auto* foot=new QHBoxLayout;foot->setSpacing(3);box->addLayout(foot);auto* info=new AssetLabel("正在读取素材…");info->setTextFormat(Qt::PlainText);
    info->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);foot->addWidget(info,1);
    auto* drag=new AssetDragButton(pane);foot->addWidget(drag);
    auto zoomButton=[foot,picture](QString name,QString caption,QString tip,auto action){
        auto* button=new QToolButton;button->setObjectName(name);button->setText(caption);button->setToolTip(tip);
        button->setAccessibleName(tip);foot->addWidget(button);
        QObject::connect(button,&QToolButton::clicked,picture,[picture,action]{action();picture->setFocus();});
        return button;
    };
    zoomButton("zoomOut","−","缩小（−）",[picture]{picture->zoomBy(.8,picture->rect().toRectF().center());});
    auto* zoomLabel=new QLabel("—");zoomLabel->setObjectName("zoomPercent");zoomLabel->setAlignment(Qt::AlignCenter);
    zoomLabel->setMinimumWidth(zoomLabel->fontMetrics().horizontalAdvance("6400%"));foot->addWidget(zoomLabel);
    zoomButton("zoomIn","+","放大（+）",[picture]{picture->zoomBy(1.25,picture->rect().toRectF().center());});
    zoomButton("zoomActual","1:1","查看原始像素（1）",[picture]{picture->actualSize();});
    zoomButton("zoomFit","适应","适应窗口（0）",[picture]{picture->fit();});
    auto* stfButton=new QToolButton;stfButton->setObjectName("assetStf");stfButton->setText("STF");
    stfButton->setCheckable(true);stfButton->setToolTip("非破坏性显示拉伸（Ctrl+A），不修改原始浮点像素");
    foot->addWidget(stfButton);
    auto* linkButton=new QToolButton;linkButton->setObjectName("linkView");linkButton->setText("同步");
    linkButton->setCheckable(true);linkButton->setToolTip("勾选后与其他已开启「同步」的图像窗口联动缩放与平移");
    foot->addWidget(linkButton);
    auto* window=new AssetWindow;
    connect(handoff,&QPushButton::clicked,pane,[this,window]{useCalibrationProduct(window->property("asset").toString());});
    auto* stfShortcut=new QShortcut(QKeySequence(Qt::CTRL|Qt::Key_A),pane);
    stfShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(stfShortcut,&QShortcut::activated,stfButton,&QToolButton::toggle);
    drag->path=[window]{return window->property("asset").toString();};
    window->renameRequested=[this,window]{renameAsset(window);};
    connect(playRecording,&QPushButton::clicked,pane,[=,this]{
        const auto path=window->property("asset").toString();
        if(!path.isEmpty())showPreview(path,nullptr,{},pane,false,frameNumber->value()-1);
    });
    zoomButton("inspectStatistics","统计","查看当前图像或录像帧的线性像素统计",[=,this]{
        const auto path=window->property("asset").toString();
        if(path.isEmpty())return;
        showPreview(path,nullptr,{},pane,false,isImage(path)?-1:frameNumber->value()-1);
        if(preview)preview->showStatistics();
    });
    info->path=[window]{return window->property("asset").toString();};
    info->setObjectName("assetLabel");
    info->setToolTip("拖入兼容的素材参数或图像容器");
    window->setAttribute(Qt::WA_DeleteOnClose);window->setWidget(pane);addWorkspaceWindow(window);
    if(auto* menu=window->systemMenu()){
        auto* rename=new QAction("重命名素材…",menu);rename->setObjectName("renameAssetMenu");
        connect(rename,&QAction::triggered,window,[window]{window->renameRequested();});
        auto* copyImage=new QAction("复制当前画面",menu);
        connect(copyImage,&QAction::triggered,pane,[this,picture]{
            const auto& frame=picture->currentFrame();
            if(!frame.isNull()){QApplication::clipboard()->setImage(frame);note("已复制当前画面到剪贴板");}
        });
        auto* actualAction=new QAction("1:1 原始像素",menu);
        connect(actualAction,&QAction::triggered,picture,[picture]{picture->actualSize();picture->setFocus();});
        auto* fitAction=new QAction("适应窗口",menu);
        connect(fitAction,&QAction::triggered,picture,[picture]{picture->fit();picture->setFocus();});
        auto* statsAction=new QAction("像素统计…",menu);
        connect(statsAction,&QAction::triggered,pane,[=,this]{
            const auto path=window->property("asset").toString();
            if(path.isEmpty())return;
            showPreview(path,nullptr,{},pane,false,isImage(path)?-1:frameNumber->value()-1);
            if(preview)preview->showStatistics();
        });
        auto* fitsHeaderAction=new QAction("查看 FITS 头…",menu);fitsHeaderAction->setObjectName("inspectFitsHeader");
        connect(fitsHeaderAction,&QAction::triggered,pane,[this,window,frameNumber]{
            const auto path=window->property("asset").toString();
            if(!path.isEmpty())showFitsHeader(path,qMax(0,frameNumber->value()-1));
        });
        auto* saveAction=new QAction("图像另存为…",menu);
        connect(saveAction,&QAction::triggered,pane,[this,window]{
            exportImagePath(window->property("asset").toString());
        });
        auto* finishAction=new QAction("图像精修…",menu);
        finishAction->setObjectName("finishAssetMenu");
        connect(menu,&QMenu::aboutToShow,pane,[window,finishAction]{
            finishAction->setVisible(isImage(window->property("asset").toString()));
        });
        connect(finishAction,&QAction::triggered,pane,[this,window]{
            const auto path=window->property("asset").toString();
            if(isImage(path))openFinishing(path);
        });
        if(!menu->actions().isEmpty()){
            auto* first=menu->actions().front();
            menu->insertAction(first,rename);
            menu->insertAction(first,copyImage);
            menu->insertSeparator(first);
            menu->insertAction(first,actualAction);
            menu->insertAction(first,fitAction);
            menu->insertAction(first,statsAction);
            menu->insertAction(first,fitsHeaderAction);
            menu->insertAction(first,finishAction);
            menu->insertAction(first,saveAction);
            menu->insertSeparator(first);
        }else{
            menu->addActions({rename,copyImage,actualAction,fitAction,statsAction,fitsHeaderAction,finishAction,saveAction});
        }
    }
    picture->stepFrame=[slider](int delta){
        if(!slider->isVisible()||slider->maximum()<=1)return;
        if(delta==std::numeric_limits<int>::min())slider->setValue(slider->minimum());
        else if(delta==std::numeric_limits<int>::max())slider->setValue(slider->maximum());
        else slider->setValue(qBound(slider->minimum(),slider->value()+delta,slider->maximum()));
    };
    picture->togglePlay=[playRecording]{
        if(playRecording->isVisible())playRecording->click();
    };
    window->setProperty("originalName",QFileInfo(source).fileName());
    window->setWindowTitle(QFileInfo(source).fileName());window->resize(520,410);
    connect(window,&QObject::destroyed,this,[this]{QTimer::singleShot(0,this,&Workspace::syncAssets);});
    connect(stackRecording,&QPushButton::clicked,pane,[this,window]{
        openStackingWorkspace(window->property("asset").toString());
    });
    connect(extract,&QPushButton::clicked,pane,[=,this]{
        auto* tool=openTool(*findTool("extract-frame"),{{"number",slider->value()}},window->property("asset").toString());
        tool->findChild<QPushButton*>("run")->click();
    });
    connect(ephemeris,&QPushButton::clicked,pane,[=,this]{
        QVariantMap values{{"utc",window->property("frameUtc")}};
        const auto path=window->property("observedObject").toString()+" "+window->property("asset").toString();
        const auto known=observationBody(path);if(!known.isEmpty())values["body"]=known;
        openEphemeris(values);
    });
    connect(locate,&QPushButton::clicked,pane,[this,window]{locateByUtc(window);});
    picture->setObjectName("picture");
    picture->applyPin=[this,window](const QString& uid,bool execute){applyShortcut(uid,window,execute);};
    picture->processDrop=[this,window](const ApplyDrop& request,bool submit){
        if(!request.availableIn(this))return false;
        const auto* process=dynamic_cast<const ProcessDrop*>(&request);
        const auto* parameters=dynamic_cast<const ParameterDrop*>(&request);
        if(!process&&(!parameters||!parameters->runOnAsset))return false;
        const auto& steps=process?process->steps:parameters->steps;
        const auto path=window->property("asset").toString();
        auto reason=targetProblem(*steps.front().tool,path,window);
        if(reason.isEmpty())reason=recordProblem(steps.front(),path);
        for(const auto& step:steps){
            if(!reason.isEmpty())break;
            reason=parameterProblem(*step.tool,step.values);
        }
        if(!reason.isEmpty()){statusBar()->showMessage(reason,4000);return false;}
        if(submit){
            if(process)process->run(window,process->values,process->copy);
            else parameters->runOnAsset(window);
        }
        return true;
    };
    const QPointer<PreviewClient> service(previewClient);
    const DisplayStfSliders stf{stfShadows,stfMidtones,stfHighlights};
    struct AssetRender {
        quint64 generation=0;
        QString id;
        QPointer<QProcess> fallback;
        bool autoStf=false,native=false;
    };
    const auto render=std::make_shared<AssetRender>();
    const auto readoutReqId=std::make_shared<QString>();
    const auto readoutPoint=std::make_shared<QPoint>(-1,-1);
    auto* readoutTimer=new QTimer(pane);readoutTimer->setSingleShot(true);readoutTimer->setInterval(35);
    auto* frameDelay=new QTimer(pane);frameDelay->setSingleShot(true);frameDelay->setInterval(28);
    const auto previewFolder=session.files.path();

    auto cancelRender=[=]{
        ++render->generation;
        if(service)service->cancel(render->id);
        render->id.clear();
        if(render->fallback){
            render->fallback->kill();
            render->fallback.clear();
        }
    };
    auto cancelReadout=[=]{
        readoutTimer->stop();
        if(service)service->cancel(*readoutReqId);
        readoutReqId->clear();
    };
    auto present=[=,this](const QJsonObject& meta,QImage frame,bool full,bool automatic,const QString& transport){
        if(automatic){stf.sync(meta);render->autoStf=false;}
        window->setProperty("stfApplied",stfButton->isChecked());
        window->setProperty("previewTransport",transport);
        int count=meta["frames"].toInt();
        const QSize sourceSize(meta["width"].toInt(),meta["height"].toInt());
        if(!full){
            window->setProperty("previewScale",qMin(double(frame.width())/sourceSize.width(),double(frame.height())/sourceSize.height()));
        }
        window->setProperty("loaded",true);
        window->setProperty("frameCount",count);
        window->setProperty("rasterSize",sourceSize);
        window->setProperty("channels",meta["channels"].toInt());
        window->setProperty("sourceBits",meta["source_bits"].toInt());
        const int sourceChannels=meta["source_channels"].toInt(meta["channels"].toInt());
        window->setProperty("sourceChannels",sourceChannels);
        {
            const QSignalBlocker block(slider),blockNumber(frameNumber);
            slider->setRange(1,count);frameNumber->setRange(1,count);
        }
        window->setProperty("displayedFrame",slider->value());
        const bool sequence=accepts(*findTool("extract-frame"),window->property("asset").toString());
        const QString utc=meta["utc"].toString();window->setProperty("frameUtc",utc);
        window->setProperty("observedObject",meta["object"].toString());
        const QFileInfo file(window->property("asset").toString());
        QString weights=file.dir().filePath(file.completeBaseName()+"_coverage.tif");
        if(file.fileName()=="atlas.fits"&&file.dir().exists("atlas.json"))weights=file.dir().filePath("coverage.fits");
        const bool hasCoverage=!sequence&&QFileInfo::exists(weights);coverage->setProperty("path",hasCoverage?weights:QString());coverage->setVisible(hasCoverage);
        ephemeris->setVisible(sequence||!utc.isEmpty());
        QString measurements;
        if(!sequence)for(const auto* suffix:{".difference.json",".background.json",".drift.json",".astrometry.json",".coordinates.json",".profile.json",".geometry.json"}){
            const auto path=file.absoluteFilePath()+suffix;
            if(QFileInfo::exists(path)){measurements=path;break;}
        }
        measurement->setProperty("path",measurements);measurement->setVisible(!measurements.isEmpty());
        const bool master=!sequence&&QStringList{"dark","flat","hotpixels"}.contains(imageProducingJob(file.absoluteFilePath())["tool"].toString());
        handoff->setVisible(master);
        frameNav->setVisible(master||sequence||!utc.isEmpty()||hasCoverage||!measurements.isEmpty());
        slider->setVisible(sequence);frameNumber->setVisible(sequence);playRecording->setVisible(sequence);
        extract->setVisible(sequence);extract->setEnabled(sequence);
        stackRecording->setVisible(sequence);
        ephemeris->setText(sequence?"此帧星历":"图像星历");
        ephemeris->setEnabled(!utc.isEmpty());
        ephemeris->setToolTip(utc.isEmpty()?"素材没有此帧的 UTC 时间戳":"以此帧 UTC 打开星历");
        const int color=meta["source_color"].toInt(-1);
        const bool singleAvi=sourceChannels==1&&color==0&&file.suffix().compare("avi",Qt::CaseInsensitive)==0;
        QString format=sourceChannels==3?"RGB":"单通道";
        if(color>=8&&color<=11)format="Bayer "+QStringList{"RGGB","GRBG","GBRG","BGGR"}.at(color-8);
        else if(sms::isMosaicColor(color))format="原始 CFA";
        else if(singleAvi&&meta["source_bits"].toInt()>0)format=QString("%1 位单通道").arg(meta["source_bits"].toInt());
        info->setToolTip(singleAvi?"如果来自彩色相机，请在对齐与叠加中按相机设置选择 Bayer 排列。":
                                  "拖入兼容的素材参数或图像容器");
        QString details=QString("%1 × %2   ·   %3").arg(meta["width"].toInt()).arg(meta["height"].toInt()).arg(format);
        if(count>1)details+=QString("   ·   共 %1 帧").arg(count);
        // Keep the shortcut when playback crosses an untimed member of a mixed sequence.
        if(sequence&&meta["has_frame_utc"].toBool())locate->setProperty("timedSource",file.filePath());
        const bool canLocate=sequence&&locate->property("timedSource")==file.filePath();
        window->setProperty("hasFrameUtc",meta["has_frame_utc"].toBool());
        frameTime->setText(utc.isEmpty()?QString():"拍摄 UTC   "+QString(utc).replace('T',' '));
        frameTime->setVisible(!utc.isEmpty());locate->setVisible(canLocate);timeBar->setVisible(canLocate||!utc.isEmpty());
        frameTime->setToolTip(meta["time_basis"].toString());
        info->setText(details);
        box->activate();
        picture->setFrame(std::move(frame),sourceSize);
        if(const auto saved=window->property("pendingView");saved.isValid()){
            window->setProperty("pendingView",{});picture->restoreView(saved.toMap());
        }
        emit documentPixelsChanged();
    };
    auto load=[=,this](int number,bool full){
        frameDelay->stop();cancelRender();cancelReadout();
        const auto path=window->property("asset").toString();
        if(path.isEmpty())return;
        render->native=full;
        const auto ticket=render->generation;
        const bool automatic=stfButton->isChecked()&&render->autoStf;
        QJsonObject request{{"op","preview"},{"path",path},{"frame",number-1},{"native",full},{"raw_sequence",true}};
        if(window->property("manifest").isValid()){
            auto m=QJsonObject::fromVariantMap(window->property("manifest").toMap());
            m["checker"]=true;
            if(!window->property("maskView").toString().isEmpty()){
                m["maskView"]=window->property("maskView").toString();m["viewMode"]=window->property("viewMode").toString();
            }
            request["op"]="compose_layers";request["manifest"]=m;
        }
        QJsonObject transfer;
        if(stfButton->isChecked())stf.addTo(transfer,automatic);
        for(auto it=transfer.begin();it!=transfer.end();++it)request[it.key()]=it.value();
        auto fallback=[=,this]{
            if(request.contains("manifest")){info->setText("图层预览暂不可用，请检查图层资源");return;}
            auto* proc=worker(pane);
            render->fallback=proc;
            const auto output=QDir(previewFolder).filePath(QUuid::createUuid().toString(QUuid::Id128)+".bmp");
            QStringList args{"preview",path,output,"frame",QString::number(number-1),"native",full?"1":"0"};
            for(auto it=transfer.begin();it!=transfer.end();++it)
                args<<it.key()<<(it.value().isBool()?QString("1"):QString::number(it.value().toDouble(),'g',12));
            connect(proc,&QObject::destroyed,this,[output]{QFile::remove(output);});
            connect(proc,&QProcess::errorOccurred,pane,[=](QProcess::ProcessError error){
                if(error!=QProcess::FailedToStart)return;
                if(render->fallback==proc)render->fallback.clear();
                if(ticket==render->generation)info->setText("无法启动预览："+proc->errorString());
                proc->deleteLater();
            });
            connect(proc,&QProcess::finished,pane,[=,this](int code,QProcess::ExitStatus status){
                if(render->fallback==proc)render->fallback.clear();
                const auto reply=QJsonDocument::fromJson(proc->readAllStandardOutput()).object();
                const auto error=QString::fromUtf8(proc->readAllStandardError()).trimmed();
                proc->deleteLater();
                if(ticket!=render->generation)return;
                QImage raster;
                if(code==0&&status==QProcess::NormalExit)raster.load(output);
                if(raster.isNull()||reply.isEmpty()){
                    info->setText("读取失败  "+(error.isEmpty()?QString("预览文件无效"):error));note(info->text());
                }else present(reply,std::move(raster),full,automatic,"cli");
            });
            proc->start(pp::workerPath("pp_image"),args);
        };
        if(!service){fallback();return;}
        render->id=service->send(request,[=](const QJsonObject& reply){
            if(ticket!=render->generation)return;
            render->id.clear();
            auto raster=reply["ok"].toBool()?PreviewClient::decodeImage(reply):QImage{};
            if(raster.isNull()){
                if(request.contains("manifest")&&!reply["cancelled"].toBool()){
                    info->setText("请检查图层  "+reply["error"].toString());window->setProperty("layerError",reply["error"].toString());
                }else if(!reply["cancelled"].toBool())fallback();
                return;
            }
            window->setProperty("layerError",{});window->setProperty("geometryInfo",reply["geometry"].toObject().toVariantMap());
            present(reply,std::move(raster),full,automatic,"service");
        });
    };
    auto loadFrame=[=](int number){
        const double scale=window->property("previewScale").toDouble();
        load(number,scale>0&&scale<1&&picture->zoom()>scale+1e-6);
    };
    auto automaticStf=[=]{
        render->autoStf=true;
        if(stfButton->isChecked())loadFrame(slider->value());
        else stfButton->setChecked(true);
    };
    connect(stfAuto,&QPushButton::clicked,pane,automaticStf);
    connect(stfButton,&QToolButton::toggled,pane,[=,this](bool on){
        stfBar->setVisible(on);
        render->autoStf=on&&!restoringProject;
        loadFrame(slider->value());
    });
    auto onStfSlide=[=]{
        stf.guardRange();render->autoStf=false;
        if(stfButton->isChecked())loadFrame(slider->value());
    };
    for(auto* control:{stfShadows,stfMidtones,stfHighlights})
        connect(control,&QSlider::valueChanged,pane,onStfSlide);
    connect(stfReset,&QPushButton::clicked,pane,[=]{
        stf.sync({});render->autoStf=false;
        if(stfButton->isChecked())loadFrame(slider->value());
    });
    connect(readoutTimer,&QTimer::timeout,pane,[=,this]{
        if(!service||!window->property("loaded").toBool()||readoutPoint->x()<0)return;
        const auto path=window->property("asset").toString();
        if(path.isEmpty())return;
        if(!readoutReqId->isEmpty()){service->cancel(*readoutReqId);readoutReqId->clear();}
        emit probeChanged(window,*readoutPoint);
        QJsonObject req{{"op","inspect"},{"path",path},{"kind","pixel"},{"frame",qMax(0,slider->value()-1)},{"raw_sequence",true},
                        {"x",readoutPoint->x()},{"y",readoutPoint->y()},{"radius",0}};
        if(window->property("manifest").isValid())req["manifest"]=QJsonObject::fromVariantMap(window->property("manifest").toMap());
        *readoutReqId=service->send(req,[=,this](const QJsonObject& reply){
            readoutReqId->clear();
            if(!reply.value("ok").toBool())return;
            const auto lin=reply["linear"].toObject(),adu=reply["adu16"].toObject();
            const int ch=reply["channels"].toInt(1);
            const QString text=ch==3?
                QString("(%1, %2)  |  R %3 (%4)   G %5 (%6)   B %7 (%8)   L %9")
                    .arg(reply["x"].toInt()).arg(reply["y"].toInt())
                    .arg(lin["r"].toDouble(),0,'f',4).arg(adu["r"].toInt())
                    .arg(lin["g"].toDouble(),0,'f',4).arg(adu["g"].toInt())
                    .arg(lin["b"].toDouble(),0,'f',4).arg(adu["b"].toInt())
                    .arg(lin["l"].toDouble(),0,'f',4):
                QString("(%1, %2)  |  亮度 %3  (16 位 ADU %4)")
                    .arg(reply["x"].toInt()).arg(reply["y"].toInt())
                    .arg(lin["l"].toDouble(),0,'f',4).arg(adu["l"].toInt());
            window->setProperty("lastReadout",text);
            statusBar()->showMessage(text);
        });
    });
    picture->pointerMoved=[=](QPoint pt){
        if(!window->property("loaded").toBool())return;
        *readoutPoint=pt;
        readoutTimer->start();
    };
    picture->pointerLeft=[=]{
        readoutTimer->stop();
        *readoutPoint={-1,-1};
    };
    connect(pane,&QObject::destroyed,this,[service,render,readoutReqId]{
        if(service){service->cancel(render->id);service->cancel(*readoutReqId);}
    });
    picture->viewChanged=[=,this]{
        if(!window->property("loaded").toBool())return;
        const double percent=picture->zoom()*100;
        zoomLabel->setText(QString::number(percent,'f',percent<10?1:0)+"%");
        if(picture->needsDetail()&&!render->native)load(slider->value(),true);
        if(linkButton->isChecked())syncLinkedViews(window,picture->viewState());
    };
    connect(linkButton,&QToolButton::toggled,pane,[=,this](bool on){
        if(on&&window->property("loaded").toBool())syncLinkedViews(window,picture->viewState());
    });
    connect(frameDelay,&QTimer::timeout,pane,[=]{loadFrame(slider->value());});
    connect(frameNumber,&QSpinBox::valueChanged,slider,&QSlider::setValue);
    connect(slider,&QSlider::valueChanged,pane,[=,this](int number){
        frameNumber->setValue(number);window->setProperty("loaded",false);
        ephemeris->setEnabled(false);extract->setEnabled(false);
        info->setText(QString("正在读取第 %1 帧…").arg(number));
        cancelRender();cancelReadout();frameDelay->start();
        if(preview&&preview->followsDocument()&&lastAsset==window)
            preview->request(window->property("asset").toString(),nullptr,{},pane,true,number-1);
    });
    window->display=[=](const QString& path,int requestedFrame){
        const QSignalBlocker block(slider),blockNumber(frameNumber);
        slider->setRange(1,requestedFrame);frameNumber->setRange(1,requestedFrame);
        slider->setValue(requestedFrame);frameNumber->setValue(requestedFrame);frameNav->hide();timeBar->hide();
        window->setProperty("asset",path);window->setProperty("loaded",false);window->setProperty("channels",0);
        window->setProperty("stfApplied",false);window->setProperty("lastReadout",{});
        info->setCursor(Qt::OpenHandCursor);
        window->setProperty("previewScale",0.);window->setToolTip(path);info->setText("正在读取素材…");load(requestedFrame,false);
    };
    window->refreshPixels=[=]{load(slider->value(),false);};
    window->hibernate=[=]{
        frameDelay->stop();cancelRender();cancelReadout();
        window->setProperty("pendingView",picture->viewState());
        window->setProperty("sleeping",true);window->setProperty("loaded",false);
        picture->setFrame({},{});window->setProperty("loaded",false);
    };
    window->history.push_back({source,window->windowTitle()});
    window->display(source,1);window->show();activateDocument(window);picture->setFocus();
    if(lastAsset!=window){lastAsset=window;syncAssets();}
}
void Workspace::syncLinkedViews(QMdiSubWindow* source,const QVariantMap& state){
    if(syncingLinkedViews)return;
    syncingLinkedViews=true;
    for(auto* w:workspaceWindows()){
        if(w==source||!dynamic_cast<AssetWindow*>(w))continue;
        auto* link=w->findChild<QToolButton*>("linkView");
        auto* view=dynamic_cast<ImageView*>(w->findChild<QWidget*>("picture"));
        if(link&&link->isChecked()&&view&&w->property("loaded").toBool())view->restoreView(state);
    }
    syncingLinkedViews=false;
}
void Workspace::exportImage(){
    exportImagePath(selectedAsset());
}
void Workspace::exportImagePath(const QString& path){
    auto source=path;
    if(!isImage(source)){note("请先激活一幅静态图像");return;}
    const auto suggestion=imageExportSource(source);
    const auto originalFolder=QFileInfo(QDir::cleanPath(suggestion.originalPath)).absolutePath();
    const auto cacheFolder=QFileInfo(resultsDir).canonicalFilePath();
    const auto relative=QDir(cacheFolder).relativeFilePath(QFileInfo(originalFolder).canonicalFilePath());
    const bool inCache=!cacheFolder.isEmpty()&&!QDir::isAbsolutePath(relative)&&relative!=".."&&!relative.startsWith("../");
    const QStringList folders{settings.value("lastImageExportDirectory").toString(),inCache?QString():originalFolder,
                              QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),QDir::homePath()};
    const auto folder=std::find_if(folders.cbegin(),folders.cend(),[this](const QString& path){
        const QFileInfo candidate(path);
        return candidate.isDir()&&candidate.isWritable()&&!session.contains(path);
    });
    const QDir directory(folder==folders.cend()?QDir::homePath():*folder);

    const QString tiff="16 位 TIFF (*.tif *.tiff)",fits="浮点 FITS (*.fits *.fit *.fts)",png="16 位 PNG (*.png)";
    const QString filter=sms::isFitsPath(source.toStdWString())?fits:QFileInfo(source).suffix().compare("png",Qt::CaseInsensitive)==0?png:tiff;
    const auto suffixFor=[&](const QString& format){return format==fits?"fits":format==png?"png":"tif";};
    const QString suffix=suffixFor(filter);
    auto baseName=suggestion.baseName;
    if(QFileInfo(directory.filePath(baseName+"."+suffix))==QFileInfo(source))baseName+="_副本";
    QFileDialog dialog(this,"图像另存为",directory.absolutePath());
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setNameFilters({tiff,fits,png});
    dialog.selectNameFilter(filter);
    dialog.setDefaultSuffix(suffix);
    dialog.selectFile(baseName+"."+suffix);
    connect(&dialog,&QFileDialog::filterSelected,&dialog,[&](const QString& selected){dialog.setDefaultSuffix(suffixFor(selected));});
    if(dialog.exec()!=QDialog::Accepted)return;
    const auto name=dialog.selectedFiles().value(0);
    if(name.isEmpty())return;
    if(session.contains(name)){note("请选择临时目录以外的位置保存图像");return;}
    if(auto* w=currentDocument();w&&w->property("asset")==source&&w->property("manifest").isValid()){
        if(QMessageBox::question(this,"导出可见合成","透明区域将填充黑色，JPEG 为有损格式。继续导出？")!=QMessageBox::Yes)return;
        source=visibleSource(w);if(source.isEmpty())return;
    }
    const QFileInfo target(name);
    const bool overwrite=target.exists();
    const QString destination=target.dir().filePath(".planetprocessing-export-"+QUuid::createUuid().toString(QUuid::Id128)+"."+target.suffix());
    auto* proc=worker(this);
    connect(proc,&QProcess::finished,this,[this,proc,name,destination,overwrite,source](int code,QProcess::ExitStatus status){
        if(proc->property("exportCancelled").toBool()){
            QFile::remove(destination);
            note("已取消导出  "+name);
        }else if(code||status!=QProcess::NormalExit){
            QFile::remove(destination);
            note("导出失败  "+QString::fromUtf8(proc->readAllStandardError()).trimmed());
        }else{
            const QString backup=overwrite?name+".bak-"+QUuid::createUuid().toString(QUuid::Id128).left(8):QString();
            const bool replaced=overwrite&&QFile::rename(name,backup);
            if((!overwrite||replaced)&&QFile::rename(destination,name)){
                if(replaced)QFile::remove(backup);
                exportedCopies.removeIf([&](QHash<QString,QString>::iterator it){return QFileInfo(it.value())==QFileInfo(name);});
                if(session.contains(source))exportedCopies[QFileInfo(source).canonicalFilePath()]=name;
                settings.setValue("lastImageExportDirectory",QFileInfo(name).absolutePath());
                note("已保存  "+name);
            }else{
                if(replaced)QFile::rename(backup,name);
                QFile::remove(destination);
                note("无法保存到目标文件  "+name);
            }
        }
        proc->deleteLater();
    });
    connect(proc,&QProcess::errorOccurred,this,[this,proc](QProcess::ProcessError e){if(e==QProcess::FailedToStart){note(proc->errorString());proc->deleteLater();}});
    const auto cancel=[this,proc,name]{
        proc->setProperty("exportCancelled",true);
        if(cancelQueuedProcessing(*proc)){
            note("已取消导出  "+name);
            proc->deleteLater();
        }else{
            proc->kill();
            proc->waitForFinished();
        }
    };
    connect(proc,&QProcess::started,proc,[proc]{if(proc->property("exportCancelled").toBool())proc->kill();});
    queueProcessing(*proc,pp::workerPath("pp_image"),{"convert",source,destination},{"导出图像",name,cancel,cancel});
}
