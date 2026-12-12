#include "thumbnail_scheduler.h"
ThumbnailScheduler::ThumbnailScheduler(QObject* parent):QObject(parent){
    timer.setSingleShot(true);
    connect(&timer,&QTimer::timeout,this,&ThumbnailScheduler::dispatch);
}
void ThumbnailScheduler::reset(){pending.clear();failed.clear();cache.clear();}
QPixmap ThumbnailScheduler::request(QString key,QJsonObject job){
    if(auto* cached=cache.object(key))return *cached;
    if(active!=key&&!failed.contains(key)){pending[key]=job;if(active.isEmpty()&&!timer.isActive())timer.start(12);}
    return {};
}
void ThumbnailScheduler::dispatch(){
    if(!active.isEmpty())return;
    while(!pending.isEmpty()){
        auto key=pending.firstKey();auto request=pending.take(key);
        if(visible&&!visible(key))continue;
        active=key;
        client.send(request,[this,key](const QJsonObject& reply){
            active.clear();
            auto image=PreviewClient::decodeImage(reply);
            if(image.isNull())failed.insert(key);
            else cache.insert(key,new QPixmap(QPixmap::fromImage(image)),int(image.sizeInBytes()/1024+1));
            if(ready)ready(key,reply);
            timer.start(1);
        });
        return;
    }
}
