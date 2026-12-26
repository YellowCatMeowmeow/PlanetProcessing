#include "observing_body.h"
#include "workspace.h"
#include "lunar_workbench.h"
#include "personal_profile.h"
#include "solar_checkpoint.h"
#include "layers_dock.h"
#include "document_manager.h"
#include "workspace_layout.h"
#include "image_tray_dock.h"
#include "history_dock.h"
#include "histogram_inspector_dock.h"
#include "workspace_paths.h"
#include "appearance_dialog.h"
#include "tool_icon_registry.h"
#include "tool_icon_dialog.h"
#include "workspace_state.h"
#include "workspace_support.h"
#include "catalog_consolidation.h"
#include "asset_input.h"
#include "process_drag.h"
#include "image_view.h"
#include "preview_client.h"
#include "preview_window.h"
#include "processing_queue.h"
#include "process_job.h"
#include "core.h"
#include <QtWidgets>
#include <QStandardPaths>
#include "compute_calibration.h"
#include <algorithm>
#include <iostream>

namespace {
QString bundledFile(const QString& relativePath){
    const QDir executableDirectory(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const auto resource=executableDirectory.filePath("../Resources/"+relativePath);
    if(QFileInfo(resource).isFile())return QDir::cleanPath(resource);
#endif
    const auto path=executableDirectory.filePath(relativePath);
    if(QFileInfo(path).isFile())return path;
    return QDir(QStringLiteral(PP_SOURCE_DIR)).filePath(relativePath);
}

void openHelpFile(QWidget* parent,const QString& relativePath){
    auto path=bundledFile(relativePath);
    if(!QFileInfo(path).isFile()||!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
        QMessageBox::information(parent,"打开帮助文件","无法打开 "+QDir::toNativeSeparators(path));
}

void showShortcutGuide(QWidget* parent){
    QDialog dialog(parent);dialog.setObjectName("shortcutGuideDialog");
    dialog.setWindowTitle("快捷键速查");dialog.resize(590,470);
    auto* layout=new QVBoxLayout(&dialog);
    auto* guide=new QTextBrowser(&dialog);guide->setObjectName("shortcutGuideText");
    guide->setHtml(QString::fromUtf8(R"(
<h3>工作区与处理</h3>
<p><b>Ctrl+K</b>　搜索程序库<br>
<b>Ctrl+S / Ctrl+Shift+S</b>　保存工作区 / 工作区另存为<br>
<b>Ctrl+Z / Ctrl+Y</b>　撤销 / 重做图像处理<br>
<b>Ctrl+拖拽桌面图标</b>　将图标拖到图像上并直接执行已保存的参数</p>
<h3>程序容器与太阳细节列表</h3>
<p><b>Space / S</b>　开关单项效果 / 独显或恢复组合<br>
<b>F2</b>　命名效果　<b>Ctrl+D / Delete</b>　复制到下方 / 移除<br>
<b>Alt+↑ / Alt+↓</b>　上移 / 下移</p>
<h3>太阳手动筛帧（列表内）</h3>
<p><b>X / P</b>　排除 / 保留单帧并前进，选中多行时批量修改<br>
<b>Space / R</b>　切换保留状态 / 设为参考帧<br>
<b>[ / ]</b>　上一张 / 下一张已排除帧<br>
<b>Ctrl+G</b>　跳到原帧号　<b>Ctrl+Z / Ctrl+Y</b>　撤销 / 重做筛选</p>
<h3>图像与预览</h3>
<p><b>Ctrl+A</b>　打开或关闭主图像与静态预览的显示 STF，打开时自动拉伸<br>
<b>1 / 0</b>　按原始像素查看 / 适应窗口<br>
<b>+ / -</b>　放大 / 缩小<br>
<b>Space（空格）</b>　在对照预览中按住查看原图，或在录像预览中播放 / 暂停<br>
<b>Shift+拖选</b>　在共用预览中框选感兴趣区域 ROI</p>
)"));
    layout->addWidget(guide,1);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close,&dialog);
    buttons->button(QDialogButtonBox::Close)->setText("关闭");
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

void showAboutPlanetProcessing(QWidget* parent){
    QDialog dialog(parent);dialog.setObjectName("aboutPlanetProcessingDialog");
    dialog.setWindowTitle("关于 PlanetProcessing");
    auto* layout=new QVBoxLayout(&dialog);
    auto* details=new QLabel(QString("PlanetProcessing %1\n行星后期工作台\n\n"
        "PlanetProcessing 源代码采用 MIT 许可证。\n"
        "随附的第三方组件适用各自的许可条款，详见第三方声明。").arg(QStringLiteral(PP_VERSION_STRING)),&dialog);
    details->setObjectName("aboutPlanetProcessingText");
    details->setTextFormat(Qt::PlainText);details->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(details);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close,&dialog);
    auto* license=buttons->addButton("打开 LICENSE",QDialogButtonBox::ActionRole);
    auto* notices=buttons->addButton("打开 THIRD_PARTY.md",QDialogButtonBox::ActionRole);
    license->setObjectName("openLicense");notices->setObjectName("openThirdPartyNotices");
    buttons->button(QDialogButtonBox::Close)->setText("关闭");
    QObject::connect(license,&QPushButton::clicked,&dialog,[&dialog]{openHelpFile(&dialog,"LICENSE");});
    QObject::connect(notices,&QPushButton::clicked,&dialog,[&dialog]{openHelpFile(&dialog,"THIRD_PARTY.md");});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}
}

class Desk final : public QMdiArea {
public:
    std::function<void(QPoint,QString)> movePin;
    std::function<void(QString)> open;
    Desk() { setAcceptDrops(true); }
protected:
    bool eventFilter(QObject* watched,QEvent* event) override {
        if (event->type() != QEvent::WindowStateChange) return QMdiArea::eventFilter(watched,event);
        auto* window = qobject_cast<QMdiSubWindow*>(watched);
        if (!window) return QMdiArea::eventFilter(watched,event);

        const auto previous = static_cast<QWindowStateChangeEvent*>(event)->oldState();
        const auto current = window->windowState();
        const auto compactOrMaximized = Qt::WindowMinimized | Qt::WindowMaximized;
        // Shading changes the state before shrinking the frame.
        if (!(previous & compactOrMaximized) && (current & compactOrMaximized)) {
            window->setProperty("expandedGeometry",window->geometry());
        }
        if (previous.testFlag(Qt::WindowMinimized) && !current.testFlag(Qt::WindowMinimized)) {
            // Qt can leave the embedded pane hidden after restoring the frame.
            QTimer::singleShot(0,window,[window]{
                if (window->isVisible() && !window->isMinimized() && !window->isShaded() && window->widget()) {
                    window->widget()->show();
                }
            });
        }
        return QMdiArea::eventFilter(watched,event);
    }
    void checkDrag(QDragMoveEvent* e) {
        if(!e->mimeData()->hasFormat(assetDragMime)&&(e->mimeData()->hasFormat(mimePin)||e->mimeData()->hasUrls()))
            e->acceptProposedAction();else e->ignore();
    }
    void dragEnterEvent(QDragEnterEvent* e) override {checkDrag(e);}
    void dragMoveEvent(QDragMoveEvent* e) override {checkDrag(e);}
    void dropEvent(QDropEvent* e) override {
        if(e->mimeData()->hasFormat(assetDragMime)){e->ignore();return;}
        if(e->mimeData()->hasFormat(mimePin)) movePin(e->position().toPoint(),QString::fromUtf8(e->mimeData()->data(mimePin)));
        else if(e->mimeData()->hasUrls()){for(const auto& url:e->mimeData()->urls()) if(url.isLocalFile()) open(url.toLocalFile());}
        else {e->ignore();return;}
        e->acceptProposedAction();
    }
};
class Shortcut final : public QToolButton {
    QPoint start;
public:
    Workspace& host;
    const Tool& tool;
    QVariantMap preset;
    QString title;
    QString pinId;
    QVariantMap overrideSpec;
    Shortcut(Workspace& host,const Tool& tool,QVariantMap preset,QString title,QString id,QVariantMap spec)
      : QToolButton(host.area->viewport()),host(host),tool(tool),preset(std::move(preset)),title(std::move(title)) {
        pinId=id;overrideSpec=spec;
        setObjectName("desktopShortcut-"+pinId);
        setToolButtonStyle(Qt::ToolButtonTextUnderIcon);setAutoRaise(true);
        refresh();
        auto* customize=new QAction("自定义图标…",this);customize->setObjectName("customizeDesktopIcon");
        connect(customize,&QAction::triggered,this,[this]{
            if(editToolIcon(&this->host,*this->host.icons,this->tool,&overrideSpec)){
                refresh();this->host.savePins();
            }
        });
        connect(host.icons,&ToolIconRegistry::iconsChanged,this,[this](const QString& changed){
            if(changed.isEmpty()||changed==this->tool.id)setIcon(this->host.icons->render(this->tool,overrideSpec));
        });
        setContextMenuPolicy(Qt::CustomContextMenu);
        connect(this,&QWidget::customContextMenuRequested,this,[this,customize](QPoint pt){
            QMenu menu;menu.setObjectName("desktopIconMenu");
            menu.addAction(customize);
            auto* rename=menu.addAction("重命名…",this,[this]{
                bool accepted=false;
                const auto name=QInputDialog::getText(this,"重命名桌面图标","图标名称",QLineEdit::Normal,this->title,&accepted).trimmed();
                if(!accepted||name.isEmpty())return;
                this->title=name;updateLabel();this->host.savePins();
            });
            rename->setObjectName("renameDesktopIcon");
            auto* edit=menu.addAction("编辑并更新此图标",this,[this]{editPreset();});
            edit->setObjectName("editDesktopIcon");
            menu.addAction("整理桌面图标（网格对齐）",&this->host,&Workspace::arrangeDesktopIcons);
            menu.addSeparator();
            menu.addAction("从桌面移除",this,[this]{this->host.shortcuts.removeOne(this);hide();deleteLater();this->host.savePins();});
            menu.exec(mapToGlobal(pt));
        });
    }
    void refresh(){
        const auto& a=host.appearance->current();
        setIcon(host.icons->render(tool,overrideSpec));setIconSize(QSize(a.desktopSize(),a.desktopSize()));
        setFixedSize(host.shortcutSize());
        setStyleSheet(QString("QToolButton{padding:0;background:transparent;color:%1;border:1px solid transparent;border-radius:6px;}"
            "QToolButton:hover{background:%2;border-color:%3;color:%4;}")
            .arg(readableInk(a.colors["textColor"],a.colors["deskBg"]).name(),a.colors["panelBg"].name(),a.colors["accentColor"].name(),a.colors["textColor"].name()));
        updateLabel();
    }
    void updateLabel(){
        const auto metrics=fontMetrics();
        auto label=title;
        if(title.endsWith(experimentalProgramSuffix)){
            const int nameWidth=width()-8-metrics.horizontalAdvance(experimentalProgramSuffix.toString());
            label=metrics.elidedText(programBaseName(title).toString(),Qt::ElideRight,nameWidth).append(experimentalProgramSuffix);
        }
        setText(label);setToolTip(title);setAccessibleName(title);
    }
    void editPreset(){
        auto* window=host.openTool(tool,preset);
        if(auto* modes=window->findChild<QComboBox*>("processMode"))modes->setEnabled(false);
        auto* layout=qobject_cast<QVBoxLayout*>(window->widget()->layout());
        if(!layout)return;
        for(auto* child:window->children())if(auto* form=dynamic_cast<FormState*>(child)){
            auto* update=new QPushButton("更新此图标",window->widget());
            update->setObjectName("updateDesktopIcon");layout->addWidget(update);
            connect(update,&QPushButton::clicked,this,[this,form,window]{
                preset=form->capture();host.savePins();host.note("已更新桌面图标  "+title);
                window->close();
            });
            return;
        }
    }
protected:
    void mousePressEvent(QMouseEvent* e) override {start=e->position().toPoint();QToolButton::mousePressEvent(e);}
    void mouseDoubleClickEvent(QMouseEvent* e) override {
        if(e->button()==Qt::LeftButton) host.openTool(tool,preset);
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if(!(e->buttons() & Qt::LeftButton) || (e->position().toPoint()-start).manhattanLength()<QApplication::startDragDistance()) return;
        QDrag drag(this); auto* mime=new QMimeData;mime->setData(mimePin,objectName().toUtf8());drag.setMimeData(mime);
        drag.setPixmap(grab());drag.setHotSpot(start);drag.exec(Qt::MoveAction|Qt::CopyAction,Qt::MoveAction);setDown(false);
    }
};
QMdiSubWindow* Workspace::addWorkspaceWindow(QWidget* view,Qt::WindowFlags extraFlags) {
    const auto controls = Qt::SubWindow | Qt::CustomizeWindowHint | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
        Qt::WindowShadeButtonHint | Qt::WindowMaximizeButtonHint | Qt::WindowCloseButtonHint;
    auto* w=currentDesk()->addSubWindow(view, controls | extraFlags);
    documents->registerDocument(w,std::exchange(pendingDocument,{}));
    panes->attach(w,std::exchange(pendingPane,{}));
    return w;
}
void Workspace::revealWindow(QMdiSubWindow* window) {
    const bool shaded=window->isShaded();
    const bool restore=shaded||window->isMinimized();
    auto expanded=restore?window->property("expandedGeometry").toRect():QRect();
    if(shaded&&expanded.isValid())expanded.moveTopLeft(window->pos());
    if (restore) window->showNormal();
    else window->show();
    if (window->widget() && window->widget()->isHidden()) window->widget()->show();
    if(expanded.isValid())window->setGeometry(expanded);
}
QMdiSubWindow* Workspace::openSubWindow(QWidget* view,const QString& title,QSize size) {
    auto* window=addWorkspaceWindow(view);
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->setWindowTitle(title);window->resize(size);window->show();return window;
}
QMdiSubWindow* Workspace::currentDocument() const{return lastAsset.data();}
void Workspace::stashDocument(QMdiSubWindow* w){if(w)tray->stash(w);}
QString Workspace::defaultSolarCacheRoot() const{
    // Failed solar exports need their checkpoint even after the session ends.
    if(resultsDir==session.files.filePath("results"))
        return QDir(workspaceUserDataDir(settings.fileName())).filePath("solar-cache");
    return resultsDir;
}
Workspace::~Workspace(){
    tray->releaseResources();
    panes->shutdown();
    for(auto* desk:findChildren<QMdiArea*>())disconnect(desk,nullptr,this,nullptr);
}
QList<QMdiSubWindow*> Workspace::workspaceWindows() const{return documents->allDocuments();}
QMdiArea* Workspace::currentDesk() const{return panes?panes->currentDesk():area;}
void Workspace::showPanel(QString id){panes->activate(id);}
void Workspace::activateDocument(QMdiSubWindow* w){
    if(!w)return;
    panes->activate(PaneRegistry::id(w));
}
void Workspace::documentSelected(QMdiSubWindow* w){
    if(!panes||panes->moving()||restoringProject||!w)return;
    documents->activate(w);
    panes->selected(w);
    if(dynamic_cast<AssetWindow*>(w)&&!w->property("asset").toString().isEmpty()&&lastAsset!=w){
        lastAsset=w;syncAssets();
    }
    updateHistoryActions();
}
QMdiArea* Workspace::createDesk(){
    auto* desk=new Desk;
    desk->movePin=[this,desk](QPoint pos,QString id){
        for(auto* s:shortcuts) if(s->objectName()==id){
            s->setParent(desk->viewport());s->move(limitShortcut(pos-QPoint(s->width()/2,s->height()/2),desk));s->show();
            s->lower();savePins();break;
        }
    };
    desk->open=[this](const QString& path){openAsset(path);};
    connect(desk,&QMdiArea::subWindowActivated,this,&Workspace::documentSelected);
    return desk;
}
Workspace::Workspace(const QString& settingsPath,ProcessingSession* external)
    : settings(settingsPath,QSettings::IniFormat),
      ownedSession(external?nullptr:std::make_unique<ProcessingSession>(settingsPath)),
      session(external?*external:*ownedSession) {
    setWindowTitle("PlanetProcessing "+QStringLiteral(PP_VERSION_STRING)+" · 行星后期工作台");resize(1280,820);
    const auto directory=workspaceUserDataDir(settings.fileName());
    setProperty("workspaceDataDir",directory);
    appearance=new AppearanceManager(settings,directory,this);
    icons=new ToolIconRegistry(directory,this);
    documents=new DocumentManager(this);area=createDesk();
    previewClient=new PreviewClient(this);
    resultsDir=session.files.filePath("results");
    auto* fileMenu=menuBar()->addMenu("文件");
    auto* open=fileMenu->addAction("打开图像或录像…",this,&Workspace::pickFiles,QKeySequence::Open);
    fileMenu->addAction("从太阳成片记录载入参数…",this,[this]{
        auto file=QFileDialog::getOpenFileName(this,"选择太阳流程记录",{},"太阳处理记录 (*.solar.json)");
        if(file.isEmpty())return;
        QFile input(file);
        if(!input.open(QIODevice::ReadOnly))return;
        auto record=QJsonDocument::fromJson(input.readAll()).object();
        if(record["format"]!="PlanetProcessing solar result"||!record["parameters"].isObject()){
            QMessageBox::warning(this,"太阳流程记录","该文件没有可载入的太阳脚本参数。");return;
        }
        auto source=QFileInfo(file).dir().absoluteFilePath(record["source"].toString());
        auto p=record["parameters"].toObject().toVariantMap();
        auto removed=record["review"].toArray();
        auto prompt=QString("可载入太阳脚本参数。%1 帧的局部平场需要复核。\n%2").arg(removed.size()).arg(QDir::toNativeSeparators(source));
        QStringList details;
        double processingSeconds=0;
        for(auto item:record["timings"].toArray()){
            const auto stage=item.toObject();
            auto id=stage["id"].toString();
            const auto* tool=findTool(id);
            const auto name=id=="solar-stream-movie"?QString("逐帧处理与导出"):tool?tool->name:id;
            if(stage["reused"].toBool()){details<<name+" · 复用上次结果";continue;}
            const double seconds=stage["elapsed_ms"].toDouble()/1000;
            processingSeconds+=seconds;
            details<<QString("%1 · %2 秒").arg(name).arg(seconds,0,'f',2);
            for(const auto step:stage["sharpening"].toArray()){
                const auto timing=step.toObject();
                auto op=timing["operation"].toString();
                if(const auto* filter=findTool(op))op=filter->name;
                details<<QString("    %1 · CPU %2 次 / GPU %3 次 · %4 秒").arg(op)
                    .arg(timing["cpu_calls"].toInt()).arg(timing["gpu_calls"].toInt())
                    .arg(timing["elapsed_ms"].toDouble()/1000,0,'f',2);
            }
        }
        if(!details.isEmpty())prompt+=QString("\n处理用时 %1 秒。展开详细信息查看各阶段耗时与锐化后端。").arg(processingSeconds,0,'f',1);
        if(!removed.isEmpty()){
            QStringList frames;
            for(auto n:removed)frames<<QString::number(n.toInt());
            details<<"待复核原帧号  "+frames.join("、");
        }
        QMessageBox box(QMessageBox::Question,"太阳流程记录",prompt,QMessageBox::Cancel,this);
        box.setTextFormat(Qt::PlainText);
        auto* full=box.addButton("连同原片打开",QMessageBox::AcceptRole);
        auto* params=box.addButton("只载入参数",QMessageBox::ActionRole);
        full->setEnabled(QFileInfo::exists(source));
        if(!details.isEmpty())box.setDetailedText(details.join('\n'));
        box.exec();
        if(box.clickedButton()!=full&&box.clickedButton()!=params)return;
        if(box.clickedButton()==params||solarSequenceStamp(source)!=record["stamp"].toString()){
            p.remove("screen-selection");p.remove("timeline-state");
            if(box.clickedButton()==full)QMessageBox::information(this,"来源有变化","已取消旧的手选排除记录，请重新复核。");
            else source.clear();
        }else{
            p["solar-report"]=file;
            if(!p["screen-selection"].toMap().isEmpty()){
                auto selection=p["screen-selection"].toMap();selection["source"]=QFileInfo(source).canonicalFilePath();p["screen-selection"]=selection;
            }
        }
        openTool(*findTool("script-solar-timelapse"),p,source);
    });
    fileMenu->addAction("月面分块拼接…",this,[this]{
        openLunarMosaic(QFileDialog::getOpenFileNames(this,"选择同一时段的月面分块",{},"图像 (*.fits *.fit *.fts *.tif *.tiff *.png *.bmp *.jpg *.jpeg)"));
    });
    auto* folder=fileMenu->addAction("打开图像序列目录…",this,&Workspace::pickFolder);
    auto* loadWs=fileMenu->addAction("打开工作区…",this,[this]{
        const auto path=QFileDialog::getOpenFileName(this,"打开工作区",settings.value("sessionDirectory").toString(),"行星工作区 (*.ppworkspace)");
        if(!path.isEmpty())openAsset(path);
    });
    addRecentMenu(fileMenu,"最近打开的素材","recentAssetFiles");
    addRecentMenu(fileMenu,"最近打开的工作区","recentWorkspaceFiles");
    fileMenu->addAction("仅打开工作区内容…",this,[this]{
        auto path=QFileDialog::getOpenFileName(this,"沿用当前布局打开工作区",{},"行星工作区 (*.ppworkspace)");
        if(!path.isEmpty()){QString message;loadWorkspace(path,message,false);note(message);}
    });
    fileMenu->addAction("打开为副本…",this,[this]{
        auto path=QFileDialog::getOpenFileName(this,"打开为独立副本");
        if(!path.isEmpty())openAsset(path,true,true);
    })->setObjectName("openAssetCopy");
    const auto example=bundledFile("examples/木星实拍/木星处理.ppworkspace");
    if(QFileInfo::exists(example))fileMenu->addAction("打开木星实拍示例",this,[this,example]{openAsset(example);});
    auto* saveWs=fileMenu->addAction("保存工作区",this,[this]{saveWorkspaceDialog(false);},QKeySequence::Save);
    fileMenu->addAction("工作区另存为…",this,[this]{saveWorkspaceDialog(true);},QKeySequence(Qt::CTRL|Qt::SHIFT|Qt::Key_S));
    fileMenu->addSeparator();
    fileMenu->addAction("打开帧质量分析记录…",this,[this]{
        const auto path=QFileDialog::getOpenFileName(this,"打开帧质量分析",resultsDir,"质量排名 (*.pprank *.json)");
        if(!path.isEmpty())openAsset(path);
    });
    fileMenu->addAction("打开录像分段表…",this,[this]{
        const auto path=QFileDialog::getOpenFileName(this,"打开录像分段表",resultsDir,"录像分段表 (*.ppsegments)");
        if(!path.isEmpty())openAsset(path);
    });
    fileMenu->addAction("打开太阳凌日记录…",this,[this]{
        const auto path=QFileDialog::getOpenFileName(this,"打开太阳凌日记录",resultsDir,"凌日候选 (*.pptransits)");
        if(!path.isEmpty())openAsset(path);
    });
    fileMenu->addAction("图像精修…",this,[this]{openFinishing();})->setObjectName("openFinishing");
    fileMenu->addAction("图像另存为…",this,&Workspace::exportImage)->setObjectName("exportWorkspaceImage");
    auto* viewLog=fileMenu->addAction("查看处理日志");
    viewLog->setObjectName("viewProcessingLog");
    auto openLogFolder=[this](const QString& path){
        if(!QFileInfo(path).isDir()||!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
            note("无法打开日志文件夹  "+QDir::toNativeSeparators(path));
    };
    auto* logFolder=fileMenu->addAction("打开日志文件夹",this,[this,openLogFolder]{openLogFolder(session.logDirectory);});
    logFolder->setObjectName("openProcessingLogFolder");

    fileMenu->addSeparator();
    fileMenu->addAction("选择结果目录…",this,[this]{auto path=QFileDialog::getExistingDirectory(this,"选择结果目录",resultsDir);
        if(!path.isEmpty()){resultsDir=path;note("结果目录  "+path);}});
    auto* location=fileMenu->addAction("查看结果目录",this,[this]{if(QDir().mkpath(resultsDir)) QDesktopServices::openUrl(QUrl::fromLocalFile(resultsDir));});
    auto* cacheAction=fileMenu->addAction("结果缓存管理…",this,[this]{
        manageResultCache(this,resultsDir,[this]{return resultCacheReferences();});
    });
    cacheAction->setObjectName("manageResultCache");
    auto* edit=menuBar()->addMenu("编辑");
    undoImage=edit->addAction("撤销图像处理",this,[this]{
        if(auto* w=dynamic_cast<AssetWindow*>(lastAsset.data()))showRevision(w,w->revision-1);
    },QKeySequence::Undo);
    redoImage=edit->addAction("重做图像处理",this,[this]{
        if(auto* w=dynamic_cast<AssetWindow*>(lastAsset.data()))showRevision(w,w->revision+1);
    });
    redoImage->setShortcuts({QKeySequence(Qt::CTRL|Qt::Key_Y),QKeySequence(Qt::CTRL|Qt::SHIFT|Qt::Key_Z)});
    undoImage->setObjectName("undoImage");redoImage->setObjectName("redoImage");
    historyMenu=edit->addMenu("图像处理历史");historyMenu->setObjectName("imageHistory");
    connect(edit,&QMenu::aboutToShow,this,&Workspace::updateHistoryActions);
    connect(historyMenu,&QMenu::aboutToShow,this,[this]{
        historyMenu->clear();auto* doc=dynamic_cast<AssetWindow*>(lastAsset.data());if(!doc)return;
        for(int i=0;i<doc->history.size();++i){
            auto* entry=historyMenu->addAction(doc->history[i].title);
            entry->setCheckable(true);entry->setChecked(i==doc->revision);entry->setToolTip(doc->history[i].path);
            connect(entry,&QAction::triggered,doc,[this,doc,i]{showRevision(doc,i);});
        }
    });
    auto* windows=menuBar()->addMenu("窗口");
    auto* queueDock=createProcessingQueueDock(this);
    addDockWidget(Qt::BottomDockWidgetArea,queueDock);
    queueDock->hide();
    windows->addAction(queueDock->toggleViewAction());
    windows->addAction("整理桌面图标（网格对齐）",this,&Workspace::arrangeDesktopIcons);
    renameImage=windows->addAction("重命名素材…",this,[this]{renameAsset(lastAsset);},QKeySequence(Qt::Key_F2));
    renameImage->setObjectName("renameImage");updateHistoryActions();
    auto* tileAction=windows->addAction("平铺窗口",this,[this]{currentDesk()->tileSubWindows();});
    windows->addAction("层叠窗口",this,[this]{currentDesk()->cascadeSubWindows();});
    auto* themeMenu=windows->addMenu("界面主题");
    auto* themeGroup=new QActionGroup(themeMenu);
    darkThemeAction=themeMenu->addAction("深色工作台（默认）",this,[this]{setTheme(WorkspaceTheme::Dark);});
    lightThemeAction=themeMenu->addAction("浅色高对比",this,[this]{setTheme(WorkspaceTheme::Light);});
    nightThemeAction=themeMenu->addAction("天文夜视暗红",this,[this]{
        auto s=appearance->current();s.setPreset("night");QString error;
        if(!appearance->apply(s,true,error))note(error);
    });
    customThemeAction=themeMenu->addAction("自定义",this,[this]{
        if(!appearance->savedCustom())return;
        auto s=appearance->current();s.preset=appearance->savedCustom()->preset;
        s.colors=appearance->savedCustom()->colors;s.custom=true;
        QString error;if(!appearance->apply(s,true,error))note(error);
    });
    darkThemeAction->setObjectName("themeDark");lightThemeAction->setObjectName("themeLight");
    nightThemeAction->setObjectName("themeNight");customThemeAction->setObjectName("themeCustom");
    for(auto* action:{darkThemeAction,lightThemeAction,nightThemeAction,customThemeAction}){
        action->setCheckable(true);themeGroup->addAction(action);
    }
    windows->addAction("个性化外观…",this,[this]{
        QList<QPair<QPointer<QWidget>,QRect>> geometry;
        for(auto* w:workspaceWindows())if(!w->isMaximized()&&!w->isMinimized()&&!w->isShaded())
            geometry.append({w,w->geometry()});
        for(auto* icon:shortcuts)geometry.append({icon,icon->geometry()});
        const auto layout=saveState();
        if(!editAppearance(this,*appearance,*icons)){
            restoreState(layout);
            for(const auto& item:geometry)if(item.first)item.first->setGeometry(item.second);
        }else savePins();
    })->setObjectName("openAppearanceDialog");
    auto* switcher=windows->addMenu("切换到已打开窗口");
    connect(switcher,&QMenu::aboutToShow,this,[this,switcher]{
        switcher->clear();
        for(auto* w:workspaceWindows()){
            auto* entry=switcher->addAction(w->windowTitle());entry->setCheckable(true);entry->setChecked(PaneRegistry::id(w)==panes->current());
            connect(entry,&QAction::triggered,w,[this,w]{activateDocument(w);});
        }
    });
    auto* help=menuBar()->addMenu("帮助");
#ifdef PP_COMPUTE_CALIBRATION
    installComputeCalibration(this,help);
#endif
    help->addAction("快捷键速查…",this,[this]{showShortcutGuide(this);})->setObjectName("shortcutGuide");
    help->addAction("快速上手指南…",this,[this]{openHelpFile(this,"README.md");})->setObjectName("quickStartGuide");
    help->addAction("六套软件菜单与参数对照…",this,[this]{openHelpFile(this,"docs/menu-audit-0.15.0.html");});
    help->addSeparator();
    help->addAction("关于 PlanetProcessing…",this,[this]{showAboutPlanetProcessing(this);})->setObjectName("aboutPlanetProcessing");
    auto* toolbar=addToolBar("工作区");toolbar->setObjectName("workspaceToolbar");toolbar->setMovable(false);
    toolbar->addAction(open);toolbar->addAction(folder);toolbar->addAction(saveWs);
    toolbar->addSeparator();
    toolbar->addAction(undoImage);toolbar->addAction(redoImage);
    toolbar->addSeparator();
    auto* images=toolbar->addAction("图像容器",this,[this]{openTool(*findTool("image-container"));});
    auto* programs=toolbar->addAction("程序容器",this,[this]{openTool(*findTool("process-container"));});
    toolbar->addAction(tileAction);
    toolbar->addSeparator();
    auto* toggleTheme=toolbar->addAction("切换深浅主题",this,[this]{
        setTheme(currentWorkspaceTheme()==WorkspaceTheme::Dark?WorkspaceTheme::Light:WorkspaceTheme::Dark);
    });
    toggleTheme->setObjectName("toggleTheme");
    toolbar->addAction(location);
    setupProgramLibrary();
    auto* logDock=new QDockWidget("处理日志",this);
    logDock->setObjectName("processingLogDock");
    auto* logPanel=new QWidget(logDock);
    auto* logLayout=new QVBoxLayout(logPanel);
    auto* logTools=new QHBoxLayout;
    logLayout->addLayout(logTools);
    auto* copyLog=new QPushButton("复制日志",logPanel);
    copyLog->setObjectName("copyProcessingLog");
    logTools->addWidget(copyLog);
    auto* folderButton=new QPushButton(logFolder->text(),logPanel);
    folderButton->setObjectName("openLogFolder");
    folderButton->setToolTip(QDir::toNativeSeparators(session.logDirectory));
    logTools->addWidget(folderButton);
    connect(folderButton,&QPushButton::clicked,logFolder,&QAction::trigger);
    const QDir oldLogs(QFileInfo(session.settingsPath).absoluteDir().filePath("logs"));
    if(QFileInfo(oldLogs.path())!=QFileInfo(session.logDirectory)&&!oldLogs.entryList({"*.log"},QDir::Files).isEmpty()){
        auto* oldFolder=new QPushButton("打开旧版日志文件夹",logPanel);
        oldFolder->setObjectName("openLegacyLogFolder");
        logTools->addWidget(oldFolder);
        connect(oldFolder,&QPushButton::clicked,this,[openLogFolder,oldLogs]{openLogFolder(oldLogs.path());});
    }
    logTools->addStretch();
    log=new QPlainTextEdit(logPanel);
    log->setObjectName("processingLogText");
    log->setReadOnly(true);
    logLayout->addWidget(log);
    connect(copyLog,&QPushButton::clicked,this,[this]{
        QApplication::clipboard()->setText(log->toPlainText());
        statusBar()->showMessage("已复制本次处理日志",2500);
    });
    logDock->setWidget(logPanel);
    addDockWidget(Qt::BottomDockWidgetArea,logDock);
    logDock->hide();
    windows->addAction(logDock->toggleViewAction());
    connect(viewLog,&QAction::triggered,this,[this]{showPanel("processing-log");});
    note("工作台已启动");
    statusBar()->showMessage("双击桌面图标打开处理程序，按 Ctrl+K 搜索。快速上手指南位于「帮助」菜单。");
    connect(appearance,&AppearanceManager::changed,this,&Workspace::updateAppearance);
    auto panel=[&](QString title,QString object,QString id,QWidget* content){
        auto* dock=new QDockWidget(title,this);dock->setObjectName(object);
        dock->setProperty("studioId",id);dock->setWidget(content);dock->hide();
        windows->addAction(title,this,[this,id]{showPanel(id);})->setObjectName("show-"+id);
    };
    panel("图像收纳","imageTrayDock","image-tray",tray=new ImageTrayDock(*this));
    panel("直方图与像素探针","histogramInspectorDock","histogram-dock",new HistogramInspectorDock(*this));
    panel("图层与蒙版","layersDock","layers-dock",layersPanel=new LayersDock(*this));
    auto* timeline=new QWidget;timeline->setObjectName("solarTimelineHost");
    auto* area=new QVBoxLayout(timeline);area->setContentsMargins(3,3,3,3);
    area->addWidget(new QLabel("在太阳序列脚本的「筛帧」页点击「打开时间轴」，即可检查邻帧和拍摄间隔。"));
    panel("序列时间轴","solarTimelineDock","timeline-dock",timeline);
    panel("历史与快照","historyDock","history-dock",new HistoryDock(*this));
    windows->addAction("收纳当前图像",this,[this]{stashDocument(lastAsset);})->setObjectName("stashAsset");
    panes=new LayoutController(*this,windows);
    setupToolbar(toolbar,windows,{open,folder,loadWs,saveWs,undoImage,redoImage,images,programs,tileAction,toggleTheme,location,logFolder});
    installProfileMenu(*this,edit,settings);
    updateAppearance();
    loadPins();
}
void Workspace::closeEvent(QCloseEvent* event){
    auto& queue=ProcessingQueue::instance();
    const auto tasks=queue.tasks();
    if(tasks.isEmpty()){panes->saveLast();QMainWindow::closeEvent(event);return;}

    QMessageBox confirm(QMessageBox::Warning,"退出 PlanetProcessing",{},QMessageBox::Yes|QMessageBox::Cancel,this);
    confirm.setObjectName("confirmQueueExit");
    confirm.button(QMessageBox::Yes)->setText("中止任务并退出");
    confirm.button(QMessageBox::Cancel)->setText("取消");
    confirm.setDefaultButton(QMessageBox::Cancel);
    auto refresh=[&]{
        const auto current=queue.tasks();
        const auto running=std::count_if(current.cbegin(),current.cend(),[](const auto& task){return task.running;});
        confirm.setText(QString("运行中 %1 项，排队中 %2 项。\n要中止这些任务并退出吗？")
            .arg(running).arg(current.size()-running));
    };
    connect(&queue,&ProcessingQueue::tasksChanged,&confirm,refresh);
    refresh();
    if(confirm.exec()!=QMessageBox::Yes){event->ignore();return;}

    const auto remaining=queue.tasks();
    // Cancel waiting work before stopping the active process, which releases the queue slot.
    for(const auto& task:remaining)if(!task.running)queue.requestCancellation(task.id);
    for(const auto& task:remaining)if(task.running)queue.requestCancellation(task.id);
    panes->saveLast();QMainWindow::closeEvent(event);
}
void Workspace::note(const QString& message){log->appendPlainText(session.log(message));statusBar()->showMessage(message);}
QStringList Workspace::recentItems(const QString& key) const{
    return settings.value(key).toStringList().mid(0,10);
}
void Workspace::rememberRecent(const QString& key,const QString& value){
    if(value.isEmpty())return;
    auto items=recentItems(key);
    if(!items.isEmpty()&&items.front()==value)return;
    items.removeIf([&](const QString& item){return item.compare(value,Qt::CaseInsensitive)==0;});
    items.prepend(value);
    settings.setValue(key,items.mid(0,10));
    if(key=="recentTools")emit programHistoryChanged();
}
void Workspace::addRecentMenu(QMenu* parent,const QString& title,const QString& key){
    auto* menu=parent->addMenu(title);menu->setObjectName(key);
    auto rebuild=[this,menu,key]{
        menu->clear();
        const auto items=recentItems(key);
        for(const auto& path:items){
            auto label=QFileInfo(path).fileName();
            if(label.isEmpty())label=QDir::toNativeSeparators(path);
            auto* action=menu->addAction(label.replace("&","&&"),this,[this,path]{openAsset(path);});
            action->setData(path);action->setToolTip(QDir::toNativeSeparators(path));
            action->setEnabled(QFileInfo::exists(path));
        }
        if(!items.isEmpty())menu->addSeparator();
        auto* clear=menu->addAction("清空记录",this,[this,key]{settings.remove(key);});
        clear->setObjectName("clearRecent");clear->setEnabled(!items.isEmpty());
    };
    menu->setToolTipsVisible(true);
    connect(menu,&QMenu::aboutToShow,this,rebuild);
    rebuild();
}
void Workspace::openLunarMosaic(QStringList paths){
    if(paths.isEmpty())return;
    if(paths.size()<2||paths.size()>9){QMessageBox::information(this,"月面分块拼接","请选择 2–9 张已叠加的月面分块。");return;}
    openSubWindow(makeLunarWorkbench(*this,paths),"月面分块拼接",{920,600});
}
void Workspace::openStackingWorkspace(const QString& target){
    const auto* stack=findTool("script-as4");
    auto* active=currentDesk()->activeSubWindow();
    const auto selected=target.isEmpty()?selectedAsset():target;
    const auto source=accepts(*stack,selected)?selected:QString();
    const auto windows=workspaceWindows();
    for(auto i=windows.crbegin();i!=windows.crend();++i){
        auto* window=*i;
        if(!window->property("stackWorkspace").toBool())continue;
        auto* input=window->findChild<AssetInput*>("input");
        if((window==active&&target.isEmpty())||source.isEmpty()||(input&&input->path()==source)){
            activateDocument(window);
            return;
        }
    }
    const auto* document=assetWindow(source);
    const auto name=QFileInfo(source).completeBaseName();
    const auto body=observationBody((document?document->property("observedObject").toString():QString())+" "+name);
    const bool surface=body=="Moon"||body=="Sun"||name=="月亮";
    const auto preset=surface?QVariantMap{{"target","surface"},{"selection","对齐点局部择优"}}:QVariantMap{};
    openTool(*stack,preset,source);
}
void Workspace::pickFiles(){for(const auto& p:QFileDialog::getOpenFileNames(this,"打开素材",{},mediaFileFilter())) openAsset(p);}
void Workspace::pickFolder(){const auto p=QFileDialog::getExistingDirectory(this,"打开图像序列");if(!p.isEmpty())openAsset(p);}
QVector<ProcessStep> Workspace::droppedSteps(const QMimeData* mime,bool& copy) const{
    if(auto* drop=ProcessDrop::from(mime)){
        if(drop->availableIn(this)){copy=drop->copy;return drop->steps;}
    }else if(auto* drop=dynamic_cast<const ParameterDrop*>(ApplyDrop::from(mime))){
        if(drop->availableIn(this)&&!drop->steps.isEmpty()){copy=drop->steps.front().copy;return drop->steps;}
    }else if(mime->hasFormat(mimePin)){
        for(auto* icon:shortcuts)if(icon->objectName()==QString::fromUtf8(mime->data(mimePin))){
            copy=icon->preset.value("createCopy",true).toBool();
            if(icon->tool.id=="process-container")return icon->preset["bypass"].toBool()?QVector<ProcessStep>{}:activeSteps(icon->preset["steps"].toList());
            if(!icon->tool.command.isEmpty()){
                auto values=icon->preset;values.remove("createCopy");return {{&icon->tool,values,copy}};
            }
        }
    }
    return {};
}
void Workspace::showPreview(const QString& path,const Tool* tool,const QVariantMap& params,QWidget* source,bool debounce,int sequenceFrame,
                            const QVector<ProcessStep>& recipe){
    if(!preparePreview(source,debounce))return;
    const auto* doc=dynamic_cast<AssetWindow*>(assetWindow(path));
    QVariant manifest=doc?doc->property("manifest"):QVariant{};
    QString resolved=path;
    if(doc&&source==this&&!previewSteps.isEmpty()&&previewSteps.front().input){
        auto* form=previewSteps.front().input->window();
        for(auto* p=previewSteps.front().input->parentWidget();p;p=p->parentWidget()){
            if(auto* box=p->findChild<QComboBox*>("inputSourceMode")){
                if(box->currentIndex()==2&&!doc->history.isEmpty()){manifest={};resolved=doc->history.front().path;}
                if(box->currentIndex()==1){
                    for(auto v:doc->property("layers").toList())if(v.toMap()["id"]==doc->property("targetLayerId")&&v.toMap()["kind"]=="pixel"){
                        resolved=v.toMap()["imagePath"].toString();manifest={};break;
                    }
                }
                break;
            }
            if(p==form||qobject_cast<QMdiSubWindow*>(p))break;
        }
    }
    preview->setProperty("layerManifest",manifest);preview->setProperty("layerSource",resolved);
    if(recipe.isEmpty())preview->request(resolved,tool,params,source,debounce,sequenceFrame);
    else preview->requestJob(path,recipe,source,debounce);
}
bool Workspace::preparePreview(QWidget* source,bool debounce){
    if(debounce && (!preview || !preview->follows(source)))return false;
    if(source!=this&&!debounce)leaveJointPreview();
    if(!preview){
        preview=new PreviewWindow(previewClient);
        preview->assetName=[this](const QString& path){return assetName(path);};
        preview->dismissed=[this]{leaveJointPreview();};
        preview->moveStep=[this](int row,int delta){
            const int dest=row+delta;
            if(row<0||row>=previewSteps.size()||dest<0||dest>=previewSteps.size())return;
            previewSteps.move(row,dest);refreshJointPreview(false,dest);
        };
        connect(preview->findChild<QCheckBox*>("jointEffectVisible"),&QCheckBox::clicked,preview,[this](bool on){
            int i=preview->findChild<QComboBox*>("jointSteps")->currentIndex();
            if(i<0||i>=previewSteps.size()||!previewSteps[i].toggle)return;
            previewSteps[i].toggle->setProperty("jointHidden",!on);refreshJointPreview(false,i);
        });
        preview->removeStep=[this](int row){
            if(row>=0&&row<previewSteps.size()&&previewSteps[row].toggle)previewSteps[row].toggle->setChecked(false);
        };
        preview->cropRequested=[this](const QString& path,QRect region,QWidget* owner){
            const auto sample=owner?owner->property("sampleRegionKind").toString():QString();
            const auto prefix=sample.isEmpty()?QString("crop"):sample;
            const QVariantMap values{{prefix+"-x",region.x()},{prefix+"-y",region.y()},
                                     {prefix+"-width",region.width()},{prefix+"-height",region.height()}};
            if(owner&&(owner->property("cropForm").toBool()||!sample.isEmpty())&&owner->findChild<AssetInput*>("input")->path()==path){
                for(auto i=values.begin();i!=values.end();++i)owner->findChild<QDoubleSpinBox*>("value_"+i.key())->setValue(i.value().toDouble());
            }else if(sample.isEmpty()){
                openTool(*findTool("crop"),values,path);
            }
        };
        addWorkspaceWindow(preview,Qt::WindowStaysOnTopHint);
        preview->move(qMax(0,currentDesk()->viewport()->width()-preview->width()-12),12);
    }
    if(!debounce){
        activateDocument(preview);
        preview->raise();
    }
    return true;
}
void Workspace::bindPreviewButton(QPushButton* button,const Tool& tool,AssetInput* input,std::function<QVariantMap()> values){
    button->setCheckable(true);
    button->setToolTip("按下将此步骤加入预览，再点一次撤去此步骤。多个步骤按加入顺序执行。");
    connect(button,&QPushButton::toggled,this,[this,button,&tool,input,values](bool on){
        if(on){button->setProperty("jointHidden",false);previewSteps.push_back({button,input,&tool,values()});refreshJointPreview(true,int(previewSteps.size())-1);}
        else{previewSteps.removeIf([button](const PreviewStep& step){return step.toggle==button;});refreshJointPreview();}
    });
    connect(button,&QObject::destroyed,this,[this]{
        if(std::any_of(previewSteps.begin(),previewSteps.end(),[](const PreviewStep& s){return s.toggle.isNull();}))refreshJointPreview();
    },Qt::QueuedConnection);
}
void Workspace::updatePreviewStep(QPushButton* button,const QVariantMap& params){
    for(auto& step:previewSteps)if(step.toggle==button){
        if(step.params!=params){step.params=params;refreshJointPreview();}
        return;
    }
}
void Workspace::leaveJointPreview(){
    for(const auto& step:previewSteps)if(step.toggle){
        const QSignalBlocker block(step.toggle);step.toggle->setChecked(false);
    }
    previewSteps.clear();if(preview)preview->setJointSteps({},-1);
}
void Workspace::refreshJointPreview(bool open,int row){
    previewSteps.removeIf([](const PreviewStep& step){return step.toggle.isNull();});
    if(previewSteps.isEmpty()){
        if(preview&&preview->follows(this)){
            preview->setJointSteps({},-1);
            if(lastAsset){
                const auto path=selectedAsset();auto* frame=lastAsset->findChild<QSpinBox*>("frameNumber");
                preview->request(path,nullptr,{},lastAsset->widget(),true,!isImage(path)&&frame?frame->value()-1:-1);
            }else preview->close();
        }
        return;
    }
    QVariantList rows;
    QStringList names;
    for(const auto& step:previewSteps){
        if(step.toggle->property("jointHidden").toBool()){names<<step.tool->name+"（隐藏）";continue;}
        names<<step.tool->name;
        if(step.tool->id=="process-container")rows.append(step.params.value("recipe").toList());
        else rows.append(storeSteps({{step.tool,step.params}}));
    }
    auto recipe=activeSteps(rows);
    const bool fast=!recipe.isEmpty()&&std::all_of(recipe.cbegin(),recipe.cend(),[](const ProcessStep& step){
        const auto& tool=*step.tool;
        return tool.engine==Engine::Image&&tool.input==Input::Image&&
               !hasMultipleChannelOutputs(tool,step.values)&&
               !QStringList{"latitude-convert","surface-distance","longitude-rate","wj-measurement-time"}.contains(tool.id);
    });
    auto visible=std::find_if(previewSteps.cbegin(),previewSteps.cend(),[](const auto& s){return !s.toggle->property("jointHidden").toBool();});
    const auto& first=visible==previewSteps.cend()?previewSteps.first():*visible;
    const auto active = selectedAsset();
    auto path = first.input && (!fast || previewSteps.size() == 1 || active.isEmpty()) ? first.input->path() : active;
    if (fast) {
        // In a direct image pipeline, RGB assembly receives R from the primary
        // input. Use the explicit R selection even when the assembly is a later step.
        for (const auto& step : previewSteps) {
            if (!step.toggle->property("jointHidden").toBool() && step.tool->id == "rgb-combine" && step.input && step.input->hasHeldPath() && !step.input->path().isEmpty()) {
                path = step.input->path();
                break;
            }
        }
    }
    if(isImage(path))recipe=recipeForImage(std::move(recipe),path);
    if(recipe.isEmpty()){showPreview(path,nullptr,{},this,!open,frameForPreview(path));}
    else if(!fast||!isImage(path)){
        showPreview(path,nullptr,{},this,!open,-1,recipe);
    }else if(previewSteps.size()==1&&first.tool->id!="process-container"){
        showPreview(path,first.tool,first.params,this,!open);
    }else{
        QVariantList effects;
        for(const auto& step:recipe){
            QVariantMap params;
            for(const auto& field:step.tool->fields)params[field.key]=fieldValue(field,step.values);
            effects<<QVariantMap{{"id",step.tool->command},{"name",step.tool->name},{"values",params}};
        }
        showPreview(path,findTool("process-container"),{{"steps",effects}},this,!open);
    }
    if(preview){
        preview->setJointSteps(names,row);
        const bool editable=isImage(path)&&!recipe.isEmpty()&&std::all_of(recipe.cbegin(),recipe.cend(),[](const ProcessStep& s){return isImageEditorTool(*s.tool)&&s.tool->id!="panel-psf";});
        preview->editJoint->setVisible(editable);
        preview->editJointRecipe=[this,path,rows]{
            leaveJointPreview();if(preview)preview->hide();
            openFinishing(path,{{"steps",rows},{"reuseEditor",true}});
        };
    }
}
QSize Workspace::shortcutSize() const{
    const auto& a=appearance->current();
    const QFontMetrics fm(qApp->font());
    return {qMax(132,fm.horizontalAdvance("太阳序列后期与延时")+2*a.padH()),
        qMax(62,a.desktopSize()+fm.height()+2*a.padV()+9)};
}
QPoint Workspace::limitShortcut(QPoint pos,QMdiArea* desk) const{
    const auto available=(desk?desk:currentDesk())->viewport()->size()-shortcutSize();
    return {qBound(0,pos.x(),qMax(0,available.width())),qBound(0,pos.y(),qMax(0,available.height()))};
}
Shortcut* Workspace::addShortcut(const Tool& tool,const QVariantMap& params,const QString& title,QPoint pos,QString id,const QVariantMap& spec){
    if(QUuid(id).isNull()||std::any_of(shortcuts.begin(),shortcuts.end(),[&](auto* s){return s->pinId==id;}))
        id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto* icon=new Shortcut(*this,tool,params,title,id,spec);
    icon->setParent(currentDesk()->viewport());shortcuts<<icon;icon->move(pos);icon->show();icon->lower();return icon;
}
void Workspace::pin(const Tool& tool,const QVariantMap& preset,const QString& label,QPoint pos){
    if(pos.isNull()){
        const auto step=shortcutSize()+QSize(8,8);
        int slot=0;const int rows=qMax(1,(currentDesk()->viewport()->height()-16)/step.height());
        do {pos=QPoint(16+(slot/rows)*step.width(),16+(slot%rows)*step.height());++slot;}
        while(std::any_of(shortcuts.begin(),shortcuts.end(),[&](auto* s){return s->geometry().intersects(QRect(pos,shortcutSize()));}));
    }
    addShortcut(tool,preset,label,limitShortcut(pos));savePins();
}
void Workspace::applyShortcut(const QString& id,QMdiSubWindow* target,bool execute){
    for(auto* icon:shortcuts)if(icon->objectName()==id){
        activateDocument(target);
        auto* window=openTool(icon->tool,icon->preset,target->property("asset").toString());
        if(execute||icon->tool.id=="process-container")
            if(auto* run=window->findChild<QPushButton*>("run"))run->click();
        return;
    }
}
void Workspace::arrangeDesktopIcons(){
    const auto step=shortcutSize()+QSize(8,8);
    const int rows=qMax(1,(currentDesk()->viewport()->height()-16)/step.height());
    int slot=0;for(int i=0;i<shortcuts.size();++i){
        if(shortcuts[i]->parentWidget()!=currentDesk()->viewport())continue;
        shortcuts[i]->move(limitShortcut({16+(slot/rows)*step.width(),16+(slot%rows)*step.height()}));++slot;
        shortcuts[i]->lower();
    }
    savePins();
}
void Workspace::savePins(){
    settings.setValue("pins",pinStates());settings.sync();
}
QVariantList Workspace::pinStates(bool portable) const{
    QVariantList list;
    for(auto* s:shortcuts){
        QVariantMap item{{"id",s->tool.id},{"pinId",s->pinId},{"label",s->title},{"params",s->preset},{"x",s->x()},{"y",s->y()}};
        item["desk"]=PaneRegistry::id(s->parentWidget()->parentWidget());
        if(!s->overrideSpec.isEmpty())item["iconOverride"]=portable?icons->portable(s->overrideSpec):s->overrideSpec;
        list<<item;
    }
    return list;
}
static QString pinLabel(const Tool& tool,const QString& saved){
    static const QHash<QString,QStringList> previous{
        {"script-as4",{"AutoStakkert! 4 风格叠加"}},{"analyze",{"帧质量分析"}},
        {"as3",{"导出 AS4 会话"}},{"as3-stack",{"按 AS4 会话叠加"}},
        {"as4-original",{"AS!4 会话叠加"}},{"as4-drizzle",{"AS!4 Drizzle 与重采样"}},
        {"as4-sigma",{"AS!4 Sigma 剔除叠加"}},{"rwv-wavelets",{"联动小波 · 读取 RegiStax RWV"}},
        {"registax-wavelets",{"RegiStax 六层小波参数"}},{"registax-original",{"RegiStax 6 小波与宏"}},
        {"astro-original",{"AstroSurface 局部处理与滤镜"}},{"wj-measurement-time",{"从 WinJUPOS 测量写入 FITS 时间"}}
    };
    const auto normalized=saved.simplified();
    const auto baseName=programBaseName(tool.name).toString().simplified();
    const auto normalizedBase=programBaseName(normalized).toString().simplified();
    if(normalized==baseName||normalizedBase==baseName||previous.value(tool.id).contains(normalized)||previous.value(tool.id).contains(normalizedBase))return tool.name;
    for(const QString prefix:{"AS!4 ","AstroSurface ","PIPP ","ImPPG ","RegiStax ","WinJUPOS "}){
        if(normalized==prefix+baseName||normalized==prefix+tool.name||normalizedBase==prefix+baseName)return tool.name;
    }
    return saved;
}
void Workspace::importPins(const QVariantList& pins){
    for(const auto& entry:pins){
        const auto row=entry.toMap();auto params=row.value("params").toMap();
        const auto* tool=restoreTool(row.value("id").toString(),params);
        if(!tool)continue;
        const auto label=pinLabel(*tool,row.value("label").toString());if(label.isEmpty())continue;
        const auto id=row.value("pinId").toString();
        const auto spec=icons->restore(row.value("iconOverride").toMap());
        const auto pos=limitShortcut({row.value("x").toInt(),row.value("y").toInt()});
        const auto found=std::find_if(shortcuts.begin(),shortcuts.end(),[&](auto* icon){
            return icon->tool.id==tool->id&&icon->title==label&&icon->preset==params&&icon->overrideSpec==spec;
        });
        auto* icon=found==shortcuts.end()?addShortcut(*tool,params,label,pos,id,spec):*found;
        if(auto* desk=panes->desk(row.value("desk").toString()))icon->setParent(desk->viewport());
        icon->move(pos);icon->show();icon->lower();
    }
    savePins();
}
void Workspace::loadPins(){
    bool save=false;
    if(settings.contains("pins")){
        const auto list=settings.value("pins").toList();
        for(const auto& value:list){
            const auto map=value.toMap();auto params=map["params"].toMap();
            if(auto* t=restoreTool(map.value("id").toString(),params)){
                const auto id=map["pinId"].toString();
                auto* icon=addShortcut(*t,params,pinLabel(*t,map["label"].toString()),{map["x"].toInt(),map["y"].toInt()},
                    id,icons->restore(map["iconOverride"].toMap()));
                if(auto* desk=panes->desk(map.value("desk").toString())){
                    icon->setParent(desk->viewport());icon->show();icon->lower();
                }
                save|=icon->pinId!=id;
            }
        }
    }else{
        const auto step=shortcutSize()+QSize(12,10);
        int k=0;for(QString id:{"script-as4","script-derotation","wavelet","wiener","rgbalign","stretch"}){
            const auto* t=findTool(id);addShortcut(*t,{},t->name,{18+(k/3)*step.width(),18+(k%3)*step.height()});++k;
        }
        save=true;
    }
    if(save)savePins();
}
void Workspace::updateAppearance(){
    const auto& s=appearance->current();
    panes->refreshDesks();
    auto* action=s.custom?customThemeAction:s.preset=="night"?nightThemeAction:s.preset=="light"?lightThemeAction:darkThemeAction;
    customThemeAction->setVisible(s.custom||appearance->savedCustom().has_value());action->setChecked(true);
    icons->refreshTheme();
    for(auto* pin:shortcuts){pin->refresh();pin->move(limitShortcut(pin->pos(),qobject_cast<QMdiArea*>(pin->parentWidget()->parentWidget())));}
}
void Workspace::setTheme(WorkspaceTheme theme){
    auto s=appearance->current();s.setPreset(theme==WorkspaceTheme::Dark?"dark":"light");
    QString error;
    if(!appearance->apply(s,true,error)){note(error);return;}
    note(theme==WorkspaceTheme::Dark?"已切换为深色工作台主题":"已切换为浅色高对比主题");
}
void Workspace::saveWorkspaceDialog(bool saveAs){
    auto path=saveAs?QString():currentWorkspacePath;
    if(path.isEmpty()){
        const auto baseDir=currentWorkspacePath.isEmpty()?settings.value("sessionDirectory").toString():currentWorkspacePath;
        path=QFileDialog::getSaveFileName(this,"保存工作区",baseDir,"行星工作区 (*.ppworkspace)");
        if(path.isEmpty())return;
        if(QFileInfo(path).suffix().isEmpty())path+=".ppworkspace";
    }
    QString error;
    int temporaryCount=0;
    if(saveWorkspace(path,error,&temporaryCount)){
        rememberWorkspace(path);
        settings.setValue("sessionDirectory",QFileInfo(path).absolutePath());
        note(temporaryCount?QString("工作区已保存 · %1 项未导出的临时素材仅在本次会话可用").arg(temporaryCount):"工作区已保存  "+path);
    }else QMessageBox::warning(this,"保存工作区失败",error);
}
void Workspace::smoke(const QString& directory){
    resultsDir=QDir(directory).filePath("results");
    const auto options=QCoreApplication::arguments().mid(2);
    const auto sequence=options.isEmpty()?QDir(directory).filePath("输入 序列"):QFileInfo(options.front()).absoluteFilePath();
    if(options.isEmpty())QDir().mkpath(sequence);
    for(int k=0;options.isEmpty()&&k<8;++k){
        QImage img(96,96,QImage::Format_RGB32);
        for(int y=0;y<96;++y)for(int x=0;x<96;++x){
            double radius=std::hypot(x-47-(k%3),y-48);
            int v=radius<28?int(114+55*std::sin(.6*y)+22*std::cos(.42*x)):5;
            img.setPixel(x,y,qRgb(v,v/2+5,v/3));
        }
        if(!img.save(QDir(sequence).filePath(QString("%1.png").arg(k)))){QCoreApplication::exit(3);return;}
    }
    openAsset(sequence);
    auto* timer=new QTimer(this);timer->setInterval(100);
    auto stage=std::make_shared<int>(0);auto seconds=std::make_shared<QElapsedTimer>();seconds->start();
    auto running=std::make_shared<QPointer<QMdiSubWindow>>();
    auto trigger=[this,running](QString id,QString path){
        auto* t=findTool(id);*running=openTool(*t,{},path);
        (*running)->findChild<QPushButton*>("run")->click();
    };
    connect(timer,&QTimer::timeout,this,[=,this]{
        if(seconds->elapsed()>95000){std::cerr<<"UI smoke stage "<<*stage<<" timed out\n"<<log->toPlainText().toStdString();QCoreApplication::exit(4);return;}
        if(*stage==0&&lastAsset&&lastAsset->property("loaded").toBool()){
            if(shortcuts.size()!=6){QCoreApplication::exit(5);return;}
            auto* t=findTool("wavelet");pin(*t,{{"hfGain",97}},"测试预设",{380,220});
            if(settings.value("pins").toList().size()!=7){QCoreApplication::exit(6);return;}
            trigger("stack",sequence);++*stage;
        }else if(*stage==1&&*running&&(*running)->property("completed").toBool()&&isImage(selectedAsset())&&lastAsset->property("loaded").toBool()){
            trigger("wavelet",selectedAsset());++*stage;
        }else if(*stage==2&&*running&&(*running)->property("completed").toBool()&&selectedAsset().endsWith("wavelet.fits")&&lastAsset->property("loaded").toBool()){
            trigger("wiener",selectedAsset());++*stage;
        }else if(*stage==3&&*running&&(*running)->property("completed").toBool()&&selectedAsset().endsWith("wiener.fits")&&lastAsset->property("loaded").toBool()){
            if(options.size()>1){
                const auto docs=area->subWindowList();
                for(auto* w:docs)w->hide();
                for(auto* w:docs){
                    if(w->property("asset").toString()==sequence){w->setGeometry(330,15,560,275);w->show();}
                    if(w->property("asset").toString().endsWith("wavelet.fits")){w->setGeometry(503,308,480,315);w->show();}
                }
                auto* params=openTool(*findTool("wavelet"),{},selectedAsset());params->setGeometry(14,288,480,415);
                area->setActiveSubWindow(params);
                QApplication::processEvents();
                if(!grab().save(options[1])){QCoreApplication::exit(7);return;}
                if(options.size()>2){
                    for(auto* w:area->subWindowList())w->hide();
                    auto* collection=openTool(*findTool("image-container"));
                    collection->setGeometry(12,12,460,276);
                    collection->findChild<QPushButton*>("addOpen")->click();
                    auto recipe=storeSteps({{findTool("wavelet"),{{"hfGain",97}}},{findTool("wiener"),{}}});
                    auto* chain=openTool(*findTool("process-container"),{{"steps",recipe}});
                    chain->setGeometry(12,302,460,382);
                    auto* steps=chain->findChild<QListWidget*>();steps->setCurrentRow(0);steps->itemClicked(steps->item(0));
                    auto* editor=area->activeSubWindow();editor->setGeometry(482,302,490,390);
                    editor->findChild<QPushButton*>("previewButton")->click();preview->setGeometry(482,12,490,276);
                    ++*stage;return;
                }
            }
            timer->stop();std::cout<<"Passed desktop sequence, stack, wavelet, Wiener, result windows and preset checks.\n";QCoreApplication::exit(0);
        }else if(*stage==4&&preview&&preview->property("loaded").toBool()){
            timer->stop();QApplication::processEvents();
            QCoreApplication::exit(grab().save(options[2])?0:7);
        }
    });timer->start();
}
