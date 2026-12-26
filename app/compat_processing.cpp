#include "psf_source.h"
#include "compat_processing.h"
#include "registration.hpp"
#include "work_progress.h"
#include "richardson_lucy.h"
#include "sequence.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <iostream>

namespace {
solar::Image luminance(const sms::Image& image){
    solar::Image gray;
    gray.w=image.w;gray.h=image.h;gray.p=sms::gray(image).p;
    return gray;
}
int whole(const Params& p,const QString& key,int fallback,int low,int high){
    const double v=number(p,key,fallback,low,high);
    if(v!=std::floor(v))throw std::runtime_error(("请输入整数："+key).toStdString());
    return int(v);
}
int presetInt(QSettings& ini,const QString& key,int low,int high){
    bool ok=false;const int v=ini.value(key).toInt(&ok);
    if(!ok||v<low||v>high)throw std::runtime_error(("RWV 参数缺失或超出支持范围："+key).toStdString());
    return v;
}
}

QVector<Params> registaxSettings(const QString& path){
    if(path.isEmpty())return {Params{}};
    if(path.endsWith(".rwv",Qt::CaseInsensitive))return {Params{{"rwv",path}}};
    auto wavelet=[](const QString& file){
        QSettings ini(file,QSettings::IniFormat);
        if(!ini.contains("WAVELET/Waveletscheme_ItemIndex"))throw std::runtime_error("缺少 RegiStax 小波设置");
        Params p;auto value=[&](const QString& key){return ini.value("WAVELET/"+key);};
        p["scheme"]=value("Waveletscheme_ItemIndex").toInt()==1?"线性":"二进制";
        p["method"]=value("ConvolveMethod_ItemIndex").toInt()==1?"高斯":"默认";
        p["link"]=value("LinkLayers1_Checked").toBool()?"联动":"独立";
        p["initial"]=value("LevelStep_Value").toString();p["step"]=value("Multiplicant_Value").toString();
        for(int i=1;i<=6;++i){const auto id=QString::number(i);
            p["gain-"+id]=QString::number(value("Layer"+id+"Slider_Position").toDouble()/100.);
            p["sharp-"+id]=value("GaussLayer"+id+"_Value").toString();p["denoise-"+id]=value("BlurLayer"+id+"_Value").toString();
            p["enabled-"+id]=value("ShowLayer"+id+"_Checked").toBool()?"启用":"关闭";
        }
        return p;
    };
    QFile file(path);if(!file.open(QIODevice::ReadOnly)||file.size()>1024*1024)throw std::runtime_error("无法读取 RegiStax 宏");
    const auto text=QString::fromUtf8(file.readAll()).trimmed();
    if(text.startsWith("[WAVELET]",Qt::CaseInsensitive))return {wavelet(path)};
    QVector<Params> steps;
    for(auto line:text.split('\n',Qt::SkipEmptyParts)){
        line=line.trimmed();if(line.isEmpty()||line.startsWith(';')||line.startsWith('#')||line.startsWith("SaveWavelet-",Qt::CaseInsensitive))continue;
        if(!line.startsWith("Wavelet-",Qt::CaseInsensitive))throw std::runtime_error(("不支持的 RegiStax 宏命令 "+line).toStdString());
        const auto settings=QFileInfo(path).dir().filePath(line+".ini");steps<<wavelet(settings);
    }
    if(steps.isEmpty())throw std::runtime_error("宏中没有小波处理步骤");return steps;
}

WaveletPreset readWaveletPreset(const Params& p){
    const auto file=p.value("rwv");
    std::unique_ptr<QSettings> ini;
    if(!file.isEmpty()){
        if(!QFileInfo(file).isFile())throw std::runtime_error("找不到 RWV 预设");
        ini=std::make_unique<QSettings>(file,QSettings::IniFormat);
    }
    bool linked=p.value("link","联动")=="联动";
    int initial=whole(p,"initial",1,1,16),step=whole(p,"step",0,0,16);
    int scheme=p.value("scheme","线性")=="线性",method=p.value("method","高斯")=="高斯";
    if(ini){
        linked=presetInt(*ini,"scheme/Linked",0,1)!=0;
        initial=presetInt(*ini,"scheme/initial",1,16);step=presetInt(*ini,"scheme/step",0,16);
        scheme=presetInt(*ini,"scheme/itemindex",0,1);method=presetInt(*ini,"method/itemindex",0,1);
    }
    WaveletPreset preset;
    preset.linked=linked;
    for(int layer=0;layer<6;++layer){
        const QString id=QString::number(layer+1),key="layer"+id;
        const int solo=p.value("inspection-layer").toInt();
        const bool enabled=(!solo||solo==layer+1)&&(ini?presetInt(*ini,"checkbox/"+key,0,1):p.value("enabled-"+id,"启用")=="启用");
        const double gain=ini?presetInt(*ini,"slider/"+key,-1000,1000)/100.:number(p,"gain-"+id,layer==0?1.:0.,-1,10);
        const double sharp=ini?presetInt(*ini,"Gauss/"+key,0,1000)/100.:number(p,"sharp-"+id,.1,0,10);
        const double denoise=ini?presetInt(*ini,"Blur/"+key,0,1000)/100.:number(p,"denoise-"+id,0,0,10);
        const double scale=scheme?initial+layer*(1.+step):initial*std::exp2(layer);
        preset.layers[layer]={std::max(.25,scale*(method?.5+sharp:1.)),enabled?gain:0.,denoise};
    }
    return preset;
}

solar::Image presetWavelets(const solar::Image& input,const Params& p){
    const auto preset=readWaveletPreset(p);
    auto current=input,result=input;
    for(const auto& layer:preset.layers){
        const auto next=solar::blur(current,layer.sigma);
        auto band=current;
        for(size_t i=0;i<band.p.size();++i)band.p[i]-=next.p[i];
        if(layer.gain!=0&&layer.denoise>0)band=solar::blur(band,layer.denoise);
        for(size_t i=0;i<current.p.size();++i){
            const float extra=layer.gain!=0?float(layer.gain*band.p[i]):0.f;
            result.p[i]+=extra;
            current.p[i]=next.p[i]+(preset.linked?extra:0.f);
        }
    }
    return result;
}

sms::Image localMask(const sms::Image& image,const Params& p){
    const auto shape=p.value("shape","矩形");
    const bool point=shape=="控制点";
    if(!point&&shape!="矩形"&&shape!="椭圆")throw std::runtime_error("选区形状无效");
    const double feather=number(p,"feather",8,0,4096),blend=number(p,"blend",1,0,1);
    int left=0,top=0,w=image.w,h=image.h,cx=0,cy=0;
    double radius=1,lt=0,ct=0;
    if(point){
        cx=whole(p,"point-x",0,0,image.w-1);cy=whole(p,"point-y",0,0,image.h-1);
        radius=number(p,"point-radius",24,1,64000);
        lt=number(p,"luma-tolerance",.12,0,4);ct=number(p,"color-tolerance",.12,0,4);
        left=std::max(0,int(std::floor(cx-radius)));top=std::max(0,int(std::floor(cy-radius)));
        w=std::min(image.w,int(std::ceil(cx+radius))+1)-left;h=std::min(image.h,int(std::ceil(cy+radius))+1)-top;
    }else{
        left=whole(p,"crop-x",0,0,image.w-1);top=whole(p,"crop-y",0,0,image.h-1);
        w=whole(p,"crop-width",0,0,image.w-left);h=whole(p,"crop-height",0,0,image.h-top);
        if(!w)w=image.w-left;if(!h)h=image.h-top;
    }
    sms::Image mask(image.w,image.h);
    auto lum=[&](int x,int y){return image.c==1?double(image.at(x,y)): .2126*image.at(x,y,0)+.7152*image.at(x,y,1)+.0722*image.at(x,y,2);};
    const double center=lum(cx,cy);
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        double edge=std::min({x+.5,y+.5,w-x-.5,h-y-.5});
        if(shape=="椭圆")edge=(1.-std::hypot((2.*x+1-w)/w,(2.*y+1-h)/h))*.5*std::min(w,h);
        if(point)edge=radius-std::hypot(left+x-cx,top+y-cy);
        if(edge<=0)continue;
        const double t=feather?std::min(1.,edge/feather):1.;
        double weight=blend*t*t*(3.-2.*t);
        if(point){
            const double l=lum(left+x,top+y),diff=l-center;
            double d=lt?diff*diff/(lt*lt):0.;
            if(image.c==3&&ct)for(int c=0;c<3;++c){
                const double chroma=image.at(left+x,top+y,c)-image.at(cx,cy,c)-diff;
                d+=chroma*chroma/(3*ct*ct);
            }
            weight*=std::exp(-.5*d);
        }
        mask.at(left+x,top+y)=float(weight);
    }
    return mask;
}
sms::Image localEnhancement(sms::Image image,const Params& p){
    const int iterations=whole(p,"iterations",3,0,60);
    const double sigma=number(p,"psf",1.2,.1,10),gain=number(p,"gain",40,0,400);
    if(!number(p,"blend",1,0,1)||(!iterations&&!gain))return image;
    const auto mask=localMask(image,p);
    const auto before=luminance(image);
    auto after=iterations?pp::richardsonLucy(before,sigma,iterations,1,{},rlPsf(p)):before;
    if(gain)after=solar::waveletSharpen(after,1,gain,8,0,0);
    for(size_t i=0;i<mask.p.size();++i)if(mask.p[i]>0){
        for(int c=0;c<image.c;++c){
            auto& v=image.p[i*image.c+c];
            v+=float(mask.p[i]*double(after.p[i]-before.p[i])*(image.c==1||std::abs(before.p[i])<1e-10?1.:v/before.p[i]));
        }
    }
    return image;
}

QJsonObject screenPlanetFrames(const QString& input,const QString& output,const Params& p){
    sms::SerReader reader(input.toStdWString());
    const int minimum=whole(p,"diameter",10,1,64000),margin=whole(p,"margin",1,0,1000);
    const double cutoff=number(p,"threshold",.18,0,1),saturation=number(p,"saturation",.99,.01,1);
    const int limit=whole(p,"max-saturated",20,-1,1000000000);
    const bool disk=p.value("check-disk","启用")=="启用";
    std::vector<uint32_t> keep;
    QSaveFile audit(output+".frames.jsonl");
    if(QFileInfo::exists(audit.fileName())||!audit.open(QIODevice::WriteOnly))throw std::runtime_error("不能创建筛帧记录");
    for(uint32_t index=0;index<reader.info.frames;++index){
        if(pp::progressSample(index,reader.info.frames))pp::workProgress("检测盘面与筛帧",index,reader.info.frames);
        const auto frame=reader.frame(index,-1,true);
        const auto gray=sms::gray(frame);
        std::vector<unsigned char> mask(gray.p.size());int saturated=0;
        for(size_t i=0;i<mask.size();++i){
            mask[i]=disk&&gray.p[i]>cutoff;
            const float* pix=frame.p.data()+i*frame.c;
            saturated+=*std::max_element(pix,pix+frame.c)>=saturation;
        }
        size_t largest=0;int diameter=0;bool border=false;
        std::vector<size_t> queue;
        for(size_t i=0;disk&&i<mask.size();++i)if(mask[i]){
            queue.clear();queue.push_back(i);mask[i]=0;
            int x0=frame.w,y0=frame.h,x1=-1,y1=-1;
            auto visit=[&](size_t pos){if(mask[pos]){mask[pos]=0;queue.push_back(pos);}};
            for(size_t j=0;j<queue.size();++j){
                const size_t pos=queue[j];int x=int(pos%frame.w),y=int(pos/frame.w);
                x0=std::min(x0,x);x1=std::max(x1,x);y0=std::min(y0,y);y1=std::max(y1,y);
                if(x)visit(pos-1);if(x+1<frame.w)visit(pos+1);
                if(y)visit(pos-frame.w);if(y+1<frame.h)visit(pos+frame.w);
            }
            if(queue.size()>largest){
                largest=queue.size();diameter=std::min(x1-x0+1,y1-y0+1);
                border=x0<margin||y0<margin||x1>=frame.w-margin||y1>=frame.h-margin;
            }
        }
        QString reason;
        if(disk&&diameter<minimum)reason="missing-or-small";
        else if(disk&&border)reason="edge";
        else if(limit>=0&&saturated>limit)reason="overexposed";
        else keep.push_back(index);
        QJsonObject row{{"source_frame",qint64(index)},{"saturated_pixels",saturated},{"diameter",diameter},{"accepted",reason.isEmpty()},{"reason",reason}};
        if(reader.info.hasTimestamps)row["utc_ticks"]=QString::number(reader.timestamp(index));
        auto line=QJsonDocument(row).toJson(QJsonDocument::Compact)+'\n';
        if(audit.write(line)!=line.size())throw std::runtime_error("无法写入逐帧判定");
    }
    if(!audit.commit())throw std::runtime_error("无法保存逐帧判定");
    if(keep.empty())throw std::runtime_error("全部帧均被剔除，逐帧原因已保存到 .frames.jsonl");
    pp::workProgress("检测盘面与筛帧",reader.info.frames,reader.info.frames);
    reader.exportSer(output.toStdWString(),keep,nullptr,false,[](size_t done,size_t total){pp::workProgress("写入筛选后的 SER",done,total);});
    return {{"file",output},{"frames",qint64(keep.size())},{"rejected",qint64(reader.info.frames-keep.size())}};
}

QJsonObject stabilizeLimb(const QString& input,const QString& output,const Params& p){
    sms::SerReader reader(input.toStdWString());
    const int ref=whole(p,"reference-frame",1,1,int(reader.info.frames))-1;
    const auto mode=p.value("align-mode","disk");
    const bool texture=mode=="texture",hybrid=mode=="hybrid";
    if(!texture&&!hybrid&&mode!="disk")throw std::runtime_error("未知的配准方式");
    const auto reference=luminance(reader.frame(ref));
    const auto anchor=texture?solar::Disk{}:solar::detectDisk(reference);
    if(!texture&&!anchor.valid)throw std::runtime_error("参考帧无法拟合整盘，请选择盘缘清晰的帧或使用局部相位相关");
    QTemporaryDir stage(QFileInfo(output).absolutePath()+"/.limb-XXXXXX");
    if(!stage.isValid())throw std::runtime_error("无法创建稳像临时目录");
    QFile record(stage.filePath("alignment.jsonl"));
    if(!record.open(QIODevice::WriteOnly))throw std::runtime_error("无法创建稳像记录");
    const auto missing=p.value("missing","遇到无效帧停止");
    std::vector<solar::Disk> disks;
    std::vector<solar::Shift> corrections;
    if(hybrid){
        solar::AdjacentDiskTracker tracker(anchor.r);
        disks.resize(reader.info.frames);
        for(uint32_t i=0;i<reader.info.frames;++i){
            if(pp::progressSample(i,reader.info.frames))pp::workProgress("盘缘拟合与邻帧互相关",i,reader.info.frames);
            solar::Image loaded;
            if(i!=uint32_t(ref))loaded=luminance(reader.frame(i));
            const auto& source=i==uint32_t(ref)?reference:loaded;
            disks[i]=i==uint32_t(ref)?anchor:solar::detectDisk(source);
            if(!disks[i].valid&&missing!="跳过无效帧")
                throw std::runtime_error(QString("第 %1 帧盘缘拟合失败").arg(i+1).toStdString());
            tracker.observe(i,source,disks[i]);
        }
        const int radius=whole(p,"jitter-radius",10,1,50);
        corrections=tracker.corrections(reader.info.frames,ref,2*radius+1);
        pp::workProgress("盘缘拟合与邻帧互相关",reader.info.frames,reader.info.frames);
    }
    int count=0;
    for(uint32_t i=0;i<reader.info.frames;++i){
        if(pp::progressSample(i,reader.info.frames))pp::workProgress("稳像与写入",i,reader.info.frames);
        const auto frame=reader.frame(i);
        solar::Shift shift{0,0,1};
        QJsonObject row{{"source_frame",qint64(i)},{"mode",mode}};
        if(texture){
            if(i!=uint32_t(ref))shift=solar::textureShift(reference,luminance(frame));
            row["confidence"]=shift.confidence;
        }else{
            const auto limb=hybrid?disks[i]:(i==uint32_t(ref)?anchor:solar::detectDisk(luminance(frame)));
            shift={limb.x-anchor.x,limb.y-anchor.y,limb.valid?1.:0.};
            row["radius"]=limb.r;
            if(hybrid){
                shift.x-=corrections[i].x;shift.y-=corrections[i].y;
                row["correction_x"]=corrections[i].x;row["correction_y"]=corrections[i].y;
            }
        }
        const bool valid=shift.confidence>0;
        row["valid"]=valid;
        if(!valid&&missing!="跳过无效帧")throw std::runtime_error(QString("第 %1 帧配准失败").arg(i+1).toStdString());
        if(valid){
            const float dx=float(shift.x),dy=float(shift.y);
            auto file=QString("frame_%1.fits").arg(i,9,10,QChar('0'));
            sms::Observation obs;const auto original=reader.imagePath(i);
            if(!original.empty()&&sms::isFitsPath(original))obs=sms::readObservation(original);
            if(reader.info.hasTimestamps)obs=sms::referenceObservation(obs,reader.timestamp(i),"source frame");
            if(dx==0&&dy==0)sms::writeFits(stage.filePath(file).toStdWString(),frame,obs);
            else sms::writeFits(stage.filePath(file).toStdWString(),sms::warpRigid(frame,{dx,dy},0,sms::Resampling::Cubic),obs);
            row["file"]=file;row["shift_x"]=-dx;row["shift_y"]=-dy;++count;
        }
        auto line=QJsonDocument(row).toJson(QJsonDocument::Compact)+'\n';
        if(record.write(line)!=line.size())throw std::runtime_error("稳像记录写入失败");
    }
    if(!record.flush())throw std::runtime_error("稳像记录写入失败");
    record.close();
    if(!QDir().rename(stage.path(),output))throw std::runtime_error("无法发布稳像结果");
    stage.setAutoRemove(false);
    pp::workProgress("稳像与写入",reader.info.frames,reader.info.frames);
    return {{"output",output},{"frames",count},{"reference_frame",ref+1}};
}

QJsonObject alignImages(const QString& input,const QString& output,const Params& p,bool limb){
    sms::SerReader reader(input.toStdWString());
    if(reader.info.frames<2)throw std::runtime_error("序列配准至少需要两帧");
    const auto first=reader.frame(0);std::unique_ptr<sms::GlobalRegistration> registration;
    const auto reference=limb?solar::detectDisk(luminance(first)):solar::Disk{};
    if(limb&&!reference.valid)throw std::runtime_error("首帧没有可拟合的日轮");
    if(!limb)registration=std::make_unique<sms::GlobalRegistration>(first);
    const bool pad=p.value("canvas")=="保留全部",fractional=p.value("subpixel","启用")=="启用";
    double left=0,top=0,right=first.w,bottom=first.h;
    QVector<sms::Shift> shifts{{0,0}};
    pp::workProgress("测量帧间位移",0,reader.info.frames-1);
    for(uint32_t i=1;i<reader.info.frames;++i){
        const auto frame=reader.frame(i);sms::Shift delta;
        if(limb){
            const auto disk=solar::detectDisk(luminance(frame));
            if(!disk.valid)throw std::runtime_error(QString("第 %1 帧的盘缘拟合失败").arg(i+1).toStdString());
            delta={float(disk.x-reference.x),float(disk.y-reference.y)};
        }else delta=registration->match(frame);
        if(!fractional){delta.x=std::round(delta.x);delta.y=std::round(delta.y);}
        shifts<<delta;
        const double x=-delta.x,y=-delta.y;
        left=pad?std::min(left,x):std::max(left,x);top=pad?std::min(top,y):std::max(top,y);
        right=pad?std::max(right,x+first.w):std::min(right,x+first.w);bottom=pad?std::max(bottom,y+first.h):std::min(bottom,y+first.h);
        if(pp::progressSample(i,reader.info.frames-1))pp::workProgress("测量帧间位移",i,reader.info.frames-1);
    }
    const int x0=int(pad?std::floor(left):std::ceil(left)),y0=int(pad?std::floor(top):std::ceil(top));
    const int w=int(pad?std::ceil(right):std::floor(right))-x0,h=int(pad?std::ceil(bottom):std::floor(bottom))-y0;
    if(w<=0||h<=0)throw std::runtime_error("各帧没有公共区域");
    QTemporaryDir stage(QFileInfo(output).absolutePath()+"/.align-XXXXXX");if(!stage.isValid())throw std::runtime_error("无法创建配准目录");
    for(uint32_t i=0;i<reader.info.frames;++i){
        if(pp::progressSample(i,reader.info.frames))pp::workProgress("对齐图像与写入",i,reader.info.frames);
        const auto frame=reader.frame(i);sms::Image result(w,h,frame.c);const auto d=shifts.at(i);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            const float sx=x+x0+d.x,sy=y+y0+d.y;if(sx<0||sy<0||sx>frame.w-1||sy>frame.h-1)continue;
            frame.samplePixel(sx,sy,&result.at(x,y),sms::Resampling::Cubic);
        }
        sms::Observation obs;const auto path=reader.imagePath(i);if(sms::isFitsPath(path))obs=sms::readObservation(path);
        if(reader.info.hasTimestamps)obs=sms::referenceObservation(obs,reader.timestamp(i),"aligned frame");
        sms::writeFits(stage.filePath(QString("frame_%1.fits").arg(i,8,10,QChar('0'))).toStdWString(),result,obs);
    }
    if(!QDir().rename(stage.path(),output))throw std::runtime_error("无法发布配准结果");
    pp::workProgress("对齐图像与写入",reader.info.frames,reader.info.frames);
    stage.setAutoRemove(false);return {{"output",output},{"frames",qint64(reader.info.frames)}};
}

