#include "workspace.h"
#include "workspace_state.h"
#include "workspace_support.h"
#include "workspace_icons.h"
#include "catalog_consolidation.h"
#include "asset_input.h"
#include "process_drag.h"
#include "image_view.h"
#include "preview_client.h"
#include "preview_window.h"
#include "processing_queue.h"
#include "process_job.h"
#include "core.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QtWidgets>
#include <QScreen>
#include <QStandardPaths>
#include <QWindow>
#include <algorithm>
#include <iostream>

namespace {
constexpr QSize shortcutSize(132,74);
constexpr int layoutFontPixels=12;

constexpr struct {
    int pixels;
    const char* label;
} interfaceFontChoices[]={
    {0,"自动（随屏幕）"},
    {12,"紧凑"},
    {14,"标准"},
    {17,"较大"},
    {20,"特大"},
};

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
    const auto path=bundledFile(relativePath);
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

static QString colorFor(const Tool& t) {
    if(t.group=="素材与标定") return "#68c7b8";
    if(t.group=="图像几何") return "#7eb2e8";
    if(t.group=="分析与叠加") return "#88a4f0";
    if(t.group=="锐化与降噪") return "#b896ec";
    if(t.group=="亮度与背景") return "#e0ba72";
    if(t.group=="颜色与通道") return "#e28fa7";
    if(t.group=="图像分析与测量") return "#77cca0";
    if(t.group=="行星测量与自转") return "#e39d6c";
    if(t.group=="时间序列") return "#d6b274";
    if(t.group=="观测与天体图鉴") return "#7bc9df";
    if(t.group=="脚本") return "#a3c979";
    if(t.group=="容器") return "#98adc7";
    return "#c19ede";
}
QIcon glyph(const Tool& t) {
    QIcon icon;
    const QColor accent(colorFor(t));
    for (const int ratio : {1,2}) {
        QPixmap pixels(48*ratio,48*ratio);
        pixels.setDevicePixelRatio(ratio);
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        painter.setRenderHints(QPainter::Antialiasing|QPainter::TextAntialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#302d37"));
        painter.drawRoundedRect(QRectF(1,1,46,46),11,11);
        painter.setPen(accent);
        auto font=QFontDatabase::systemFont(QFontDatabase::GeneralFont);
        font.setPixelSize(t.mark.size()>2?17:24);
        font.setWeight(QFont::DemiBold);
        painter.setFont(font);
        painter.drawText(QRect(0,0,48,48),Qt::AlignCenter,t.mark);
        painter.end();
        icon.addPixmap(pixels);
    }
    return icon;
}
class Desk final : public QMdiArea {
    bool showGrid=true;
public:
    std::function<void(QPoint,QString)> movePin;
    std::function<void(QString)> open;
    Desk() { setAcceptDrops(true); setBackground(palette().color(QPalette::AlternateBase)); }
    void setIdle(bool idle) {
        if (showGrid==idle) return;
        showGrid=idle;
        viewport()->update();
    }
protected:
    void paintEvent(QPaintEvent* event) override {
        QMdiArea::paintEvent(event);
        if (!showGrid) return;
        const auto bounds=event->rect();
        constexpr int step=23;
        auto dot=palette().color(QPalette::WindowText);
        dot.setAlpha(24);
        QPainter painter(viewport());
        painter.setPen(dot);
        for (int y=bounds.top()/step*step+step/2;y<=bounds.bottom();y+=step)
            for (int x=bounds.left()/step*step+step/2;x<=bounds.right();x+=step)
                painter.drawPoint(x,y);
    }
    void changeEvent(QEvent* event) override {
        QMdiArea::changeEvent(event);
        if(event->type()==QEvent::PaletteChange)setBackground(palette().color(QPalette::AlternateBase));
    }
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
    // Keep saved positions in the original desktop coordinates at every font size.
    QPoint layoutPosition;
public:
    Workspace& host;
    const Tool& tool;
    QVariantMap preset;
    QString title;
    Shortcut(Workspace& host,const Tool& tool,QVariantMap preset,QString title,QPoint position)
      : QToolButton(host.area->viewport()),layoutPosition(position),host(host),tool(tool),preset(std::move(preset)),title(std::move(title)) {
        setObjectName("desktopShortcut-"+QUuid::createUuid().toString(QUuid::Id128));
        setIcon(glyph(tool));
        setToolButtonStyle(Qt::ToolButtonTextUnderIcon);setAutoRaise(true);
        setProperty("desktopShortcut",true);
        updateSize();
        setContextMenuPolicy(Qt::CustomContextMenu);
        connect(this,&QWidget::customContextMenuRequested,this,[this](QPoint pt){
            QMenu menu;menu.setObjectName("desktopIconMenu");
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
    QPoint savedPosition() const { return layoutPosition; }
    void moveTo(QPoint position) {
        layoutPosition=position;
        positionOnDesktop();
    }
    void positionOnDesktop() {
        const auto position=layoutPosition*host.interfaceScale();
        const auto room=parentWidget()->size()-size();
        move(qBound(0,position.x(),qMax(0,room.width())),qBound(0,position.y(),qMax(0,room.height())));
    }
    void updateSize() {
        const auto scale=host.interfaceScale();
        setIconSize(QSize(27,27)*scale);
        setFixedSize(shortcutSize*scale);
        positionOnDesktop();
        updateLabel();
    }
    void updateLabel(){
        const auto metrics=fontMetrics();
        const int available=width()-10;
        auto label=metrics.elidedText(title,Qt::ElideRight,available);
        if(title.endsWith(experimentalProgramSuffix)){
            const int nameWidth=available-metrics.horizontalAdvance(experimentalProgramSuffix.toString());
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
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter||event->key()==Qt::Key_Space) {
            if (!event->isAutoRepeat()) host.openTool(tool,preset);
            event->accept();
            return;
        }
        QToolButton::keyPressEvent(event);
    }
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
    auto* window=area->addSubWindow(view,controls|extraFlags);
    window->installEventFilter(this);
    connect(window,&QWidget::windowTitleChanged,this,&Workspace::scheduleWindowRefresh);
    connect(window,&QObject::destroyed,this,&Workspace::scheduleWindowRefresh,Qt::QueuedConnection);
    scheduleWindowRefresh();
    return window;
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
Workspace::Workspace(const QString& settingsPath) : settings(settingsPath,QSettings::IniFormat) {
    setWindowTitle("PlanetProcessing "+QStringLiteral(PP_VERSION_STRING)+" · 行星后期工作台");resize(1280,820);
    if(settings.contains("appearance/theme")){
        const auto savedTheme=settings.value("appearance/theme").toString();
        const auto mode=savedTheme=="light"?WorkspaceTheme::Light:WorkspaceTheme::Dark;
        if(qApp&&mode!=currentWorkspaceTheme())applyWorkspaceTheme(*qApp,mode);
    }
    const int savedFontPixels=settings.value("appearance/fontPixels").toInt();
    for(const auto& choice:interfaceFontChoices)
        if(savedFontPixels==choice.pixels)preferredFontPixels=savedFontPixels;
    updateInterfaceFont(screen());
    auto* workbench=new QWidget(this);
    auto* workbenchLayout=new QVBoxLayout(workbench);
    workbenchLayout->setContentsMargins(0,0,0,0);
    workbenchLayout->setSpacing(0);
    auto* windowStrip=new QWidget(workbench);
    windowStrip->setObjectName("windowStrip");
    auto* stripLayout=new QHBoxLayout(windowStrip);
    stripLayout->setContentsMargins(7,3,6,4);
    stripLayout->setSpacing(4);
    auto* stripLabel=new QLabel("工作区",windowStrip);
    stripLabel->setObjectName("windowStripLabel");
    stripLayout->addWidget(stripLabel);
    windowTabs=new QTabBar(windowStrip);
    windowTabs->setObjectName("windowTabs");
    windowTabs->setAccessibleName("已打开窗口");
    windowTabs->setDocumentMode(true);
    windowTabs->setDrawBase(false);
    windowTabs->setExpanding(false);
    windowTabs->setElideMode(Qt::ElideMiddle);
    windowTabs->setUsesScrollButtons(true);
    windowTabs->hide();
    stripLayout->addWidget(windowTabs,1);
    workbenchLayout->addWidget(windowStrip);
    auto* desk=new Desk;
    area=desk;
    workbenchLayout->addWidget(area,1);
    setCentralWidget(workbench);
    auto activateTab=[this](int index){
        if (auto* window=openWindowTabs.value(index).data()) {
            revealWindow(window);
            area->setActiveSubWindow(window);
            window->raise();
        }
    };
    connect(windowTabs,&QTabBar::currentChanged,this,activateTab);
    connect(windowTabs,&QTabBar::tabBarClicked,this,[this,activateTab](int index){
        if (auto* window=openWindowTabs.value(index).data(); window&&(window->isShaded()||window->isMinimized()))
            activateTab(index);
    });
    area->viewport()->installEventFilter(this);
    previewClient=new PreviewClient(this);
    resultsDir=settings.value("results",QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).filePath("PlanetProcessing")).toString();
    desk->movePin=[this](QPoint pos,QString id){
        for(auto* s:shortcuts) if(s->objectName()==id){
            const auto room=area->viewport()->size()-s->size();
            const QPoint position(qBound(0,pos.x()-s->width()/2,qMax(0,room.width())),
                                  qBound(0,pos.y()-s->height()/2,qMax(0,room.height())));
            s->moveTo(position/interfaceScale());
            s->lower();savePins();break;
        }
    };
    desk->open=[this](const QString& path){openAsset(path);};
    auto* fileMenu=menuBar()->addMenu("文件");
    auto* open=fileMenu->addAction("打开图像或录像…",this,&Workspace::pickFiles,QKeySequence::Open);
    auto* folder=fileMenu->addAction("打开图像序列目录…",this,&Workspace::pickFolder);
    fileMenu->addAction("打开工作区…",this,[this]{
        const auto path=QFileDialog::getOpenFileName(this,"打开工作区",settings.value("sessionDirectory").toString(),"行星工作区 (*.ppworkspace)");
        if(!path.isEmpty())openAsset(path);
    });
    addRecentMenu(fileMenu,"最近打开的素材","recentAssetFiles");
    addRecentMenu(fileMenu,"最近打开的工作区","recentWorkspaceFiles");
    bundledExamplePath=QFileInfo(bundledFile("examples/木星实拍/木星处理.ppworkspace")).canonicalFilePath();
    if(!bundledExamplePath.isEmpty())fileMenu->addAction("打开木星实拍示例",this,[this]{openAsset(bundledExamplePath);});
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
    fileMenu->addAction("图像另存为…",this,&Workspace::exportImage);
    fileMenu->addSeparator();
    fileMenu->addAction("选择结果目录…",this,[this]{auto path=QFileDialog::getExistingDirectory(this,"选择结果目录",resultsDir);
        if(!path.isEmpty()){resultsDir=path;settings.setValue("results",path);note("结果目录  "+path);}});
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
    auto* tileAction=windows->addAction("平铺窗口",area,&QMdiArea::tileSubWindows);
    windows->addAction("层叠窗口",area,&QMdiArea::cascadeSubWindows);
    auto* themeMenu=windows->addMenu("界面主题");
    auto* themeGroup=new QActionGroup(themeMenu);
    darkThemeAction=themeMenu->addAction("深色工作台（默认）",this,[this]{setTheme(WorkspaceTheme::Dark);});
    lightThemeAction=themeMenu->addAction("浅色高对比",this,[this]{setTheme(WorkspaceTheme::Light);});
    darkThemeAction->setCheckable(true);lightThemeAction->setCheckable(true);
    darkThemeAction->setObjectName("themeDark");lightThemeAction->setObjectName("themeLight");
    themeGroup->addAction(darkThemeAction);themeGroup->addAction(lightThemeAction);
    darkThemeAction->setChecked(currentWorkspaceTheme()==WorkspaceTheme::Dark);
    lightThemeAction->setChecked(currentWorkspaceTheme()==WorkspaceTheme::Light);
    auto* sizeMenu=windows->addMenu("界面字号");
    sizeMenu->setObjectName("interfaceFontSizeMenu");
    auto* sizeGroup=new QActionGroup(sizeMenu);
    for(const auto& choice:interfaceFontChoices){
        auto* action=sizeMenu->addAction(QString::fromUtf8(choice.label),this,[this,pixels=choice.pixels]{
            preferredFontPixels=pixels;
            settings.setValue("appearance/fontPixels",pixels);
            settings.sync();
            updateInterfaceFont(screen());
        });
        action->setData(choice.pixels);
        action->setCheckable(true);
        sizeGroup->addAction(action);
        action->setChecked(choice.pixels==preferredFontPixels);
    }
    auto* switcher=windows->addMenu("切换到已打开窗口");
    connect(switcher,&QMenu::aboutToShow,this,[this,switcher]{
        switcher->clear();
        for(auto* w:area->subWindowList(QMdiArea::ActivationHistoryOrder)){
            if(!w->isVisible())continue;
            auto* entry=switcher->addAction(w->windowTitle());entry->setCheckable(true);entry->setChecked(w==area->activeSubWindow());
            connect(entry,&QAction::triggered,w,[this,w]{revealWindow(w);area->setActiveSubWindow(w);w->raise();});
        }
    });
    auto* help=menuBar()->addMenu("帮助");
    help->addAction("快捷键速查…",this,[this]{showShortcutGuide(this);})->setObjectName("shortcutGuide");
    help->addAction("快速上手指南…",this,[this]{openHelpFile(this,"README.md");})->setObjectName("quickStartGuide");
    help->addAction("六套软件菜单与参数对照…",this,[this]{openHelpFile(this,"docs/menu-audit-0.15.0.html");});
    help->addSeparator();
    help->addAction("关于 PlanetProcessing…",this,[this]{showAboutPlanetProcessing(this);})->setObjectName("aboutPlanetProcessing");
    auto* libraryDock=setupProgramLibrary();
    auto* showLibrary=libraryDock->toggleViewAction();
    showLibrary->setObjectName("toggleProgramLibrary");
    windows->addAction(showLibrary);
    auto* containerMenu=windows->addMenu("容器");
    containerMenu->addAction("图像容器",this,[this]{openTool(*findTool("image-container"));});
    containerMenu->addAction("程序容器",this,[this]{openTool(*findTool("process-container"));});
    using I=WorkspaceIcon;
    auto* toolbar=addToolBar("工作台");
    toolbar->setObjectName("workspaceToolbar");
    toolbar->setMovable(false);
    toolbar->setFloatable(false);
    auto addCommand=[toolbar](QAction* action,I icon,const QString& label=QString(),
                              QPalette::ColorRole role=QPalette::WindowText){
        action->setIcon(workspaceSymbol(icon,role));
        action->setIconVisibleInMenu(false);
        if (!label.isEmpty()) action->setIconText(label);
        toolbar->addAction(action);
        auto* button=qobject_cast<QToolButton*>(toolbar->widgetForAction(action));
        button->setToolButtonStyle(label.isEmpty()?Qt::ToolButtonIconOnly:Qt::ToolButtonTextBesideIcon);
        return button;
    };
    addCommand(open,I::Open,"打开素材",QPalette::HighlightedText)->setObjectName("openMediaButton");
    addCommand(folder,I::Sequence,"打开序列");
    addCommand(saveWs,I::Save,"保存工作区");
    toolbar->addSeparator();
    addCommand(undoImage,I::Undo);
    addCommand(redoImage,I::Redo);
    auto* spacer=new QWidget(toolbar);
    spacer->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
    toolbar->addWidget(spacer);
    auto* containers=new QToolButton(toolbar);
    containers->setText("容器");
    containers->setToolButtonStyle(Qt::ToolButtonTextOnly);
    containers->setPopupMode(QToolButton::InstantPopup);
    containers->setMenu(containerMenu);
    toolbar->addWidget(containers);
    addCommand(showLibrary,I::Sidebar);
    addCommand(tileAction,I::Tile);
    addCommand(location,I::Folder);
    toolbar->addSeparator();
    toggleThemeAction=new QAction(this);
    toggleThemeAction->setObjectName("toggleTheme");
    toggleThemeAction->setText(currentWorkspaceTheme()==WorkspaceTheme::Dark?"切换到浅色主题":"切换到深色主题");
    connect(toggleThemeAction,&QAction::triggered,this,[this]{
        setTheme(currentWorkspaceTheme()==WorkspaceTheme::Dark?WorkspaceTheme::Light:WorkspaceTheme::Dark);
    });
    addCommand(toggleThemeAction,currentWorkspaceTheme()==WorkspaceTheme::Dark?I::Sun:I::Moon);
    auto fitToolbar=[this,toolbar]{
        const auto size=QSize(16,16)*interfaceScale();
        toolbar->setIconSize(size);
        windowTabs->setIconSize(size);
    };
    connect(this,&Workspace::interfaceSizeChanged,toolbar,fitToolbar);
    fitToolbar();
    auto* logDock=new QDockWidget("处理记录",this);log=new QPlainTextEdit;log->setReadOnly(true);log->setMaximumBlockCount(400);
    logDock->setWidget(log);addDockWidget(Qt::BottomDockWidgetArea,logDock);logDock->hide();windows->addAction(logDock->toggleViewAction());
    connect(area,&QMdiArea::subWindowActivated,this,[this](QMdiSubWindow* w){
        scheduleWindowRefresh();
        if(dynamic_cast<AssetWindow*>(w)&&!w->property("asset").toString().isEmpty()){
            lastAsset=w;
            syncAssets();
        }
        updateHistoryActions();
    });
    auto* assetCount=new QLabel;
    assetCount->setObjectName("workspaceMediaCount");
    auto countAssets=[assetCount](const QStringList& paths){assetCount->setText(QString("%1 个素材").arg(paths.size()));};
    connect(this,&Workspace::assetSelectionChanged,assetCount,countAssets);
    countAssets({});
    statusBar()->addPermanentWidget(assetCount);
    statusBar()->showMessage("就绪");
    loadPins();
    scheduleWindowRefresh();
}
void Workspace::showEvent(QShowEvent* event){
    QMainWindow::showEvent(event);
    if(auto* window=windowHandle()){
        connect(window,&QWindow::screenChanged,this,&Workspace::watchScreen,Qt::UniqueConnection);
        watchScreen(window->screen());
    }
    scheduleWindowRefresh();
}

bool Workspace::eventFilter(QObject* watched,QEvent* event){
    if(event->type()==QEvent::Resize&&area&&watched==area->viewport()){
        for(auto* shortcut:shortcuts)shortcut->positionOnDesktop();
        const auto available=area->viewport()->size();
        for(auto* window:area->subWindowList())if(window->property("stackWorkspace").toBool()&&!window->isMaximized()){
            window->resize(window->size().boundedTo(available));
            const auto room=available-window->size();
            window->move(qBound(0,window->x(),qMax(0,room.width())),qBound(0,window->y(),qMax(0,room.height())));
        }
    }
    if((event->type()==QEvent::Show||event->type()==QEvent::Hide)&&qobject_cast<QMdiSubWindow*>(watched))
        scheduleWindowRefresh();
    return QMainWindow::eventFilter(watched,event);
}

void Workspace::scheduleWindowRefresh(){
    if (windowRefreshPending) return;
    windowRefreshPending=true;
    QTimer::singleShot(0,this,&Workspace::refreshWindowTabs);
}

void Workspace::refreshWindowTabs(){
    windowRefreshPending=false;
    const QSignalBlocker updates(windowTabs);
    for (int i=int(openWindowTabs.size())-1;i>=0;--i) {
        if (openWindowTabs[i]&&!openWindowTabs[i]->isHidden()) continue;
        openWindowTabs.removeAt(i);
        windowTabs->removeTab(i);
    }
    for (auto* window : area->subWindowList()) {
        if (window->isHidden()) continue;
        const auto title=window->windowTitle();
        int index=int(openWindowTabs.indexOf(window));
        if (index<0) {
            const auto icon=window->property("asset").toString().isEmpty()?WorkspaceIcon::Tool:WorkspaceIcon::Image;
            index=windowTabs->addTab(workspaceSymbol(icon,QPalette::PlaceholderText),title);
            openWindowTabs.append(window);
            auto* close=new QToolButton(windowTabs);
            close->setObjectName("windowTabClose");
            close->setAccessibleName("关闭窗口");
            close->setToolTip("关闭");
            close->setIcon(workspaceSymbol(WorkspaceIcon::Close,QPalette::PlaceholderText));
            close->setIconSize(QSize(13,13));
            connect(close,&QToolButton::clicked,window,&QWidget::close);
            windowTabs->setTabButton(index,QTabBar::RightSide,close);
        }
        if (windowTabs->tabText(index)!=title) windowTabs->setTabText(index,title);
        windowTabs->setTabToolTip(index,title);
    }
    if (auto* active=area->activeSubWindow()) windowTabs->setCurrentIndex(int(openWindowTabs.indexOf(active)));
    windowTabs->setVisible(!openWindowTabs.isEmpty());
    static_cast<Desk*>(area)->setIdle(openWindowTabs.isEmpty());
}

void Workspace::watchScreen(QScreen* display){
    disconnect(screenGeometryConnection);
    if(display)
        screenGeometryConnection=connect(display,&QScreen::availableGeometryChanged,this,
                                         [this,display]{updateInterfaceFont(display);});
    updateInterfaceFont(display);
}

void Workspace::updateInterfaceFont(QScreen* display){
    auto font=QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    const auto available=display?display->availableSize():QSize();
    const int pixels=preferredFontPixels?preferredFontPixels:
        qMax(automaticWorkspaceFontPixels(available),QFontInfo(font).pixelSize());
    font.setPixelSize(pixels);
    const bool changed=pixels!=interfaceFontPixels;
    interfaceFontPixels=pixels;
    applyWorkspaceFont(*qApp,font);
    if(!changed)return;
    for(auto* shortcut:shortcuts)shortcut->updateSize();
    emit interfaceSizeChanged();
}

qreal Workspace::interfaceScale() const { return qreal(interfaceFontPixels)/layoutFontPixels; }

void Workspace::closeEvent(QCloseEvent* event){
    auto& queue=ProcessingQueue::instance();
    const auto tasks=queue.tasks();
    if(tasks.isEmpty()){QMainWindow::closeEvent(event);return;}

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
    QMainWindow::closeEvent(event);
}
void Workspace::note(const QString& message){log->appendPlainText(QTime::currentTime().toString("HH:mm:ss")+"  "+message);statusBar()->showMessage(message);}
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
            if(icon->tool.id=="process-container")return restoreSteps(icon->preset["steps"].toList());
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
    if(recipe.isEmpty())preview->request(path,tool,params,source,debounce,sequenceFrame);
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
        preview->move(qMax(0,area->viewport()->width()-preview->width()-12),12);
    }
    if(!debounce){
        revealWindow(preview);
        preview->raise();
    }
    return true;
}
void Workspace::bindPreviewButton(QPushButton* button,const Tool& tool,AssetInput* input,std::function<QVariantMap()> values,
                                  PreviewWindow* embedded){
    button->setCheckable(true);
    button->setToolTip("按下将此步骤加入预览，再点一次撤去此步骤。多个步骤按加入顺序执行。");
    connect(button,&QPushButton::toggled,this,[this,button,&tool,input,values,embedded](bool on){
        if(on){previewSteps.push_back({button,input,&tool,values(),embedded});refreshJointPreview(true,int(previewSteps.size())-1);}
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
        if(step.embedded)step.embedded->setJointSteps({},-1);
    }
    previewSteps.clear();if(preview)preview->setJointSteps({},-1);
}
PreviewWindow* Workspace::jointPreview() const{
    for(const auto& step:previewSteps)if(step.toggle&&step.embedded)return step.embedded;
    return preview;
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
    QVector<ProcessStep> recipe;
    QStringList names;
    for(const auto& step:previewSteps){
        names<<step.tool->name;
        if(step.tool->id=="process-container")recipe.append(restoreSteps(step.params.value("recipe").toList()));
        else recipe.push_back({step.tool,step.params});
    }
    const bool fast=!recipe.isEmpty()&&std::all_of(recipe.cbegin(),recipe.cend(),[](const ProcessStep& step){
        const auto& tool=*step.tool;
        return tool.engine==Engine::Image&&tool.input==Input::Image&&
               !hasMultipleChannelOutputs(tool,step.values)&&
               !QStringList{"latitude-convert","surface-distance","longitude-rate","wj-measurement-time"}.contains(tool.id);
    });
    const auto& first=previewSteps.first();
    const auto active = selectedAsset();
    auto path = first.input && (!fast || previewSteps.size() == 1 || active.isEmpty()) ? first.input->path() : active;
    if (fast) {
        // In a direct image pipeline, RGB assembly receives R from the primary
        // input. Use the explicit R selection even when the assembly is a later step.
        for (const auto& step : previewSteps) {
            if (step.tool->id == "rgb-combine" && step.input && step.input->hasHeldPath() && !step.input->path().isEmpty()) {
                path = step.input->path();
                break;
            }
        }
    }
    if(auto* embedded=jointPreview();embedded&&embedded!=preview){
        if(preview&&preview->follows(this))preview->hide();
        embedded->requestJob(path,recipe,this,!open);
        embedded->setJointSteps(names.size()>1?names:QStringList{},row);
        return;
    }
    open=open||!preview||!preview->follows(this);
    if((!fast||!isImage(path))&&!recipe.isEmpty()){
        showPreview(path,nullptr,{},this,!open,-1,recipe);
    }else if(previewSteps.size()==1&&first.tool->id!="process-container"){
        showPreview(path,first.tool,first.params,this,!open);
    }else{
        QVariantList effects;
        for(const auto& step:recipe){
            QVariantMap params;
            for(const auto& field:step.tool->fields)params[field.key]=step.values.value(field.key,field.initial);
            effects<<QVariantMap{{"id",step.tool->command},{"name",step.tool->name},{"values",params}};
        }
        showPreview(path,findTool("process-container"),{{"steps",effects}},this,!open);
    }
    if(preview)preview->setJointSteps(names,row);
}
void Workspace::pin(const Tool& tool,const QVariantMap& preset,const QString& label,QPoint pos){
    if(pos.isNull()){
        int slot=0;const int rows=qMax(2,int(area->viewport()->height()/interfaceScale())/86);
        do {pos=QPoint(16+(slot/rows)*138,16+(slot%rows)*82);++slot;}
        while(std::any_of(shortcuts.begin(),shortcuts.end(),[pos](auto* s){
            return QRect(s->savedPosition(),shortcutSize).contains(pos+QPoint(40,24));
        }));
    }
    addShortcut(tool,preset,label,pos);
    savePins();
}
void Workspace::addShortcut(const Tool& tool,const QVariantMap& preset,const QString& label,QPoint position){
    auto* icon=new Shortcut(*this,tool,preset,label,position);
    shortcuts<<icon;
    icon->show();
    icon->lower();
}
void Workspace::applyShortcut(const QString& id,QMdiSubWindow* target,bool execute){
    for(auto* icon:shortcuts)if(icon->objectName()==id){
        auto* window=openTool(icon->tool,icon->preset,target->property("asset").toString());
        if(execute||icon->tool.id=="process-container")
            if(auto* run=window->findChild<QPushButton*>("run"))run->click();
        return;
    }
}
void Workspace::arrangeDesktopIcons(){
    const int rows=qMax(1,(int(area->viewport()->height()/interfaceScale())-16)/82);
    for(int i=0;i<shortcuts.size();++i){
        shortcuts[i]->moveTo({16+(i/rows)*138,16+(i%rows)*82});
        shortcuts[i]->lower();
    }
    savePins();
}
void Workspace::savePins(){
    settings.setValue("pins",pinStates());settings.sync();
}
QVariantList Workspace::pinStates() const{
    QVariantList list;
    for(auto* s:shortcuts){
        const auto pos=s->savedPosition();
        list<<QVariantMap{{"id",s->tool.id},{"label",s->title},{"params",s->preset},{"x",pos.x()},{"y",pos.y()}};
    }
    return list;
}
static QString pinLabel(const Tool& tool,const QString& saved){
    static const QHash<QString,QStringList> previous{
        {"script-as4",{"AutoStakkert! 4 风格叠加","序列分析与叠加"}},{"analyze",{"帧质量分析"}},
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
        const QPoint pos(row.value("x").toInt(),row.value("y").toInt());
        auto found=std::find_if(shortcuts.begin(),shortcuts.end(),[&](auto* icon){return icon->tool.id==tool->id&&icon->title==label&&icon->preset==params;});
        if(found==shortcuts.end())addShortcut(*tool,params,label,pos);else (*found)->moveTo(pos);
    }
    savePins();
}
void Workspace::loadPins(){
    if(settings.contains("pins")){
        auto list=settings.value("pins").toList();
        if(!settings.value("removedBundledExamplePin").toBool()&&!bundledExamplePath.isEmpty()){
            QFile file(bundledExamplePath);
            if(file.open(QIODevice::ReadOnly)){
                // Remove the original imported sample once, including its saved position.
                const auto example=QJsonDocument::fromJson(file.readAll()).object()["pins"].toVariant().toList();
                for(const auto& pin:example)if(pin.toMap().value("id")=="process-container")list.removeAll(pin);
                settings.setValue("removedBundledExamplePin",true);
            }
        }
        for(const auto& value:list){auto map=value.toMap();auto params=map["params"].toMap();if(auto* t=restoreTool(map.value("id").toString(),params)){
            QPoint pos(map["x"].toInt(),map["y"].toInt());addShortcut(*t,params,pinLabel(*t,map["label"].toString()),pos);
        }}
    }else{
        settings.setValue("removedBundledExamplePin",true);
        int k=0;for(QString id:{"script-as4","script-derotation","wavelet","wiener","rgbalign","stretch"}){
            const auto* t=findTool(id);addShortcut(*t,{},t->name,{18+(k/3)*145,18+(k%3)*84});++k;
        }
    }
    savePins();
}

void Workspace::setTheme(WorkspaceTheme theme){
    if(qApp)applyWorkspaceTheme(*qApp,theme);
    settings.setValue("appearance/theme",theme==WorkspaceTheme::Light?"light":"dark");
    settings.sync();
    if(darkThemeAction)darkThemeAction->setChecked(theme==WorkspaceTheme::Dark);
    if(lightThemeAction)lightThemeAction->setChecked(theme==WorkspaceTheme::Light);
    const bool dark=theme==WorkspaceTheme::Dark;
    toggleThemeAction->setText(dark?"切换到浅色主题":"切换到深色主题");
    toggleThemeAction->setIcon(workspaceSymbol(dark?WorkspaceIcon::Sun:WorkspaceIcon::Moon));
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
    if(saveWorkspace(path,error)){
        currentWorkspacePath=path;
        settings.setValue("sessionDirectory",QFileInfo(path).absolutePath());
        note("工作区已保存  "+path);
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
