
#include "workspace_layout.h"
#include "layout_hosts.h"
#include "workspace.h"
#include "document_manager.h"
using namespace DockLayout;

namespace {
QRect globalRect(QWidget* w){return QRect(w->mapToGlobal(QPoint()),w->size());}
bool titleHit(QMdiSubWindow* w,QPoint pt){
    if(!w->widget()||!w->windowFlags().testFlag(Qt::WindowTitleHint))return false;
    QStyleOptionTitleBar opt;
    opt.initFrom(w);opt.titleBarFlags=w->windowFlags();opt.titleBarState=w->windowState();opt.text=w->windowTitle();
    const int border=w->style()->pixelMetric(QStyle::PM_MdiSubWindowFrameWidth,nullptr,w);
    opt.rect={border,0,w->width()-2*border,w->style()->pixelMetric(QStyle::PM_TitleBarHeight,nullptr,w)+border};
    return pt.y()>=border&&w->style()->subControlRect(QStyle::CC_TitleBar,&opt,QStyle::SC_TitleBarLabel,w).contains(pt);
}
QJsonObject anchorFor(Drop d){
    return {{"side",int(d.side)},{"target",d.target},{"host",d.host},{"index",d.index},{"rect",rect(d.rect)},{"ratio",d.ratio}};
}
Drop anchorDrop(QJsonObject a){
    return {Side(a["side"].toInt()),a["target"].toString(),a["host"].toString(),a["index"].toInt(-1),rect(a["rect"]),std::clamp(a["ratio"].toDouble(.5),.01,.99)};
}
QRect half(QRect r,Side s,double fraction){
    const int w=qRound((r.width()-5)*fraction),h=qRound((r.height()-5)*fraction);
    if(s==Left)r.setWidth(w);else if(s==Right)r.setLeft(r.right()-w+1);
    if(s==Top)r.setHeight(h);else if(s==Bottom)r.setTop(r.bottom()-h+1);
    return r;
}
}
class DockCompassOverlay final : public QWidget {
public:
    QList<QPair<QRect,Side>> buttons;
    QRect preview,hit;
    QString message;
    explicit DockCompassOverlay(QWidget* parent):QWidget(parent){
        setObjectName("dockCompass");setAttribute(Qt::WA_TransparentForMouseEvents);
        setGeometry(parent->rect());show();raise();
    }
    void paintEvent(QPaintEvent*) override{
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);auto color=palette().highlight().color();
        if(!preview.isEmpty()){
            auto fill=color;fill.setAlpha(64);p.setPen(QPen(color,2));p.setBrush(fill);
            p.drawRect(preview.adjusted(1,1,-1,-1));
        }
        for(auto [r,s]:buttons){
            p.setPen(QPen(color,1));p.setBrush(r==hit?color:palette().window().color());p.drawRoundedRect(r,5,5);
            p.setPen(r==hit?palette().highlightedText().color():palette().windowText().color());
            p.drawText(r,Qt::AlignCenter,QStringList{"","←","→","↑","↓","合"}.value(s));
        }
        if(!message.isEmpty()){
            auto r=QRect(width()/2-124,height()/2+60,248,28);
            p.fillRect(r,palette().window());p.setPen(palette().windowText().color());p.drawText(r,Qt::AlignCenter,message);
        }
    }
};
void LayoutController::beginMove(QWidget* source,QString id,QPoint position){
    cancelMove();gesture.id=id;gesture.source=source;gesture.start=position;
    gesture.focus=QApplication::focusWidget();gesture.offset=source->mapFromGlobal(position);
}
void LayoutController::cancelMove(){
    if(gesture.overlay){gesture.overlay->hide();gesture.overlay->deleteLater();}
    auto last=gesture;gesture={};
    if(last.dragging&&last.source&&QWidget::mouseGrabber()==last.source)last.source->releaseMouse();
    if(last.dragging&&last.focus&&last.focus->isVisible())last.focus->setFocus();
}
void LayoutController::previewDrop(QPoint global,bool ctrl){
    auto* p=registry.find(gesture.id);if(!p){cancelMove();return;}
    gesture.last=global;gesture.drop={};
    QString host;
    for(auto it=frames.cbegin();it!=frames.cend();++it)
        if(it.value()->isVisible()&&globalRect(roots[it.key()]).contains(global)){host=it.key();break;}
    auto* root=roots[host];const auto at=root->mapFromGlobal(global);
    const bool inside=root->rect().contains(at);
    if(gesture.overlay&&(!inside||gesture.overlay->parent()!=root)){
        gesture.overlay->hide();gesture.overlay->deleteLater();gesture.overlay=nullptr;
    }
    if(!inside){
        if(!locked())gesture.drop={Float,{},{},-1,QRect(global-QPoint(85,15),p->content->size().expandedTo({450,330}))};
        return;
    }
    if(!gesture.overlay)gesture.overlay=new DockCompassOverlay(root);
    auto* overlay=gesture.overlay.data();
    overlay->buttons.clear();overlay->preview={};overlay->hit={};overlay->message.clear();
    QTabWidget* target=nullptr;
    for(auto* g:groups)if(g->property("hostId")==host&&g->isVisible()&&globalRect(g).contains(global)){target=g;break;}
    auto* bar=target?target->tabBar():nullptr;
    QString key=bar?bar->tabData(bar->currentIndex()).toString():QString();
    auto* area=desk(key);
    auto local=target?QRect(target->mapTo(root,QPoint()),target->size()):root->rect();
    auto button=[&](QPoint center,Side s,bool outer){
        auto box=QRect(0,0,outer?36:34,outer?36:34);box.moveCenter(center);overlay->buttons.append({box,s});
        if(!box.contains(at)||!overlay->hit.isNull())return;
        overlay->hit=box;
        if(!outer&&key==p->id&&bar&&bar->count()==1)return;
        bool horizontal=s==Left||s==Right;
        auto region=outer?root->rect():local;
        const int span=horizontal?region.width():region.height();
        auto ratio=outer?qMin(horizontal?.22:.24,double(horizontal?320:260)/qMax(1,span-5)):.5;
        if(s!=Tab){
            int minimum=horizontal?122:84;
            if(span<minimum*2+5){overlay->message="空间不足，可合并为标签";return;}
            ratio=qMax(ratio,double(minimum)/(span-5));
        }
        if(!outer&&key==p->id&&bar->count()>1)key=bar->tabData(bar->currentIndex()?0:1).toString();
        gesture.drop={s,outer?QString():key,host,-1,{},ratio};
        overlay->preview=half(region,s,ratio);
    };
    if(!ctrl&&!locked()){
        auto r=root->rect();auto center=r.center();
        button({26,center.y()},Left,true);button({r.right()-26,center.y()},Right,true);
        button({center.x(),26},Top,true);button({center.x(),r.bottom()-26},Bottom,true);
        if(!target&&root->layout()->count()&&panes(state["root"].toObject()).isEmpty()&&host.isEmpty()){
            if(overlay->hit.isNull()){gesture.drop={Tab};overlay->preview=r;}
        }else if(target&&local.width()>=114&&local.height()>=114){
            auto c=local.center();
            button(c+QPoint(-38,0),Left,false);button(c+QPoint(38,0),Right,false);
            button(c+QPoint(0,-38),Top,false);button(c+QPoint(0,38),Bottom,false);button(c,Tab,false);
        }
        if(overlay->hit.isNull()&&bar&&bar->isVisible()&&globalRect(bar).contains(global)){
            auto pt=bar->mapFromGlobal(global);int index=bar->tabAt(pt);
            if(index<0)index=bar->count();else if(pt.x()>bar->tabRect(index).center().x())++index;
            int x=index==bar->count()?bar->tabRect(index-1).right():bar->tabRect(index).left();
            overlay->preview=QRect(bar->mapTo(root,QPoint(x,0)),QSize(4,bar->height()));
            gesture.drop={Tab,key,host,index};
        }
    }
    if(overlay->hit.isNull()&&gesture.drop.side==Invalid){
        if(area&&p->kind!="desk"&&p->kind!="slot"&&(!locked()||(p->frame&&p->frame->mdiArea()==area))){
            auto size=p->freeRect.isValid()?p->freeRect.size():p->content->size();
            if(p->frame&&desk(PaneRegistry::id(p->frame->mdiArea())))size=p->frame->size();
            auto offset=gesture.offset;offset.setX(qMin(offset.x(),size.width()-25));
            auto pos=area->viewport()->mapFromGlobal(global)-offset;
            pos.setY(qMax(0,pos.y()));
            gesture.drop={Free,key,{},-1,QRect(pos,size)};
            overlay->preview=QRect(area->viewport()->mapTo(root,pos),size).intersected(local);
        }else if((ctrl||p->kind=="desk")&&!locked()){
            gesture.drop={Float,{},{},-1,QRect(global-QPoint(75,12),p->content->size().expandedTo({460,340}))};
            overlay->message="松开后悬浮为独立窗口";
        }
    }
    overlay->update();
}
bool LayoutController::commitMove(QString id,Drop d){
    auto* p=registry.find(id);if(!p||d.side==Invalid||rendering)return false;
    if(d.side==Free&&(!desk(d.target)||p->kind=="desk"||p->kind=="slot"))return false;
    if(d.side==Free&&p->frame&&p->frame->mdiArea()==desk(d.target)){
        if(d.rect.isValid())p->frame->move(d.rect.topLeft());
        p->frame->raise();owner.documentSelected(p->frame);return true;
    }
    if(locked())return false;
    auto before=snapshot(),l=before;
    auto from=location(l,id);
    if(d.side==Free&&!d.rect.isValid())d.rect=p->freeRect;
    if(d.side==Float&&!d.rect.isValid())d.rect=QRect(owner.mapToGlobal(QPoint{70,60}),p->content->size().expandedTo({480,360}));
    if(!move(l,id,d))return false;
    if(d.side==Free||d.side==Float||d.side==Hide){
        auto anchors=l["anchors"].toObject();auto anchor=anchorFor(from);
        if(from.side!=Free&&p->freeRect.isValid())anchor["freeRect"]=rect(p->freeRect);
        if(from.side!=Hide&&from.side!=Invalid&&!(from.side==Tab&&from.target.isEmpty()&&!from.host.isEmpty()))
            anchors[id]=anchor;
        l["anchors"]=anchors;
    }
    if(!restore(l,false,false))return false;
    setPrevious(before);
    if(d.side!=Hide)activate(id);
    return true;
}
void LayoutController::hidePane(QString id){
    if(!locked()){commitMove(id,{Hide});return;}
    auto l=snapshot();move(l,id,{Hide});restore(l,false,false);
}
void LayoutController::restorePane(QString id){
    auto* p=registry.find(id);if(!p)return;
    auto d=anchorDrop(p->anchor);
    if(locked()){
        auto l=snapshot();move(l,id,{Float,{},{},-1,QRect(owner.mapToGlobal(QPoint{64,60}),QSize(520,360))});
        restore(l,false,false);activate(id);return;
    }
    if(d.side!=Invalid&&d.side!=Hide&&commitMove(id,d))return;
    if(id=="image-tray")commitMove(id,{Bottom,{},{},-1,{},.32});
    else if(id=="history-dock"||id=="histogram-dock"||id=="layers-dock")commitMove(id,{Right,{},{},-1,{},.30});
    else if(p->kind=="panel"&&id!="program-library")commitMove(id,{Bottom,{},{},-1,{},.26});
    else commitMove(id,{id=="workspace-toolbar"?Top:Left,{},{},-1,{},id=="workspace-toolbar"?.07:.25});
}
void LayoutController::floatOrReturn(QString id){
    if(locked())return;
    auto* p=registry.find(id);if(!p)return;
    auto from=location(snapshot(),id);
    if(!from.host.isEmpty()||from.side==Free){
        if(commitMove(id,anchorDrop(p->anchor)))return;
        commitMove(id,{Right});return;
    }
    if(p->document()&&currentDesk()->isVisible())commitMove(id,{Free,activeDesk});
    else commitMove(id,{Float});
}
void LayoutController::returnHost(QString host){
    if(locked())return;
    auto l=snapshot();QJsonArray other;
    for(auto v:l["floating"].toArray())if(v.toObject()["hostId"]==host){
        auto ids=panes(v.toObject()["root"].toObject());
        if(ids.size()==1&&desk(ids.front())){floatOrReturn(ids.front());return;}
    }
    for(auto v:l["floating"].toArray()){
        auto f=v.toObject();if(f["hostId"]==host)l["root"]=split(l["root"].toObject(),f["root"].toObject(),true,.55);
        else other<<f;
    }
    l["floating"]=other;restore(l,true,false);
}
void LayoutController::closePane(QString id){
    auto* p=registry.find(id);if(!p)return;
    if(p->document()){owner.documents->requestClose(p->content->property("documentId").toString());return;}
    if(locked())return;
    if(auto* d=desk(id);d&&!d->subWindowList().isEmpty()){
        QMessageBox box(QMessageBox::Question,"收起自由桌面","桌面上仍有窗口。收起后可以从「窗口 → 窗格」恢复。",QMessageBox::Cancel,&owner);
        auto* keep=box.addButton("连同窗口收起",QMessageBox::AcceptRole);
        auto* pop=box.addButton("整体弹出",QMessageBox::ActionRole);
        QString other;for(auto key:registry.ids())if(key!=id&&desk(key)&&desk(key)->isVisible()){other=key;break;}
        auto* transfer=other.isEmpty()?nullptr:box.addButton("移到"+desk(other)->windowTitle(),QMessageBox::ActionRole);
        box.exec();
        if(box.clickedButton()==pop){commitMove(id,{Float});return;}
        if(transfer&&box.clickedButton()==transfer){
            auto l=snapshot();for(auto* w:d->subWindowList())move(l,PaneRegistry::id(w),{Free,other,{},-1,w->geometry()});
            move(l,id,{Hide});restore(l,true,false);return;
        }
        if(box.clickedButton()!=keep)return;
    }
    hidePane(id);
}
void LayoutController::showMenu(QString id,QPoint global){
    auto* p=registry.find(id);if(!p)return;
    auto* menu=new QMenu(&owner);menu->setAttribute(Qt::WA_DeleteOnClose);menu->setObjectName("paneMenu");
    if(!locked()){
        for(auto s:{Left,Right,Top,Bottom})menu->addAction(QStringList{"","移到左侧","移到右侧","移到上方","移到下方"}.value(s),
            this,[this,id,s]{commitMove(id,{s,{},{},-1,{},.26});});
        auto* merge=menu->addMenu("合并到");
        auto* freeMenu=p->kind!="desk"&&p->kind!="slot"?menu->addMenu("放入自由桌面"):nullptr;
        for(auto* group:groups){
            auto* bar=group->tabBar();
            for(int i=0;i<bar->count();++i){
                auto key=bar->tabData(i).toString();if(key==id)continue;
                auto host=group->property("hostId").toString();
                merge->addAction(bar->tabText(i),this,[this,id,key,host]{commitMove(id,{Tab,key,host});});
                if(freeMenu&&desk(key))freeMenu->addAction(bar->tabText(i),this,[this,id,key]{commitMove(id,{Free,key});});
            }
        }
        menu->addAction("弹出独立窗口",this,[this,id]{commitMove(id,{Float});});
        menu->addAction("回到上次停靠位置",this,[this,id]{
            if(auto* p=registry.find(id);p&&!commitMove(id,anchorDrop(p->anchor)))commitMove(id,{Right});
        });
        auto host=location(snapshot(),id).host;
        if(!host.isEmpty())menu->addAction("整个浮窗移回主区",this,[this,host]{returnHost(host);});
        menu->addSeparator();
    }
    if(p->kind=="image"&&p->frame&&p->frame->systemMenu()){
        auto* image=menu->addMenu("图像操作");
        for(auto* action:p->frame->systemMenu()->actions()){
            image->addAction(action);if(action->text()=="图像另存为…")break;
        }
    }
    if(p->kind=="image")menu->addAction("打开为副本",this,[this,id]{
        if(auto* p=registry.find(id))owner.openAsset(p->content->property("asset").toString(),false,true);
    });
    if(p->kind=="image"||p->content->property("animationPath").isValid())menu->addAction("收纳",this,[this,id]{if(auto* item=registry.find(id))owner.stashDocument(item->frame);});
    if(p->document()&&!locked())menu->addAction("收起并保留",this,[this,id]{hidePane(id);});
    if(p->kind=="toolbar")if(auto* edit=owner.findChild<QAction*>("customizeToolbar"))menu->addAction(edit);
    if(p->kind=="toolbar")menu->addAction("切换横排 / 竖排",this,[this,id]{
        auto* bar=static_cast<QToolBar*>(registry.find(id)->content.data());
        bar->setOrientation(bar->orientation()==Qt::Horizontal?Qt::Vertical:Qt::Horizontal);
    });
    menu->addAction(p->document()?"关闭":"隐藏",this,[this,id]{closePane(id);})->setEnabled(!locked()||p->document());
    menu->popup(global);
}

bool LayoutController::eventFilter(QObject* watched,QEvent* event){
    if(rendering||leaving)return false;
    auto type=event->type();
    if(watched==&owner){
        if(type==QEvent::Show)for(auto* frame:frames)frame->show();
        if(type==QEvent::Hide)for(auto* frame:frames)frame->hide();
    }
    if(!gesture.id.isEmpty()){
        if(!gesture.source||(type==QEvent::UngrabMouse&&watched==gesture.source&&gesture.dragging)){
            cancelMove();return false;
        }
        if(type==QEvent::ApplicationDeactivate||type==QEvent::WindowDeactivate||
           (type==QEvent::MouseMove&&!(static_cast<QMouseEvent*>(event)->buttons()&Qt::LeftButton))){
            cancelMove();return false;
        }
        if(type==QEvent::KeyPress||type==QEvent::KeyRelease){
            int key=static_cast<QKeyEvent*>(event)->key();
            if(key==Qt::Key_Escape){cancelMove();return true;}
            if(key==Qt::Key_Control&&gesture.dragging){previewDrop(gesture.last,type==QEvent::KeyPress);return true;}
        }
        if(type==QEvent::MouseMove||type==QEvent::MouseButtonRelease){
            auto* m=static_cast<QMouseEvent*>(event);
            auto pos=m->globalPosition().toPoint();
            if(type==QEvent::MouseButtonRelease){
                auto id=gesture.id;auto dragging=gesture.dragging;
                auto* bar=qobject_cast<QTabBar*>(gesture.source.data());
                if(dragging)previewDrop(pos,m->modifiers()&Qt::ControlModifier);
                auto drop=gesture.drop;
                if(auto* p=registry.find(id);p&&p->kind=="image"&&m->modifiers().testFlag(Qt::AltModifier))drop={Hide};
                cancelMove();
                if(dragging){if(drop.side==Hide){if(auto* p=registry.find(id))owner.stashDocument(p->frame);}else commitMove(id,drop);return true;}
                if(bar){activate(id);return true;}
                return false;
            }
            if(!gesture.dragging){
                if((gesture.start-pos).manhattanLength()<QApplication::startDragDistance())return false;
                if(auto* w=qobject_cast<QMdiSubWindow*>(gesture.source)){
                    // End Qt's own title move before we capture across top-level hosts.
                    QMouseEvent release(QEvent::MouseButtonRelease,QPointF(-10,-10),QPointF(pos),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
                    rendering=true;QApplication::sendEvent(w,&release);rendering=false;
                }
                gesture.dragging=true;
                gesture.source->grabMouse(Qt::ClosedHandCursor);
            }
            previewDrop(pos,m->modifiers()&Qt::ControlModifier);
            if(gesture.overlay&&m->modifiers().testFlag(Qt::AltModifier)){
                if(auto* p=registry.find(gesture.id);p&&p->kind=="image"){
                    gesture.overlay->message="松开后收起，可从窗口菜单找回";gesture.overlay->preview={};
                }
            }
            return true;
        }
    }
    if(type!=QEvent::MouseButtonPress&&type!=QEvent::MouseButtonDblClick&&type!=QEvent::ContextMenu&&
       type!=QEvent::FocusIn&&type!=QEvent::Close&&type!=QEvent::Resize)return false;
    auto* widget=qobject_cast<QWidget*>(watched);if(!widget)return false;
    auto* ancestor=widget;
    while(ancestor&&ancestor!=&owner)ancestor=ancestor->parentWidget();
    if(!ancestor)return false;
    if(type==QEvent::Resize){
        if(auto* area=qobject_cast<QMdiArea*>(widget);area&&desk(PaneRegistry::id(area)))resizeFreeWindows(area);
        if(auto* bar=qobject_cast<QToolBar*>(widget);bar&&bar->objectName()=="workspaceToolbar"){
            auto dir=bar->height()>bar->width()?Qt::Vertical:Qt::Horizontal;
            if(bar->orientation()!=dir)bar->setOrientation(dir);
        }
        return false;
    }
    auto* window=qobject_cast<QMdiSubWindow*>(widget);
    if(type==QEvent::Close){
        auto id=PaneRegistry::id(widget);auto* p=registry.find(id);if(!p)return false;
        if(!p->document()){
            event->ignore();QTimer::singleShot(0,this,[this,id]{closePane(id);});return true;
        }
        if(auto* stop=widget->findChild<QPushButton*>("stop");stop&&stop->isEnabled()){
            QMessageBox box(QMessageBox::Question,"任务尚未完成","关闭时如何处理当前任务？",QMessageBox::Cancel,widget);
            auto* hide=box.addButton("隐藏并继续",QMessageBox::AcceptRole);
            auto* cancel=box.addButton("停止任务",QMessageBox::DestructiveRole);box.exec();
            if(box.clickedButton()==hide)hidePane(id);
            else if(box.clickedButton()==cancel)stop->click();
            event->ignore();return true;
        }
        if(window&&p->kind=="image"&&window->testAttribute(Qt::WA_DeleteOnClose)){
            window->setProperty("closingDocument",true);
            QTimer::singleShot(0,this,[this,guard=QPointer<QMdiSubWindow>(window)]{
                if(!guard||leaving)return;
                if(!guard->isHidden()){guard->setProperty("closingDocument",false);return;}
                if(owner.lastAsset==guard)owner.lastAsset=nullptr;
                owner.syncAssets();
            });
        }
        return false;
    }
    if(type==QEvent::FocusIn||type==QEvent::MouseButtonPress){
        for(auto* child=widget;child&&child!=&owner;child=child->parentWidget()){
            if(auto* w=qobject_cast<QMdiSubWindow*>(child)){owner.documentSelected(w);break;}
            auto id=PaneRegistry::id(child);
            if(registry.find(id)){active=id;if(desk(id))activeDesk=id;break;}
        }
        if(type==QEvent::FocusIn)return false;
    }
    if(type==QEvent::MouseButtonPress&&!locked()){
        if(auto* handle=qobject_cast<QSplitterHandle*>(widget);handle&&handle->splitter()->objectName()=="dockSplit")
            setPrevious(snapshot());
    }
    auto* bar=qobject_cast<QTabBar*>(widget);
    if(bar&&bar->objectName()!="dockTabs")return false;
    QString id=widget->property("gripPane").toString();
    if(!bar&&!window&&id.isEmpty())return false;
    auto pt=type==QEvent::ContextMenu?static_cast<QContextMenuEvent*>(event)->pos():static_cast<QMouseEvent*>(event)->position().toPoint();
    if(bar){
        int i=bar->tabAt(pt);if(i<0)i=bar->currentIndex();id=bar->tabData(i).toString();
    }else if(window&&titleHit(window,pt))id=PaneRegistry::id(window);
    if(!registry.find(id))return false;
    if(type==QEvent::ContextMenu){showMenu(id,widget->mapToGlobal(pt));return true;}
    auto* m=static_cast<QMouseEvent*>(event);
    if(m->button()!=Qt::LeftButton)return false;
    if(type==QEvent::MouseButtonDblClick){
        cancelMove();if(!window){floatOrReturn(id);return true;}return false;
    }
    if(!locked()||window){beginMove(widget,id,m->globalPosition().toPoint());return bar!=nullptr||widget->property("gripPane").isValid();}
    return false;
}