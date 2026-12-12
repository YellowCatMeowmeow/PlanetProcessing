
#include "workspace.h"
#include "workspace_layout.h"
#include "workspace_state.h"
#include "asset_input.h"
#include "process_job.h"
#include "processing_queue.h"
#include <QtWidgets>
#include <QTest>
#include <stdexcept>
#include <iostream>
using namespace DockLayout;
namespace {
void check(bool ok,const char* reason){if(!ok)throw std::runtime_error(reason);}
void pump(){QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);QApplication::processEvents();}
void waitFor(std::function<bool()> ok){
    QElapsedTimer t;t.start();while(!ok()&&t.elapsed()<20000)QTest::qWait(15);check(ok(),"timed out");
}
void shot(Workspace& host,QString name){
    if(auto path=qEnvironmentVariable("PP_UI_ARTIFACTS");!path.isEmpty())host.grab().save(QDir(path).filePath(name+".png"));
}
void gesture(QWidget* widget,QPoint start,QPoint global,bool cancel=false){
    QTest::mousePress(widget,Qt::LeftButton,{},start);
    auto end=widget->mapFromGlobal(global);
    QMouseEvent moveEvent(QEvent::MouseMove,end,global,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(widget,&moveEvent);
    if(cancel)QTest::keyClick(widget,Qt::Key_Escape);
    QTest::mouseRelease(widget,Qt::LeftButton,{},end);pump();
}
}
bool checkWorkbenchLayout(Workspace& host,const QDir& dir,QString mode){
    if(!QStringList{"--document-registry","--dock-layout","--mixed-desktop","--layout-roundtrip"}.contains(mode))return false;
    auto* c=host.workbench();host.resize(1280,820);host.show();pump();
    QString a=dir.filePath("A.png"),b=dir.filePath("B.png"),error;
    auto* d=c->desk("workspace-desk");check(d&&d->isVisible(),"default desk missing");
    if(mode=="--dock-layout"){
        for(auto side:{Left,Right,Top,Bottom,Tab})for(bool outer:{false,true}){
            auto l=factory();
            check(move(l,"processing-log",{side,outer?QString():"workspace-desk"}),"split or merge failed");
            check(panes(l["root"].toObject()).count("processing-log")==1,"split duplicate");
            check(move(l,"processing-log",{Hide}),"detach failed");
            check(panes(l["root"].toObject())==panes(factory()["root"].toObject()),"empty node");
        }
        auto* bar=d->parentWidget()->parentWidget()->findChild<QTabBar*>("dockTabs");
        check(bar!=nullptr,"tab bar");
        auto* root=host.centralWidget();
        auto* library=host.findChild<QDockWidget*>("programLibraryDock");
        check(library&&library->isVisible(),"program library missing");
        auto* source=library->parentWidget();
        while(source&&!qobject_cast<QTabWidget*>(source))source=source->parentWidget();
        check(source,"no program tab");
        bar=static_cast<QTabWidget*>(source)->tabBar();
        const auto edge=root->mapToGlobal(QPoint{root->width()-27,root->height()/2});
        gesture(bar,bar->tabRect(0).center(),edge,true);
        check(library->mapTo(&host,QPoint()).x()<120,"escape moved library");
        gesture(bar,bar->tabRect(0).center(),edge);
        check(library->mapTo(&host,QPoint()).x()>550,"root compass did not dock");
        c->undo();pump();
        check(library->mapTo(&host,QPoint()).x()<120,"layout undo");
        check(c->commitMove("processing-log",{Tab,"program-library"}),"add tab");
        check(c->commitMove("processing-log",{Tab,"program-library",{},0}),"reorder");
        check(location(c->snapshot(),"processing-log").index==0,"tab order");
        c->setLocked(true);check(!c->commitMove("processing-log",{Right}),"lock");c->setLocked(false);
        c->activate("program-library");pump();shot(host,"dock");
        for(bool outer:{true,false})for(auto side:{Left,Right,Top,Bottom,Tab}){
            if(outer&&side==Tab)continue;
            check(c->restore(factory(),false,false),"reset compass fixture");pump();
            auto parentGroup=[](QWidget* w){
                while(w&&!qobject_cast<QTabWidget*>(w))w=w->parentWidget();
                return qobject_cast<QTabWidget*>(w);
            };
            auto* from=parentGroup(library)->tabBar();
            QWidget* receiver=outer?root:parentGroup(d);
            auto point=receiver->rect().center();
            if(outer){
                if(side==Left)point.setX(26);
                if(side==Right)point.setX(receiver->width()-27);
                if(side==Top)point.setY(26);
                if(side==Bottom)point.setY(receiver->height()-27);
            }else point+=QList<QPoint>{{},{-38,0},{38,0},{0,-38},{0,38},{}}[side];
            gesture(from,from->tabRect(0).center(),receiver->mapToGlobal(point));
            auto destination=location(c->snapshot(),"program-library");
            check(destination.side==side&&(!outer||destination.target=="workspace-toolbar"),"incorrect compass hit");
        }
        check(c->restore(factory(),true,false),"factory before built-ins");
        for(int i=1;i<=5;++i){
            check(c->restore(factory(i),true,false),"built-in template");pump();
            if(i==2){
                host.openAsset(a);auto* editor=host.openTool(*findTool("stretch"),{},a);pump();
                check(editor->mdiArea()!=d&&editor->isVisible()&&host.workspaceWindows().size()==2,"empty slot was not populated");
                check(c->restore(factory(),true,false),"factory restore");
                check(editor->mdiArea()==d&&host.workspaceWindows().size()==2,"template lost open windows");
            }
        }
        return true;
    }
    host.openAsset(a);
    auto* w=host.workspaceWindows().last();const auto id=PaneRegistry::id(w);
    waitFor([&]{return w->property("loaded").toBool();});
    if(mode=="--document-registry"){
        host.openAsset(a);check(host.workspaceWindows().size()==1,"same path");
        host.openAsset(a,false,true);auto* copy=host.workspaceWindows().last();
        check(copy!=w&&copy->property("documentId")!=w->property("documentId"),"copy identity");
        JobTarget job{a,w};w->setProperty("revisionId",2);check(!job.destination(),"late job overwrites revision");
        check(c->commitMove(id,{Hide}),"hide");c->activate(id);
        check(w->isVisible(),"show hidden document");
        auto file=dir.filePath("two.ppworkspace");check(host.saveWorkspace(file,error),"save");
        Workspace other(dir.filePath("other.ini"));other.show();
        check(other.loadWorkspace(file,error)&&other.workspaceWindows().size()==2,"copy restore");
        QFile old(dir.filePath("old.ppworkspace"));check(old.open(QIODevice::WriteOnly),"legacy fixture");
        old.write(R"({"format":"PlanetProcessing workspace","version":1,"windows":[{"kind":"image","revisions":[{"path":"B.png"}],"rect":[20,30,360,320]}],"lastAsset":"B.png"})");old.close();
        check(other.loadWorkspace(old.fileName(),error)&&other.selectedAsset()==b,"v1 migration");
        check(other.saveWorkspace(dir.filePath("upgraded.ppworkspace"),error),"v1 to v2");
        const auto sample=QStringLiteral(PP_SOURCE_DIR)+"/examples/木星实拍/木星处理.ppworkspace";
        QFile original(sample);check(original.open(QIODevice::ReadOnly),"Jupiter fixture");
        const auto bytes=original.readAll();original.close();
        Workspace legacy(dir.filePath("legacy.ini"));legacy.resultsDir=dir.filePath("legacy-results");legacy.show();
        check(legacy.loadWorkspace(sample,error)&&legacy.assets().size()==2,"v1 Jupiter session");
        auto* target=dynamic_cast<AssetWindow*>(legacy.workspaceWindows().last());
        if(!target)for(auto* item:legacy.workspaceWindows())if((target=dynamic_cast<AssetWindow*>(item)))break;
        check(target,"no Jupiter asset");
        waitFor([&]{return target->property("loaded").toBool();});
        auto input=target->property("asset").toString();legacy.workbench()->activate(PaneRegistry::id(target));
        auto* stretch=legacy.openTool(*findTool("stretch"),{{"mid",.38},{"createCopy",false}},input);
        stretch->findChild<QPushButton*>("run")->click();
        waitFor([&]{return stretch->property("completed").toBool();});
        check(target->history.size()==2,"Jupiter edit did not reach intended branch");
        legacy.workbench()->activate(PaneRegistry::id(target));legacy.findChild<QAction*>("undoImage")->trigger();
        check(target->revision==0,"Jupiter undo");
        auto saved=dir.filePath("Jupiter-v2.ppworkspace");
        check(legacy.saveWorkspace(saved,error),"Jupiter v2 save");legacy.hide();
        Workspace round(dir.filePath("round.ini"));round.show();
        check(round.loadWorkspace(saved,error)&&round.assets().size()==2,"Jupiter v2 restore");
        bool retained=false;
        for(auto* item:round.workspaceWindows())if(auto* doc=dynamic_cast<AssetWindow*>(item);doc&&doc->property("asset")==input)
            retained=doc->history.size()==2&&doc->revision==0&&doc->property("documentId")==target->property("documentId");
        check(retained&&original.open(QIODevice::ReadOnly)&&original.readAll()==bytes,"v1 source or revision history changed");
        return true;
    }
    if(mode=="--mixed-desktop"){
        auto* form=host.openTool(*findTool("stretch"),{{"mid",.31}},a);
        auto* input=form->findChild<AssetInput*>("input");input->setPath(a,true);
        auto* stf=w->findChild<QToolButton*>("assetStf");stf->click();
        waitFor([&]{return w->property("stfApplied").toBool();});
        auto* root=host.centralWidget();
        gesture(w,{w->width()/2,12},root->mapToGlobal(QPoint{26,root->height()/2}));
        check(w->mdiArea()!=d&&form->mdiArea()==d&&w->isVisible(),"title drag failed");
        auto* picture=w->findChild<QWidget*>("picture");
        QElapsedTimer clock;clock.start();
        for(int i=0;i<20;++i){
            check(c->commitMove(id,{Free,"workspace-desk"}),"return");
            check(w->mdiArea()==d&&w->widget()->isVisible(),"lost content");
            check(c->commitMove(id,{Left,{},{},-1,{},.42}),"redock");pump();
        }
        std::cout<<"20 dock/free cycles incl. event dispatch: "<<clock.elapsed()<<" ms"<<std::endl;
        check(host.workspaceWindows().size()==2&&picture==w->findChild<QWidget*>("picture")&&stf->isChecked(),"instance lost");
        host.openAsset(b);check(input->path()==a&&input->hasHeldPath(),"held input lost");
        auto formId=PaneRegistry::id(form);
        c->activate(formId);
        form->findChild<QPushButton*>("previewButton")->click();
        auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
        check(preview,"preview window");waitFor([&]{return preview->property("loaded").toBool();});
        check(c->commitMove(PaneRegistry::id(preview),{Tab,id}),"dock preview");
        check(c->commitMove(formId,{Float}),"float form");
        c->activate(id);pump();
        check(preview==host.findChild<QMdiSubWindow*>("sharedPreview")&&preview->property("loaded").toBool(),"preview was reset");
        check(c->commitMove(formId,{Free,"workspace-desk",{},-1,{32,52,465,430}}),"return form");
        form->findChild<QCheckBox*>("createCopy")->setChecked(false);
        form->findChild<QPushButton*>("run")->click();
        check(processingQueuedOrRunning(),"no pending job");
        check(c->commitMove(formId,{Tab,"program-library"}),"dock running form");
        check(c->commitMove(id,{Float}),"float job target");
        waitFor([&]{return form->property("completed").toBool();});
        check(dynamic_cast<AssetWindow*>(w)->history.size()==2&&w->property("asset")!=a,"misdirected result");
        check(c->commitMove(id,{Left,{},{},-1,{},.42}),"return job target");
        check(c->commitMove(formId,{Free,"workspace-desk"}),"free job window");
        c->activate(id);host.findChild<QAction*>("undoImage")->trigger();
        waitFor([&]{return w->property("asset")==a&&w->property("loaded").toBool();});
        host.openAsset(QStringLiteral(PP_SOURCE_DIR)+"/examples/木星实拍/木星_170帧.tif");
        auto* jupiter=host.workspaceWindows().last();
        waitFor([&]{return jupiter->property("loaded").toBool();});
        check(c->commitMove(PaneRegistry::id(jupiter),{Tab,id}),"real image tab");
        check(c->commitMove(PaneRegistry::id(preview),{Tab,id}),"regroup preview");
        check(c->commitMove("workspace-toolbar",{Top,{},{},-1,{},.065}),"toolbar move");
        check(c->commitMove("program-library",{Hide}),"hide library");
        host.resize(1480,870);pump();form->move(64,105);
        c->activate(PaneRegistry::id(jupiter));c->activate(formId);pump();
        shot(host,"mixed");
        check(c->commitMove(PaneRegistry::id(jupiter),{Free,"workspace-desk"}),"release real image");
        auto* group=w->parentWidget();
        while(group&&!qobject_cast<QTabWidget*>(group))group=group->parentWidget();
        check(group,"no dock group");
        auto* tabs=static_cast<QTabWidget*>(group)->tabBar();
        c->activate(id);gesture(tabs,tabs->tabRect(tabs->currentIndex()).center(),d->viewport()->mapToGlobal(QPoint(113,75)));
        check(w->mdiArea()==d&&w->isVisible(),"drag into free desk failed");return true;
    }
    auto other=c->newDesk();check(c->desk(other),"new desk");
    check(c->commitMove(id,{Free,other}),"move desk");
    auto* form=host.openTool(*findTool("stretch"));auto formId=PaneRegistry::id(form);
    check(c->commitMove(formId,{Float}),"float");pump();
    check(form->window()!=&host&&form->window()->isVisible(),"floating host");
    auto saved=dir.filePath("test.ppworkspace");check(host.saveWorkspace(saved,error),"project");
    auto l=c->snapshot(true);
    check(!QJsonDocument(l).toJson().contains(a.toUtf8()),"template path leak");
    auto bad=l;auto root=bad["root"].toObject();root["weights"]=QJsonArray{0,1};bad["root"]=root;
    check(!c->restore(bad)&&!c->restore({}),"invalid layout");
    check(migrate({-1840,40,1024,780},{-1920,0,1920,1080},{0,0,960,540})==QRect(40,20,512,390),"screen migration");
    Workspace restored(dir.filePath("other.ini"));restored.show();check(restored.loadWorkspace(saved,error),"project load");pump();
    check(restored.workbench()->desk(other)&&restored.workbench()->desk(other)->subWindowList().size()==1,"secondary desk");
    check(restored.workbench()->snapshot()["floating"].toArray().size()==1,"float load");
    auto* floating=restored.findChild<QWidget*>("floatingDockFrame");
    check(floating&&floating->isVisible(),"restored frame hidden");
    auto* floatingRoot=floating->findChild<QWidget*>("splitDockWorkspace");
    auto* pictureWindow=restored.workbench()->desk(other)->subWindowList().first();
    auto* floatingTabs=floatingRoot->findChild<QTabWidget*>("dockGroup");
    check(floatingTabs&&floatingTabs->isVisible(),"missing floating tab group");
    gesture(pictureWindow,{pictureWindow->width()/2,12},floatingTabs->mapToGlobal(floatingTabs->rect().center()+QPoint(-38,0)));
    check(pictureWindow->window()==floating,"cross-host compass did not dock");
    auto splitFrame=restored.workbench()->snapshot()["floating"].toArray().first().toObject();
    check(splitFrame["root"].toObject()["type"]=="split","floating root was not split");
    floating->close();pump();
    check(pictureWindow->window()==&restored&&pictureWindow->isVisible()&&restored.workspaceWindows().size()==2,
          "moving the entire floating frame back lost content");
    check(restored.workbench()->snapshot()["floating"].toArray().isEmpty(),"empty floating frame not removed");
    auto duplicate=factory();duplicate["hidden"]=QJsonArray{"program-library"};
    check(!c->restore(duplicate),"duplicate pane accepted");
    auto unknown=factory();unknown["root"]=tabs({"future","workspace-desk"});
    check(c->restore(unknown,true,false),"unknown panel blocked layout");
    check(!panes(c->snapshot()["root"].toObject()).contains("future"),"unknown panel retained");
    c->undo();pump();
    auto dirPath=dir.filePath("profile");QDir().mkpath(dirPath+"/layouts");
    auto defaultFile=dirPath+"/layouts/default.json";
    check(c->save(defaultFile),"template save");
    QFile broken(dirPath+"/layouts/last.json");check(broken.open(QIODevice::WriteOnly),"last fixture");
    broken.write("[broken");broken.close();
    Workspace fresh(dirPath+"/settings.ini");fresh.show();pump();
    check(fresh.workspaceWindows().isEmpty()&&fresh.workbench()->desk(other),"startup fallback or template opened content");
    fresh.openAsset(b);pump();
    check(fresh.workspaceWindows().last()->mdiArea()==fresh.workbench()->desk(other),"secondary desk slot was lost");
    fresh.close();check(broken.open(QIODevice::ReadOnly)&&broken.readAll()=="[broken","last layout overwritten on failure");
    return true;
}