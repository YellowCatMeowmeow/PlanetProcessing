#include "workspace.h"
#include "workspace_state.h"
#include "image_view.h"
#include "asset_input.h"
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
QString storedPath(const QDir& base,const QString& path,bool reading){
    if(path.trimmed().isEmpty())return {};
    if(reading)return QDir::cleanPath(base.absoluteFilePath(path));
    const auto absolute=QFileInfo(path).absoluteFilePath(),relative=base.relativeFilePath(absolute);
    return relative==".."||relative.startsWith("../")?absolute:relative;
}
QVariantMap mapParameters(const Tool& tool,QVariantMap params,const QDir& base,bool reading){
    for(const auto& f:tool.fields)if(f.file&&params.contains(f.key))params[f.key]=storedPath(base,params[f.key].toString(),reading);
    if(tool.id=="solar-screen"||tool.id=="script-solar-timelapse"){
        auto selected=params.value("screen-selection").toMap();
        if(selected.contains("source")){
            selected["source"]=storedPath(base,selected["source"].toString(),reading);
            params["screen-selection"]=selected;
        }
    }
    if(tool.id=="analyze"&&params.contains("ranking"))params["ranking"]=storedPath(base,params["ranking"].toString(),reading);
    if(tool.id=="image-container"){
        for(const auto* key:{"images","results"})if(params.contains(key)){
            auto items=params.value(key).toList();
            for(auto& item:items){auto row=item.toMap();row["path"]=storedPath(base,row.value("path").toString(),reading);item=row;}
            params[key]=items;
        }
    }else if(tool.id=="process-container"||tool.id=="script-solar-timelapse"){
        const auto key=tool.id=="process-container"?"steps":"detail-steps";
        if(!params.contains(key))return params;
        auto steps=params.value(key).toList();
        for(auto& item:steps){
            auto row=item.toMap();const auto* step=findTool(row.value("id").toString());
            if(step&&!step->command.isEmpty())row["values"]=mapParameters(*step,row.value("values").toMap(),base,reading);
            item=row;
        }
        params[key]=steps;
    }
    return params;
}
QVariantList mapPins(QVariantList pins,const QDir& base,bool reading){
    for(auto& item:pins){auto p=item.toMap();if(auto* t=findTool(p.value("id").toString()))p["params"]=mapParameters(*t,p.value("params").toMap(),base,reading);item=p;}
    return pins;
}
QVariantMap captureWindow(QMdiSubWindow* w,const QDir& base){
    if(const auto* doc=dynamic_cast<AssetWindow*>(w)){
        QVariantList revisions;const auto frame=doc->findChild<QSpinBox*>("frameNumber")->value();
        for(int i=0;i<doc->history.size();++i){const auto& r=doc->history[i];
            revisions<<QVariantMap{{"path",storedPath(base,r.path,false)},{"title",r.title},{"frame",i==doc->revision?frame:r.frame}};
        }
        const auto* picture=static_cast<ImageView*>(doc->findChild<QWidget*>("picture"));
        return {{"kind","image"},{"original",doc->property("originalName")},{"alias",doc->property("assetAlias").toString()},{"revisions",revisions},{"revision",doc->revision},
            {"view",doc->property("pendingView").isValid()?doc->property("pendingView"):picture->viewState()}};
    }
    for(const auto* child:w->children())if(const auto* form=dynamic_cast<const FormState*>(child)){
        const auto* selector=w->findChild<AssetInput*>("input");
        return {{"kind","process"},{"id",form->id},{"params",mapParameters(*findTool(form->id),form->capture(),base,false)},
            {"input",storedPath(base,selector?selector->path():QString(),false)},{"holdInput",selector&&selector->hasHeldPath()}};
    }
    for(const auto* key:{"rankingReport","segmentPlan","measurementPath","solarTransitRecord"})if(w->property(key).isValid())
        return {{"kind",key},{"path",storedPath(base,w->property(key).toString(),false)}};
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
    for(auto* w:area->subWindowList()){
        collectOpenPaths(captureWindow(w,base),base,references.openAssets);
        for(const char* key:{"asset","source","rankingFile"}){
            const auto path=w->property(key).toString();
            if(!path.isEmpty()&&QFileInfo::exists(path))references.openAssets<<QFileInfo(path).absoluteFilePath();
        }
    }
    if(preview){
        const auto path=preview->property("source").toString();
        if(!path.isEmpty())references.openAssets<<path;
    }
    collectOpenPaths(mapPins(pinStates(),base,false),base,references.openAssets);
    references.openAssets.removeDuplicates();
    references.openAssets.sort();
    references.recentWorkspaces=recentItems("recentWorkspaceFiles");
    if(!currentWorkspacePath.isEmpty())references.recentWorkspaces<<currentWorkspacePath;
    references.recentWorkspaces.removeDuplicates();
    return references;
}

bool Workspace::saveWorkspace(const QString& path,QString& error){
    const auto base=QFileInfo(path).absoluteDir();QVariantList windows;
    for(auto* w:area->subWindowList(QMdiArea::StackingOrder)){
        auto entry=captureWindow(w,base);if(entry.isEmpty())continue;
        auto rect=w->geometry();
        if (w->isMinimized() || w->isShaded() || w->isMaximized()) {
            const auto expanded = w->property("expandedGeometry").toRect();
            if (expanded.isValid()) rect = expanded;
            else if (w->normalGeometry().isValid()) rect = w->normalGeometry();
            if (w->isShaded()) rect.moveTopLeft(w->pos());
        }
        entry["rect"]=QVariantList{rect.x(),rect.y(),rect.width(),rect.height()};
        entry["display"]=w->isMinimized()||w->isShaded()?"minimized":w->isMaximized()?"maximized":"normal";
        entry["active"]=w==area->activeSubWindow();windows<<entry;
    }
    const auto bytes=QJsonDocument::fromVariant(QVariantMap{{"format","PlanetProcessing workspace"},{"version",1},{"windows",windows},
        {"lastAsset",storedPath(base,selectedAsset(),false)},{"pins",mapPins(pinStates(),base,false)}}).toJson(QJsonDocument::Indented);
    QSaveFile f(path);
    if(!f.open(QIODevice::WriteOnly)||f.write(bytes)!=bytes.size()||!f.commit()){error=f.errorString();return false;}
    rememberWorkspace(path);
    return true;
}

bool Workspace::loadWorkspace(const QString& path,QString& message){
    QFile file(path);if(!file.open(QIODevice::ReadOnly)){message=file.errorString();return false;}
    QJsonParseError why;const auto data=QJsonDocument::fromJson(file.readAll(),&why).object();
    if(why.error!=QJsonParseError::NoError||data["format"]!="PlanetProcessing workspace"||data["version"].toInt()!=1||!data["windows"].isArray()){
        message="工作区格式或版本无效  "+path;return false;
    }
    const auto base=QFileInfo(path).absoluteDir();QPointer<QMdiSubWindow> active;
    int opened=0;QStringList missing;
    auto resolve=[&](const QVariant& p){return storedPath(base,p.toString(),true);};
    auto available=[&](const QString& p){if(QFileInfo::exists(p))return true;if(!p.isEmpty()&&!missing.contains(p))missing<<p;return false;};
    for(const auto& row:data["windows"].toArray()){
        const auto entry=row.toObject().toVariantMap();const auto kind=entry.value("kind").toString();QMdiSubWindow* w=nullptr;
        if(kind=="image"){
            const auto revisions=entry.value("revisions").toList();QVector<AssetWindow::Revision> valid;int current=0;
            for(int i=0;i<revisions.size();++i){
                const auto r=revisions[i].toMap();const auto p=resolve(r.value("path"));
                if(!available(p)||(!isImage(p)&&!accepts(*findTool("extract-frame"),p)))continue;
                if(i<=entry.value("revision").toInt())current=int(valid.size());
                valid.push_back({p,r.value("title",QFileInfo(p).fileName()).toString(),std::max(1,r.value("frame",1).toInt())});
            }
            if(valid.isEmpty())continue;
            const auto& rev=valid[current];w=assetWindow(rev.path);
            if(!w){
                openAsset(rev.path,false);auto* doc=dynamic_cast<AssetWindow*>(assetWindow(rev.path));if(!doc)continue;
                const auto alias=entry.value("alias").toString();
                doc->history=valid;doc->revision=current;doc->setWindowTitle(alias.isEmpty()?rev.title:alias);doc->setProperty("originalName",entry.value("original"));
                if(!alias.isEmpty())doc->setProperty("assetAlias",alias);
                doc->setProperty("pendingView",entry.value("view"));if(rev.frame!=1)doc->display(rev.path,rev.frame);w=doc;
            }
        }else if(kind=="process"){
            auto params=entry.value("params").toMap();const auto input=resolve(entry.value("input"));
            const auto* t=restoreTool(entry.value("id").toString(),params,input);if(!t)continue;
            w=openTool(*t,mapParameters(*t,params,base,true),input);
            if(auto* selector=w->findChild<AssetInput*>("input"))selector->setPath(input,entry.value("holdInput").toBool());
        }else if(kind=="rankingReport"||kind=="segmentPlan"||kind=="measurementPath"||kind=="solarTransitRecord"){
            const auto p=resolve(entry.value("path"));if(!available(p))continue;
            if(kind=="rankingReport")analysisPlot(p);else if(kind=="segmentPlan")segmentTable(p);
            else if(kind=="solarTransitRecord")solarTransitReview(p);else showMeasurementTable(p);
            for(auto* existing:area->subWindowList())if(existing->property(kind.toLatin1().constData())==p){w=existing;break;}
        }
        if(!w)continue;
        placeWindow(w,entry,area->viewport()->size());w->raise();++opened;
        if(entry.value("active").toBool())active=w;
    }
    if(auto* doc=assetWindow(resolve(data["lastAsset"].toString())))lastAsset=doc;
    if(active)area->setActiveSubWindow(active);updateHistoryActions();
    importPins(mapPins(data["pins"].toArray().toVariantList(),base,true));
    message=QString("已打开工作区 · %1 个窗口").arg(opened);
    if(!missing.isEmpty())message+=QString("\n有 %1 个素材路径无法读取\n").arg(missing.size())+missing.join('\n');
    rememberWorkspace(path);
    return true;
}
