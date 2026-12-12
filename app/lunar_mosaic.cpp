#include "core.h"
#include <QtCore>
#include <QTransform>

namespace {
struct Tile {
    QTransform inverse;
    int w,h,c,id;
    double gain;
    std::unique_ptr<QTemporaryFile> file;
    const float* pixels;
    float at(int x,int y,int channel)const{return pixels[(size_t(y)*w+x)*c+channel];}
    double sample(double x,double y,int channel)const{
        int i=int(x),j=int(y),k=qMin(i+1,w-1),l=qMin(j+1,h-1);
        return gain*std::lerp(std::lerp(double(at(i,j,channel)),double(at(k,j,channel)),x-i),
                              std::lerp(double(at(i,l,channel)),double(at(k,l,channel)),x-i),y-j);
    }
};
}

QJsonObject renderLunarMosaic(QString recipe,QString output){
    QFile f(recipe);
    if(!f.open(QIODevice::ReadOnly))throw std::runtime_error("请重新打开月面拼接方案");
    auto plan=QJsonDocument::fromJson(f.readAll()).object();
    auto items=plan["tiles"].toArray();
    double feather=plan.value("feather").toDouble(64);
    if(items.size()<2||items.size()>9||feather<0||feather>4096)throw std::runtime_error("请检查拼接分块和羽化宽度");
    const auto base=QFileInfo(output).absolutePath();
    QTemporaryDir stage(base+"/.pp-mosaic-XXXXXX");
    if(!stage.isValid())throw std::runtime_error("请检查拼接输出目录的写入权限");
    QRectF bounds;std::vector<Tile> tiles;
    int channels=0,id=0;
    for(auto element:items){
        auto map=element.toObject();++id;
        if(!map.value("enabled").toBool(true))continue;
        auto im=sms::readImage(map["path"].toString().toStdWString());
        if(!channels)channels=im.c;
        if(im.c!=channels||im.w!=map["w"].toInt()||im.h!=map["h"].toInt())
            throw std::runtime_error("分块尺寸已改变或通道不一致，请先统一彩色或单色后重新定位");
        auto m=map["transform"].toArray();
        if(m.size()!=6)throw std::runtime_error("分块定位数据不完整");
        QTransform t(m[0].toDouble(),m[1].toDouble(),m[2].toDouble(),m[3].toDouble(),m[4].toDouble(),m[5].toDouble());
        const double gain=map.value("gain").toDouble(1.);
        if(!t.isInvertible()||gain<=0||gain>8)throw std::runtime_error("分块变换或增益无效");
        bounds=bounds.united(t.mapRect(QRectF(0,0,im.w,im.h)));
        // Keep only one decoded source on the heap. Map the linear planes for row-wise sampling.
        auto file=std::make_unique<QTemporaryFile>(stage.filePath("tile-XXXXXX"));
        const auto bytes=qint64(im.p.size()*sizeof(float));
        if(!file->open()||file->write(reinterpret_cast<const char*>(im.p.data()),bytes)!=bytes||!file->flush())
            throw std::runtime_error("拼接缓存写入失败，请检查目标盘剩余空间");
        auto* pixels=reinterpret_cast<const float*>(file->map(0,bytes));
        if(!pixels)throw std::runtime_error("无法映射分块缓存，请检查剩余空间");
        tiles.push_back({t.inverted(),im.w,im.h,im.c,id,gain,std::move(file),pixels});
    }
    if(tiles.size()<2)throw std::runtime_error("至少启用两块图像");
    if(!std::isfinite(bounds.width())||!std::isfinite(bounds.height())||
       bounds.width()>INT_MAX/4||bounds.height()>INT_MAX/4)throw std::runtime_error("画布范围异常，请检查分块位置");
    const double left=std::floor(bounds.left()),top=std::floor(bounds.top());
    const int w=int(std::ceil(bounds.right())-left),h=int(std::ceil(bounds.bottom())-top);
    if(4.*w*h*(channels+2)>QStorageInfo(base).bytesAvailable())throw std::runtime_error("目标盘剩余空间不足，请更换输出目录");
    const auto stem=QFileInfo(output).completeBaseName();
    QStringList paths{base+"/"+stem+"_coverage.fits",base+"/"+stem+"_source.fits",output};
    for(int pass=0;pass<3;++pass){
        auto dest=stage.filePath(QString::number(pass)+".fits");
        sms::writeFitsRows(dest.toStdWString(),w,h,pass==2?channels:1,{},[&](int c,int y,float* row){
            for(int x=0;x<w;++x){
                double sum=0,weight=0,best=0;int source=0,count=0;
                for(const auto& tile:tiles){
                    auto p=tile.inverse.map(QPointF(x+left+.5,y+top+.5));
                    double u=p.x(),v=p.y();
                    if(u<0||v<0||u>=tile.w||v>=tile.h)continue;
                    double edge=std::min({u,v,tile.w-u,tile.h-v});
                    double k=feather>0?std::clamp(edge/feather,1.e-6,1.):1;
                    if(k>best){best=k;source=tile.id;}
                    if(pass==2){
                        double pixel=tile.sample(std::clamp(u-.5,0.,tile.w-1.),std::clamp(v-.5,0.,tile.h-1.),c);
                        if(!feather&&count)continue;
                        sum+=pixel*k;weight+=k;
                    }
                    ++count;
                }
                row[x]=pass==0?float(count):pass==1?float(source):float(weight?sum/weight:0);
            }
        });
    }
    plan["origin"]=QJsonArray{left,top};plan["size"]=QJsonArray{w,h};
    plan["coverage"]=paths[0];plan["sourceIndex"]=paths[1];
    const auto record=base+"/"+stem+".mosaic.json";
    QFile manifest(stage.filePath("plan.json"));auto bytes=QJsonDocument(plan).toJson();
    if(!manifest.open(QIODevice::WriteOnly)||manifest.write(bytes)!=bytes.size()||!manifest.flush())
        throw std::runtime_error("拼接记录写入失败");
    manifest.close();
    for(const auto& path:paths)if(QFileInfo::exists(path))throw std::runtime_error("结果已存在，请更换输出名称");
    if(!QFile::rename(manifest.fileName(),record))throw std::runtime_error("记录已存在或不可写，请更换输出名称");
    for(int i=0;i<paths.size();++i)if(!QFile::rename(stage.filePath(QString::number(i)+".fits"),paths[i]))
        throw std::runtime_error("无法保存拼接结果，请检查文件名和目标目录");
    return plan;
}
