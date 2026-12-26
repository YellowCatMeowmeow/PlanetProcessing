#include "solar_checkpoint.h"
#include "solar_cache_copy.h"
#include "solar_sequence_list.h"
#include <QLockFile>
#include <QStorageInfo>
#include <QTemporaryDir>
#include "solar.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

bool solarCacheChild(const QString& parent,const QString& path){
    const auto directory=QDir(parent).canonicalPath();
    const auto child=QFileInfo(path).canonicalFilePath();
    return !directory.isEmpty()&&!child.isEmpty()&&child.startsWith(directory+'/',Qt::CaseInsensitive);
}

QString solarSequenceStamp(const QString& path){
    const QFileInfo source(path);
    if(!source.exists())return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto add=[&](const QFileInfo& file){
        if(!file.isFile()||file.size()<=0)return false;
        hash.addData(file.canonicalFilePath().toUtf8());
        hash.addData(QByteArray::number(file.size())+':'+QByteArray::number(file.lastModified().toMSecsSinceEpoch())+'\n');
        return true;
    };
    if(!source.isDir()&&!add(source))return {};
    if(source.isDir()||source.suffix().compare("smslist",Qt::CaseInsensitive)==0){
        try{
            const auto files=solar::sequenceImagePaths(path.toStdWString());
            if(files.empty())return {};
            for(const auto& file:files)if(!add(QFileInfo(QString::fromStdWString(file.wstring()))))return {};
        }catch(const std::exception&){return {};}
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool SolarCheckpoint::save() const {
    const QJsonObject data{{"version",2},{"source",source},{"source_stamp",sourceStamp},
        {"seed",seed},{"seed_label",seedLabel},{"parameters",QJsonObject::fromVariantMap(parameters)},
        {"create_copy",createCopy},{"plan",plan},{"completed",completed},{"finished",finished}};
    const auto bytes=QJsonDocument(data).toJson(QJsonDocument::Compact);
    QSaveFile file(QDir(folder).filePath("resume.json"));
    return file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size()&&file.commit();
}

std::optional<SolarCheckpoint> latestSolarCheckpoint(const QString& root,const QString& source,const QString& requested){
    const auto original=QFileInfo(source).canonicalFilePath();
    if(original.isEmpty())return {};
    static const QRegularExpression name(R"(^solar-work-[a-zA-Z0-9]{6}$)");
    std::optional<SolarCheckpoint> latest;
    QDateTime modified;
    for(const auto& folder:QDir(root).entryInfoList({"solar-work-*"},QDir::Dirs|QDir::NoSymLinks|QDir::NoDotAndDotDot)){
        if(!requested.isEmpty()&&folder.fileName()!=requested)continue;
        if(!name.match(folder.fileName()).hasMatch()||folder.isJunction()||!solarCacheChild(root,folder.absoluteFilePath()))continue;
        const QFileInfo journal(QDir(folder.absoluteFilePath()).filePath("resume.json"));
        if(journal.isSymLink()||(latest&&journal.lastModified()<=modified)||journal.size()>16*1024*1024)continue;
        QFile file(journal.absoluteFilePath());
        if(!file.open(QIODevice::ReadOnly))continue;
        const auto data=QJsonDocument::fromJson(file.readAll()).object();
        if((data["version"].toInt()!=1&&data["version"].toInt()!=2)||data["finished"].toBool()||!data["parameters"].isObject()||
           data["source"].toString().compare(original,Qt::CaseInsensitive)!=0)continue;
        auto seed=data["seed"].toString();
        if(seed.isEmpty()&&data["completed"].toArray().isEmpty()&&data["plan"].toArray().isEmpty())continue;
        if(!seed.isEmpty()&&(!solarCacheChild(root,seed)||QFileInfo(seed).suffix().compare("smslist",Qt::CaseInsensitive)!=0))continue;
        latest=SolarCheckpoint{folder.canonicalFilePath(),original,data["source_stamp"].toString(),seed,data["seed_label"].toString(),
            data["parameters"].toObject().toVariantMap(),data["create_copy"].toBool(true),false,
            data["plan"].toArray(),data["completed"].toArray()};
        modified=journal.lastModified();
    }
    return latest;
}

int SolarCheckpoint::reusablePrefix(const QJsonArray& current,QString& input)const{
    int count=0;
    // A checkpoint never attests to a partial encode or to the final product.
    while(count<completed.size()&&count<plan.size()&&count+1<current.size()){
        if(plan.at(count)!=current.at(count))break;
        auto item=completed.at(count).toObject();
        auto path=QDir(folder).filePath(item["input"].toString());
        auto expected=item["stamp"].toString();
        if(expected.isEmpty()||!solarCacheChild(folder,path)||solarSequenceStamp(path)!=expected)break;
        input=path;++count;
    }
    return count;
}

std::pair<QString,QString> copySolarCheckpoint(const SolarCheckpoint& old,const QString& root){
    auto fail=[](const QString& reason){return std::make_pair(QString(),reason);};
    const auto oldRoot=QFileInfo(old.folder).absolutePath();
    if(QDir(root)==QDir(old.folder)||solarCacheChild(old.folder,root)||!QFileInfo(root).isDir())
        return fail("请在原任务之外选择缓存目录");
    QLockFile lock(QDir(old.folder).filePath("resume.lock"));lock.setStaleLockTime(0);
    if(!lock.tryLock())return fail("原任务正在运行，停止后再复制断点");
    auto saved=latestSolarCheckpoint(oldRoot,old.source,QFileInfo(old.folder).fileName());
    if(!saved||saved->plan!=old.plan||saved->completed!=old.completed||saved->parameters!=old.parameters||
       saved->seed!=old.seed||saved->sourceStamp!=old.sourceStamp)
        return fail("原断点已更新，请重新选择");
    auto valid=[&]{
        QString input;
        return (old.sourceStamp.isEmpty()||old.sourceStamp==solarSequenceStamp(old.source))&&
            old.reusablePrefix(old.plan,input)==old.completed.size();
    };
    if(!valid())return fail("原素材或阶段文件有变化，请先核对上次进度");
    QTemporaryDir temp(QDir(root).filePath("solar-work-XXXXXX"));
    if(!temp.isValid())return fail("无法创建新的任务目录，请检查写入权限");
    SolarCheckpoint next=*saved;next.folder=temp.path();
    struct List {QString name,header;QStringList paths;};
    QList<List> lists;
    QMap<QString,QString> copies;
    qint64 bytes=0;
    auto prepare=[&](const QString& input,const QString& owner)->QString{
        if(!solarCacheChild(owner,input)||!input.endsWith(".smslist",Qt::CaseInsensitive)||QFileInfo(input).isSymLink())return {};
        List list;list.name=QString("stage-%1.smslist").arg(lists.size());
        list.header=QString::fromStdString(pp::SolarSequenceHints::read(input.toStdWString()).header());
        for(const auto& path:solar::sequenceImagePaths(input.toStdWString())){
            const QFileInfo file(QString::fromStdWString(path.wstring()));
            auto src=file.canonicalFilePath();
            if(src.isEmpty()||file.isSymLink())return {};
            if(solarCacheChild(owner,src)){
                if(!copies.contains(src)){
                    const auto dest=QString("frames/%1/").arg(copies.size())+file.fileName();
                    copies.insert(src,dest);bytes+=file.size();
                }
                list.paths<<temp.filePath(copies[src]);
            }else list.paths<<src; // A screening list may point to original images.
        }
        if(list.paths.isEmpty())return {};
        lists<<list;return list.name;
    };
    try{
        if(!old.seed.isEmpty()){
            auto name=prepare(old.seed,QFileInfo(old.seed).absolutePath());
            if(name.isEmpty())return fail("旧线性清单不可读");
            next.seed=temp.filePath(name);
        }
        for(int i=0;i<next.completed.size();++i){
            auto stage=next.completed.at(i).toObject();
            auto name=prepare(QDir(old.folder).filePath(stage["input"].toString()),old.folder);
            if(name.isEmpty())return fail("只能迁移经过校验的完整序列");
            stage["input"]=name;next.completed[i]=stage;
        }
    }catch(const std::exception&){return fail("中间序列缺失，请检查上次的任务目录");}
    const auto free=QStorageInfo(temp.path()).bytesAvailable();
    if(free>=0&&free<bytes)return fail(QString("迁移需要 %1 GB，目标盘剩余 %2 GB")
        .arg(bytes/1073741824.,0,'f',2).arg(free/1073741824.,0,'f',2));
    auto digest=[](const QString& file){
        QCryptographicHash hash(QCryptographicHash::Sha256);QFile reader(file);
        return reader.open(QIODevice::ReadOnly)&&hash.addData(&reader)?hash.result():QByteArray();
    };
    for(auto it=copies.cbegin();it!=copies.cend();++it){
        const auto dst=temp.filePath(it.value());
        if(!QDir().mkpath(QFileInfo(dst).absolutePath())||!QFile::copy(it.key(),dst))return fail("复制失败，请检查缓存目录的空间和权限");
        auto check=digest(dst);
        if(check.isEmpty()||check!=digest(it.key()))return fail("复制的图像与原阶段不一致");
    }
    for(const auto& list:lists){
        QSaveFile file(temp.filePath(list.name));
        auto data=(list.header+list.paths.join('\n')+'\n').toUtf8();
        if(!file.open(QIODevice::WriteOnly)||file.write(data)!=data.size()||!file.commit())return fail("无法重建阶段清单");
    }
    for(int i=0;i<next.completed.size();++i){
        auto stage=next.completed.at(i).toObject();
        auto stamp=solarSequenceStamp(temp.filePath(stage["input"].toString()));
        if(stamp.isEmpty())return fail("无法校验新阶段清单");
        stage["stamp"]=stamp;next.completed[i]=stage;
    }
    QSaveFile record(temp.filePath("process.json"));
    const auto data=QJsonDocument(QJsonObject{{"tool","script-solar-timelapse"},{"input",old.source},{"output",temp.filePath("result")}}).toJson();
    if(!valid()||!record.open(QIODevice::WriteOnly)||record.write(data)!=data.size()||!record.commit()||!next.save())
        return fail("断点校验或保存失败，原进度已保留");
    temp.setAutoRemove(false);
    return {next.folder,{}};
}