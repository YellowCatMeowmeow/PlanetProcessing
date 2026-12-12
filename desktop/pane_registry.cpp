#include "pane_registry.h"
#include <QUuid>
QString Pane::title() const{
    if(content&&!content->windowTitle().isEmpty())return content->windowTitle();
    return kind=="image"?"素材":kind=="preview"?"实时预览":"处理窗口";
}
Pane& PaneRegistry::add(QString id,QString kind,QWidget* content){
    if(id.isEmpty()||items.contains(id))id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    content->setProperty("paneId",id);
    order<<id;
    auto& item=items[id];item.id=id;item.kind=kind;item.content=content;
    if(item.document()){
        item.frame=qobject_cast<QMdiSubWindow*>(content);
        item.flags=content->windowFlags();
    }
    return item;
}
Pane* PaneRegistry::find(const QString& id){
    auto i=items.find(id);return i!=items.end()&&i->content?&i.value():nullptr;
}
QStringList PaneRegistry::ids() const{
    QStringList result;
    for(const auto& id:order)if(items.value(id).content)result<<id;
    return result;
}
