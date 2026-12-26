#include "native_paths.h"
#include "layer_stack.h"
#include "workspace_state.h"
#include "workspace_support.h"
#include "script_workflow.h"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QTemporaryFile>
#include <QUuid>

namespace Layers {
QVariantList stack(AssetWindow* doc){
    if(!doc)return {};
    auto items=doc->property("layers").toList();
    if(items.isEmpty())items<<QVariantMap{{"id","bg"},{"name","背景"},{"kind","pixel"},{"imagePath",doc->property("asset")},{"locked",true},{"fit","native-center"}};
    return items;
}
QVariantMap manifest(AssetWindow* doc,QVariantList items){
    QVariantMap result{{"source",doc->property("asset")},{"version",1},{"layers",executableList(items)}};
    return result;
}
void install(AssetWindow* doc,QVariantList items,QString active){
    doc->setProperty("layers",items);doc->setProperty("targetLayerId",active.isEmpty()?QString("bg"):active);
    doc->setProperty("manifest",items.isEmpty()?QVariant{}:QVariant(manifest(doc,items)));
}
void change(AssetWindow* doc,QVariantList items,QString active,QString title,bool continuous){
    if(!doc||doc->history.isEmpty())return;
    auto path=doc->property("asset").toString();
    auto old=doc->history.at(doc->revision);
    if(items==old.layers)return;
    doc->history.resize(doc->revision+1);
    const auto key=active+"/"+title;
    bool amend=continuous&&doc->property("gesture").toString()==key&&doc->revision>0&&old.layerId==active&&old.title==title;
    if(!amend){doc->history.append(AssetWindow::Revision{path,title,1,items,active});++doc->revision;}
    else doc->history[doc->revision].layers=items;
    auto* timer=doc->findChild<QTimer*>("layerGesture");
    if(!timer){
        timer=new QTimer(doc);timer->setObjectName("layerGesture");timer->setSingleShot(true);
        QObject::connect(timer,&QTimer::timeout,doc,[doc]{doc->setProperty("gesture",{});});
    }
    doc->setProperty("gesture",continuous?key:QString());timer->start(400);
    install(doc,items,active);
    doc->setProperty("revisionId",doc->property("revisionId").toULongLong()+1);
    auto* render=doc->findChild<QTimer*>("layerRender");
    if(!render){
        render=new QTimer(doc);render->setObjectName("layerRender");render->setSingleShot(true);
        QObject::connect(render,&QTimer::timeout,doc,[doc]{if(doc->refreshPixels)doc->refreshPixels();});
    }
    if(!continuous||!render->isActive())render->start(continuous?45:0);
}
void addPixels(AssetWindow* doc,QStringList files,QString replace){
    if(!doc||files.isEmpty())return;
    auto items=stack(doc);QString active;
    for(auto file:files){
        if(!isImage(file))continue;
        if(!replace.isEmpty()){
            int i=index(items,replace);if(i<0)return;
            auto layer=items[i].toMap();if(layer["kind"]!="pixel"||layer["locked"].toBool())return;
            layer["imagePath"]=file;items[i]=layer;active=replace;
        }else{
            active=unique();
            items<<QVariantMap{{"id",active},{"name",QFileInfo(file).completeBaseName()},{"kind","pixel"},{"fit","fit"},{"imagePath",file},{"binding","static"}};
        }
    }
    if(!active.isEmpty())change(doc,items,active,replace.isEmpty()?"添加像素图层":"替换像素图层");
}
QString materialize(AssetWindow* doc,QString folder,QString& error,QVariantList items){
    if(!doc)return {};
    if(items.isEmpty())items=doc->property("layers").toList();
    if(items.isEmpty())return doc->property("asset").toString();
    auto data=QJsonDocument::fromVariant(manifest(doc,items)).toJson(QJsonDocument::Compact);
    QByteArray key=data;
    std::function<void(QVariantList)> visit=[&](QVariantList values){
        for(auto v:values){
            auto layer=v.toMap();visit(layer["layers"].toList());
            for(auto path:{layer["imagePath"].toString(),layer["mask"].toMap()["path"].toString()})if(!path.isEmpty()){
                QFileInfo f(path);key+=QByteArray::number(f.size())+"/"+QByteArray::number(f.lastModified().toMSecsSinceEpoch());
            }
        }
    };
    visit(items);
    QDir dir(QDir(folder).filePath("layer-snapshots"));dir.mkpath(".");
    QString out=dir.filePath(QString::fromLatin1(QCryptographicHash::hash(key,QCryptographicHash::Sha256).toHex())+".fits");
    if(QFileInfo(out).size()>2880)return out;
    QTemporaryFile file(dir.filePath("manifest-XXXXXX.json"));
    if(!file.open()||file.write(data)!=data.size()){error="无法创建合成清单";return {};}
    file.close();
    QProcess job;job.start(pp::workerPath("pp_image"),{"compose-layers",file.fileName(),out});
    if(!job.waitForFinished(-1)||job.exitCode()||job.exitStatus()!=QProcess::NormalExit||!QFileInfo::exists(out)){
        error="合成未完成，请检查图层与磁盘空间  "+QString::fromUtf8(job.readAllStandardError()).trimmed();return {};
    }
    return out;
}
}
