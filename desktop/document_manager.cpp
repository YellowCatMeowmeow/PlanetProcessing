#include "document_manager.h"
#include "workspace_state.h"
#include <QUuid>

void DocumentManager::registerDocument(QMdiSubWindow* w,QString id){
    if(QUuid(id).isNull()||byId(id))id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    w->setProperty("documentId",id);
    w->setProperty("revisionId",1);
    order.append(w);
    connect(w,&QObject::destroyed,this,[this]{order.removeIf([](const auto& w){return !w;});});
}
void DocumentManager::activate(QMdiSubWindow* w){
    if(w&&order.removeOne(w))order.append(w);
}
QList<QMdiSubWindow*> DocumentManager::allDocuments() const{
    QList<QMdiSubWindow*> result;
    for(const auto& w:order)if(w&&!w->property("closingDocument").toBool())result<<w.data();
    return result;
}
QMdiSubWindow* DocumentManager::byId(const QString& id) const{
    if(!id.isEmpty())for(const auto& w:order)if(w&&w->property("documentId")==id)return w;
    return nullptr;
}
QMdiSubWindow* DocumentManager::currentAsset() const{
    for(auto i=order.crbegin();i!=order.crend();++i)
        if(dynamic_cast<AssetWindow*>(i->data())&&!(*i)->property("stashed").toBool()&&!(*i)->isHidden()&&!(*i)->property("closingDocument").toBool())return i->data();
    return nullptr;
}
bool DocumentManager::requestClose(const QString& id){
    auto* w=byId(id);return w&&w->close();
}
QStringList DocumentManager::references() const{
    QStringList paths;
    for(auto* w:allDocuments()){
        if(auto* image=dynamic_cast<AssetWindow*>(w))for(const auto& revision:image->history)paths<<revision.path;
        for(const auto* key:{"asset","source","rankingFile","animationPath","inputRecord"}){
            auto path=w->property(key).toString();if(!path.isEmpty())paths<<path;
        }
    }
    return paths;
}
