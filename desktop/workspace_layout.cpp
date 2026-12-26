#include "workspace_layout.h"
#include "layout_hosts.h"
#include "workspace.h"
#include "workspace_state.h"
#include "workspace_paths.h"
#include "preview_window.h"
#include "processing_queue.h"
#include "document_manager.h"
using namespace DockLayout;

namespace {
class EmbeddedWindow final : public QMdiArea {
public:
    QPointer<QMdiSubWindow> frame;
    EmbeddedWindow(){
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    void fit(){if(frame&&frame->mdiArea()==this)frame->setGeometry(viewport()->rect());}
    void resizeEvent(QResizeEvent* e) override{QMdiArea::resizeEvent(e);fit();}
};
class Group final : public QTabWidget {
public:
    using QTabWidget::QTabWidget;
    QSize minimumSizeHint() const override{return {116,78};}
};
QString selectedTab(QTabWidget* group){
    return group->tabBar()->tabData(group->currentIndex()).toString();
}
QJsonObject screenState(QWidget* w){
    auto* screen=w->screen();auto normal=w->isMaximized()?w->normalGeometry():w->geometry();
    return {{"screen",screen->name()},{"normalRect",rect(normal)},{"maximized",w->isMaximized()},
            {"savedAvailableGeometry",rect(screen->availableGeometry())}};
}
QRect visibleRect(QJsonObject record){
    auto r=rect(record["normalRect"]);auto* screen=QGuiApplication::primaryScreen();int best=0;
    for(auto* s:QGuiApplication::screens()){
        if(!s->name().isEmpty()&&s->name()==record["screen"]){screen=s;break;}
        auto overlap=s->availableGeometry().intersected(r);
        if(!overlap.isEmpty()&&overlap.width()*overlap.height()>best){best=overlap.width()*overlap.height();screen=s;}
    }
    const auto available=screen->availableGeometry();
    auto mapped=migrate(r,rect(record["savedAvailableGeometry"]),available);
    return migrate(mapped,{},available.adjusted(4,28,-4,-4));
}
void positionWindow(QWidget* w,QJsonObject record){
    auto r=visibleRect(record);
    if(w->isMaximized())w->setWindowState(Qt::WindowNoState);
    w->setGeometry(r);
    if(record["maximized"].toBool())w->setWindowState(Qt::WindowMaximized);
    w->setProperty("available",w->screen()->availableGeometry());
}
QRect expanded(QMdiSubWindow* w){
    QRect r=w->geometry();
    if(w->isShaded()||w->isMaximized()||w->isMinimized()){
        auto normal=w->property("expandedGeometry").toRect();
        if(normal.isValid())r=normal;
        if(w->isShaded())r.moveTopLeft(w->pos());
    }
    return r;
}
QStringList treeIds(QJsonObject l){
    auto ids=panes(l["root"].toObject());
    for(auto f:l["floating"].toArray())ids<<panes(f.toObject()["root"].toObject());
    return ids;
}
}

LayoutController::LayoutController(Workspace& parent,QMenu* windows):QObject(&parent),owner(parent){
    owner.panes=this;owner.setProperty("available",owner.screen()->availableGeometry());
    directory=workspaceResource(&owner,"layouts");
    parking=new QWidget(&owner);parking->hide();
    auto* main=new SplitDockWorkspace(&owner);roots.insert({},main);owner.setCentralWidget(main);
    installDesk("workspace-desk","自由桌面 A");
    for(const auto& pair:QList<QPair<QString,QString>>{{"program-library","programLibraryDock"},{"processing-queue","processingQueueDock"},{"processing-log","processingLogDock"}}){
        auto* dock=owner.findChild<QDockWidget*>(pair.second);
        owner.removeDockWidget(dock);dock->setParent(parking,Qt::Widget);
        dock->setFeatures(QDockWidget::DockWidgetClosable);
        auto* blank=new QWidget;blank->setFixedHeight(0);dock->setTitleBarWidget(blank);
        registry.add(pair.first,"panel",dock);
        auto* toggle=dock->toggleViewAction();
        disconnect(toggle,nullptr,dock,nullptr);toggle->setEnabled(true);toggle->setChecked(false);
        connect(toggle,&QAction::triggered,this,[this,id=pair.first](bool on){
            if(on||state["hidden"].toArray().contains(id))activate(id);else if(!locked())hidePane(id);
        });
    }
    for(auto* dock:owner.findChildren<QDockWidget*>()){
        auto id=dock->property("studioId").toString();if(id.isEmpty())continue;
        dock->setParent(parking,Qt::Widget);dock->setFeatures(QDockWidget::NoDockWidgetFeatures);
        auto* blank=new QWidget;blank->setFixedHeight(0);dock->setTitleBarWidget(blank);
        registry.add(id,"panel",dock);
    }
    auto* bar=owner.findChild<QToolBar*>("workspaceToolbar");
    owner.removeToolBar(bar);bar->setParent(parking,Qt::Widget);
    registry.add("workspace-toolbar","toolbar",bar);
    auto* grip=new QLabel(" ⠿ ");grip->setCursor(Qt::ArrowCursor);grip->setToolTip("按住并拖动工具栏 · 右键设置布局或编辑按钮");
    grip->setProperty("gripPane","workspace-toolbar");grip->setObjectName("toolbarGrip");
    bar->insertWidget(bar->actions().first(),grip);
    setupMenus(windows);
    const auto startup=owner.settings.value("layoutStartup","last").toString();
    if(!((startup=="last"&&load(directory+"/last.json",false))||
        (startup!="factory"&&load(directory+"/default.json",false))))restore(factory(),false,false);
    auto watch=[this](QScreen* screen){
        connect(screen,&QScreen::availableGeometryChanged,this,[this]{repairScreens();});
        connect(screen,&QScreen::logicalDotsPerInchChanged,this,[this]{repairScreens();});
    };
    for(auto* screen:qApp->screens())watch(screen);
    connect(qApp,&QGuiApplication::screenAdded,this,watch);
    connect(qApp,&QGuiApplication::screenRemoved,this,[this]{QTimer::singleShot(0,this,&LayoutController::repairScreens);});
    auto* summary=new QLabel;summary->setObjectName("workspaceSummary");
    owner.statusBar()->addPermanentWidget(summary);
    auto refresh=[this,summary]{
        auto* w=owner.lastAsset.data();QStringList info;
        if(w){
            const auto size=w->property("rasterSize").toSize();
            if(size.isValid())info<<QString("%1 × %2  ·  %3 通道").arg(size.width()).arg(size.height()).arg(w->property("sourceChannels").toInt());
            if(size.isValid()){
                auto bits=w->property("sourceBits").toInt();
                info<<(bits?QString("%1 位").arg(bits):QString("处理 32 位浮点"));
            }
            if(auto* zoom=w->findChild<QLabel*>("zoomPercent"))info<<zoom->text();
        }
        int n=ProcessingQueue::instance().tasks().size();if(n)info<<QString("计算 %1 项").arg(n);
        auto text=info.join("   ");if(summary->text()!=text)summary->setText(text);
    };
    auto* timer=new QTimer(this);connect(timer,&QTimer::timeout,this,refresh);timer->start(350);
    qApp->installEventFilter(this);
}
LayoutController::~LayoutController(){qApp->removeEventFilter(this);}
void LayoutController::shutdown(){
    leaving=true;rendering=true;qApp->removeEventFilter(this);
    for(auto* w:owner.workspaceWindows())disconnect(w,nullptr,this,nullptr);
}
void LayoutController::installDesk(QString id,QString name){
    auto* area=id=="workspace-desk"?owner.area:owner.createDesk();
    area->setObjectName(id);area->setWindowTitle(name);
    area->setBackground(owner.appearance->current().colors["deskBg"]);
    registry.add(id,"desk",area);
}
void LayoutController::refreshDesks(){
    for(auto id:registry.ids())if(auto* d=desk(id))d->setBackground(owner.appearance->current().colors["deskBg"]);
}
QMdiArea* LayoutController::desk(QString id) const{
    auto* p=registry.find(id);return p&&p->kind=="desk"?qobject_cast<QMdiArea*>(p->content):nullptr;
}
QMdiArea* LayoutController::currentDesk() const{
    auto* d=desk(activeDesk);return d?d:owner.area;
}
QString LayoutController::newDesk(){
    if(locked())return {};
    QString id="desk-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto l=snapshot();auto a=l["desks"].toArray();
    a<<desktop(id,QString("自由桌面 %1").arg(a.size()+1));l["desks"]=a;
    move(l,id,{Right,activeDesk});if(location(l,id).side==Invalid)move(l,id,{Right});
    if(!restore(l,true,false))return {};
    activate(id);return id;
}
void LayoutController::attach(QMdiSubWindow* w,QString id){
    auto kind=dynamic_cast<AssetWindow*>(w)?"image":dynamic_cast<PreviewWindow*>(w)?"preview":"tool";
    if(QUuid(id).isNull())id.clear();
    id=registry.add(id,kind,w).id;
    connect(w,&QObject::destroyed,this,[this,id]{if(!leaving)removePane(id);});
    if(!owner.restoringProject)QTimer::singleShot(0,w,[this,id]{if(!leaving)routeNew(id);});
}
void LayoutController::routeNew(QString id){
    auto* item=registry.find(id);if(!item||!item->frame||!desk(PaneRegistry::id(item->frame->mdiArea())))return;
    if(item->frame->property("closingDocument").toBool())return;
    const auto kind=item->kind;auto l=snapshot();auto ids=treeIds(l);
    for(auto slot:ids)if(slot.startsWith("slot:"+kind+":")){
        remap(l,{{id,{}}});remap(l,{{slot,id}});restore(l,false,false);activate(id);return;
    }
    auto saved=l["freeSlots"].toArray();
    for(int i=0;i<saved.size();++i){
        auto entry=saved.at(i).toObject();auto deskId=entry["desk"].toString();
        if(entry["kind"]!=kind||!ids.contains(deskId)||!desk(deskId))continue;
        saved.removeAt(i);l["freeSlots"]=saved;
        move(l,id,{Free,deskId,{},-1,rect(entry["rect"])});
        restore(l,false,false);activate(id);return;
    }
    if(!ids.contains(PaneRegistry::id(item->frame->mdiArea()))){
        QString target;
        for(auto key:ids)if(auto* p=registry.find(key);p&&p->kind==kind){target=key;break;}
        if(target.isEmpty())for(auto key:ids)if(auto* p=registry.find(key);p&&p->document()){target=key;break;}
        if(target.isEmpty())move(l,id,{locked()?Float:Right});else move(l,id,{Tab,target,location(l,target).host});
        restore(l,false,false);activate(id);
    }
}
void LayoutController::removePane(QString id){
    if(gesture.id==id)cancelMove();
    auto* item=registry.find(id);if(item&&item->page)item->page->deleteLater();
    registry.remove(id);
    if(active==id)active.clear();
    if(treeIds(state).contains(id)||state["hidden"].toArray().contains(id))
        QTimer::singleShot(0,this,[this]{if(!leaving)restore(snapshot(),false,false);});
}
void LayoutController::selected(QMdiSubWindow* w){
    if(rendering||!w)return;
    auto id=PaneRegistry::id(w);if(!registry.find(id))return;
    active=id;
    if(auto deskId=PaneRegistry::id(w->mdiArea());desk(deskId))activeDesk=deskId;
}
void LayoutController::rememberFocus(QString id){
    if(rendering||id.isEmpty())return;
    active=id;
    if(auto* d=desk(id)){
        activeDesk=id;if(auto* w=d->currentSubWindow())owner.documentSelected(w);
    }else if(auto* p=registry.find(id);p&&p->document())owner.documentSelected(p->frame);
}
void LayoutController::activate(QString id){
    auto* p=registry.find(id);if(!p||rendering)return;
    p->content->setProperty("stashed",false);
    if(p->content->property("sleeping").toBool()){
        p->content->setProperty("sleeping",false);
        if(auto* doc=dynamic_cast<AssetWindow*>(p->frame.data());doc&&doc->refreshPixels)doc->refreshPixels();
    }
    QString parentId=p->frame?PaneRegistry::id(p->frame->mdiArea()):QString();
    if(state["hidden"].toArray().contains(id)){restorePane(id);return;}
    if(desk(parentId)&&state["hidden"].toArray().contains(parentId)&&!owner.restoringProject){
        if(location(state,id).side==Free)restorePane(parentId);else routeNew(id);
        return;
    }
    for(auto* group:groups){
        auto* bar=group->tabBar();
        for(int i=0;i<bar->count();++i){
            auto key=bar->tabData(i).toString();
            if(key!=id&&key!=parentId)continue;
            group->setCurrentIndex(i);
            if(group->window()!=&owner&&!owner.restoringProject){
                if(group->window()->isMinimized())group->window()->showNormal();
                group->window()->raise();group->window()->activateWindow();
            }
            break;
        }
    }
    p=registry.find(id);if(!p)return;
    if(auto* w=p->frame.data()){
        Workspace::revealWindow(w);
        if(auto* d=w->mdiArea())d->setActiveSubWindow(w);
        w->raise();owner.documentSelected(w);
    }else rememberFocus(id);
}
void LayoutController::place(Pane& pane,QMdiArea* area,QJsonObject entry){
    auto* w=pane.frame.data();
    if(!w){
        w=new QMdiSubWindow;w->setProperty("paneId",pane.id);
        w->setWidget(pane.content);w->setWindowTitle(pane.title());pane.frame=w;
        pane.flags=Qt::SubWindow|Qt::WindowTitleHint|Qt::WindowSystemMenuHint|Qt::WindowCloseButtonHint;
    }
    const bool free=!PaneRegistry::id(area).isEmpty();
    if(w->mdiArea()!=area){
        if(auto* old=w->mdiArea()){
            if(!PaneRegistry::id(old).isEmpty())pane.freeRect=expanded(w);
            w->showNormal();w->hide();old->removeSubWindow(w);
        }
        const auto flags=free?pane.flags:Qt::WindowFlags(Qt::SubWindow|Qt::FramelessWindowHint);
        w->setWindowFlags(flags);area->addSubWindow(w,flags);
    }
    if(!free){
        auto* embedded=static_cast<EmbeddedWindow*>(area);
        embedded->frame=w;
        embedded->setMinimumSize(w->minimumSizeHint().expandedTo(w->minimumSize()));
        w->show();if(w->widget())w->widget()->show();embedded->fit();return;
    }
    auto r=rect(entry["rect"]);if(!r.isValid())r=pane.freeRect;
    if(!r.isValid())r=QRect(QPoint(15,15),w->size().expandedTo({320,240}));
    auto display=entry["display"].toString();
    if(w->isShaded()||w->isMaximized()||w->isMinimized())w->showNormal();
    if(w->widget()&&w->widget()->layout())w->widget()->layout()->activate();
    w->show();if(w->widget())w->widget()->show();w->raise();w->setGeometry(r);
    if(display=="minimized"){w->setProperty("expandedGeometry",r);w->showShaded();}
    else if(display=="maximized")w->showMaximized();
}
QWidget* LayoutController::page(Pane& pane){
    if(pane.kind=="desk"||pane.kind=="slot"||pane.kind=="toolbar"&&!pane.frame)return pane.content;
    if(!pane.document()&&pane.frame){
        auto* w=pane.frame.data();if(w->mdiArea())w->mdiArea()->removeSubWindow(w);
        w->setWidget(nullptr);pane.content->setParent(parking);w->deleteLater();pane.frame=nullptr;
    }
    if(pane.kind=="toolbar")return pane.content;
    if(!pane.page){
        auto* scroll=new QScrollArea(parking);scroll->setFrameShape(QFrame::NoFrame);scroll->setWidgetResizable(true);
        if(pane.document()){
            scroll->setWidget(new EmbeddedWindow);
            connect(pane.content,&QObject::destroyed,scroll,&QObject::deleteLater);
        }
        else scroll->setWidget(pane.content);
        pane.page=scroll;
    }
    auto* scroll=static_cast<QScrollArea*>(pane.page.data());
    if(pane.document())place(pane,static_cast<EmbeddedWindow*>(scroll->widget()),{});
    else if(scroll->widget()!=pane.content)scroll->setWidget(pane.content);
    pane.content->show();
    return scroll;
}
QWidget* LayoutController::makeTree(QJsonObject node,QString host){
    if(node.isEmpty()){
        auto* empty=new QWidget;auto* box=new QVBoxLayout(empty);box->addStretch();
        for(auto label:{"打开素材…","新建自由桌面","恢复布局"}){
            auto* button=new QPushButton(label);box->addWidget(button,0,Qt::AlignCenter);
            connect(button,&QPushButton::clicked,this,[this,label]{
                if(QString(label)=="打开素材…")owner.pickFiles();else if(QString(label)=="新建自由桌面")newDesk();else restore(factory());
            });
        }
        box->addStretch();return empty;
    }
    if(node["type"]=="split"){
        auto* split=new QSplitter(node["orientation"]=="horizontal"?Qt::Horizontal:Qt::Vertical);
        split->setObjectName("dockSplit");split->setChildrenCollapsible(false);split->setHandleWidth(5);
        QList<int> sizes;auto weights=node["weights"].toArray();double total=0;
        for(auto weight:weights)total+=weight.toDouble();
        for(auto v:node["children"].toArray()){
            auto* child=makeTree(v.toObject(),host);split->addWidget(child);
            sizes<<qMax(1,qRound(weights[sizes.size()].toDouble()/total*10000));
        }
        split->setSizes(sizes);
        for(int i=1;i<split->count();++i)split->handle(i)->setEnabled(!locked());
        return split;
    }
    auto* group=new Group;groups<<group;
    group->setObjectName("dockGroup");group->setDocumentMode(true);group->setElideMode(Qt::ElideMiddle);
    group->setProperty("hostId",host);
    auto* bar=group->tabBar();bar->setObjectName("dockTabs");bar->setAcceptDrops(true);bar->setExpanding(false);
    bar->setUsesScrollButtons(true);bar->setSelectionBehaviorOnRemove(QTabBar::SelectPreviousTab);
    bar->setAccessibleName("工作台窗格");bar->setFocusPolicy(Qt::StrongFocus);
    auto ids=node["panes"].toArray();const bool toolbar=ids.size()==1&&ids.first()=="workspace-toolbar";
    if(!toolbar){
        auto* close=new QToolButton;close->setText("×");close->setToolTip("关闭或隐藏当前窗格");close->setAutoRaise(true);
        close->setAccessibleName("关闭当前窗格");
        auto* corner=new QWidget;auto* buttons=new QHBoxLayout(corner);
        buttons->setContentsMargins(0,0,0,0);buttons->setSpacing(1);
        auto* pop=new QToolButton;pop->setObjectName("floatDesktop");pop->setAutoRaise(true);
        pop->setIcon(pop->style()->standardIcon(host.isEmpty()?QStyle::SP_TitleBarMaxButton:QStyle::SP_TitleBarNormalButton));
        pop->setToolTip(host.isEmpty()?"悬浮整个自由桌面（含窗口）":"将自由桌面停靠回主窗口");
        pop->setAccessibleName(pop->toolTip());buttons->addWidget(pop);buttons->addWidget(close);
        group->setCornerWidget(corner);
        auto sync=[this,group,pop]{pop->setVisible(desk(selectedTab(group))!=nullptr);pop->setEnabled(!locked());};
        connect(group,&QTabWidget::currentChanged,pop,sync);connect(this,&LayoutController::layoutChanged,pop,sync);
        connect(pop,&QToolButton::clicked,this,[this,group]{floatOrReturn(selectedTab(group));});
        connect(close,&QToolButton::clicked,this,[this,group]{closePane(selectedTab(group));});
    }
    for(auto v:ids){
        auto id=v.toString();auto* p=registry.find(id);if(!p)continue;
        auto* content=page(*p);
        auto i=group->addTab(content,p->content->windowIcon(),p->title());
        bar->setTabData(i,id);bar->setTabToolTip(i,p->title()+" · 拖动重排，右键选择位置");
        connect(p->content,&QWidget::windowTitleChanged,bar,[bar,i](QString s){bar->setTabText(i,s);bar->setTabToolTip(i,s);});
        connect(p->content,&QWidget::windowIconChanged,bar,[bar,i](QIcon icon){bar->setTabIcon(i,icon);});
        if(id==node["active"])group->setCurrentIndex(i);
    }
    if(ids.contains("program-library"))group->setMinimumWidth(230);
    if(toolbar){
        bar->hide();group->setMinimumSize(20,20);
        group->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    }
    connect(group,&QTabWidget::currentChanged,this,[this,group](int i){
        if(!rendering&&i>=0)rememberFocus(selectedTab(group));
    });
    return group;
}


void LayoutController::render(QJsonObject next,bool geometry){
    rendering=true;owner.setUpdatesEnabled(false);
    // Park persistent pages before retiring transient splitters. No close events.
    for(auto* group:groups){
        group->blockSignals(true);
        while(group->count()){
            auto* widget=group->widget(0);group->removeTab(0);widget->setParent(parking);
        }
    }
    groups.clear();
    for(auto* root:roots)root->clear();
    state=next;lockAction->setChecked(locked());
    if(geometry&&rect(state["window"].toObject()["normalRect"]).isValid()){
        positionWindow(&owner,state["window"].toObject());owner.setProperty("layoutRestored",true);
    }
    for(auto id:state["hidden"].toArray()){
        if(auto* p=registry.find(id.toString());p&&p->frame){
            auto* widget=page(*p);widget->setParent(parking);
        }
    }
    auto* main=roots.value({});auto* tree=makeTree(state["root"].toObject(),{});
    main->layout()->addWidget(tree);tree->show();main->layout()->activate();
    QSet<QString> keep;
    for(auto v:state["floating"].toArray()){
        auto f=v.toObject();auto id=f["hostId"].toString();keep.insert(id);
        bool created=!frames.contains(id);
        if(created){
            auto* frame=new FloatingDockFrame(&owner);frames[id]=frame;
            frame->bringBack=[this,id]{returnHost(id);};
            auto* root=new SplitDockWorkspace(frame);roots[id]=root;
            frame->layout()->addWidget(root);
        }
        auto* frame=frames[id];auto* root=roots[id];
        auto inside=panes(f["root"].toObject());
        frame->setWindowTitle(inside.size()==1&&desk(inside.first())?
            desk(inside.first())->windowTitle()+" · PlanetProcessing":QString("PlanetProcessing · 浮动工作台"));
        if(geometry||created)positionWindow(frame,f);
        auto* child=makeTree(f["root"].toObject(),id);root->layout()->addWidget(child);child->show();
        if(owner.isVisible())frame->show();
    }
    for(auto id:frames.keys())if(!keep.contains(id)){
        auto* frame=frames.take(id);roots.remove(id);frame->hide();frame->deleteLater();
    }
    for(auto v:state["desks"].toArray()){
        auto d=v.toObject();auto* area=desk(d["id"].toString());if(!area)continue;
        area->setWindowTitle(d["name"].toString());
        for(auto row:d["windows"].toArray()){
            auto e=row.toObject();auto* p=registry.find(e["paneId"].toString());if(!p)continue;
            if(!p->document()&&p->page)static_cast<QScrollArea*>(p->page.data())->takeWidget();
            place(*p,area,e);
        }
        if(auto* p=registry.find(d["active"].toString());p&&p->frame&&p->frame->mdiArea()==area)
            area->setActiveSubWindow(p->frame);
    }
    auto visible=treeIds(state);
    if(!visible.contains(activeDesk))for(auto id:visible)if(desk(id)){activeDesk=id;break;}
    for(auto id:registry.ids())if(auto* d=desk(id))resizeFreeWindows(d);
    owner.setUpdatesEnabled(true);rendering=false;
    emit layoutChanged();
}
void LayoutController::resizeFreeWindows(QMdiArea* area){
    if(!area->isVisible())return;
    auto size=area->viewport()->size();
    for(auto* w:area->subWindowList()){
        if(w->isMaximized()||w->isMinimized()||area->width()<120||area->height()<100)continue;
        w->move(qBound(0,w->x(),qMax(0,size.width()-w->width())),
                qBound(0,w->y(),qMax(0,size.height()-w->height())));
    }
}
QJsonObject LayoutController::snapshot(bool asTemplate) const{
    auto l=state;
    l["window"]=screenState(&owner);
    std::function<QJsonObject(QWidget*,QJsonObject)> read=[&](QWidget* widget,QJsonObject node){
        if(auto* splitter=qobject_cast<QSplitter*>(widget)){
            auto sizes=splitter->sizes();
            if(!sizes.contains(0)&&splitter->isVisible()){
                QJsonArray weights;for(int size:sizes)weights<<size;node["weights"]=weights;
            }
            auto a=node["children"].toArray();
            for(int i=0;i<a.size();++i)a[i]=read(splitter->widget(i),a.at(i).toObject());
            node["children"]=a;
        }else if(auto* group=qobject_cast<QTabWidget*>(widget))node["active"]=selectedTab(group);
        return node;
    };
    auto capture=[&](QString id,QJsonObject node){
        auto* root=roots.value(id);
        if(root&&root->layout()->count())return read(root->layout()->itemAt(0)->widget(),node);
        return node;
    };
    l["root"]=capture({},l["root"].toObject());
    QJsonArray floating;
    for(auto v:l["floating"].toArray()){
        auto f=v.toObject();auto id=f["hostId"].toString();if(!frames.contains(id))continue;
        auto geometry=screenState(frames[id]);
        for(auto it=geometry.begin();it!=geometry.end();++it)f[it.key()]=it.value();
        f["root"]=capture(id,f["root"].toObject());floating<<f;
    }
    l["floating"]=floating;
    QJsonArray desks;
    for(auto v:l["desks"].toArray()){
        auto d=v.toObject();auto* area=desk(d["id"].toString());if(!area)continue;
        QJsonArray windows;
        for(auto* w:area->subWindowList(QMdiArea::StackingOrder)){
            const auto id=PaneRegistry::id(w);if(!registry.find(id))continue;
            windows<<QJsonObject{{"paneId",id},{"rect",rect(expanded(w))},{"z",windows.size()},
                {"display",w->isShaded()||w->isMinimized()?"minimized":w->isMaximized()?"maximized":"normal"}};
        }
        d["windows"]=windows;d["active"]=PaneRegistry::id(area->currentSubWindow());desks<<d;
    }
    l["desks"]=desks;
    QJsonObject anchors;
    for(auto id:registry.ids()){
        auto* p=registry.find(id);
        if(!asTemplate||!p->document()){
            auto anchor=p->anchor;if(p->freeRect.isValid())anchor["freeRect"]=rect(p->freeRect);
            if(!anchor.isEmpty())anchors[id]=anchor;
        }
    }
    l["anchors"]=anchors;
    if(asTemplate){
        QHash<QString,QString> map;QMap<QString,int> count;
        for(auto id:registry.ids()){
            auto* p=registry.find(id);if(!p->document())continue;
            QString key;
            do key=QString("slot:%1:%2").arg(p->kind).arg(count[p->kind]++);while(registry.find(key));
            map[id]=key;
        }
        remap(l,map);
        l.remove("anchors");
    }
    return l;
}
void LayoutController::installSlot(QString id){
    auto* empty=new QLabel;empty->setAlignment(Qt::AlignCenter);empty->setWordWrap(true);
    auto kind=id.section(':',1,1);
    empty->setWindowTitle(kind=="preview"?"实时预览":kind=="image"?"素材":"处理参数");
    empty->setText(kind=="preview"?"在处理窗中点「预览」":kind=="image"?"从「文件」打开素材":"从程序库打开处理程序");
    registry.add(id,"slot",empty);
}
bool LayoutController::restore(QJsonObject l,bool remember,bool geometry){
    if(rendering||leaving)return false;
    auto ids=registry.ids();QSet<QString> known;
    for(auto id:ids)if(registry.find(id)->kind!="slot")known.insert(id);
    for(auto v:l["desks"].toArray()){
        auto id=v.toObject()["id"].toString();
        if((known.contains(id)&&!desk(id))||(id!="workspace-desk"&&!id.startsWith("desk-")))return false;
    }
    // Only recognized reusable placeholders can cause a new widget to be made.
    auto available=QStringList();
    for(auto id:ids)if(registry.find(id)->document())available<<id;
    static const QRegularExpression slot("^slot:(tool|preview|image):[0-9]{1,5}$");
    std::function<void(QJsonValue,int)> scan=[&](QJsonValue value,int depth){
        if(depth>80)return;
        if(value.isString()&&slot.match(value.toString()).hasMatch())known.insert(value.toString());
        if(value.isArray())for(auto v:value.toArray())scan(v,depth+1);
        if(value.isObject())for(auto v:value.toObject())scan(v,depth+1);
    };
    scan(l,0);
    QString error;
    if(!validate(l,known,error))return false;
    for(auto entry:l["desks"].toArray())for(auto child:entry.toObject()["windows"].toArray())
        if(desk(child.toObject()["paneId"].toString()))return false;
    if(l["root"].toObject().isEmpty()&&l["floating"].toArray().isEmpty()&&l["hidden"].toArray().isEmpty())l=factory();
    auto before=remember?snapshot():QJsonObject();
    QHash<QString,QString> bindings;
    auto placed=treeIds(l);
    auto anchors=l["anchors"].toObject();
    for(auto v:l["desks"].toArray())for(auto w:v.toObject()["windows"].toArray())placed<<w.toObject()["paneId"].toString();
    for(auto v:l["hidden"].toArray())placed<<v.toString();
    for(auto id:placed)available.removeAll(id);
    auto visible=treeIds(l);
    auto freeSlots=l["freeSlots"].toArray();
    for(auto id:placed)if(id.startsWith("slot:")){
        auto it=std::find_if(available.begin(),available.end(),[&](auto key){return registry.find(key)->kind==id.section(':',1,1);});
        if(it!=available.end()){bindings[id]=*it;available.erase(it);}
        else if(!visible.contains(id)){
            auto position=location(l,id);
            if(position.side==Free)freeSlots<<QJsonObject{{"kind",id.section(':',1,1)},{"desk",position.target},{"rect",rect(position.rect)}};
            bindings[id]={};
        }
        else if(!registry.find(id))installSlot(id);
    }
    l["freeSlots"]=freeSlots;remap(l,bindings);
    QSet<QString> desks;
    for(auto v:l["desks"].toArray()){
        auto d=v.toObject();auto id=d["id"].toString();desks.insert(id);
        if(!desk(id))installDesk(id,d["name"].toString());
    }
    // Desks omitted by a template may still own desktop shortcuts.
    auto ds=l["desks"].toArray();
    for(auto id:registry.ids())if(desk(id)&&!desks.contains(id)){
        ds<<desktop(id,registry.find(id)->title());desks.insert(id);
    }
    l["desks"]=ds;visible=treeIds(l);
    QString dest;
    for(auto id:visible)if(desk(id)&&(dest.isEmpty()||id==activeDesk))dest=id;
    for(auto id:registry.ids()){
        auto* p=registry.find(id);
        if(p->kind=="slot"&&!visible.contains(id)){p->content->deleteLater();registry.remove(id);continue;}
        if(anchors.contains(id)){
            p->anchor=anchors[id].toObject();p->freeRect=rect(p->anchor["freeRect"]);
        }
        if(location(l,id).side!=Invalid)continue;
        if(!p->document())move(l,id,{Hide});
        else if(!dest.isEmpty())move(l,id,{Free,dest,{},-1,p->freeRect.isValid()?p->freeRect:expanded(p->frame)});
        else {
            QString target;
            for(auto key:treeIds(l))if(auto* q=registry.find(key);q&&q->kind==p->kind){target=key;break;}
            if(target.isEmpty())move(l,id,{Right});else move(l,id,{Tab,target,location(l,target).host});
        }
    }
    if(remember)setPrevious(before);
    render(l,geometry);return true;
}
void LayoutController::setPrevious(QJsonObject previousState){
    previous=previousState;undoAction->setEnabled(!previous.isEmpty());
}
void LayoutController::undo(){
    if(previous.isEmpty()||locked())return;
    restore(previous,true,false);
}
void LayoutController::setLocked(bool on){
    cancelMove();state["locked"]=on;lockAction->setChecked(on);
    for(auto* split:owner.findChildren<QSplitter*>("dockSplit"))
        for(int i=1;i<split->count();++i)split->handle(i)->setEnabled(!on);
}
void LayoutController::repairScreens(){
    if(leaving)return;
    for(auto* w:QList<QWidget*>{&owner}+owner.findChildren<QWidget*>("floatingDockFrame")){
        if(w->isMaximized()||w->isMinimized())continue;
        auto info=screenState(w);auto prior=w->property("available").toRect();
        if(prior.isValid())info["savedAvailableGeometry"]=rect(prior);
        positionWindow(w,info);
    }
}
void LayoutController::recover(){
    setLocked(false);repairScreens();
    auto l=snapshot();auto floating=l["floating"].toArray();l["floating"]=QJsonArray();
    for(auto v:floating)l["root"]=split(l["root"].toObject(),v.toObject()["root"].toObject(),true,.55);
    if(l["hidden"].toArray().contains("workspace-desk"))move(l,"workspace-desk",{Right});
    for(auto id:l["hidden"].toArray())move(l,id.toString(),{Tab,"workspace-desk"});
    restore(l,true,false);
    for(auto id:registry.ids())if(auto* d=desk(id))resizeFreeWindows(d);
}