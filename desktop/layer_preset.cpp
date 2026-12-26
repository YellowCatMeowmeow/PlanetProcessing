
#include "layer_preset.h"
#include <QDir>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include "script_workflow.h"
#include <QUuid>
namespace Layers {
QString unique(){return QUuid::createUuid().toString(QUuid::Id128);}
int index(const QVariantList& items,QString id){
    for(int i=0;i<items.size();++i)if(items[i].toMap()["id"]==id)return i;
    return -1;
}
bool compatible(const Tool& t){
    if(t.engine!=Engine::Image||t.input!=Input::Image)return false;
    if(QStringList{"registax-original","panel-clone","panel-psf-apply"}.contains(t.command))return false;
    return isSolarDetailTool(t)||QStringList{"imppg-points","imppg-curve","stretch","autostf","menu-invert","menu-gamma","menu-saturation",
        "menu-rgb-gain","imppg-awb","solar-colorize","rgb-shift","astro-hsl","imppg-exposure","panel-levels"}.contains(t.command);
}
QVariantMap adjustment(const Tool& t,const QVariantMap& params){
    int stage=isSolarDetailTool(t)?4:QStringList{"solar-colorize","menu-saturation","menu-rgb-gain","imppg-awb","astro-hsl"}.contains(t.command)?5:3;
    return {{"id",unique()},{"name",t.name},{"kind","adjustment"},{"toolId",t.id},{"toolParams",params},{"stage",stage}};
}
QVariantList executableList(QVariantList items){
    for(auto& item:items){
        auto layer=item.toMap();
        if(layer["kind"]=="group")layer["layers"]=executableList(layer["layers"].toList());
        if(layer["kind"]=="adjustment"){
            auto params=layer["toolParams"].toMap();
            const auto* t=restoreTool(layer["toolId"].toString(),params);
            QVariantMap values;
            if(t&&compatible(*t)){
                const auto args=argumentsFor(*t,"input","output",params);
                for(int i=3;i+1<args.size();i+=2)values[args[i]]=args[i+1];
                layer["step"]=QVariantMap{{"id",t->command},{"name",t->name},{"values",values}};
            }else layer.remove("step");
        }
        for(auto k:{"toolParams","toolId","locked","expanded"})layer.remove(k);
        item=layer;
    }
    return items;
}
}
namespace Presets {
using Map=QVariantMap;
QVariantMap create(QVariantList items,QSize size,QString name){
    if(!items.isEmpty()&&items.first().toMap()["id"]=="bg")items.removeFirst();
    return {{"format","PlanetProcessing layer preset"},{"name",name},{"version",1},{"base","current-frame"},
        {"referenceSize",QVariantList{size.width(),size.height()}},{"layers",items}};
}
QString validate(Map preset){
    if(preset["format"]!="PlanetProcessing layer preset"||preset["version"].toInt()!=1||preset["base"]!="current-frame")
        return "无法识别配方版本或背景绑定";
    QSet<QString> ids{"bg"};
    std::function<QString(QVariantList,int)> check=[&](QVariantList layers,int depth)->QString{
        if(depth>16||layers.isEmpty())return "配方需要至少一个有效图层";
        for(auto v:layers){
            auto l=v.toMap();auto name=l["name"].toString(),id=l["id"].toString();
            if(id.isEmpty()||ids.contains(id)||ids.size()>=512)return name+" 的图层编号缺失、重复或数量超限";
            ids.insert(id);
            if(l["kind"]=="group"){
                auto error=check(l["layers"].toList(),depth+1);if(!error.isEmpty())return error;
            }else if(l["kind"]=="pixel"){
                if(!QFileInfo(l["imagePath"].toString()).isFile()&&l.value("visible",true).toBool())return name+" 缺少参考文件，请重新定位";
                if(l["binding"]=="ordered"||l["binding"]=="time"){
                    auto list=l["sync"].toList();if(list.isEmpty())return name+" 未指定逐帧对应关系";
                    QSet<QString> times;
                    for(auto v:list){
                        auto rec=v.toMap();auto key=rec["utc"].toString();
                        if(l["binding"]=="time"&&(key.isEmpty()||times.contains(key)))return name+" 的拍摄时间有缺失或重复";
                        times.insert(key);if(rec["imagePath"].toString().isEmpty())return name+" 同步文件缺失";
                    }
                }
            }else if(l["kind"]=="adjustment"){
                auto params=l["toolParams"].toMap();auto* t=restoreTool(l["toolId"].toString(),params);
                if(!t||!Layers::compatible(*t))return name+" 不支持作为调整层";
            }else return name+" 包含未知图层类型";
            auto mask=l["mask"].toMap();
            if(mask["kind"]=="file"&&!QFileInfo(mask["path"].toString()).isFile())return name+" 缺少灰度蒙版，请重新定位";
        }
        return {};
    };
    return check(preset["layers"].toList(),0);
}
QString save(QString file,Map p){
    auto error=validate(p);if(!error.isEmpty())return error;
    QSaveFile f(file);auto data=QJsonDocument::fromVariant(p).toJson();
    return f.open(QIODevice::WriteOnly)&&f.write(data)==data.size()&&f.commit()?QString():f.errorString();
}
Map load(QString file,QString& error){
    QFile f(file);if(!f.open(QIODevice::ReadOnly)||f.size()>16*1024*1024){error="配方不可读或包含过多笔画";return {};}
    auto p=QJsonDocument::fromJson(f.readAll()).toVariant().toMap();
    error=validate(p);return error.isEmpty()?p:Map{};
}
QList<Map> examples(){
    QList<Map> result;
    auto item=[](QString id,QString name,QString mask,double strength){
        auto layer=Layers::adjustment(*findTool(id),{});layer["name"]=name;layer["opacity"]=strength;
        if(!mask.isEmpty())layer["mask"]=Map{{"kind",mask},{"feather",6},{"space",mask=="disk"||mask=="prominence"?"disk":"canvas"}};
        return layer;
    };
    auto rim=item("wavelet","日珥增强","prominence",.65);rim["blend"]="screen";
    result<<create({item("wavelet","日面细节","disk",.8),rim,item("solar-colorize","渐变上色","",1)},{},"太阳 Hα · 完整日面与日珥")
          <<create({item("unsharp","黑子结构","shadows",.55)},{},"太阳白光 · 黑子")
          <<create({item("wavelet","云带","disk",.65)},{},"木星 · 完整盘面")
          <<create({item("unsharp","局部对比","detail",.65)},{},"月面 · 局部对比");
    auto edge=item("unsharp","盘缘过渡","limb",.18);
    auto halo=item("imppg-exposure","日珥亮度","prominence",.6);
    halo["toolParams"]=Map{{"factor",1.8}};
    result<<create({halo,item("wavelet","日面细节","disk",.6),edge,
                    item("wavelet","日珥结构","prominence",.25),item("solar-colorize","统一渐变","",1)},
                    {},"太阳 · 日面、盘缘、日珥分区");
    auto lum=item("wavelet","明度细节","",.65);lum["blend"]="luminosity";
    result<<create({lum},{},"LRGB · 彩色图明度增强");
    return result;
}
}