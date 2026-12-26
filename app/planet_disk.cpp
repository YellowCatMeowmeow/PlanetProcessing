#include "planet_disk.h"
#include "work_progress.h"
#include "map_ephemeris.h"
#include "observing_body.h"
#include "observing_overlay.h"
#include "observing.h"
#include "capture_metadata.h"
#include "derotation_timing.h"
#include "menu_processing.h"
#include <QTemporaryDir>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include "observation.h"
#include "solar.hpp"
#include <iostream>
#include <deque>
#include <omp.h>
#ifdef PP_RUST_SHARPEN
#include "pp_ffi.h"
#endif

namespace {
constexpr double rad=sms::pi/180.;
struct Point {double x,y;};
// X points right in the north-up view. Y is the polar axis and Z is the
// equatorial direction on the central meridian. Depth is positive toward Earth.
struct Surface {double x,y,z;};
struct Disk {
    double cx,cy,rx,ry,cosP,sinP,cosB,sinB;
    bool inverse(int x,int y,Surface& s) const {
        const double dx=x-cx,dy=y-cy;
        const double u=(dx*cosP+dy*sinP)/rx,v=(dx*sinP-dy*cosP)/ry;
        const double zz=1-u*u-v*v;if(zz<0)return false;
        const double depth=std::sqrt(zz);s={u,v*cosB+depth*sinB,depth*cosB-v*sinB};return true;
    }
    Point project(Surface s,double& depth) const {
        depth=s.y*sinB+s.z*cosB;const double u=rx*s.x,v=ry*(s.y*cosB-s.z*sinB);
        return {cx+u*cosP+v*sinP,cy+u*sinP-v*cosP};
    }
};
// A distant planet can cover less than the normal 3% limb cut. Only accept
// the small-object fit for a single resolved disk surrounded by dark sky.
solar::Disk isolatedPlanet(const solar::Image& mono){
    const auto d=solar::detectDisk(mono,true);
    if(!d.valid)return {};
    if(d.r<6)throw std::runtime_error("候选盘面半径不足 6 px，请使用原分辨率图像或手动设置圆心和赤道半径");
    if(std::min({d.x,d.y,mono.w-1-d.x,mono.h-1-d.y})<d.r*1.25)return {};
    const double area=sms::pi*d.r*d.r;
    if(area>mono.p.size()*.035)return {};
    std::array<float,48> inner{},sky{};
    for(int i=0;i<int(inner.size());++i){
        const double angle=2*sms::pi*i/inner.size();
        auto sample=[&](double scale){
            return mono.at(int(std::lround(d.x+scale*d.r*std::cos(angle))),
                           int(std::lround(d.y+scale*d.r*std::sin(angle))));
        };
        inner[i]=sample(.7);sky[i]=sample(1.25);
    }
    std::sort(inner.begin(),inner.end());std::sort(sky.begin(),sky.end());
    if(inner[5]<=sky[42]+1.e-6f)return {};
    const double cut=(inner[5]+sky[42])*.5;
    const auto bright=std::count_if(mono.p.begin(),mono.p.end(),[cut](float v){return v>cut;});
    return bright>=.65*area&&bright<=1.6*area?d:solar::Disk{};
}
Disk geometry(const sms::Image& im,const Params& p,bool saturn,QJsonObject* record=nullptr){
    double x=number(p,"cx",-1,-1,64000),y=number(p,"cy",-1,-1,64000),r=number(p,"radius",0,0,64000);
    bool smallFit=false;
    const double ratio=number(p,"ratio",1,.5,1),pa=number(p,"pa",0,-180,180),lat=number(p,"latitude",0,-90,90);
    if(x<0||y<0||r==0){
        const auto ring=saturn?fitSaturnOutline(im,ratio,pa*rad,true):std::optional<SaturnOutline>{};
        if(ring){
            if(x<0)x=ring->x;
            if(y<0)y=ring->y;
            if(r==0)r=ring->radius;
        }else{
            solar::Image mono;mono.w=im.w;mono.h=im.h;mono.p=sms::gray(im).p;
            auto detected=solar::detectDisk(mono);
            if(!detected.valid&&!saturn){
                detected=isolatedPlanet(mono);
                smallFit=detected.valid;
            }
            if(!detected.valid)throw std::runtime_error("无法自动拟合完整盘缘，请载入盘面测量，或在预览中设置圆心和赤道半径");
            if(x<0)x=detected.x;if(y<0)y=detected.y;if(r==0)r=detected.r;
        }
    }
    if(x>=im.w||y>=im.h||r<1)throw std::runtime_error("圆心超出图像或半径小于 1 px");
    if(record)*record={{"cx",x},{"cy",y},{"equatorial_radius_px",r},{"apparent_polar_radius_px",r*ratio},
        {"north_clockwise_deg",pa},{"disk_center_latitude_deg",lat},{"width",im.w},{"height",im.h}};
    if(record&&smallFit)(*record)["small_disk_fit"]=true;
    return {x,y,r,r*ratio,std::cos(pa*rad),std::sin(pa*rad),std::cos(lat*rad),std::sin(lat*rad)};
}
double radiansPerMinute(const Params& p){
    // Same approximate sidereal periods as PlanetCapture's derotation planner.
    static const QMap<QString,double> hours{{"木星 III",9.925},{"火星",24.6229},{"土星近似",10.7},{"天王星",17.24},{"海王星",16.11}};
    const auto body=p.value("body","木星 III"),direction=p.value("direction","向右");
    if(!hours.contains(body)||(direction!="向右"&&direction!="向左"))throw std::runtime_error("不支持的自转模型或方向");
    return (direction=="向左"?-1.:1.)*2*sms::pi/(60*hours[body]);
}
struct Turn {
    double c,s;
    explicit Turn(double angle):c(std::cos(angle)),s(std::sin(angle)){}
    Surface source(Surface dest) const{return {dest.x*c-dest.z*s,dest.y,dest.x*s+dest.z*c};}
};
bool inFrame(Point q,const sms::Image& im){return q.x>=0&&q.y>=0&&q.x<=im.w-1&&q.y<=im.h-1;}
sms::Image rotate(const sms::Image& im,const Disk& disk,double angle){
    sms::Image out=im;if(!angle)return out;
    const Turn turn(angle);
    #pragma omp parallel for if(im.p.size()>450000)
    for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x){
        Surface dest;if(!disk.inverse(x,y,dest))continue;
        double depth;const Point src=disk.project(turn.source(dest),depth);auto* pixel=&out.at(x,y);
        if(depth>0&&inFrame(src,im))im.samplePixel(float(src.x),float(src.y),pixel,sms::Resampling::Cubic);
        else std::fill_n(pixel,im.c,0.f);
    }
    return out;
}
template<class Visit>
void projectedPixels(const sms::Image& im,const Disk& disk,int w,double cm,const QString& direction,double minimum,Visit visit){
    const int h=w/2;cm*=rad;
    if(direction!="向左"&&direction!="向右")throw std::runtime_error("经度方向不正确");
    const double sign=direction=="向左"?-1.:1.;
    std::vector<double> sine(w),cosine(w);
    for(int x=0;x<w;++x){const double a=sign*((x+.5)*2*sms::pi/w-cm);sine[x]=std::sin(a);cosine[x]=std::cos(a);}
    #pragma omp parallel for if(w*h>150000)
    for(int y=0;y<h;++y){
        const double lat=(.5-(y+.5)/h)*sms::pi,sl=std::sin(lat),cl=std::cos(lat);
        for(int x=0;x<w;++x){double depth;const Point q=disk.project({cl*sine[x],sl,cl*cosine[x]},depth);
            if(depth>minimum&&inFrame(q,im))visit(x,y,q,depth);}
    }
}
sms::Image mapDisk(const sms::Image& im,const Disk& disk,const Params& p){
    const int w=int(number(p,"map-width",720,64,4096));sms::Image out(w,w/2,im.c);
    projectedPixels(im,disk,w,number(p,"meridian",0,0,360),p.value("lon-direction","向左"),0,[&](int x,int y,Point q,double){
        im.samplePixel(float(q.x),float(q.y),&out.at(x,y),sms::Resampling::Cubic);
    });
    return out;
}
void grid(sms::Image& im,const Disk& disk,double step){
    // Mark parallels and meridians by projecting curves; screen spacing stays
    // subpixel even on large disks, without scanning a bounding box per curve.
    auto mark=[&](Point q){
        int x=int(std::lround(q.x)),y=int(std::lround(q.y));
        if(x<0||x>=im.w||y<0||y>=im.h)return;
        if(im.c==1)im.at(x,y)=1;
        else{im.at(x,y,0)=.1f;im.at(x,y,1)=1.f;im.at(x,y,2)=.6f;}
    };
    const int n=std::max(180,int(std::ceil(2*sms::pi*disk.rx*1.5)));
    std::vector<Point> meridians,parallels;
    for(double a=0;step>0&&a<180;a+=step){
        meridians.push_back({std::sin(a*rad),std::cos(a*rad)});
        if(a)meridians.push_back({-std::sin(a*rad),std::cos(a*rad)});
    }
    if(step>0)meridians.push_back({0,-1});
    for(double b=0;step>0&&b<90;b+=step){
        parallels.push_back({std::sin(b*rad),std::cos(b*rad)});
        if(b)parallels.push_back({-std::sin(b*rad),std::cos(b*rad)});
    }
    for(int i=0;i<=n;++i){
        const double lon=2*sms::pi*i/n,lat=lon*.5-sms::pi*.5;
        const double sl=std::sin(lon),cl=std::cos(lon),sb=std::sin(lat),cb=std::cos(lat);
        for(auto m:meridians){double z;auto q=disk.project({cb*m.x,sb,cb*m.y},z);if(z>=0)mark(q);}
        for(auto b:parallels){double z;auto q=disk.project({b.y*sl,b.x,b.y*cl},z);if(z>=0)mark(q);}
        const double u=disk.rx*cl,v=disk.ry*sl;
        mark({disk.cx+u*disk.cosP+v*disk.sinP,disk.cy+u*disk.sinP-v*disk.cosP});
    }
}
}

QJsonObject planetAtlas(const QString& source,const QString& output,const Params& p){
    const auto csv=p.value("ephemeris");MapEphemeris table(csv,p.value("cm-system","CM III"));
    const double maxGap=60*number(p,"max-gap",30,.01,240),cutoff=number(p,"min-depth",.1,0,.95),power=number(p,"limb-power",1,0,6);
    const int w=int(number(p,"map-width",720,64,4096)),h=w/2;const auto direction=p.value("lon-direction","向左");
    sms::SerReader reader(source.toStdWString());sms::Options options;
    options.first=int(number(p,"first",0,0,INT_MAX));options.last=int(number(p,"last",-1,-1,INT_MAX));options.step=int(number(p,"step",1,1,100000));
    const auto indices=sms::frameIndices(reader.info,options);
    if(indices.size()<2)throw std::runtime_error("地图拼接至少需要两幅带拍摄 UTC 的 FITS 图像");
    struct Entry {sms::fs::path file;quint64 utc;double cm;};
    std::vector<Entry> inputs;
    uint64_t first=UINT64_MAX,last=0;
    for(auto index:indices){
        const auto path=reader.imagePath(index);if(!sms::isFitsPath(path))throw std::runtime_error("地图序列中的每一项都应为带 UTC 的 FITS");
        const auto obs=sms::readObservation(path);if(!obs.ticks)throw std::runtime_error("有 FITS 缺少可用的拍摄 UTC");
        const auto known=observationBody(QString::fromStdString(obs.object));
        if(!known.isEmpty()&&known.compare(table.body,Qt::CaseInsensitive)!=0)throw std::runtime_error("图像 OBJECT 和星历天体不一致");
        inputs.push_back({path,obs.ticks,table.meridian(obs.ticks,maxGap)});first=std::min(first,obs.ticks);last=std::max(last,obs.ticks);
    }
    const size_t cells=size_t(w)*h;std::vector<double> weights(cells),sum;std::vector<uint32_t> contributors(cells);
    QJsonArray observations;int channels=0;
    pp::workProgress("投影并拼接行星图",0,inputs.size());
    for(const auto& entry:inputs){
        const auto image=sms::readImage(entry.file);
        if(!channels){channels=image.c;sum.resize(cells*channels);}
        if(channels!=image.c)throw std::runtime_error("地图序列混用了单色和 RGB 图像，请先统一通道");
        QJsonObject row;const auto disk=geometry(image,p,observationBody(table.body)=="Saturn",&row);
        projectedPixels(image,disk,w,entry.cm,direction,cutoff,[&](int x,int y,Point q,double depth){
            float values[3]{};image.samplePixel(float(q.x),float(q.y),values,sms::Resampling::Cubic);
            const double weight=power==1?depth:std::pow(depth,power);const size_t pixel=size_t(y)*w+x;
            weights[pixel]+=weight;++contributors[pixel];for(int c=0;c<channels;++c)sum[pixel*channels+c]+=weight*values[c];
        });
        row["file"]=QString::fromStdWString(entry.file.wstring());row["utc"]=QString::fromStdString(sms::utcString(entry.utc));
        row["central_meridian_deg"]=entry.cm;observations.append(row);
        pp::workProgress("投影并拼接行星图",observations.size(),inputs.size());
    }
    sms::Image atlas(w,h,channels),coverage(w,h);size_t covered=0;
    for(size_t i=0;i<cells;++i){
        if(!contributors[i])continue;++covered;coverage.p[i]=float(double(contributors[i])/inputs.size());
        for(int c=0;c<channels;++c)atlas.p[i*channels+c]=float(sum[i*channels+c]/weights[i]);
    }
    if(!covered)throw std::runtime_error("没有任何地图像素获得有效覆盖，请检查盘面测量和边缘阈值");
    const auto target=QFileInfo(output).absoluteFilePath();const auto parent=QFileInfo(target).absoluteDir();
    QTemporaryDir stage(parent.filePath(".pp-atlas-XXXXXX"));if(!stage.isValid())throw std::runtime_error("无法创建地图输出目录");
    const auto span=sms::spanObservation({},first,last);
    sms::writeFits(stage.filePath("atlas.fits").toStdWString(),atlas,span);
    sms::writeFits(stage.filePath("coverage.fits").toStdWString(),coverage,span);
    QJsonObject info{{"file",QDir(target).filePath("atlas.fits")},{"coverage",QDir(target).filePath("coverage.fits")},{"source",source},
        {"body",table.body},{"ephemeris",csv},{"central_meridian_system",table.system},{"longitude_increases",direction},
        {"width",w},{"height",h},{"covered_fraction",double(covered)/cells},{"frames",qint64(inputs.size())},
        {"min_depth",cutoff},{"limb_power",power},{"coverage_units","fraction of input observations covering each map pixel"},
        {"projection","equirectangular, north up, column centers increase 0 to 360 degrees"},{"observations",observations}};
    QFile record(stage.filePath("atlas.json"));const auto bytes=QJsonDocument(info).toJson();
    if(!record.open(QIODevice::WriteOnly)||record.write(bytes)!=bytes.size()||!record.flush())throw std::runtime_error("无法写入地图测量记录");
    record.close();if(!QDir().rename(stage.path(),target))throw std::runtime_error("无法发布地图目录，请使用新路径");
    stage.setAutoRemove(false);info.remove("observations");return info;
}

sms::Image planetImage(sms::Image image,const QString& op,const Params& p,sms::Observation& observation,QJsonObject* record){
    if(op=="longitude-rate"){
        const double hours=number(p,"reference-hours",9.925,.01,100000),lat=number(p,"latitude",0,-90,90);
        const double a=number(p,"equator-km",71492,1,1000000)*1000,ratio=number(p,"polar-ratio",.93512,.1,1);
        const double s=std::sin(lat*rad),radius=a*std::cos(lat*rad)/std::sqrt(1-(1-ratio*ratio)*s*s);
        if(std::abs(lat)==90)throw std::runtime_error("极点没有可用于漂移换算的经度圈");
        const double sidereal=8640/hours,sign=p.value("direction","逆自转（木星西经）")=="顺自转"?1:-1;
        const double input=number(p,"value",0,-1000000,1000000);
        const auto unit=p.value("unit","经度漂移（°/日）");
        double change=sign*input;
        if(unit=="相对风速（m/s，顺自转为正）")change=input*86400/(radius*rad);
        else if(unit=="特征恒星周期（小时）"){
            if(input<=0)throw std::runtime_error("请输入正的恒星周期");
            change=8640/input-sidereal;
        }else if(unit!="经度漂移（°/日）")throw std::runtime_error("未知漂移单位");
        if(sidereal+change<=0)throw std::runtime_error("此换算要求特征沿天体自转方向运行，且角速度大于零");
        if(record)*record={{"format","planetprocessing-rate-1"},{"latitude",lat},{"reference_hours",hours},
             {"longitude_positive",sign>0?"prograde":"retrograde"},{"degrees_per_day",sign*change},
             {"prograde_m_s",change*rad*radius/86400},{"sidereal_hours",8640/(sidereal+change)},{"parallel_radius_km",radius/1000}};
        return image;
    }
    if(op=="latitude-convert"){
        const double input=number(p,"input-lat",0,-90,90),ratio=number(p,"polar-ratio",1,.1,1);
        const bool geo=p.value("from","行星地理纬度")=="行星地理纬度";const double q=ratio*ratio;
        const double result=std::atan2(std::sin(input*rad)*(geo?q:1),std::cos(input*rad)*(geo?1:q))/rad;
        if(record)*record={{"format","planetprocessing-latitude-1"},{"polar_ratio",ratio},{"planetographic_deg",geo?input:result},{"planetocentric_deg",geo?result:input}};
        return image;
    }
    if(op=="surface-distance"){
        const double a=number(p,"lat1",0,-90,90)*rad,b=number(p,"lat2",0,-90,90)*rad;
        const double l1=number(p,"lon1",0,0,360),l2=number(p,"lon2",0,0,360),delta=std::remainder(l2-l1,360.)*rad;
        const double x=std::cos(b)*std::sin(delta),y=std::cos(a)*std::sin(b)-std::sin(a)*std::cos(b)*std::cos(delta);
        const double dot=std::sin(a)*std::sin(b)+std::cos(a)*std::cos(b)*std::cos(delta);
        const double angle=std::atan2(std::hypot(x,y),dot),radius=number(p,"km-radius",0,0,1000000);
        if(record)*record={{"format","planetprocessing-distance-1"},{"lat1",a/rad},{"lon1",l1},{"lat2",b/rad},{"lon2",l2},
            {"angular_distance_deg",angle/rad},{"reference_radius_km",radius},{"arc_km",radius>0?QJsonValue(radius*angle):QJsonValue(QJsonValue::Null)}};
        return image;
    }
    if(op=="satellite-offset"){
        const double x1=number(p,"x1",-1,-1,image.w-1),y1=number(p,"y1",-1,-1,image.h-1);
        const double x2=number(p,"x2",-1,-1,image.w-1),y2=number(p,"y2",-1,-1,image.h-1);
        const double dx=x2-x1,dy=y2-y1,north=number(p,"north",0,-180,180)*rad,scale=number(p,"scale",0,0,60);
        if(std::min({x1,y1,x2,y2})<0||scale<=0)throw std::runtime_error("请先选取参考点、卫星中心，并填写实测像元尺度");
        const double dn=(dx*std::sin(north)-dy*std::cos(north))*scale;
        const bool eastRight=p.value("east")=="顺时针 90°";
        const double de=(dx*std::cos(north)+dy*std::sin(north))*scale*(eastRight?1:-1);
        if(!dx&&!dy)throw std::runtime_error("参考点和卫星位置相同，无法确定位置角");
        if(record)*record={{"format","planetprocessing-offset-1"},{"x1",x1},{"y1",y1},{"x2",x2},{"y2",y2},{"arcsec_per_pixel",scale},
            {"celestial_north_clockwise_deg",north/rad},{"east_clockwise_from_north",eastRight},{"east_arcsec",de},{"north_arcsec",dn},
            {"separation_arcsec",std::hypot(de,dn)},{"position_angle_deg",std::fmod(std::atan2(de,dn)/rad+360.,360.)}};
        return image;
    }
    auto body=observationBody(p.value("body"));
    if(body.isEmpty())body=observationBody(QString::fromStdString(observation.object));
    if(body.isEmpty())body=observationBody(p.value("source-file"));
    const Disk disk=geometry(image,p,op=="saturn-rings"||body=="Saturn",record);
    if(op=="saturn-rings"){
        const double inner=number(p,"inner",1.24,1.001,5),outer=number(p,"outer",2.27,1.001,5);
        if(inner>=outer)throw std::runtime_error("内缘须位于外缘以内");
        for(double radius:{inner*disk.rx,outer*disk.rx}){
            const int samples=std::max(64,int(std::ceil(4*sms::pi*radius)));
            for(int i=0;i<samples;++i){
                const double angle=2*sms::pi*i/samples,u=radius*std::cos(angle),z=radius*std::sin(angle),v=-z*disk.sinB;
                if(z<0&&u*u/(disk.rx*disk.rx)+v*v/(disk.ry*disk.ry)<1)continue;
                const auto x=int(std::lround(disk.cx+u*disk.cosP+v*disk.sinP)),y=int(std::lround(disk.cy+u*disk.sinP-v*disk.cosP));
                if(x<0||x>=image.w||y<0||y>=image.h)continue;
                if(image.c==3){image.at(x,y,0)=.15f;image.at(x,y,1)=1;image.at(x,y,2)=.85f;}else image.at(x,y)=1;
            }
        }
        if(record){(*record)["inner_semimajor_px"]=inner*disk.rx;(*record)["outer_semimajor_px"]=outer*disk.rx;
            (*record)["inner_semiminor_px"]=inner*disk.rx*std::abs(disk.sinB);(*record)["outer_semiminor_px"]=outer*disk.rx*std::abs(disk.sinB);}
        return image;
    }
    if(op=="diskgrid"){
        const double step=number(p,"grid",30,0,90);
        if(step>0&&step<1)throw std::runtime_error("经纬网间隔须为 0 或至少 1°");
        grid(image,disk,step);return image;
    }
    if(op=="diskmap"){
        if(record){
            (*record)["central_meridian_deg"]=number(p,"meridian",0,0,360);
            (*record)["central_meridian_system"]=p.value("cm-system","未指定");
            (*record)["longitude_increases"]=p.value("lon-direction","向左");
            (*record)["projection"]="equirectangular";
        }
        return mapDisk(image,disk,p);
    }
    const double rate=radiansPerMinute(p);
    if(op=="derotate"){
        const auto minutes=number(p,"minutes",0,-240,240);
        if(record){
            (*record)["offset_minutes"]=minutes;
            (*record)["rotation_degrees"]=rate*minutes/rad;
            if(observation.ticks)(*record)["input_utc_ticks"]=QString::number(observation.ticks);
        }
        if(minutes){
            const auto target=observation.ticks?qint64(observation.ticks)+qint64(std::llround(minutes*600000000.)):0;
            observation=sms::referenceObservation(observation,uint64_t(target),"derotation reference");
        }
        if(record&&observation.ticks)(*record)["reference_utc_ticks"]=QString::number(observation.ticks);
        return rotate(image,disk,rate*minutes);
    }
    const QString green=p.value("green"),blue=p.value("blue");
    if(green.isEmpty()!=blue.isEmpty())throw std::runtime_error("独立分色输入需要同时选择绿、蓝两张图像");
    double redMinutes=number(p,"r-offset",0,-240,240),blueMinutes=number(p,"b-offset",0,-240,240);
    const bool fromFits=p.value("rgb-time","手动时间差")=="读取三幅 FITS 的 UTC";
    if(fromFits&&green.isEmpty())throw std::runtime_error("自动计算时间差需要三幅带 UTC 的独立单色 FITS");
    if(!green.isEmpty()){
        sms::Observation gt,bt;
        auto g=sms::readImage(green.toStdWString(),&gt),b=sms::readImage(blue.toStdWString(),&bt);
        if(image.c!=1||g.c!=1||b.c!=1||g.w!=image.w||g.h!=image.h||b.w!=image.w||b.h!=image.h)
            throw std::runtime_error("独立 R、G、B 必须是同尺寸且已对齐的单通道图像");
        if(fromFits){
            if(!observation.ticks||!gt.ticks||!bt.ticks)throw std::runtime_error("红、绿、蓝三幅 FITS 都需要有效 UTC 时间");
            redMinutes=double(qint64(gt.ticks)-qint64(observation.ticks))/600000000.;
            blueMinutes=double(qint64(gt.ticks)-qint64(bt.ticks))/600000000.;
            if(std::max(std::abs(redMinutes),std::abs(blueMinutes))>240)throw std::runtime_error("FITS 曝光时间差超过支持的 240 分钟");
        }
        observation=std::move(gt);
        std::erase_if(observation.cards,[](const auto& card){return card.starts_with("FILTER  ");});
        sms::Image rgb(image.w,image.h,3);
        for(size_t i=0;i<image.p.size();++i){rgb.p[3*i]=image.p[i];rgb.p[3*i+1]=g.p[i];rgb.p[3*i+2]=b.p[i];}
        image=std::move(rgb);
    }
    if(image.c!=3)throw std::runtime_error("请选择 RGB 图像，或以红通道为输入并指定绿、蓝通道");
    if(record){
        (*record)["red_offset_minutes"]=redMinutes;(*record)["blue_offset_minutes"]=blueMinutes;
        (*record)["red_rotation_degrees"]=rate*redMinutes/rad;(*record)["blue_rotation_degrees"]=rate*blueMinutes/rad;
        (*record)["time_source"]=fromFits?"FITS UTC":"manual";
        if(observation.ticks)(*record)["reference_utc_ticks"]=QString::number(observation.ticks);
    }
    sms::Image out=image;
    for(int ch:{0,2}){
        const double a=rate*(ch==0?redMinutes:blueMinutes);if(!a)continue;
        const Turn turn(a);
        #pragma omp parallel for if(image.p.size()>450000)
        for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){Surface dest;if(!disk.inverse(x,y,dest))continue;
            double z;auto q=disk.project(turn.source(dest),z);
            out.at(x,y,ch)=z>0&&inFrame(q,image)?image.sample(float(q.x),float(q.y),ch,sms::Resampling::Cubic):0.f;}
    }
    return out;
}

namespace {
uint64_t observationBoundary(const sms::Observation& observation,std::string_view key){
    for(const auto& card:observation.cards)if(card.starts_with(key)){
        const auto begin=card.find('\'');
        const auto end=begin==std::string::npos?begin:card.find('\'',begin+1);
        if(end!=std::string::npos){
            const auto ticks=sms::parseUtc(card.substr(begin+1,end-begin-1));
            if(sms::validUtcTicks(ticks))return ticks;
        }
    }
    return observation.ticks;
}

// Input stacks can overlap and a previous derotation may have used an
// explicit reference epoch outside its capture interval.
struct ExposureSpan {
    uint64_t first=UINT64_MAX,last=0;
    void add(uint64_t begin,uint64_t end){
        first=std::min(first,begin);
        last=std::max(last,end);
    }
    void add(const sms::Observation& observation){
        const auto begin=observationBoundary(observation,"DATE-BEG");
        const auto end=observationBoundary(observation,"DATE-END");
        if(begin<=end)add(begin,end);
        else add(observation.ticks,observation.ticks);
    }
    void describe(QJsonObject& record)const{
        record["date_begin"]=QString::fromStdString(sms::utcString(first));
        record["date_end"]=QString::fromStdString(sms::utcString(last));
    }
};
}

sms::Image derotateStack(const QString& source,const Params& p,QJsonObject& record,sms::Observation& outputTime){
    sms::SerReader reader(source.toStdWString());
    sms::Options selection;
    auto integer=[&](const QString& name,int initial,int lo,int hi){
        const auto value=number(p,name,initial,lo,hi);
        if(value!=std::floor(value))throw std::runtime_error("帧范围及步长必须是整数");
        return int(value);
    };
    selection.first=integer("first",0,0,1000000000);
    selection.last=integer("last",-1,-1,1000000000);
    selection.step=integer("step",1,1,100000);
    const auto indices=sms::frameIndices(reader.info,selection);
    const auto count=indices.size();
    if(count<2)throw std::runtime_error("自转叠加至少需要两帧，请调整范围或步长");
    const uint32_t ref=indices[count/2];const double rate=radiansPerMinute(p);
    double dt=number(p,"interval",0,0,86400);
    const auto referenceTime=sms::readObservation(reader.imagePath(ref));
    const bool fits=sms::isFitsPath(reader.imagePath(ref));
    const bool imageTimes=dt==0 && (fits||referenceTime.ticks);
    const bool ticks=dt==0 && (reader.info.hasTimestamps || imageTimes);
    if(!ticks&&dt==0 && reader.info.nominalFps>0)dt=1./reader.info.nominalFps;
    if(!ticks && !(dt>0))throw std::runtime_error("素材没有帧时间，请输入相邻图像中点之间的秒数");
    const auto refTicks=imageTimes?referenceTime.ticks:reader.timestamp(ref);
    if(imageTimes&&!refTicks)throw std::runtime_error("参考 FITS 缺少可用 UTC，请核对 DATE-AVG、DATE-OBS、TIMESYS，或指定帧间隔");
    const bool saturn=observationBody(p.value("body"))=="Saturn";
    auto reference=reader.frame(ref);const auto outDisk=geometry(reference,p,saturn,&record);
    sms::Image sum(reference.w,reference.h,reference.c);std::vector<float> weights(size_t(sum.w)*sum.h);
    const int left=std::max(0,int(std::floor(outDisk.cx-outDisk.rx)));
    const int top=std::max(0,int(std::floor(outDisk.cy-outDisk.rx)));
    const int right=std::min(sum.w-1,int(std::ceil(outDisk.cx+outDisk.rx)));
    const int bottom=std::min(sum.h-1,int(std::ceil(outDisk.cy+outDisk.rx)));
    const int width=right-left+1;
    const auto cells=size_t(width)*(bottom-top+1);
    const int workers=std::min({8,omp_get_max_threads(),std::max(1,int(cells/12000))});
    // Reuse reference surface coordinates across frames without allocating an
    // unbounded three-double buffer for large lunar/planetary images.
    std::vector<Surface> surface;
    if(cells<=32*1024*1024/sizeof(Surface)){
        surface.resize(cells);
        for(int y=top;y<=bottom;++y)for(int x=left;x<=right;++x){
            auto& dest=surface[size_t(y-top)*width+x-left];
            if(!outDisk.inverse(x,y,dest))dest.x=2;
        }
    }
    const bool fixed=number(p,"cx",-1,-1,64000)>=0 && number(p,"cy",-1,-1,64000)>=0 && number(p,"radius",0,0,64000)>0;
    uint64_t previous=0,first=0;
    ExposureSpan span;
    pp::workProgress("序列自转校正与叠加",0,count);
    for(size_t ordinal=0;ordinal<count;++ordinal){
        const auto i=indices[ordinal];
        double seconds=(double(ref)-i)*dt;
        if(ticks){
            uint64_t t;
            if(imageTimes){
                const auto time=i==ref?referenceTime:sms::readObservation(reader.imagePath(i));
                t=time.ticks;
                span.add(time);
            }else{
                t=reader.timestamp(i);
                span.add(t,t);
            }
            if(!sms::validUtcTicks(t)||t<previous)throw std::runtime_error("素材时间戳缺失或倒序，请核对顺序，或明确指定帧间隔");
            if(!ordinal)first=t;previous=t;seconds=(refTicks>=t?double(refTicks-t):-double(t-refTicks))/1e7;
        }
        sms::Image loaded;if(i!=ref)loaded=reader.frame(i);
        const auto& im=i==ref?reference:loaded;
        if(im.w!=sum.w||im.h!=sum.h||im.c!=sum.c)throw std::runtime_error("序列帧尺寸或通道数不同");
        const auto srcDisk=fixed||i==ref?outDisk:geometry(im,p,saturn);
        const Turn turn(rate*seconds/60.);
        #pragma omp parallel for if(workers>1) num_threads(workers) schedule(static)
        for(int y=top;y<=bottom;++y)for(int x=left;x<=right;++x){
            Surface dest;
            if(surface.empty()){if(!outDisk.inverse(x,y,dest))continue;}
            else{dest=surface[size_t(y-top)*width+x-left];if(dest.x==2)continue;}
            double z;const Point q=srcDisk.project(turn.source(dest),z);
            if(z<=0||!inFrame(q,im))continue;float pixel[3];im.samplePixel(float(q.x),float(q.y),pixel,sms::Resampling::Cubic);
            for(int c=0;c<sum.c;++c)sum.at(x,y,c)+=float(z)*pixel[c];
            weights[size_t(y)*sum.w+x]+=float(z);
        }
        if(pp::progressSample(ordinal+1,count))pp::workProgress("序列自转校正与叠加",ordinal+1,count);
    }
    if(ticks&&first==previous)throw std::runtime_error("所有帧的时间戳相同，请指定帧间隔");
    for(size_t i=0;i<weights.size();++i)if(weights[i]>0)
        for(int c=0;c<sum.c;++c)reference.p[i*sum.c+c]=sum.p[i*sum.c+c]/weights[i];
    record["frames"]=qint64(count);record["reference_frame_zero_based"]=qint64(ref);
    record["first_frame_zero_based"]=qint64(indices.front());record["last_frame_zero_based"]=qint64(indices.back());
    record["source_frames"]=qint64(reader.info.frames);record["step"]=selection.step;
    record["time_source"]=imageTimes?(fits?"FITS UTC":"TIFF UTC"):ticks?"SER UTC":p.value("interval").toDouble()>0?"user interval":"video fps";
    if(imageTimes)record["reference_time_keyword"]=QString::fromStdString(referenceTime.basis);
    if(refTicks||referenceTime.ticks)record["reference_utc_ticks"]=QString::number(refTicks?refTicks:referenceTime.ticks);
    record["rotation_degrees_per_minute"]=rate/rad;
    if(ticks){
        record["first_utc_ticks"]=QString::number(first);record["last_utc_ticks"]=QString::number(previous);
        span.describe(record);
        outputTime=sms::spanObservation(referenceTime,span.first,span.last,refTicks,"derotation reference frame");
    }else{
        // A manual cadence doesn't establish the absolute start or end.
        record["interval_seconds"]=dt;
        outputTime=sms::referenceObservation(referenceTime,refTicks?refTicks:referenceTime.ticks,"stack reference");
    }
    return reference;
}

namespace {
struct CalibratedFrame {
    sms::Image image;
    sms::Observation time;
    Disk shape;
    double meridian;
    double weight=1;
};

sms::Observation stackObservation(const QString& path,sms::Observation obs){
    obs=derotationObservation(path,std::move(obs));
    if(sms::validUtcTicks(obs.ticks))return obs;
    throw std::runtime_error("缺少曝光中点 UTC。请使用带时间的 FITS、工作台叠加的带时间 TIFF，或保留原录像的采集记录");
}

void accumulateProjection(const sms::Image& image,const Disk& shape,const Turn& turn,const Surface& surface,
                          double destinationLevel,double limbDarkening,double frameWeight,float* sum,float& total){
    double z;
    const auto point=shape.project(turn.source(surface),z);
    if(z<=0||!inFrame(point,image))return;
    float pixel[3];image.samplePixel(float(point.x),float(point.y),pixel,sms::Resampling::Cubic);
    const auto weight=float(frameWeight*z*z);
    const auto correction=float(destinationLevel/(limbDarkening+(1-limbDarkening)*std::min(z,1.)));
    for(int c=0;c<image.c;++c)sum[c]+=weight*pixel[c]*correction;
    total+=weight;
}

sms::Image mergeCalibrated(const std::deque<CalibratedFrame>& window,const Disk& canvas,size_t anchor,
                           double meridian,double direction,double limbDarkening=1){
    const auto& middle=window[anchor];
    const auto& ref=middle.shape;
    sms::Image out(middle.image.w,middle.image.h,middle.image.c);
    std::vector<Turn> turns;
    for(const auto& frame:window)turns.emplace_back(direction*std::remainder(meridian-frame.meridian,360.)*rad);
    const int workers=std::min({8,omp_get_max_threads(),std::max(1,int(out.p.size()/48000))});
    #pragma omp parallel for if(workers>1) num_threads(workers) schedule(static)
    for(int y=0;y<out.h;++y)for(int x=0;x<out.w;++x){
        auto* output=&out.at(x,y);
        const double dx=x-canvas.cx,dy=y-canvas.cy;
        const double u=(dx*canvas.cosP+dy*canvas.sinP)/canvas.rx;
        const double v=(dx*canvas.sinP-dy*canvas.cosP)/canvas.ry;
        // Carry the center exposure's limb and sky on the same registered canvas.
        const Point background{ref.cx+u*ref.rx*ref.cosP+v*ref.ry*ref.sinP,
                               ref.cy+u*ref.rx*ref.sinP-v*ref.ry*ref.cosP};
        if(inFrame(background,middle.image))middle.image.samplePixel(float(background.x),float(background.y),output,sms::Resampling::Cubic);
        Surface surface;
        if(!canvas.inverse(x,y,surface))continue;
        const double destinationDepth=std::sqrt(std::max(0.,1-u*u-v*v));
        const double destinationLevel=limbDarkening+(1-limbDarkening)*destinationDepth;
        float sum[3]{},total=0;
        for(size_t i=0;i<window.size();++i){
            const auto& frame=window[i];
            accumulateProjection(frame.image,frame.shape,turns[i],surface,destinationLevel,limbDarkening,frame.weight,sum,total);
        }
        if(total>0){
            const double mix=std::clamp((1-std::hypot(u,v))*canvas.rx/4.,0.,1.);
            for(int c=0;c<out.c;++c)output[c]=float((1-mix)*output[c]+mix*sum[c]/total);
        }
    }
    return out;
}

Disk calibratedShape(const QJsonObject& record,const QString& body){
    const double angle=record["north_clockwise_deg"].toDouble()*rad;
    const double latitude=record["disk_center_latitude_deg"].toDouble()*rad;
    const double polar=pp::observing::bodyPolarRatio(body);
    const double b=std::atan2(std::sin(latitude),polar*std::cos(latitude));
    return {record["cx"].toDouble(),record["cy"].toDouble(),record["equatorial_radius_px"].toDouble(),
            record["apparent_polar_radius_px"].toDouble(),std::cos(angle),std::sin(angle),std::cos(b),std::sin(b)};
}
}

QJsonObject derotateWindows(const QString& source,const QString& output,const Params& p){
    sms::SerReader reader(source.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
    const double size=number(p,"window-size",5,3,15);
    const auto width=uint32_t(size);
    if(size!=width||width%2==0)throw std::runtime_error("窗口必须使用 3–15 之间的奇数帧");
    if(reader.info.frames<width)throw std::runtime_error("素材不足一个完整窗口");
    if(reader.imagePath(0).empty())throw std::runtime_error("请选择已叠加的行星静态图像序列");
    const bool northUp=p.value("output-orientation")=="north";
    const bool mirror=p.value("mirrored","0")=="1";
    const auto mode=p.value("calibration-mode","individual");
    if(mode!="equatorial"&&mode!="individual")throw std::runtime_error("未知的盘面定标方式");
    const bool equatorial=mode=="equatorial";
    const double cameraHint=number(p,"celestial-north",0,-180,180);
    const double maxMinutes=number(p,"max-span",12,1,60);
    const auto count=reader.info.frames-width+1;
    const QFileInfo destination(output);
    if(!destination.dir().exists())throw std::runtime_error("输出的上级目录不存在");
    QTemporaryDir staged(destination.dir().filePath("derotation-XXXXXX"));
    if(!staged.isValid())throw std::runtime_error("无法创建自转叠加临时目录");
    auto writeReport=[&](const QString& suffix,const QJsonObject& object){
        QSaveFile file(staged.filePath(suffix));const auto bytes=QJsonDocument(object).toJson();
        if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())
            throw std::runtime_error("无法保存逐帧定标与叠加记录");
    };
    Params settings=p;
    settings.remove("utc"); // Every frame supplies its own observation time.
    settings["grid"]="0";
    const auto target=p.value("target","auto");
    QString body=target=="auto"?QString{}:target;
    const QStringList supported{"Jupiter","Mars","Saturn","Uranus","Neptune"};
    uint64_t previous=0;
    struct MeasuredImage { sms::Image image; sms::Observation observation; QJsonObject geometry; };
    auto measure=[&](uint32_t i,const SharedDiskCalibration* shared)->MeasuredImage{
        const auto path=QString::fromStdWString(reader.imagePath(i).wstring());
        try{
            sms::Observation obs;
            auto image=sms::readImage(path.toStdWString(),&obs);
            obs=stackObservation(path,std::move(obs));
            if(obs.ticks<=previous)
                throw std::runtime_error("曝光中点需要严格递增，请按拍摄时刻排列");
            previous=obs.ticks;
            if(image.w!=reader.info.w||image.h!=reader.info.h||image.c!=reader.info.channels())
                throw std::runtime_error("请使用尺寸和通道相同的叠加图");
            if(target=="auto"){
                auto identified=observationBody(QString::fromStdString(obs.object));
                if(identified.isEmpty())identified=observationBody(QFileInfo(path).fileName());
                if(identified.isEmpty()&&body.isEmpty())identified=observationBody(path);
                if(body.isEmpty())body=identified;
                if(!identified.isEmpty()&&identified!=body)throw std::runtime_error("检测到混合天体，请分别处理不同天体的图像");
                if(body.isEmpty()&&!p.contains("target"))body="Jupiter";
            }
            if(!supported.contains(body))throw std::runtime_error("请选择目标天体（木星、火星、土星、天王星或海王星）");
            settings["target"]=body;
            settings["source-file"]=path;
            QJsonObject record;
            observingOverlay(image,settings,obs,record,false,shared);
            if(!record["central_meridian_west_deg"].isDouble())throw std::runtime_error("计算不到行星中央经线");
            record["frame"]=qint64(i+1);
            record["time_source"]=QString::fromStdString(obs.basis);
            return {std::move(image),std::move(obs),std::move(record)};
        }catch(const std::exception& e){
            throw std::runtime_error(QString("%1：%2").arg(QFileInfo(path).fileName(),QString::fromUtf8(e.what())).toStdString());
        }
    };
    SharedDiskCalibration shared{cameraHint,0};
    QJsonArray initial;
    QJsonObject sharedDetails;
    if(equatorial){
        std::vector<double> scales,angles;
        const auto median=[](std::vector<double>& values){
            std::sort(values.begin(),values.end());
            return .5*(values[(values.size()-1)/2]+values[values.size()/2]);
        };
        pp::workProgress("测量整段的相机方向和尺度",0,reader.info.frames);
        for(uint32_t i=0;i<reader.info.frames;++i){
            const auto record=measure(i,nullptr).geometry;
            scales.push_back(record["arcsec_per_px"].toDouble());
            if(record["axis_source"]=="cloud-belts"||record["ring_axis_fit"].toBool()){
                const double pole=record["pole_angle_deg"].toDouble();
                const double camera=record["north_clockwise_deg"].toDouble()+(mirror?-pole:pole);
                angles.push_back(cameraHint+std::remainder(camera-cameraHint,360.));
            }
            initial.append(record);
            if(pp::progressSample(i+1,reader.info.frames))pp::workProgress("测量整段的相机方向和尺度",i+1,reader.info.frames);
        }
        shared.arcsecPerPixel=median(scales);
        if(!(shared.arcsecPerPixel>0))throw std::runtime_error("无法测出整段的像元尺度");
        if(!angles.empty())shared.celestialNorth=std::remainder(median(angles),360.);
        sharedDetails={{"arcsec_per_px",shared.arcsecPerPixel},{"celestial_north_deg",shared.celestialNorth},
            {"axis_measurements",qint64(angles.size())},{"axis_source",angles.empty()?"camera-hint":"sequence-median"}};
        previous=0;
    }
    QJsonArray calibrations,products;
    std::deque<CalibratedFrame> window;
    Disk canvas{};
    const uint64_t total=reader.info.frames;
    pp::workProgress("逐张定圆心与滑窗自转叠加",0,total);
    for(uint32_t i=0;i<reader.info.frames;++i){
        auto [image,obs,record]=measure(i,equatorial?&shared:nullptr);
        if(equatorial){
            const auto before=initial[i].toObject();
            record["measured_north_clockwise_deg"]=before["north_clockwise_deg"];
            record["measured_equatorial_radius_px"]=before["equatorial_radius_px"];
            record["measured_arcsec_per_px"]=before["arcsec_per_px"];
        }
        window.push_back({std::move(image),std::move(obs),calibratedShape(record,body),
            record["central_meridian_west_deg"].toDouble()});
        calibrations.append(record);
        if(window.size()==width){
            if(double(window.back().time.ticks-window.front().time.ticks)>maxMinutes*600000000.)
                throw std::runtime_error("窗口跨越拍摄中断，请拆分序列或调整最大时间跨度");
            const auto& middle=window[width/2];
            if(products.isEmpty()){
                canvas=middle.shape;
                if(northUp){canvas.cosP=1;canvas.sinP=0;}
            }
            const auto name=QString("frame-%1.fits").arg(products.size()+1,6,10,QChar('0'));
            Disk destinationDisk=canvas;
            destinationDisk.cosB=middle.shape.cosB;destinationDisk.sinB=middle.shape.sinB;
            auto combined=mergeCalibrated(window,destinationDisk,width/2,middle.meridian,mirror?-1.:1.);
            ExposureSpan span;
            for(const auto& frame:window)span.add(frame.time);
            auto observation=sms::spanObservation(middle.time,span.first,span.last,middle.time.ticks,"derotation window center frame");
            observation.object=body.toStdString();
            std::erase_if(observation.cards,[](const std::string& card){return card.starts_with("OBJECT  ");});
            auto objectCard="OBJECT  = '"+observation.object+"'";
            objectCard.resize(80,' ');
            observation.cards.push_back(std::move(objectCard));
            sms::writeFits(staged.filePath(name).toStdWString(),combined,observation);
            QJsonObject product{{"file",name},{"first_frame",qint64(i+2-width)},{"reference_frame",qint64(i+1-width/2)},
                {"last_frame",qint64(i+1)},{"utc",QString::fromStdString(sms::utcString(middle.time.ticks))},
                {"central_meridian_west_deg",middle.meridian}};
            span.describe(product);
            products.append(product);
            window.pop_front();
        }
        if(pp::progressSample(i+1,total))pp::workProgress("逐张定圆心与滑窗自转叠加",i+1,total);
    }
    QJsonObject report{{"format","planetprocessing-planet-windows/1"},{"body",body},{"calibration_mode",mode},
        {"window_size",int(width)},{"north_up",northUp},{"mirrored",mirror},{"source",source},{"calibrations",calibrations},{"frames",products}};
    if(equatorial)report["shared_calibration"]=sharedDetails;
    writeReport("derotation.json",report);
    if(!QDir().rename(staged.path(),output))throw std::runtime_error("无法发布叠加结果，输出目录可能已存在");
    staged.setAutoRemove(false);
    return {{"directory",output},{"body",body},{"frames",qint64(count)},{"source_frames",qint64(reader.info.frames)},{"window_size",int(width)}};
}

std::optional<LimbProtection> resolveDerotatedLimb(const QString& source,int width,int height,double feather){
    if(source.isEmpty()||feather<=0)return {};
    const QFileInfo frame(source);
    if(!frame.fileName().startsWith("frame-")||!sms::isFitsPath(source.toStdWString()))return {};
    QFile file(frame.dir().filePath("derotation.json"));
    if(!file.open(QIODevice::ReadOnly)||file.size()>64*1024*1024)return {};
    const auto report=QJsonDocument::fromJson(file.readAll()).object();
    const auto format=report["format"].toString();
    if(format!="planetprocessing-planet-windows/1"&&format!="planetprocessing-jupiter-windows/1")return {};
    const auto frames=report["frames"].toArray();
    bool validIndex=false;
    const int number=frame.completeBaseName().mid(6).toInt(&validIndex);
    if(!validIndex||number<=0||number>frames.size()||frames[number-1].toObject()["file"]!=frame.fileName())return {};
    // All outputs use the ellipse of the first complete window's reference
    // exposure. This also recovers geometry from earlier versions' reports.
    const int reference=frames.first().toObject()["reference_frame"].toInt();
    const auto calibrations=report["calibrations"].toArray();
    if(reference<=0||reference>calibrations.size())return {};
    const auto geometry=calibrations[reference-1].toObject();
    if(geometry["width"]!=width||geometry["height"]!=height)return {};
    const auto cx=geometry["cx"].toDouble(),cy=geometry["cy"].toDouble();
    const auto rx=geometry["equatorial_radius_px"].toDouble(),ry=geometry["apparent_polar_radius_px"].toDouble();
    if(rx<=0||ry<=0)return {};
    const double angle=report["north_up"].toBool()?0:geometry["north_clockwise_deg"].toDouble()*rad;
    return LimbProtection{cx,cy,rx,ry,angle,0,feather};
}

void protectDerotatedLimb(const QString& source,int width,int height,double feather,
                         std::span<const float> original,std::span<float> sharpened){
    const auto limb=resolveDerotatedLimb(source,width,height,feather);
    if(!limb)return;
    const auto [cx,cy,rx,ry,angle,inset,transition]=*limb;
    const auto c=std::cos(angle),s=std::sin(angle);
    const double minor=std::min(rx,ry);
    const double fullStrength=1-transition/minor;
    #pragma omp parallel for if(original.size()>180000)
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){
        const double dx=x-cx,dy=y-cy;
        const auto r=std::hypot((dx*c+dy*s)/rx,(dx*s-dy*c)/ry);
        if(r<=fullStrength)continue;
        const auto i=size_t(y)*width+x;
        if(r>=1){
            sharpened[i]=original[i];
            continue;
        }
        const auto t=(1-r)*minor/transition;
        const auto weight=t*t*(3-2*t);
        sharpened[i]=float(std::lerp(double(original[i]),double(sharpened[i]),weight));
    }
}

namespace {
void saveCalibrationJson(const QString& path,const QJsonObject& object){
    QSaveFile file(path);
    const auto bytes=QJsonDocument(object).toJson();
    if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())
        throw std::runtime_error("无法保存去自转记录");
}

QJsonObject loadCalibrationJson(const QString& path){
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)||file.size()>64*1024*1024)
        throw std::runtime_error("无法读取盘面定标记录");
    const auto object=QJsonDocument::fromJson(file.readAll()).object();
    if(object["format"]!="planetprocessing-derotation-calibrations/1")
        throw std::runtime_error("请选择多图盘面定标生成的 JSON");
    return object;
}

struct RotationInput {
    QString path;
    sms::RasterInfo raster;
    sms::Observation time;
    QJsonObject calibration;
};

QString imageStamp(const QString& path){
    return QString::number(sms::fs::last_write_time(path.toStdWString()).time_since_epoch().count());
}

std::vector<RotationInput> rotationInputs(const QString& source,const Params& p){
    const sms::SerReader reader(source.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
    if(reader.info.frames<2||reader.imagePath(0).empty())
        throw std::runtime_error("请选择至少两幅带 UTC 的静态叠加图（目录或 .smslist）");
    const auto calibrationPath=p.value("calibrations");
    const auto saved=calibrationPath.isEmpty()?QJsonObject{}:loadCalibrationJson(calibrationPath);
    const auto records=saved["frames"].toArray();
    if(!saved.isEmpty()&&records.size()!=reader.info.frames)throw std::runtime_error("定标记录的帧数和输入不同");
    const auto target=p.value("target","auto");
    QString body=target=="auto"?saved["body"].toString():target;
    const bool mirrored=p.value("mirrored","0")=="1";
    if(!saved.isEmpty()&&(mirrored!=saved["mirrored"].toBool()||body!=saved["body"].toString()))
        throw std::runtime_error("定标记录与目标天体或镜像设置不一致");
    static const QStringList supported{"Jupiter","Mars","Saturn","Uranus","Neptune"};
    std::vector<RotationInput> inputs;
    inputs.reserve(reader.info.frames);
    int channels=0;
    pp::workProgress("读取观测时间与盘面定标",0,reader.info.frames);
    for(uint32_t i=0;i<reader.info.frames;++i){
        const auto path=QString::fromStdWString(reader.imagePath(i).wstring());
        const QFileInfo file(path);
        try{
            const auto stamp=imageStamp(path);
            const auto raster=sms::inspectRaster(path.toStdWString());
            auto observation=stackObservation(path,sms::readObservation(path.toStdWString()));
            if(channels&&channels!=raster.channels)throw std::runtime_error("请使用通道一致的图像");
            channels=raster.channels;
            auto identified=observationBody(QString::fromStdString(observation.object));
            if(identified.isEmpty())identified=observationBody(file.fileName());
            if(body.isEmpty())body=identified.isEmpty()?observationBody(source):identified;
            if(!supported.contains(body))throw std::runtime_error("请选择目标天体（木星、火星、土星、天王星或海王星）");
            if(!identified.isEmpty()&&identified!=body)throw std::runtime_error("输入中包含另一个天体");
            const auto ticks=QString::number(observation.ticks);
            QJsonObject calibration;
            if(!saved.isEmpty()){
                calibration=records[i].toObject();
                if(QFileInfo(calibration["file"].toString())!=file||calibration["file_size"].toInteger(-1)!=file.size()||
                   calibration["file_stamp"]!=stamp||calibration["utc_ticks"]!=ticks||
                   calibration["width"]!=raster.w||calibration["height"]!=raster.h)
                    throw std::runtime_error("定标记录对应的图像已更改或顺序不一致");
                const auto shape=calibratedShape(calibration,body);
                if(shape.cx<0||shape.cx>=raster.w||shape.cy<0||shape.cy>=raster.h||shape.rx<1||shape.ry<=0||
                   !calibration["cx"].isDouble()||!calibration["cy"].isDouble()||
                   !calibration["central_meridian_west_deg"].isDouble())
                    throw std::runtime_error("已保存的盘面定标无效");
            }else{
                auto image=sms::readImage(path.toStdWString());
                auto settings=p;
                settings["target"]=body;settings["source-file"]=path;settings["grid"]="0";
                settings.remove("utc");
                if(p.value("use-measurements","1")=="1"){
                    auto xml=path+".ims.xml";
                    if(!QFileInfo::exists(xml))xml=file.dir().filePath(file.completeBaseName()+".ims.xml");
                    if(QFileInfo::exists(xml)){settings["preset"]=xml;settings=measurementGeometry(path,settings);}
                }
                observingOverlay(image,settings,observation,calibration,false);
                if(!calibration["central_meridian_west_deg"].isDouble())throw std::runtime_error("计算不到行星中央经线");
                if(settings.contains("preset"))calibration["measurement"]=settings.value("preset");
                calibration["file"]=file.absoluteFilePath();calibration["file_size"]=file.size();
                calibration["file_stamp"]=stamp;calibration["utc_ticks"]=ticks;
                calibration["time_source"]=QString::fromStdString(observation.basis);
            }
            if(imageStamp(path)!=stamp)throw std::runtime_error("读取定标期间图像已更改");
            inputs.push_back({path,raster,std::move(observation),std::move(calibration)});
        }catch(const std::exception& error){
            throw std::runtime_error(QString("%1：%2").arg(file.fileName(),QString::fromUtf8(error.what())).toStdString());
        }
        if(pp::progressSample(i+1,reader.info.frames))pp::workProgress("读取观测时间与盘面定标",i+1,reader.info.frames);
    }
    return inputs;
}

std::vector<double> frameWeights(const Params& p,size_t count){
    const auto text=p.value("weights").trimmed();
    if(text.isEmpty())return std::vector<double>(count,1);
    const auto fields=text.split(QRegularExpression("[,，;\\s]+"),Qt::SkipEmptyParts);
    if(size_t(fields.size())!=count)throw std::runtime_error("帧权重数量须与图像数一致");
    std::vector<double> weights;
    for(const auto& field:fields){
        bool ok=false;const auto weight=field.toDouble(&ok);
        if(!ok||!std::isfinite(weight)||weight<0||weight>1e9)throw std::runtime_error("帧权重须在 0 到 10⁹ 之间");
        weights.push_back(weight);
    }
    if(std::count_if(weights.begin(),weights.end(),[](double v){return v>0;})<2)
        throw std::runtime_error("至少两幅图像的权重须大于零");
    return weights;
}

sms::Image readCalibratedImage(const RotationInput& input){
    const QFileInfo file(input.path);
    const auto path=input.path.toStdWString();
    auto checkSource=[&]{
        if(QFileInfo(input.path).size()!=input.calibration["file_size"].toInteger(-1)||
           imageStamp(input.path)!=input.calibration["file_stamp"].toString())
            throw std::runtime_error(("投影期间图像已更改："+file.fileName()).toStdString());
    };
    checkSource();
    auto image=sms::readImage(path);
    checkSource();
    if(image.w!=input.raster.w||image.h!=input.raster.h||image.c!=input.raster.channels)
        throw std::runtime_error(("图像尺寸或通道数与定标不一致："+file.fileName()).toStdString());
    return image;
}

sms::Image streamCalibrated(const std::vector<RotationInput>& inputs,std::span<const double> weights,
                            const QString& body,const Disk& canvas,size_t anchor,double meridian,
                            double direction,double limbDarkening,size_t count){
    const auto reference=readCalibratedImage(inputs[anchor]);
    const auto ref=calibratedShape(inputs[anchor].calibration,body);
    sms::Image sum(reference.w,reference.h,reference.c);
#ifdef PP_RUST_SHARPEN
    const auto rustDisk=[](const Disk& disk){
        return PpRotationDisk{disk.cx,disk.cy,disk.rx,disk.ry,disk.cosP,disk.sinP,disk.cosB,disk.sinB};
    };
    const PpRotationCanvas parameters{rustDisk(canvas),rustDisk(ref),limbDarkening,
        uint32_t(sum.w),uint32_t(sum.h),uint32_t(sum.c)};
    const auto maxWeight=*std::max_element(weights.begin(),weights.end());
    size_t reported=0;
    pp::workProgress("重投影并加权合成主图",0,count);
    const auto run=[&](bool cpu){
        PpRotation* handle=nullptr;
        const auto opened=pp_rotation_begin(&parameters,count,cpu,&handle);
        if(opened!=PP_OK)return opened;
        const std::unique_ptr<PpRotation,decltype(&pp_rotation_free)> stream(handle,&pp_rotation_free);
        size_t done=0;
        for(size_t i=0;i<inputs.size();++i){
            if(weights[i]<=0)continue;
            const auto& input=inputs[i];
            sms::Image frame;
            if(i!=anchor)frame=readCalibratedImage(input);
            const auto& image=i==anchor?reference:frame;
            const auto shape=rustDisk(calibratedShape(input.calibration,body));
            const double angle=direction*std::remainder(meridian-input.calibration["central_meridian_west_deg"].toDouble(),360.)*rad;
            const auto status=pp_rotation_push(handle,image.p.data(),image.p.size(),image.w,image.h,image.c,
                &shape,angle,weights[i]/maxWeight);
            if(status!=PP_OK)return status;
            if(++done>reported&&pp::progressSample(done,count)){
                reported=done;
                pp::workProgress("重投影并加权合成主图",done,count);
            }
        }
        PpComputeResult actual{};
        const auto status=pp_rotation_finish(handle,reference.p.data(),sum.p.data(),sum.p.size(),&actual);
        if(status==PP_OK&&qEnvironmentVariable("PP_COMPUTE_LOG")=="1"){
            std::clog<<"pp_image derotate-combine backend=";
            if(actual.backend==PP_COMPUTE_GPU)std::clog<<"GPU adapter "<<actual.adapter_index;
            else std::clog<<"CPU";
            std::clog<<'\n';
        }
        return status;
    };
    auto status=run(false);
    if(status==PP_GPU_ERROR)status=run(true);
    if(status!=PP_OK)throw std::runtime_error("无法累加去自转图像");
#else
    std::vector<float> totals(size_t(sum.w)*sum.h);
    const double xExtent=std::hypot(canvas.rx*canvas.cosP,canvas.ry*canvas.sinP);
    const double yExtent=std::hypot(canvas.rx*canvas.sinP,canvas.ry*canvas.cosP);
    const int left=int(std::clamp(std::floor(canvas.cx-xExtent),0.,double(sum.w-1)));
    const int top=int(std::clamp(std::floor(canvas.cy-yExtent),0.,double(sum.h-1)));
    const int right=int(std::clamp(std::ceil(canvas.cx+xExtent),0.,double(sum.w-1)));
    const int bottom=int(std::clamp(std::ceil(canvas.cy+yExtent),0.,double(sum.h-1)));
    const auto maxWeight=*std::max_element(weights.begin(),weights.end());
    const int workers=std::min({8,omp_get_max_threads(),std::max(1,int(sum.p.size()/48000))});
    size_t done=0;
    pp::workProgress("重投影并加权合成主图",0,count);
    for(size_t i=0;i<inputs.size();++i){
        if(weights[i]<=0)continue;
        const auto& input=inputs[i];
        sms::Image frame;
        if(i!=anchor)frame=readCalibratedImage(input);
        const auto& image=i==anchor?reference:frame;
        const auto shape=calibratedShape(input.calibration,body);
        const Turn turn(direction*std::remainder(meridian-input.calibration["central_meridian_west_deg"].toDouble(),360.)*rad);
        const double weight=weights[i]/maxWeight;
        #pragma omp parallel for if(workers>1) num_threads(workers) schedule(static)
        for(int y=top;y<=bottom;++y)for(int x=left;x<=right;++x){
            Surface surface;
            if(!canvas.inverse(x,y,surface))continue;
            const double dx=x-canvas.cx,dy=y-canvas.cy;
            const double u=(dx*canvas.cosP+dy*canvas.sinP)/canvas.rx;
            const double v=(dx*canvas.sinP-dy*canvas.cosP)/canvas.ry;
            const double level=limbDarkening+(1-limbDarkening)*std::sqrt(std::max(0.,1-u*u-v*v));
            accumulateProjection(image,shape,turn,surface,level,limbDarkening,weight,&sum.at(x,y),totals[size_t(y)*sum.w+x]);
        }
        if(pp::progressSample(++done,count))pp::workProgress("重投影并加权合成主图",done,count);
    }
    #pragma omp parallel for if(workers>1) num_threads(workers) schedule(static)
    for(int y=0;y<sum.h;++y)for(int x=0;x<sum.w;++x){
        const double dx=x-canvas.cx,dy=y-canvas.cy;
        const double u=(dx*canvas.cosP+dy*canvas.sinP)/canvas.rx;
        const double v=(dx*canvas.sinP-dy*canvas.cosP)/canvas.ry;
        const Point background{ref.cx+u*ref.rx*ref.cosP+v*ref.ry*ref.sinP,
                               ref.cy+u*ref.rx*ref.sinP-v*ref.ry*ref.cosP};
        float pixel[3]{};
        if(inFrame(background,reference))
            reference.samplePixel(float(background.x),float(background.y),pixel,sms::Resampling::Cubic);
        const float total=totals[size_t(y)*sum.w+x];
        auto* output=&sum.at(x,y);
        if(total>0){
            const double mix=std::clamp((1-std::hypot(u,v))*canvas.rx/4.,0.,1.);
            for(int c=0;c<sum.c;++c)output[c]=float((1-mix)*pixel[c]+mix*output[c]/total);
        }else std::copy_n(pixel,sum.c,output);
    }
#endif
    return sum;
}
}

QJsonObject calibrateDerotation(const QString& source,const QString& output,const Params& p){
    const auto inputs=rotationInputs(source,p);
    QJsonArray records;
    for(const auto& input:inputs)records.append(input.calibration);
    saveCalibrationJson(output,{{"format","planetprocessing-derotation-calibrations/1"},
        {"body",inputs.front().calibration["body"]},{"mirrored",p.value("mirrored","0")=="1"},{"frames",records}});
    return {{"file",output},{"frames",records.size()}};
}

QJsonObject derotateCombine(const QString& source,const QString& output,const Params& p){
    const auto inputs=rotationInputs(source,p);
    const auto weights=frameWeights(p,inputs.size());
    const auto body=inputs.front().calibration["body"].toString();
    const auto darkening=number(p,"limb-darkening",.9,.01,1);
    ExposureSpan span;
    std::vector<uint64_t> ticks;
    ticks.reserve(inputs.size());
    for(size_t i=0;i<inputs.size();++i){
        const auto& observation=inputs[i].time;
        ticks.push_back(observation.ticks);
        if(weights[i]<=0)continue;
        span.add(observation);
    }
    const auto [first,last]=span;
    const auto utc=p.value("reference-utc").trimmed();
    const auto reference=derotationReference(ticks,weights,utc);
    if(!sms::validUtcTicks(reference))throw std::runtime_error("参考 UTC 无效，请用 ISO 8601 时间（例如 2026-11-30T23:40:49Z）");
    const auto exactTime=QString::fromStdString(sms::utcString(reference));
    const auto ephemeris=pp::observing::disk(body,QDateTime::fromString(exactTime+'Z',Qt::ISODateWithMs));
    const auto mirror=p.value("mirrored","0")=="1";
    const auto distance=[&](uint64_t ticks){return ticks>reference?ticks-reference:reference-ticks;};
    QJsonArray frames;
    size_t anchor=0,count=0;
    for(size_t i=0;i<inputs.size();++i){
        auto record=inputs[i].calibration;
        record["weight"]=weights[i];
        frames.append(record);
        if(weights[i]<=0)continue;
        if(!count||distance(ticks[i])<distance(ticks[anchor]))anchor=i;
        ++count;
    }
    auto canvas=calibratedShape(inputs[anchor].calibration,body);
    const auto b=std::atan2(std::sin(ephemeris.latitude*rad),ephemeris.polarRatio*std::cos(ephemeris.latitude*rad));
    canvas.cosB=std::cos(b);canvas.sinB=std::sin(b);
    if(p.value("output-orientation")=="north"){canvas.cosP=1;canvas.sinP=0;}
    auto combined=streamCalibrated(inputs,weights,body,canvas,anchor,ephemeris.west,mirror?-1.:1.,darkening,count);
    const double protect=number(p,"satellite-radius",0,0,10000);
    if(protect>0){
        auto ref=calibratedShape(inputs[anchor].calibration,body);
        auto anchorImage=readCalibratedImage(inputs[anchor]);
        double sx=number(p,"satellite-x",0,0,anchorImage.w-1),sy=number(p,"satellite-y",0,0,anchorImage.h-1);
        for(int y=0;y<combined.h;++y)for(int x=0;x<combined.w;++x){
            double dx=x-canvas.cx,dy=y-canvas.cy;
            double u=(dx*canvas.cosP+dy*canvas.sinP)/canvas.rx,v=(dx*canvas.sinP-dy*canvas.cosP)/canvas.ry;
            Point pos{ref.cx+u*ref.rx*ref.cosP+v*ref.ry*ref.sinP,ref.cy+u*ref.rx*ref.sinP-v*ref.ry*ref.cosP};
            double mix=std::clamp((protect-std::hypot(pos.x-sx,pos.y-sy))/std::max(1.,protect*.2),0.,1.);
            if(mix<=0||!inFrame(pos,anchorImage))continue;
            float pixel[3];anchorImage.samplePixel(float(pos.x),float(pos.y),pixel,sms::Resampling::Cubic);
            for(int c=0;c<combined.c;++c)combined.at(x,y,c)=float(std::lerp(double(combined.at(x,y,c)),double(pixel[c]),mix));
        }
    }
    auto identity=inputs[anchor].time;
    identity.object=body.toStdString();
    std::erase_if(identity.cards,[](const auto& card){return card.starts_with("OBJECT  ");});
    auto object="OBJECT  = '"+identity.object+"'";object.resize(80,' ');
    identity.cards.push_back(std::move(object));
    const auto basis=utc.isEmpty()?"weighted exposure midpoint":"user-selected derotation reference UTC";
    const auto observation=sms::spanObservation(identity,first,last,reference,basis);
    const QFileInfo destination(output);
    const auto reportPath=destination.dir().filePath("derotation_combine.json");
    if(QFileInfo::exists(reportPath))throw std::runtime_error("输出目录中已存在 derotation_combine.json");
    QTemporaryDir stage(destination.dir().filePath("fusion-XXXXXX"));
    if(!stage.isValid())throw std::runtime_error("无法创建合成临时目录");
    QJsonObject report{{"format","planetprocessing-derotation-combine/1"},{"source",source},{"file",output},
        {"body",body},{"frames",frames},{"combined_frames",qint64(count)},{"limb_darkening",darkening},
        {"reference_utc",exactTime},{"reference_utc_ticks",QString::number(reference)},
        {"reference_time_source",basis},{"central_meridian_west_deg",ephemeris.west},
        {"date_begin",QString::fromStdString(sms::utcString(first))},{"date_end",QString::fromStdString(sms::utcString(last))}};
    const auto raster=stage.filePath("combined.fits"),sidecar=stage.filePath("report.json");
    report["anchor_index"]=int(anchor+1);
    if(protect>0)report["satellite_protection"]=QJsonObject{{"radius",protect},{"x",p.value("satellite-x").toDouble()},{"y",p.value("satellite-y").toDouble()}};
    QStringList maps;
    if(p.value("contribution")=="1"){
        // Recompute only geometry (no source reads), using the same projection and z² weight as the fusion.
        sms::Image n(combined.w,combined.h),total(n.w,n.h),dominant(n.w,n.h),peak(n.w,n.h);
        const double maximum=*std::max_element(weights.begin(),weights.end());
        for(size_t i=0;i<inputs.size();++i){
            if(weights[i]<=0)continue;
            const auto& frame=inputs[i];
            const auto shape=calibratedShape(frame.calibration,body);
            const Turn turn((mirror?-1.:1.)*std::remainder(ephemeris.west-frame.calibration["central_meridian_west_deg"].toDouble(),360.)*rad);
            #pragma omp parallel for if(n.w*n.h>262144)
            for(int y=0;y<n.h;++y)for(int x=0;x<n.w;++x){
                Surface s;if(!canvas.inverse(x,y,s))continue;
                double z;auto q=shape.project(turn.source(s),z);
                if(z<=0||q.x<0||q.y<0||q.x>frame.raster.w-1||q.y>frame.raster.h-1)continue;
                const float k=float(weights[i]/maximum*z*z);
                n.at(x,y)+=1;total.at(x,y)+=k;
                if(k>peak.at(x,y)){peak.at(x,y)=k;dominant.at(x,y)=float(i+1);}
            }
        }
        auto saveMap=[&](QString kind,const sms::Image& map){
            auto name=destination.completeBaseName()+"_"+kind+".fits";
            if(QFileInfo::exists(destination.dir().filePath(name)))throw std::runtime_error("贡献图已存在，请更换结果目录");
            sms::writeFits(stage.filePath(name).toStdWString(),map,observation);
            report[kind]=name;maps<<name;
        };
        saveMap("count",n);saveMap("weight",total);saveMap("dominant",dominant);
        report["map_scope"]="geometric projection before limb feather and satellite protection, maximum frame weight normalized to 1";
    }
    sms::writeFits(raster.toStdWString(),combined,observation);
    saveCalibrationJson(sidecar,report);
    for(auto name:maps)if(!QFile::rename(stage.filePath(name),destination.dir().filePath(name)))
        throw std::runtime_error("无法保存贡献图，请检查结果目录");
    if(!QFile::rename(raster,output))throw std::runtime_error("无法发布合成 FITS");
    if(!QFile::rename(sidecar,reportPath)){
        QFile::remove(output);
        throw std::runtime_error("无法发布合成记录");
    }
    return {{"file",output},{"report",reportPath},{"frames",qint64(count)},{"reference_utc",exactTime}};
}

LimbProtection resolvePlanetLimb(const sms::Image& input,const Params& p,const sms::Observation& observation){
    Params outline;
    for(const auto& key:{"cx","cy","radius","ratio","pa"})
        if(p.contains(QString("edge-")+key))outline[key]=p.value(QString("edge-")+key);
    auto body=observationBody(QString::fromStdString(observation.object));
    if(body.isEmpty())body=observationBody(p.value("source-file"));
    const auto disk=geometry(input,outline,body=="Saturn");
    return {disk.cx,disk.cy,disk.rx,disk.ry,std::atan2(disk.sinP,disk.cosP),
        number(p,"edge-inset",1,0,256),number(p,"edge-feather",8,.1,256)};
}

void protectPlanetLimb(const sms::Image& input,sms::Image& result,const Params& p,const sms::Observation& observation){
    const auto disk=resolvePlanetLimb(input,p,observation);
    const auto cpa=std::cos(disk.angle),spa=std::sin(disk.angle);
    const auto minor=std::min(disk.rx,disk.ry);
    #pragma omp parallel for if(input.p.size()>200000)
    for(int y=0;y<input.h;++y)for(int x=0;x<input.w;++x){
        const double dx=x-disk.cx,dy=y-disk.cy;
        const auto rho=std::hypot((dx*cpa+dy*spa)/disk.rx,(dx*spa-dy*cpa)/disk.ry);
        const auto t=std::clamp(((1-rho)*minor-disk.inset)/disk.feather,0.,1.);
        const auto blend=float(t*t*(3-2*t));
        if(blend==1)continue;
        for(int c=0;c<input.c;++c)result.at(x,y,c)=std::lerp(input.at(x,y,c),result.at(x,y,c),blend);
    }
}
