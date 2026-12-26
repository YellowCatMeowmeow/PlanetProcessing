#include "workspace.h"
#include "layer_stack.h"
#include "document_manager.h"
#include "image_tray_dock.h"
#include "workspace_layout.h"
#include <QtWidgets>
#include "workspace_state.h"
#include "image_view.h"
#include "asset_input.h"
#include "script_workflow.h"
#include "preview_window.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMdiArea>
#include <QSaveFile>
#include <QSpinBox>

namespace {
// Keep project-local assets movable with their workspace. Observing drives can
// be mounted independently, so leave paths outside the project directory absolute.
using SavedPath = std::function<QString(const QString&)>;
QString storedPath(const QDir& base,QString path,bool reading,const SavedPath& durable={}){
    if(durable)path=durable(path);
    if(path.trimmed().isEmpty())return {};
    if(reading)return QDir::cleanPath(base.absoluteFilePath(path));
    const auto absolute=QFileInfo(path).absoluteFilePath(),relative=base.relativeFilePath(absolute);
    return relative==".."||relative.startsWith("../")?absolute:relative;
}
QVariantList resourcePaths(QVariantList,QDir,bool,const SavedPath& durable={});
QVariantMap mapParameters(const Tool& tool,QVariantMap params,const QDir& base,bool reading,const SavedPath& durable={}){
    for(const auto& f:tool.fields)if(f.file&&params.contains(f.key))params[f.key]=storedPath(base,params[f.key].toString(),reading,durable);
    if(tool.id=="analyze"&&params.contains("ranking"))params["ranking"]=storedPath(base,params["ranking"].toString(),reading,durable);
    if(tool.id=="script-as4"&&params.contains("excluded-source"))
        params["excluded-source"]=storedPath(base,params["excluded-source"].toString(),reading,durable);
    if(tool.id=="process-container")for(const auto* key:{"source","previousStack"})if(params.contains(key))
        params[key]=storedPath(base,params[key].toString(),reading,durable);
    if(params.contains("layer-recipe")){
        auto p=params["layer-recipe"].toMap();
        if(!p.isEmpty()){p["layers"]=resourcePaths(p.value("layers").toList(),base,reading,durable);params["layer-recipe"]=p;}
    }
    if(tool.id=="layer-recipe"&&params.contains("manifest")){
        auto p=QJsonDocument::fromJson(params["manifest"].toString().toUtf8()).toVariant().toMap();
        if(!p.isEmpty()){
            p["layers"]=resourcePaths(p.value("layers").toList(),base,reading,durable);
            params["manifest"]=QString::fromUtf8(QJsonDocument::fromVariant(p).toJson(QJsonDocument::Compact));
        }
    }
    if(tool.id=="solar-screen"||tool.id=="script-solar-timelapse"){
        auto timeline=params.value("timeline-state").toMap();
        if(timeline.contains("source")){
            timeline["source"]=storedPath(base,timeline["source"].toString(),reading,durable);
            params["timeline-state"]=timeline;
        }
        auto selected=params.value("screen-selection").toMap();
        if(selected.contains("source")){
            selected["source"]=storedPath(base,selected["source"].toString(),reading,durable);
            params["screen-selection"]=selected;
        }
    }
    if(tool.id=="image-container"){
        for(const auto* key:{"images","results"})if(params.contains(key)){
            auto items=params.value(key).toList();
            for(auto& item:items){auto row=item.toMap();row["path"]=storedPath(base,row.value("path").toString(),reading,durable);item=row;}
            if(durable)items.removeIf([](const QVariant& item){return item.toMap().value("path").toString().isEmpty();});
            params[key]=items;
        }
    }
    if(tool.id=="image-container"||tool.id=="process-container"||tool.id=="script-solar-timelapse"||hasScriptPostSteps(tool)){
        const auto key=(tool.id=="process-container"||tool.id=="image-container")?"steps":tool.id=="script-solar-timelapse"?"detail-steps":"post-steps";
        if(!params.contains(key))return params;
        auto steps=params.value(key).toList();
        for(auto& item:steps){
            auto row=item.toMap();const auto* step=findTool(row.value("id").toString());
            if(step&&!step->command.isEmpty())row["values"]=mapParameters(*step,row.value("values").toMap(),base,reading,durable);
            auto modes=row.value("modes").toMap();
            for(auto it=modes.begin();it!=modes.end();++it)if(auto* mode=findTool(it.key()))
                it.value()=mapParameters(*mode,it.value().toMap(),base,reading,durable);
            if(!modes.isEmpty())row["modes"]=modes;
            item=row;
        }
        params[key]=steps;
    }
    return params;
}
QVariantList mapPins(QVariantList pins,const QDir& base,bool reading,const SavedPath& durable={}){
    for(auto& item:pins){auto p=item.toMap();if(auto* t=findTool(p.value("id").toString()))p["params"]=mapParameters(*t,p.value("params").toMap(),base,reading,durable);item=p;}
    return pins;
}
QVariantList resourcePaths(QVariantList rows,QDir base,bool reading,const SavedPath& durable){
    for(auto& item:rows){
        auto r=item.toMap();
        for(auto key:{"path","imagePath"})if(r.contains(key))r[key]=storedPath(base,r[key].toString(),reading,durable);
        auto mask=r.value("mask").toMap();
        if(mask.contains("path")){mask["path"]=storedPath(base,mask["path"].toString(),reading,durable);r["mask"]=mask;}
        if(r.contains("sync"))r["sync"]=resourcePaths(r["sync"].toList(),base,reading,durable);
        if(r.contains("layers"))r["layers"]=resourcePaths(r["layers"].toList(),base,reading,durable);
        item=r;
    }
    return rows;
}
QVariantMap captureWindow(QMdiSubWindow* w,const QDir& base,const SavedPath& durable={}){
    if(w->property("missingSession").isValid()){
        auto missing=w->property("missingSession").toMap();
        auto revisions=missing.value("revisions").toList();
        for(auto& row:revisions){
            auto r=row.toMap();r["path"]=storedPath(base,r.value("path").toString(),false,durable);row=r;
        }
        missing["revisions"]=revisions;return missing;
    }
    if(w->property("animationPath").isValid())return {{"kind","animation"},{"path",storedPath(base,w->property("animationPath").toString(),false,durable)}};
    if(dynamic_cast<PreviewWindow*>(w))return {{"kind","preview"},{"path",storedPath(base,w->property("source").toString(),false,durable)},
            {"frame",w->property("sequenceFrame")}};
    if(const auto* doc=dynamic_cast<AssetWindow*>(w)){
        QVariantList revisions;const auto frame=doc->findChild<QSpinBox*>("frameNumber")->value();
        int revision=0;
        for(int i=0;i<doc->history.size();++i){const auto& r=doc->history[i];
            const auto path=storedPath(base,r.path,false,durable);
            if(path.isEmpty())continue;
            if(i<=doc->revision)revision=int(revisions.size());
            revisions<<QVariantMap{{"path",path},{"title",r.title},{"layers",resourcePaths(r.layers,base,false,durable)},{"layerId",r.layerId},{"frame",i==doc->revision?frame:r.frame}};
        }
        if(revisions.isEmpty())return {};
        const auto* picture=static_cast<ImageView*>(doc->findChild<QWidget*>("picture"));
        QVariantMap display;
        for(auto name:{"assetStf","linkView"})display[name]=doc->findChild<QToolButton*>(name)->isChecked();
        for(auto name:{"assetStfShadows","assetStfMidtones","assetStfHighlights"})display[name]=doc->findChild<QSlider*>(name)->value();
        return {{"kind","image"},{"activeLayer",doc->property("targetLayerId")},{"displayOptions",display},{"layers",resourcePaths(doc->property("layers").toList(),base,false,durable)},{"snapshots",resourcePaths(doc->property("snapshots").toList(),base,false,durable)},{"original",doc->property("originalName")},{"alias",doc->property("assetAlias").toString()},{"revisions",revisions},{"revision",revision},
            {"view",doc->property("pendingView").isValid()?doc->property("pendingView"):picture->viewState()}};
    }
    for(const auto* child:w->children())if(const auto* form=dynamic_cast<const FormState*>(child)){
        const auto* selector=w->findChild<AssetInput*>("input");
        if(form->id=="finishing")
            return {{"kind","finishing"},{"params",mapParameters(*findTool("process-container"),form->capture(),base,false,durable)},
                    {"input",storedPath(base,selector->path(),false,durable)},
                    {"output",storedPath(base,w->property("exportPath").toString(),false,durable)}};
        return {{"kind","process"},{"id",form->id},{"params",mapParameters(*findTool(form->id),form->capture(),base,false,durable)},
            {"inputDocumentId",selector&&selector->document?selector->document->property("documentId"):QVariant()},{"input",storedPath(base,selector?selector->path():QString(),false,durable)},{"holdInput",selector&&selector->hasHeldPath()}};
    }
    for(const auto* key:{"rankingReport","segmentPlan","measurementPath","solarTransitRecord"})if(w->property(key).isValid()){
        const auto path=storedPath(base,w->property(key).toString(),false,durable);
        if(!path.isEmpty())return {{"kind",key},{"path",path}};
    }
    return {};
}
void collectOpenPaths(const QVariant& value,const QDir& base,QStringList& paths){
    if(value.typeId()==QMetaType::QVariantMap){
        for(const auto& member:value.toMap())collectOpenPaths(member,base,paths);
    }else if(value.typeId()==QMetaType::QVariantList){
        for(const auto& member:value.toList())collectOpenPaths(member,base,paths);
    }else if(value.typeId()==QMetaType::QString&&!value.toString().isEmpty()){
        const QFileInfo file(base,value.toString());
        if(file.exists())paths<<file.absoluteFilePath();
    }
}
void placeWindow(QMdiSubWindow* w,const QVariantMap& entry,QSize available){
    const auto geo=entry.value("rect").toList();
    if(geo.size()==4){
        const int width=std::clamp(geo[2].toInt(),1,qMax(1,available.width())),height=std::clamp(geo[3].toInt(),1,qMax(1,available.height()));
        const int x=std::clamp(geo[0].toInt(),0,qMax(0,available.width()-width)),y=std::clamp(geo[1].toInt(),0,qMax(0,available.height()-height));
        w->setGeometry(x,y,width,height);
    }
    if(entry.value("display")=="minimized")w->showShaded();
    else if(entry.value("display")=="maximized")w->showMaximized();
}
}

void Workspace::rememberWorkspace(const QString& path){
    currentWorkspacePath=QFileInfo(path).absoluteFilePath();
    rememberRecent("recentWorkspaceFiles",currentWorkspacePath);
}

ResultCacheReferences Workspace::resultCacheReferences() const{
    ResultCacheReferences references;
    const QDir base=QDir::current();
    references.openAssets=documents->references();
    for(auto* w:workspaceWindows()){
        collectOpenPaths(captureWindow(w,base),base,references.openAssets);
        references.openAssets.append(w->property("stackResultPaths").toStringList());
        for(const char* key:{"asset","source","rankingFile"}){
            const auto path=w->property(key).toString();
            if(!path.isEmpty()&&QFileInfo::exists(path))references.openAssets<<QFileInfo(path).absoluteFilePath();
        }
    }
    if(preview){
        const auto path=preview->property("source").toString();
        if(!path.isEmpty())references.openAssets<<path;
    }
    collectOpenPaths(tray->save(base),base,references.openAssets);
    collectOpenPaths(mapPins(pinStates(),base,false),base,references.openAssets);
    references.openAssets.removeDuplicates();
    references.openAssets.sort();
    references.recentWorkspaces=recentItems("recentWorkspaceFiles");
    if(!currentWorkspacePath.isEmpty())references.recentWorkspaces<<currentWorkspacePath;
    references.recentWorkspaces.removeDuplicates();
    return references;
}

bool Workspace::saveWorkspace(const QString& path,QString& error,int* temporaryCount){
    if(session.contains(path)){error="请选择会话临时目录以外的位置保存工作区";return false;}
    QSet<QString> skipped;
    const SavedPath durable=[&](const QString& value){
        if(!session.contains(value))return value;
        const auto exported=exportedCopies.value(QFileInfo(value).canonicalFilePath());
        if(QFileInfo(exported).isFile())return exported;
        skipped.insert(value);
        return QString();
    };
    const auto base=QFileInfo(path).absoluteDir();QVariantList windows,views;
    for(auto* w:workspaceWindows()){
        auto entry=captureWindow(w,base,durable);if(entry.isEmpty())continue;
        auto rect=w->geometry();
        if (w->isMinimized() || w->isShaded() || w->isMaximized()) {
            const auto expanded = w->property("expandedGeometry").toRect();
            if (expanded.isValid()) rect = expanded;
            else if (w->normalGeometry().isValid()) rect = w->normalGeometry();
            if (w->isShaded()) rect.moveTopLeft(w->pos());
        }
        entry["rect"]=QVariantList{rect.x(),rect.y(),rect.width(),rect.height()};
        entry["display"]=w->isMinimized()||w->isShaded()?"minimized":w->isMaximized()?"maximized":"normal";
        entry["paneId"]=PaneRegistry::id(w);entry["documentId"]=w->property("documentId");
        entry["active"]=PaneRegistry::id(w)==panes->current();
        entry["inputRecord"]=storedPath(base,w->property("inputRecord").toString(),false,durable);
        windows<<entry;
        if(entry["kind"]=="image")views<<QVariantMap{{"documentId",entry["documentId"]},{"paneId",entry["paneId"]},
            {"view",entry["view"]},{"displayOptions",entry["displayOptions"]}};
    }
    const auto bytes=QJsonDocument::fromVariant(QVariantMap{{"format","PlanetProcessing workspace"},{"version",2},{"windows",windows},{"views",views},
        {"activeAssetId",lastAsset?lastAsset->property("documentId"):QVariant()},{"activePaneId",panes->current()},
        {"dockLayout",panes->snapshot().toVariantMap()},{"imageTray",tray->save(base)},
        {"lastAsset",storedPath(base,selectedAsset(),false,durable)},{"pins",mapPins(pinStates(true),base,false,durable)}}).toJson(QJsonDocument::Indented);
    QSaveFile f(path);
    if(!f.open(QIODevice::WriteOnly)||f.write(bytes)!=bytes.size()||!f.commit()){error=f.errorString();return false;}
    if(temporaryCount)*temporaryCount=int(skipped.size());
    rememberWorkspace(path);
    return true;
}

bool Workspace::loadWorkspace(const QString& path,QString& message,bool withLayout){
    QFile file(path);if(!file.open(QIODevice::ReadOnly)){message=file.errorString();return false;}
    QJsonParseError why;const auto data=QJsonDocument::fromJson(file.readAll(),&why).object();
    if(why.error!=QJsonParseError::NoError||data["format"]!="PlanetProcessing workspace"||(data["version"].toInt()!=1&&data["version"].toInt()!=2)||!data["windows"].isArray()){
        message="工作区格式或版本无效  "+path;return false;
    }
    const auto base=QFileInfo(path).absoluteDir();QPointer<QMdiSubWindow> active;
    int opened=0;QStringList missing;
    const bool v2=data["version"]==2;
    const auto oldLayout=panes->snapshot();
    QHash<QString,QString> paneIds,documentIds;
    QList<QPair<QPointer<AssetInput>,QString>> held;
    restoringProject=true;
    if(!v2)panes->activeDesk="workspace-desk";
    auto resolve=[&](const QVariant& p){return storedPath(base,p.toString(),true);};
    auto available=[&](const QString& p){if(QFileInfo::exists(p))return true;if(!p.isEmpty()&&!missing.contains(p))missing<<p;return false;};
    for(const auto& row:data["windows"].toArray()){
        const auto entry=row.toObject().toVariantMap();const auto kind=entry.value("kind").toString();QMdiSubWindow* w=nullptr;
        pendingDocument=entry.value("documentId").toString();pendingPane=entry.value("paneId").toString();
        if(kind=="image"){
            const auto revisions=entry.value("revisions").toList();QVector<AssetWindow::Revision> valid;int current=0;
            for(int i=0;i<revisions.size();++i){
                const auto r=revisions[i].toMap();const auto p=resolve(r.value("path"));
                if(!available(p)||(!isImage(p)&&!accepts(*findTool("extract-frame"),p)))continue;
                if(i<=entry.value("revision").toInt())current=int(valid.size());
                valid.push_back({p,r.value("title",QFileInfo(p).fileName()).toString(),std::max(1,r.value("frame",1).toInt()),resourcePaths(r["layers"].toList(),base,true),r["layerId"].toString()});
            }
            if(valid.isEmpty()&&!revisions.isEmpty()){
                auto* placeholder=new QWidget;auto* layout=new QVBoxLayout(placeholder);
                auto missingSession=entry;auto paths=revisions;
                for(auto& row:paths){auto r=row.toMap();r["path"]=resolve(r.value("path"));row=r;}
                missingSession["revisions"]=paths;
                const auto original=paths.first().toMap().value("path").toString();
                auto* label=new QLabel("素材已移动或暂时无法访问。\n"+QDir::toNativeSeparators(original));
                label->setTextFormat(Qt::PlainText);label->setWordWrap(true);layout->addWidget(label);
                auto* locate=new QPushButton("重新定位素材…");locate->setObjectName("relocateAsset");layout->addWidget(locate);
                w=openSubWindow(placeholder,"待定位 · "+QFileInfo(original).fileName(),{440,160});
                w->setProperty("missingSession",missingSession);
                connect(locate,&QPushButton::clicked,w,[this,w]{
                    auto path=QFileDialog::getOpenFileName(w,"重新定位素材");
                    if(path.isEmpty())return;
                    auto before=panes->snapshot();openAsset(path,false,true);
                    auto* replacement=assetWindow(QFileInfo(path).absoluteFilePath());if(!replacement)return;
                    DockLayout::remap(before,{{PaneRegistry::id(w),PaneRegistry::id(replacement)}});
                    w->close();panes->restore(before,false,false);activateDocument(replacement);
                });
            }else if(!valid.isEmpty()){
                const auto& rev=valid[current];
                openAsset(rev.path,false,true);auto* doc=dynamic_cast<AssetWindow*>(lastAsset.data());if(!doc)continue;
                const auto alias=entry.value("alias").toString();
                doc->history=valid;doc->revision=current;doc->setWindowTitle(alias.isEmpty()?rev.title:alias);doc->setProperty("originalName",entry.value("original"));
                if(!alias.isEmpty())doc->setProperty("assetAlias",alias);
                doc->setProperty("pendingView",entry.value("view"));doc->setProperty("layers",resourcePaths(entry.value("layers").toList(),base,true));doc->setProperty("snapshots",resourcePaths(entry.value("snapshots").toList(),base,true));
                Layers::install(doc,doc->property("layers").toList(),entry.value("activeLayer",rev.layerId).toString());
                if(rev.frame!=1||doc->property("manifest").isValid())doc->display(rev.path,rev.frame);w=doc;
                auto display=entry.value("displayOptions").toMap();
                for(auto name:{"assetStfShadows","assetStfMidtones","assetStfHighlights"})
                    if(display.contains(name))doc->findChild<QSlider*>(name)->setValue(display[name].toInt());
                for(auto name:{"assetStf","linkView"})if(display.contains(name))doc->findChild<QToolButton*>(name)->setChecked(display[name].toBool());
            }
        }else if(kind=="finishing"){
            const auto input=resolve(entry.value("input"));
            if(!input.isEmpty()&&!available(input))continue;
            auto params=mapParameters(*findTool("process-container"),entry.value("params").toMap(),base,true);
            params["output"]=resolve(entry.value("output"));
            w=openFinishing(input,params);
        }else if(kind=="preview"){
            const auto source=resolve(entry.value("path"));
            if(!preview&&available(source)&&preparePreview(this,false)){
                preview->request(source,nullptr,{},this,false,entry.value("frame",-1).toInt());w=preview;
            }
        }else if(kind=="animation"){
            const auto source=resolve(entry.value("path"));
            if(available(source))w=openAnimation(source);
        }else if(kind=="process"){
            auto params=entry.value("params").toMap();const auto input=resolve(entry.value("input"));
            const auto* t=restoreTool(entry.value("id").toString(),params,input);if(!t)continue;
            w=openTool(*t,mapParameters(*t,params,base,true),input);
            if(w)if(auto* selector=w->findChild<AssetInput*>("input")){
                selector->setPath(input,entry.value("holdInput").toBool());
                if(selector->hasHeldPath())held.append({selector,entry.value("inputDocumentId").toString()});
            }
        }else if(kind=="rankingReport"||kind=="segmentPlan"||kind=="measurementPath"||kind=="solarTransitRecord"){
            const auto p=resolve(entry.value("path"));if(!available(p))continue;
            if(kind=="rankingReport")analysisPlot(p);else if(kind=="segmentPlan")segmentTable(p);
            else if(kind=="solarTransitRecord")solarTransitReview(p);else showMeasurementTable(p);
            for(auto* existing:workspaceWindows())if(existing->property(kind.toLatin1().constData())==p){w=existing;break;}
        }
        if(!w)continue;
        if(!entry.value("paneId").toString().isEmpty())paneIds[entry.value("paneId").toString()]=PaneRegistry::id(w);
        if(!entry.value("documentId").toString().isEmpty())documentIds[entry.value("documentId").toString()]=w->property("documentId").toString();
        w->setProperty("inputRecord",resolve(entry.value("inputRecord")));
        placeWindow(w,entry,area->viewport()->size());w->raise();++opened;
        if(entry.value("active").toBool())active=w;
    }
    pendingDocument.clear();pendingPane.clear();
    for(auto pair:held)if(pair.first&&!pair.second.isEmpty())pair.first->document=documents->byId(documentIds.value(pair.second));
    bool rebuilt=false;
    if(v2&&withLayout){
        auto layout=data["dockLayout"].toObject();
        QString validation;
        QSet<QString> known;
        for(auto id:panes->registry.ids())known.insert(id);
        for(auto it=paneIds.cbegin();it!=paneIds.cend();++it)known.insert(it.key());
        if(DockLayout::validate(layout,known,validation)){
            DockLayout::remap(layout,paneIds);
            rebuilt=panes->restore(layout,false,true);
            if(rebuilt){panes->setPrevious(oldLayout);panes->project=true;}
        }
    }
    tray->load(data["imageTray"].toObject().toVariantMap(),base,documentIds);
    auto* selected=documents->byId(documentIds.value(data["activeAssetId"].toString()));
    if(dynamic_cast<AssetWindow*>(selected))lastAsset=selected;
    else if(auto* doc=assetWindow(resolve(data["lastAsset"].toString())))lastAsset=doc;
    if(active&&!panes->snapshot()["hidden"].toArray().contains(PaneRegistry::id(active)))activateDocument(active);
    restoringProject=false;
    if(active)panes->selected(active);
    else if(rebuilt&&panes->registry.find(data["activePaneId"].toString()))
        panes->rememberFocus(data["activePaneId"].toString());
    updateHistoryActions();syncAssets();
    if(!rebuilt){
        for(auto id:paneIds)panes->routeNew(id);
    }
    importPins(mapPins(data["pins"].toArray().toVariantList(),base,true));
    message=QString("已打开工作区 · %1 个窗口").arg(opened);
    if(v2&&withLayout&&!rebuilt)message+=" · 布局不可用，已沿用现有布局";
    if(!missing.isEmpty())message+=QString("\n有 %1 个素材路径无法读取\n").arg(missing.size())+missing.join('\n');
    rememberWorkspace(path);
    if(!v2)currentWorkspacePath.clear();
    return true;
}
