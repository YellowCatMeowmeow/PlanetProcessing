#include "solar.hpp"
#include "temporal_flat.hpp"
#include "core.h"
#include "sequence.h"
#include "observation.h"
#include "solar_sequence_list.h"
#include <windows.h>
#include <shlwapi.h>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <regex>
#include <numeric>

namespace solar {
static sms::Image stackImage(const Image& image){
    sms::Image result;
    result.w=image.w;result.h=image.h;result.c=image.color()?3:1;
    result.p=image.color()?image.rgb:image.p;
    return result;
}
Image readFrame(const Sequence& sequence,size_t index){
    const auto& frame=sequence.frames.at(index);
    if(!sequence.recording)return readImage(frame.path);
    auto decoded=sequence.recording->frame(frame.recordingIndex);
    Image image;
    image.w=decoded.w;image.h=decoded.h;
    if(decoded.c==3){image.rgb=std::move(decoded.p);image.p.resize(size_t(image.w)*image.h);image.updateLuminance();}
    else image.p=std::move(decoded.p);
    return image;
}
static sms::Observation observation(const Sequence& sequence,size_t index){
    const auto& frame=sequence.frames[index];
    if(!sequence.recording)return sms::readObservation(frame.path);
    if(!sequence.recording->info.hasTimestamps)return {};
    return sms::referenceObservation({},sequence.recording->timestamp(frame.recordingIndex),"SER UTC");
}
static double quantile(std::vector<double> v,double p=.5){if(v.empty())return 0;std::sort(v.begin(),v.end());return v[size_t(std::clamp(p,0.,1.)*(v.size()-1))];}
std::vector<fs::path> sequenceImagePaths(const fs::path& folder){
    std::vector<fs::path> paths;
    if(fs::is_regular_file(folder)&&_wcsicmp(folder.extension().c_str(),L".smslist")==0){
        std::ifstream list(folder,std::ios::binary);
        if(!list)throw std::runtime_error("Cannot open the ordered image list");
        std::string row;
        while(std::getline(list,row)){
            if(paths.empty()&&row.starts_with("\xef\xbb\xbf"))row.erase(0,3);
            if(!row.empty()&&row.back()=='\r')row.pop_back();
            if(row.empty()||row.front()=='#')continue;
            const auto file=(folder.parent_path()/fs::path(std::u8string(row.begin(),row.end()))).lexically_normal();
            if(!sms::isImagePath(file)||!fs::is_regular_file(file))throw std::runtime_error("Missing or unsupported image in the ordered list");
            paths.push_back(file);
        }
        if(list.bad())throw std::runtime_error("Cannot read the ordered image list");
    }else{
        for(const auto& entry:fs::directory_iterator(folder))
            if(entry.is_regular_file()&&sms::isImagePath(entry.path()))paths.push_back(entry.path());
        std::sort(paths.begin(),paths.end(),[](const auto& a,const auto& b){
            const int order=StrCmpLogicalW(a.filename().c_str(),b.filename().c_str());
            return order?order<0:a.native()<b.native();
        });
    }
    return paths;
}
Sequence loadSequence(const fs::path& folder,bool measureReference){
    Sequence s;s.folder=fs::canonical(folder);
    if(fs::is_regular_file(s.folder)&&_wcsicmp(s.folder.extension().c_str(),L".ser")==0){
        s.recording=std::make_shared<sms::SerReader>(s.folder,nullptr,sms::SequenceMetadata::Preview);
        s.frames.reserve(s.recording->info.frames);
        for(uint32_t index=0;index<s.recording->info.frames;++index){
            s.frames.push_back(Frame{s.folder});
            s.frames.back().recordingIndex=index;
        }
    }else{
        auto paths=sequenceImagePaths(s.folder);s.frames.reserve(paths.size());
        for(auto& path:paths)s.frames.push_back(Frame{std::move(path)});
    }
    if(s.frames.empty())throw std::runtime_error("No TIFF/FITS/PNG/JPEG/BMP images in the selected sequence");
    const auto hints=pp::SolarSequenceHints::read(s.folder);
    if(!s.recording){
        for(size_t i=0;i<s.frames.size();++i)
            s.frames[i].recordingIndex=uint32_t(hints.originals.size()==s.frames.size()?hints.originals[i]-1:i);
    }
    const auto preferred=hints.reference.value_or(0);
    for(size_t i=0;i<s.frames.size();++i){
        const auto index=(std::min(preferred,s.frames.size()-1)+i)%s.frames.size();
        try{Image first=readFrame(s,index);s.reference=index;s.w=first.w;s.h=first.h;if(measureReference)s.profile=profile(first);return s;}
        catch(const std::exception& e){s.frames[index].enabled=false;s.frames[index].readable=false;s.frames[index].metrics.reason=e.what();}
    }
    throw std::runtime_error("All images in the selected folder are unreadable");
}
Metrics measure(const Image& image,const fs::path& path){
    Metrics m;m.w=image.w;m.h=image.h;m.disk=detectDisk(image);Image work=thumbnail(image,640);double sx=double(image.w)/work.w,sy=double(image.h)/work.h;
    std::vector<double> values;std::vector<uint8_t> mask(work.p.size(),1);values.reserve(work.p.size());
    for(int y=0;y<work.h;++y)for(int x=0;x<work.w;++x){bool inside=!m.disk.valid||std::hypot(x*sx-m.disk.x,y*sy-m.disk.y)<m.disk.r*.82;mask[size_t(y)*work.w+x]=inside;if(inside)values.push_back(work.at(x,y));}
    if(values.empty()){m.reason="Empty measurement region";return m;}double p10=quantile(values,.10),p90=quantile(values,.90);m.brightness=quantile(values);m.contrast=(p90-p10)/std::max(1e-6,m.brightness);
    double sharp=0,count=0,clip=0,span=std::max(1e-5,p90-p10);std::vector<double> rows(work.h),cols(work.w),rn(work.h),cn(work.w);
    for(int y=1;y<work.h-1;++y)for(int x=1;x<work.w-1;++x){size_t i=size_t(y)*work.w+x;if(!mask[i])continue;double centre=work.p[i];double lap=(work.p[i-1]+work.p[i+1]+work.p[i-work.w]+work.p[i+work.w]-4*centre)/span;sharp+=lap*lap;++count;if(centre>=.9999)++clip;
        if(mask[i-work.w]){rows[y]+=std::abs(centre-work.p[i-work.w])/span;++rn[y];}if(mask[i-1]){cols[x]+=std::abs(centre-work.p[i-1])/span;++cn[x];}}
    m.sharpness=sharp/std::max(1.,count);m.clipped=clip/std::max(1.,count);values.clear();
    for(size_t i=0;i<rows.size();++i)if(rn[i]>10)values.push_back(rows[i]/rn[i]);for(size_t i=0;i<cols.size();++i)if(cn[i]>10)values.push_back(cols[i]/cn[i]);
    m.seam=quantile(values,.995)/std::max(1e-6,quantile(values));
    if(!path.empty()){fs::path companion=path;companion.replace_extension(L".as3");std::ifstream f(companion);std::string line;
        while(std::getline(f,line)){auto p=line.find("Median quality");if(p!=std::string::npos){try{m.asQuality=std::stod(line.substr(p+14));}catch(...){}break;}}}
    return m;
}
void scoreQuality(std::vector<Frame>& frames){
    std::vector<double> sharp,bright,contrast,width,height,seam,as;int disks=0,n=0;
    for(auto& f:frames)if(f.readable){const auto& m=f.metrics;sharp.push_back(m.sharpness);bright.push_back(m.brightness);contrast.push_back(m.contrast);width.push_back(m.w);height.push_back(m.h);seam.push_back(m.seam);if(m.asQuality>=0)as.push_back(m.asQuality);disks+=m.disk.valid;++n;}
    double sm=quantile(sharp),bm=quantile(bright),cm=quantile(contrast),wm=quantile(width),hm=quantile(height),em=quantile(seam),am=quantile(as);
    for(auto& f:frames){auto& m=f.metrics;if(!f.readable){m.score=0;continue;}std::vector<std::string> reasons;
        double a=std::clamp(85+35*std::log2(std::max(m.sharpness,1e-9)/std::max(sm,1e-9)),0.,100.);
        double b=std::clamp(100-65*std::abs(std::log2(std::max(m.brightness,1e-6)/std::max(bm,1e-6))),0.,100.);
        double c=std::clamp(90-45*std::abs(std::log2(std::max(m.contrast,1e-6)/std::max(cm,1e-6))),0.,100.);
        double structure=100,complete=100;if(n>2){double delta=std::max(std::abs(std::log(std::max(1.,double(m.w))/std::max(1.,wm))),std::abs(std::log(std::max(1.,double(m.h))/std::max(1.,hm))));structure=std::clamp(100-delta*750,0.,100.);}
        double seamRatio=m.seam/std::max(1.,em);if(m.seam>4&&seamRatio>1.6)structure=std::min(structure,std::clamp(100-(seamRatio-1)*45,0.,100.));
        if(disks>n/2&&!m.disk.valid){complete=30;structure=std::min(structure,45.);reasons.push_back("disk missing/partial");}
        double ast=m.asQuality>=0?std::clamp(85+30*std::log2(std::max(1e-6,m.asQuality)/std::max(1e-6,am)),0.,100.):75;
        m.score=.35*a+.10*b+.10*c+.15*complete+.15*ast+.15*structure;
        if(structure<20)m.score=std::min(m.score,30.);else if(structure<40)m.score=std::min(m.score,48.);else if(structure<55)m.score=std::min(m.score,58.);
        if(a<12)m.score=std::min(m.score,42.);else if(a<25)m.score=std::min(m.score,58.);
        if(a<45)reasons.push_back("blur");if(b<45)reasons.push_back("brightness");if(structure<55)reasons.push_back("canvas/seam");if(m.clipped>.01)reasons.push_back("clipped highlights");
        m.reason.clear();for(auto& reason:reasons){if(!m.reason.empty())m.reason+="; ";m.reason+=reason;}
    }
}
uint64_t analysisSignature(const Sequence& s,const Settings& settings){
    uint64_t h=1469598103934665603ull;auto add=[&](uint64_t v){h^=v;h*=1099511628211ull;};add(s.reference);add(int(settings.mode));add(settings.jitterWindow);add(settings.brightnessWindow);
    for(auto& f:s.frames){add(f.enabled);for(auto c:f.path.native())add(c);}return h;
}
static Image alignedThumb(const Image& image,int w,int h,const Transform& transform,int maximum=512){
    Image reduced=thumbnail(image,maximum+128);double sourceX=double(reduced.w)/image.w,sourceY=double(reduced.h)/image.h;
    double scale=std::min(1.,double(maximum)/std::max(w,h));int tw=std::max(1,int(std::round(w*scale))),th=std::max(1,int(std::round(h*scale)));double tx=double(tw)/w,ty=double(th)/h;
    Transform t=transform;t.a*=tx/sourceX;t.b*=tx/sourceY;t.c*=ty/sourceX;t.d*=ty/sourceY;t.tx*=tx;t.ty*=ty;return warp(reduced,tw,th,t);
}
static Image detail(Image in,const Disk& disk,int fullWidth,int fullHeight){
    Image low=blur(in,std::max(6.,std::min(in.w,in.h)*.04));for(size_t i=0;i<in.p.size();++i)in.p[i]/=std::max(.02f,low.p[i]);low=blur(in,3);
    double sx=double(fullWidth)/in.w,sy=double(fullHeight)/in.h;
    for(int y=0;y<in.h;++y)for(int x=0;x<in.w;++x){double feather=disk.valid?std::clamp((.82-std::hypot(x*sx-disk.x,y*sy-disk.y)/disk.r)/.08,0.,1.):1;in.at(x,y)=float((in.at(x,y)-low.at(x,y))*feather);}return in;
}
void analyze(Sequence& original,const Settings& settings,Progress progress,const std::atomic_bool* cancel){
    if(original.frames.empty()||original.reference>=original.frames.size())throw std::runtime_error("Invalid sequence/reference");
    Sequence s=original;Image reference=readFrame(s,s.reference);s.w=reference.w;s.h=reference.h;s.profile=profile(reference,settings.black,settings.white);
    if((settings.mode==AlignMode::Hybrid||settings.mode==AlignMode::Disk)&&!s.profile.disk.valid)throw std::runtime_error("No full solar disk detected. Select local texture alignment for closeups.");
    double nan=std::numeric_limits<double>::quiet_NaN();std::vector<double> px(s.frames.size(),nan),py(px),rawGain(s.frames.size(),1);Image previous;double previousX=0,previousY=0;
    if(progress)progress(0,s.frames.size(),L"分析配准与质量");
    for(size_t i=0;i<s.frames.size();++i){checkCancel(cancel);auto& f=s.frames[i];try{
        Image loaded;if(i!=s.reference)loaded=readFrame(s,i);const Image& source=i==s.reference?reference:loaded;
        f.metrics=measure(source,f.path);f.readable=true;
        Profile current=profile(source,.25,99.75,&f.metrics.disk);rawGain[i]=std::clamp(s.profile.mid/std::max(1e-8,current.mid),.35,2.85);
        if(settings.mode==AlignMode::None||settings.mode==AlignMode::Texture)f.transform=diskTransform(source,reference,{},{});else f.transform=diskTransform(source,reference,f.metrics.disk,s.profile.disk);
        f.confidence=settings.mode==AlignMode::None?1:(f.metrics.disk.valid?1:0);
        if(settings.mode==AlignMode::Texture){auto work=alignedThumb(source,s.w,s.h,f.transform);auto shift=phaseShift(resize(reference,work.w,work.h),work);double sx=double(s.w)/work.w,sy=double(s.h)/work.h;
            if(shift.confidence>.06&&std::hypot(shift.x*sx,shift.y*sy)<std::min(s.w,s.h)*.3){f.transform.tx-=shift.x*sx;f.transform.ty-=shift.y*sy;f.confidence=shift.confidence;}else f.confidence=0;
        }else if(settings.mode==AlignMode::Hybrid&&f.enabled&&f.metrics.disk.valid&&std::abs(std::log(double(source.w)/s.w))<.08&&std::abs(std::log(double(source.h)/s.h))<.08){
            auto work=detail(alignedThumb(source,s.w,s.h,f.transform),s.profile.disk,s.w,s.h);
            if(previous.empty()){px[i]=previousX;py[i]=previousY;previous=std::move(work);}else{
                auto shift=phaseShift(previous,work);double sx=double(s.w)/work.w,sy=double(s.h)/work.h;
                if(shift.confidence>.15&&std::hypot(shift.x*sx,shift.y*sy)<12){previousX+=shift.x*sx;previousY+=shift.y*sy;px[i]=previousX;py[i]=previousY;previous=std::move(work);f.confidence=shift.confidence;}else f.confidence=0;
            }
        }
    }catch(const std::exception& e){f.readable=false;f.enabled=false;f.metrics={};f.metrics.reason=e.what();f.confidence=0;}
        if(progress)progress(i+1,s.frames.size(),L"分析配准与质量");
    }
    checkCancel(cancel);
    if(settings.mode==AlignMode::Hybrid){auto dx=jitterCorrections(px,s.reference,settings.jitterWindow),dy=jitterCorrections(py,s.reference,settings.jitterWindow);for(size_t i=0;i<s.frames.size();++i){s.frames[i].transform.tx+=dx[i];s.frames[i].transform.ty+=dy[i];}}
    std::vector<size_t> enabled;std::vector<double> logGain;
    for(size_t i=0;i<s.frames.size();++i)if(s.frames[i].enabled&&s.frames[i].readable){enabled.push_back(i);logGain.push_back(std::log(rawGain[i]));}
    auto trend=smooth(logGain,settings.brightnessWindow);
    // Keep measured transparency changes responsive. A small temporal blend
    // reduces measurement noise without smearing a sudden cloud across frames.
    double anchorOffset=0;
    for(size_t i=0;i<enabled.size();++i)if(enabled[i]==s.reference)anchorOffset=.15*(trend[i]-logGain[i]);
    for(size_t i=0;i<s.frames.size();++i)s.frames[i].gain=rawGain[i];
    for(size_t i=0;i<enabled.size();++i)s.frames[enabled[i]].gain=std::clamp(std::exp(.85*logGain[i]+.15*trend[i]-anchorOffset),.35,2.85);
    scoreQuality(s.frames);s.analyzed=true;s.signature=analysisSignature(s,settings);checkCancel(cancel);original=std::move(s);
}
static void settingsWrite(std::ostream& o,const Settings& s){
    o<<int(s.mode)<<' '<<s.jitterWindow<<' '<<s.brightnessWindow<<' '<<s.match<<' '<<s.cloud<<' '<<s.cloudScale<<' '<<s.black<<' '<<s.white<<' '<<s.exposure<<' '<<s.gamma<<' '<<s.contrast<<' '<<s.denoise<<' '<<s.localContrast<<' '<<s.prominence<<' '<<s.sharpen<<' '<<s.radius<<' '<<s.saturation<<' '<<s.multiscale<<' '<<s.invert<<' '<<int(s.palette)<<' '<<s.curve.size();for(auto p:s.curve)o<<' '<<p[0]<<' '<<p[1];o<<'\n';
    o<<"ENHANCEMENT 1 "<<int(s.sharpenMode)<<' '<<s.noisePrefilter<<' '<<s.wienerStrength<<' '<<s.psfSize<<' '<<s.hfSize<<' '<<s.hfStrength<<' '<<s.lfSize<<' '<<s.lfStrength<<' '<<s.adaptiveNoise<<' '<<s.gradient.size();
    for(const auto& stop:s.gradient)o<<' '<<stop.position<<' '<<stop.color[0]<<' '<<stop.color[1]<<' '<<stop.color[2]<<' '<<stop.midpoint;
    o<<'\n';
    o<<"SOLAR 1 "<<s.stfEnabled<<' '<<s.stfExport<<' '<<s.stfShadows<<' '<<s.stfMidtones<<' '<<s.stfHighlights<<' '<<s.northCalibrated<<' '<<s.northUp<<' '<<s.solarMirror<<' '<<s.showAxis<<' '<<s.showGrid<<' '<<s.showGong<<' '<<s.northAngle<<' '<<s.gongOpacity<<' '<<s.captureUtcOffset<<' '<<std::quoted(s.observationUtc)<<' '<<std::quoted(s.gongUtc)<<' '<<std::quoted(s.gongId)<<' '<<std::quoted(s.gongPath)<<' '<<std::quoted(s.northReference)<<'\n';
    o<<"PLAYBACK 1 "<<s.fps<<'\n';
    auto& f=s.flat;
    if(f.strength){
        o<<"FLAT 2 "<<f.strength<<' '<<f.radius<<' '<<f.scale<<' '<<f.limit<<' '<<f.anchor<<' '<<f.gap;
        for(auto r:{f.meter,f.protect})o<<' '<<r.x<<' '<<r.y<<' '<<r.w<<' '<<r.h;
        o<<'\n';
    }
}
static void settingsRead(std::istream& in,Settings& s,int version){
    int mode,palette;size_t count;in>>mode>>s.jitterWindow>>s.brightnessWindow>>s.match>>s.cloud>>s.cloudScale>>s.black>>s.white>>s.exposure>>s.gamma>>s.contrast>>s.denoise>>s.localContrast>>s.prominence>>s.sharpen>>s.radius>>s.saturation>>s.multiscale>>s.invert>>palette>>count;
    if(!in||mode<0||mode>3||palette<0||palette>(version>=4?6:version==1?4:5)||count<2||count>128)throw std::runtime_error("Invalid project settings");s.mode=AlignMode(mode);s.palette=Palette(palette);s.curve.resize(count);for(auto& p:s.curve)in>>p[0]>>p[1];
    const double scalars[]={s.match,s.cloud,s.cloudScale,s.black,s.white,s.exposure,s.gamma,s.contrast,s.denoise,s.localContrast,s.prominence,s.sharpen,s.radius,s.saturation};for(double v:scalars)if(!std::isfinite(v))throw std::runtime_error("Nonfinite settings");
    if(s.jitterWindow<1||s.jitterWindow>501||s.brightnessWindow<1||s.brightnessWindow>501||s.radius<.1||s.radius>20||s.gamma<.05||s.gamma>10||s.black<0||s.white>100||s.black>=s.white||s.match<0||s.match>1||s.cloud<0||s.cloud>1||s.denoise<0||s.denoise>1||s.sharpen<0||s.sharpen>5||std::abs(s.exposure)>6||s.contrast<0||s.contrast>5||s.saturation<0||s.saturation>3)throw std::runtime_error("Project settings out of range");
    for(auto p:s.curve)if(!std::isfinite(p[0])||!std::isfinite(p[1])||p[0]<0||p[0]>1||p[1]<0||p[1]>1)throw std::runtime_error("Invalid tone curve");
    if(version==1){s.sharpenMode=SharpenMode::Legacy;return;}
    std::string marker;int schema,sharpenMode;size_t stops;
    in>>marker>>schema>>sharpenMode>>s.noisePrefilter>>s.wienerStrength>>s.psfSize>>s.hfSize>>s.hfStrength>>s.lfSize>>s.lfStrength>>s.adaptiveNoise>>stops;
    if(!in||marker!="ENHANCEMENT"||schema!=1||sharpenMode<0||sharpenMode>1||stops<2||stops>64)throw std::runtime_error("Invalid enhancement settings");
    s.sharpenMode=SharpenMode(sharpenMode);s.gradient.resize(stops);
    const double values[]={s.noisePrefilter,s.wienerStrength,s.psfSize,s.hfSize,s.hfStrength,s.lfSize,s.lfStrength,s.adaptiveNoise};
    for(double value:values)if(!std::isfinite(value))throw std::runtime_error("Nonfinite enhancement settings");
    if(s.noisePrefilter<0||s.noisePrefilter>3||s.wienerStrength<0||s.wienerStrength>6||s.psfSize<.1||s.psfSize>6||s.hfSize<.25||s.hfSize>64||s.lfSize<.25||s.lfSize>64||s.hfStrength<0||s.hfStrength>400||s.lfStrength<0||s.lfStrength>400||s.adaptiveNoise<0||s.adaptiveNoise>100)throw std::runtime_error("Enhancement settings out of range");
    for(auto& stop:s.gradient){in>>stop.position>>stop.color[0]>>stop.color[1]>>stop.color[2]>>stop.midpoint;
        const double fields[]={stop.position,stop.color[0],stop.color[1],stop.color[2],stop.midpoint};for(double field:fields)if(!std::isfinite(field))throw std::runtime_error("Nonfinite gradient node");
        if(stop.position<0||stop.position>1||stop.midpoint<.01||stop.midpoint>.99)throw std::runtime_error("Invalid gradient node");for(double c:stop.color)if(c<0||c>1)throw std::runtime_error("Invalid gradient color");}
    if(!in||s.gradient.front().position!=0||s.gradient.back().position!=1)throw std::runtime_error("Gradient endpoints must be 0 and 1");
    for(size_t i=1;i<stops;++i)if(s.gradient[i].position-s.gradient[i-1].position<.0001)throw std::runtime_error("Gradient positions must increase");
    if(version<3)return;
    in>>marker>>schema>>s.stfEnabled>>s.stfExport>>s.stfShadows>>s.stfMidtones>>s.stfHighlights>>s.northCalibrated>>s.northUp>>s.solarMirror>>s.showAxis>>s.showGrid>>s.showGong>>s.northAngle>>s.gongOpacity>>s.captureUtcOffset>>std::quoted(s.observationUtc)>>std::quoted(s.gongUtc)>>std::quoted(s.gongId)>>std::quoted(s.gongPath)>>std::quoted(s.northReference);
    const double solarValues[]={s.stfShadows,s.stfMidtones,s.stfHighlights,s.northAngle,s.gongOpacity};
    for(double v:solarValues)if(!std::isfinite(v))throw std::runtime_error("Nonfinite solar/STF setting");
    if(!in||marker!="SOLAR"||schema!=1||s.stfShadows<0||s.stfHighlights>1||s.stfHighlights-s.stfShadows<.000001||s.stfMidtones<.0001||s.stfMidtones>.9999||std::abs(s.northAngle)>180||s.gongOpacity<0||s.gongOpacity>1||std::abs(s.captureUtcOffset)>840)throw std::runtime_error("Invalid solar/STF settings");
    if(!s.observationUtc.empty()&&!parseUtc(s.observationUtc))throw std::runtime_error("Invalid observation UTC");
    if(!s.gongUtc.empty()&&!parseUtc(s.gongUtc))throw std::runtime_error("Invalid GONG UTC");
    if(version>=4){in>>marker>>schema>>s.fps;if(!in||marker!="PLAYBACK"||schema!=1||!std::isfinite(s.fps)||s.fps<.01||s.fps>1000)throw std::runtime_error("Invalid playback FPS");}
    if(version>=5){
        auto& f=s.flat;in>>marker>>schema>>f.strength>>f.radius>>f.scale>>f.limit>>f.anchor>>f.gap;
        if(schema==2)for(auto* r:{&f.meter,&f.protect})in>>r->x>>r->y>>r->w>>r->h;
        if(!in||marker!="FLAT"||(schema!=1&&schema!=2)||!f.valid())throw std::runtime_error("Invalid temporal flat");
        s.linear=true;
    }
}
void saveProject(const fs::path& path,const Sequence& s,const Settings& settings){
    if(s.recording)throw std::runtime_error("Save a frame sequence before creating a solar project from SER");
    fs::path temp=path;temp+=L".tmp";std::ofstream out(temp,std::ios::binary|std::ios::trunc);if(!out)throw std::runtime_error("Cannot create project");
    out<<"SOLARTIMELAB_NATIVE "<<(settings.flat.strength?5:4)<<"\n"<<std::setprecision(17)<<s.reference<<' '<<s.frames.size()<<'\n';settingsWrite(out,settings);
    for(const auto& f:s.frames){std::error_code ec;auto relative=fs::relative(f.path,path.parent_path(),ec);if(ec||relative.empty())relative=f.path;
        out<<std::quoted(utf8(relative.wstring()))<<' '<<fs::file_size(f.path)<<' '<<fs::last_write_time(f.path).time_since_epoch().count()<<' '<<f.enabled<<'\n';}
    if(settings.hasStackRecipe){auto& options=settings.stackOptions;out<<"STACK 1 "<<int(options.mode)<<' '<<int(options.alignment)<<' '<<options.normalizeBrightness<<' '<<options.percentile<<' '<<options.trimPercent<<' '<<options.sigma<<' '<<options.trailThreshold<<' '<<settings.stackIndices.size();for(size_t index:settings.stackIndices)out<<' '<<index;out<<'\n';}
    out.close();if(!out)throw std::runtime_error("Project write failed");
    if(!MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))throw std::runtime_error("Cannot commit project");
}
void loadProject(const fs::path& path,Sequence& output,Settings& settings){
    std::ifstream in(path,std::ios::binary);std::string magic;int version;size_t reference,count;in>>magic>>version>>reference>>count;
    if(!in||magic!="SOLARTIMELAB_NATIVE"||(version<1||version>5)||count==0||count>100000||reference>=count)throw std::runtime_error("Not a native .sunproj project (legacy .sltproj remains in the Python version)");
    Settings loaded;settingsRead(in,loaded,version);Sequence s;s.reference=reference;
    for(size_t i=0;i<count;++i){std::string p;uintmax_t size;long long timestamp;bool enabled;in>>std::quoted(p)>>size>>timestamp>>enabled;if(!in)throw std::runtime_error("Truncated project");
        fs::path source=fs::path(wide(p));if(source.is_relative())source=path.parent_path()/source;source=fs::canonical(source);
        if(fs::file_size(source)!=size||fs::last_write_time(source).time_since_epoch().count()!=timestamp)throw std::runtime_error("Source identity changed: "+utf8(source.filename().wstring()));Frame f;f.path=source;f.enabled=enabled;s.frames.push_back(f);
    }
    std::string extra;if(in>>extra){int schema,mode,alignment;size_t n;auto& options=loaded.stackOptions;
        in>>schema>>mode>>alignment>>options.normalizeBrightness>>options.percentile>>options.trimPercent>>options.sigma>>options.trailThreshold>>n;
        if(!in||extra!="STACK"||schema!=1||mode<0||mode>int(StackMode::LightTrail)||alignment<0||alignment>2||n>s.frames.size())throw std::runtime_error("Invalid stack recipe");
        options.mode=StackMode(mode);options.alignment=StackAlignment(alignment);stackSamples(std::span<const float>{},options);loaded.stackIndices.resize(n);std::vector<bool> seen(s.frames.size());
        for(auto& index:loaded.stackIndices){in>>index;if(!in||index>=s.frames.size()||seen[index])throw std::runtime_error("Invalid stack frame selection");seen[index]=true;}loaded.hasStackRecipe=true;
    }
    s.folder=s.frames.front().path.parent_path();Image ref=readImage(s.frames[s.reference].path);s.w=ref.w;s.h=ref.h;s.profile=profile(ref,loaded.black,loaded.white);output=std::move(s);settings=std::move(loaded);
}
static fs::path canonicalOutput(const fs::path& path){
    fs::path candidate=fs::absolute(path).lexically_normal();fs::path existing=candidate,tail;
    while(!fs::exists(existing)){tail=tail.empty()?existing.filename():existing.filename()/tail;auto parent=existing.parent_path();if(parent==existing)throw std::runtime_error("Cannot resolve output directory");existing=parent;}return tail.empty()?fs::canonical(existing):(fs::canonical(existing)/tail).lexically_normal();
}
static fs::path flatDirectory(const fs::path& output){
    auto run=canonicalOutput(output);
    if(fs::exists(run)&&(!fs::is_directory(run)||!fs::is_empty(run)))
        throw std::runtime_error("Flat export requires an empty output directory");
    fs::create_directories(run);
    return run;
}
static void writeList(const fs::path& path,const pp::SolarSequenceHints& hints,std::span<const fs::path> frames){
    auto temporary=path;temporary+=L".partial";
    std::ofstream out(temporary,std::ios::binary);
    out<<hints.header();
    for(const auto& frame:frames)out<<utf8(frame.wstring())<<'\n';
    out.close();
    if(!out)throw std::runtime_error("Cannot write ordered image list");
    fs::rename(temporary,path);
}
fs::path writePreviewSequence(const Sequence& s,const fs::path& output,size_t reference,size_t frameLimit,Progress progress){
    if(!frameLimit||reference>=s.frames.size())throw std::runtime_error("Reference is outside the sequence");
    const auto count=std::min(frameLimit,s.frames.size());
    const auto first=std::min(reference>count/2?reference-count/2:0,s.frames.size()-count);
    const auto run=flatDirectory(output);
    auto hints=pp::SolarSequenceHints::read(s.folder);
    hints.reference=reference-first;hints.originals.clear();
    std::vector<fs::path> paths;
    paths.reserve(count);
    for(size_t i=first;i<first+count;++i){
        hints.originals.push_back(size_t(s.frames[i].recordingIndex)+1);
        if(s.recording){
            const auto name=fs::path(L"frame_"+std::to_wstring(i+1)+L".fits");
            sms::writeFits(run/name,stackImage(readFrame(s,i)),observation(s,i));
            paths.push_back(name);
        }else paths.push_back(fs::absolute(s.frames[i].path));
        if(progress)progress(paths.size(),count,L"准备动态预览帧");
    }
    const auto list=run/L"preview.smslist";
    writeList(list,hints,paths);
    return list;
}
fs::path screenSequence(Sequence& s,const fs::path& output,double threshold,bool requireDisk,Progress progress,bool automatic){
    const auto run=flatDirectory(output);
    if(automatic){
        for(size_t index=0;index<s.frames.size();++index){
            auto& frame=s.frames[index];
            try{frame.metrics=measure(readFrame(s,index),frame.path);frame.readable=true;}
            catch(const std::exception& error){frame.readable=false;frame.metrics.reason=error.what();}
            if(progress)progress(index+1,s.frames.size(),L"评估太阳序列质量");
        }
        scoreQuality(s.frames);
    }
    scoreQuality(s.frames);
    std::vector<fs::path> kept;
    auto hints=pp::SolarSequenceHints::read(s.folder);
    hints.originals.clear();
    size_t nearest=s.frames.size();
    for(size_t i=0;i<s.frames.size();++i){
        auto& f=s.frames[i];
        f.enabled=f.readable&&(!automatic||(f.metrics.score>=threshold&&(!requireDisk||f.metrics.disk.valid)));
        if(!f.enabled)continue;
        hints.originals.push_back(size_t(f.recordingIndex)+1);
        const auto distance=i>s.reference?i-s.reference:s.reference-i;
        if(distance<nearest){nearest=distance;hints.reference=kept.size();}
        if(s.recording){
            auto name=fs::path(L"frame_"+std::to_wstring(f.recordingIndex+1)+L".fits");
            sms::writeFits(run/name,stackImage(readFrame(s,i)),observation(s,i));
            kept.push_back(std::move(name));
        }else kept.push_back(fs::absolute(f.path));
        if(progress)progress(i+1,s.frames.size(),L"写入筛帧清单");
    }
    if(automatic)qualityCSV(run/L"quality.csv",s);
    if(kept.empty())throw std::runtime_error("筛帧后没有可用帧");
    const auto path=run/L"screened.smslist";
    writeList(path,hints,kept);
    return path;
}

using Area=pp::SolarSequenceHints::Area;
static Area intersection(Area a,Area b){
    const auto x=std::max(a.x,b.x),y=std::max(a.y,b.y);
    return {x,y,int(std::min(int64_t(a.x)+a.w,int64_t(b.x)+b.w)-x),
        int(std::min(int64_t(a.y)+a.h,int64_t(b.y)+b.h)-y)};
}
static Area safeCanvas(Area in,const Transform& t,int width,int height){
    if(!in.valid())return {};
    const double x=in.x+(in.w-1)*.5,y=in.y+(in.h-1)*.5;
    const double cx=t.a*x+t.b*y+t.tx,cy=t.c*x+t.d*y+t.ty;
    const double hw=(in.w-1)*.5,hh=(in.h-1)*.5;
    auto w=std::abs(t.a)*hw+std::abs(t.b)*hh,h=std::abs(t.c)*hw+std::abs(t.d)*hh;
    const double det=std::abs(t.a*t.d-t.b*t.c);
    auto cap=[](double numerator,double denom){return denom?numerator/denom:1.;};
    const auto scale=std::clamp(std::min(cap(hw*det,std::abs(t.d)*w+std::abs(t.b)*h),
        cap(hh*det,std::abs(t.c)*w+std::abs(t.a)*h)),0.,1.);
    w*=scale;h*=scale;
    const int left=int(std::ceil(cx-w)),top=int(std::ceil(cy-h));
    return intersection({left,top,int(std::floor(cx+w))-left+1,int(std::floor(cy+h))-top+1},{0,0,width,height});
}
static Image cropLinear(const Image& image,Area area){
    Image result(area.w,area.h);
    if(image.color())result.rgb.resize(result.p.size()*3);
    for(int y=0;y<area.h;++y){
        const auto from=size_t(y+area.y)*image.w+area.x,to=size_t(y)*area.w;
        std::copy_n(image.p.data()+from,area.w,result.p.data()+to);
        if(image.color())std::copy_n(image.rgb.data()+from*3,area.w*3,result.rgb.data()+to*3);
    }
    return result;
}
fs::path exportSequence(const Sequence& s,const Settings& settings,const fs::path& output,bool tiff16,int maximumWidth,Progress progress,const std::atomic_bool* cancel){
    return exportSequence(s,settings,output,tiff16?ExportFormat::Tiff16:ExportFormat::Png,maximumWidth,15,progress,cancel);
}
fs::path exportSequence(const Sequence& s,const Settings& settings,const fs::path& output,ExportFormat format,int maximumWidth,double fps,Progress progress,const std::atomic_bool* cancel,
                        const ExportEffects& effects){
    bool tiff16=format==ExportFormat::Tiff16,fits=format==ExportFormat::Fits,video=format==ExportFormat::Mp4||format==ExportFormat::Gif;
    if(!std::isfinite(fps)||fps<.01||fps>1000)throw std::runtime_error("帧率须为 0.01–1000 之间的数值，可输入小数");
    if(format==ExportFormat::Gif&&fps>100)throw std::runtime_error("GIF 时间单位为 0.01 秒，帧率请设为 100 FPS 或以下；更高帧率请选择 MP4");
    if(s.frames.empty())throw std::runtime_error("No sequence loaded");if(!settings.passthrough&&(!s.analyzed||s.signature!=analysisSignature(s,settings)))throw std::runtime_error("Alignment or frame selection changed. Analyze the sequence before exporting.");
    if(maximumWidth<0||maximumWidth>50000)throw std::runtime_error("Invalid export width");fs::path base=canonicalOutput(output);
    for(auto& f:s.frames){auto parent=fs::canonical(f.path.parent_path());if((fs::exists(base)&&fs::equivalent(parent,base))||_wcsicmp(parent.c_str(),base.c_str())==0)throw std::runtime_error("Output must be different from the source folder");}
    std::vector<size_t> enabled;for(size_t i=0;i<s.frames.size();++i)if(s.frames[i].enabled&&s.frames[i].readable)enabled.push_back(i);if(enabled.empty())throw std::runtime_error("No enabled frames");
    fs::create_directories(base);SYSTEMTIME now;GetLocalTime(&now);wchar_t stamp[80];swprintf_s(stamp,L"SolarTimeLab_%04u%02u%02u_%02u%02u%02u_%03u",now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond,now.wMilliseconds);
    fs::path run;
    if(settings.flatOutput)run=flatDirectory(base);
    else{run=base/stamp;for(int i=1;!fs::create_directory(run);++i)run=base/(std::wstring(stamp)+L"_"+std::to_wstring(i));}
    Image reference;
    if(!settings.passthrough)reference=effects.reference?*effects.reference:readFrame(s,s.reference);
    const Profile& p=s.profile;
    const char* formatName=fits?"Float FITS":tiff16?"16-bit TIFF":format==ExportFormat::Png?"RGB8 PNG":format==ExportFormat::Mp4?"H.264 MP4":"GIF";
    const auto previous=pp::SolarSequenceHints::read(s.folder);
    pp::SolarSequenceHints hints;
    if(settings.flatOutput&&!video)for(auto i:enabled)hints.originals.push_back(size_t(s.frames[i].recordingIndex)+1);
    Area common{0,0,s.w,s.h};
    if(settings.linear){
        for(auto i:enabled){
            const auto& f=s.frames[i];
            Area input{0,0,f.metrics.w,f.metrics.h};
            if(previous.validArea)input=intersection(input,*previous.validArea);
            common=intersection(common,safeCanvas(input,f.transform,s.w,s.h));
        }
        if(settings.northUp){
            const Disk center=p.disk.valid?p.disk:Disk{(s.w-1)/2.,(s.h-1)/2.,0,true};
            common=safeCanvas(common,northTransform(center,settings.northAngle,settings.solarMirror),s.w,s.h);
        }
        if(settings.autoCrop&&!common.valid())throw std::runtime_error("No common area remains after stabilization and rotation");
        if(!maximumWidth)hints.validArea=settings.autoCrop?Area{0,0,common.w,common.h}:common.valid()?common:Area{};
    }
    if(auto ref=std::find(enabled.begin(),enabled.end(),s.reference);ref!=enabled.end())hints.reference=size_t(ref-enabled.begin());
    std::vector<fs::path> products;
    std::ofstream manifest(run/L"manifest.json",std::ios::binary);if(!manifest)throw std::runtime_error("Cannot create export manifest");manifest<<std::setprecision(10)<<"{\n  \"application\": \"SolarTimeLab Native 1.4\",\n  \"complete\": false,\n  \"format\": \""<<formatName<<"\",\n  \"fps\": "<<fps<<",\n  \"reference\": "<<jsonString(utf8(s.frames[s.reference].path.wstring()))<<",\n  \"settings_native\": ";std::ostringstream config;settingsWrite(config,settings);manifest<<jsonString(config.str())<<",\n  \"frames\": [\n";
    std::unique_ptr<VideoWriter> writer;fs::path movie=run/(format==ExportFormat::Gif?L"animation.gif":L"timelapse.mp4");fs::path temporaryMovie=run/(format==ExportFormat::Gif?L"animation.partial.gif":L"timelapse.partial.mp4");
    TemporalFlat temporal(s,settings,enabled);
    int videoWidth=0,videoHeight=0;
    size_t completed=0;std::string failure;
    try{for(size_t index:enabled){checkCancel(cancel);auto& f=s.frames[index];Image loaded;
        const bool useReference=!settings.passthrough&&index==s.reference;
        if(!useReference){
            loaded=readFrame(s,index);
            if(effects.beforeGeometry)loaded=effects.beforeGeometry(std::move(loaded),index);
            if(settings.passthrough&&effects.afterGeometry)loaded=effects.afterGeometry(std::move(loaded),index);
        }
        const Image& source=useReference?reference:loaded;
        Image linear;
        FlatResult flat;
        double corrected=0;
        if(settings.linear){
            flat=temporal.estimate(completed);
            linear=processLinear(source,reference,p,settings,f.transform,f.gain,&flat.gain);
            if(settings.flat.strength){
                std::vector<double> pool;
                int stride=std::max(1,std::max(linear.w,linear.h)/192);
                for(int y=0;y<linear.h;y+=stride)for(int x=0;x<linear.w;x+=stride){
                    const double v=linear.at(x,y);
                    if(!std::isfinite(v)||v<1.e-6)continue;
                    if(p.disk.valid&&std::hypot(x-p.disk.x,y-p.disk.y)>.82*p.disk.r)continue;
                    pool.push_back(v);
                }
                corrected=quantile(std::move(pool));
            }
            if(settings.autoCrop)linear=cropLinear(linear,common);
            if(effects.afterGeometry)linear=effects.afterGeometry(std::move(linear),index);
        }
        RGB rgb;
        if(!fits&&!(settings.linear&&tiff16&&!linear.color()&&!maximumWidth))
            rgb=settings.linear?pixelCodes(linear):process(source,reference,p,settings,f.transform,f.gain);
        double scale=maximumWidth>0&&rgb.w>maximumWidth?double(maximumWidth)/rgb.w:1.;
        if(writer)scale=std::min({scale,double(videoWidth)/rgb.w,double(videoHeight)/rgb.h});
        if(scale<1){int nw=std::max(1,int(std::round(rgb.w*scale))),nh=std::max(1,int(std::round(rgb.h*scale)));RGB reduced{nw,nh,std::vector<uint16_t>(size_t(nw)*nh*3)};
            // Box-free bilinear RGB downsampling; depth is preserved.
            for(int y=0;y<nh;++y)for(int x=0;x<nw;++x){double px=std::clamp((x+.5)*rgb.w/nw-.5,0.,double(rgb.w-1)),py=std::clamp((y+.5)*rgb.h/nh-.5,0.,double(rgb.h-1));int ix=int(px),iy=int(py),jx=std::min(ix+1,rgb.w-1),jy=std::min(iy+1,rgb.h-1);double dx=px-ix,dy=py-iy;
                for(int c=0;c<3;++c){auto get=[&](int xx,int yy){return rgb.p[(size_t(yy)*rgb.w+xx)*3+c];};reduced.p[(size_t(y)*nw+x)*3+c]=uint16_t((get(ix,iy)*(1-dx)+get(jx,iy)*dx)*(1-dy)+(get(ix,jy)*(1-dx)+get(jx,jy)*dx)*dy+.5);}}
            rgb=std::move(reduced);
        }
        wchar_t name[64];swprintf_s(name,L"frame_%06zu.%s",completed+1,fits?L"fits":tiff16?L"tif":L"png");fs::path target=run/name,temp=target;temp+=L".partial";
        if(video){
            if(!writer){
                videoWidth=rgb.w;videoHeight=rgb.h;
                writer=std::make_unique<VideoWriter>(temporaryMovie,videoWidth,videoHeight,fps,format==ExportFormat::Gif,cancel);
            }
            if(rgb.w!=videoWidth||rgb.h!=videoHeight){
                RGB padded{videoWidth,videoHeight,std::vector<uint16_t>(size_t(videoWidth)*videoHeight*3)};
                const int x=(videoWidth-rgb.w)/2,y=(videoHeight-rgb.h)/2;
                for(int row=0;row<rgb.h;++row)
                    std::copy_n(rgb.p.data()+size_t(row)*rgb.w*3,size_t(rgb.w)*3,padded.p.data()+(size_t(y+row)*videoWidth+x)*3);
                rgb=std::move(padded);
            }
            writer->write(rgb);wcscpy_s(name,movie.filename().c_str());
        }
        else{
            if(fits){
                const auto& payload=settings.linear?linear:source;
                const auto reduced=maximumWidth>0&&payload.w>maximumWidth?
                    resize(payload,maximumWidth,std::max(1,int(std::round(double(payload.h)*maximumWidth/payload.w)))):Image{};
                sms::writeFits(temp,stackImage(reduced.empty()?payload:reduced),observation(s,index));
            }
            else if(rgb.p.empty())writeGray16(temp,linear);
            else writeRGB(temp,rgb,tiff16);
            checkCancel(cancel);fs::rename(temp,target);
            products.push_back(target.filename());
        }
        if(completed)manifest<<",\n";manifest<<"    {\"file\": "<<jsonString(utf8(name))<<", \"source\": "<<jsonString(utf8(f.path.wstring()))<<", \"source_bytes\": "<<fs::file_size(f.path)<<", \"source_mtime\": "<<fs::last_write_time(f.path).time_since_epoch().count()<<", \"gain\": "<<f.gain<<", \"original\": "<<f.recordingIndex+1<<", \"brightness\": "<<f.metrics.brightness;
        if(settings.flat.strength)manifest<<", \"corrected\": "<<corrected<<", \"applied_gain\": "<<(1-settings.match+std::clamp(f.gain,.35,2.85)*settings.match)<<", \"flat_neighbors\": "<<flat.neighbors<<", \"meter_samples\": "<<flat.meterSamples<<", \"flat_coverage\": "<<flat.coverage<<", \"flat_rms\": "<<flat.rms<<", \"flat_peak\": "<<flat.peak<<", \"flat_review\": "<<(flat.review?"true":"false");
        manifest<<", \"score\": "<<f.metrics.score<<", \"confidence\": "<<f.confidence<<", \"transform\": ["<<f.transform.a<<','<<f.transform.b<<','<<f.transform.tx<<','<<f.transform.c<<','<<f.transform.d<<','<<f.transform.ty<<"]}";
        ++completed;if(progress)progress(completed,enabled.size(),L"处理与导出帧");
    }if(writer){if(progress)progress(0,0,L"完成动画编码");writer->finish();checkCancel(cancel);fs::rename(temporaryMovie,movie);}}catch(const std::exception& e){failure=e.what();}
    writer.reset();
    manifest<<"\n  ],\n  \"written_frames\": "<<completed<<",\n  \"status\": "<<jsonString(failure.empty()?"complete":failure)<<"\n}\n";manifest.close();
    if(!manifest)throw std::runtime_error("Export manifest write failed");
    if(failure.empty()){
        qualityCSV(run/L"quality.csv",s);
        if(settings.flatOutput&&!video)writeList(run/L"sequence.smslist",hints,products);
        // Replace only the fixed-length boolean after a completely successful run.
        std::fstream update(run/L"manifest.json",std::ios::in|std::ios::out|std::ios::binary);std::string data((std::istreambuf_iterator<char>(update)),{});auto pos=data.find("\"complete\": false");if(pos!=std::string::npos){update.clear();update.seekp(std::streamoff(pos+12));update<<"true ";}
    }
    if(!failure.empty()){if(cancel&&cancel->load())throw Cancelled();throw std::runtime_error(failure+"; partial output: "+utf8(run.wstring()));}return run;
}
void qualityCSV(const fs::path& path,const Sequence& s){
    std::ofstream f(path,std::ios::binary);if(!f)throw std::runtime_error("Cannot write quality report");f<<"\xef\xbb\xbfindex,file,enabled,score,sharpness,brightness,contrast,seam,confidence,gain,reason\n";
    auto csv=[](std::string v){std::string o="\"";for(char c:v){o+=c;if(c=='"')o+='"';}return o+'"';};
    for(size_t i=0;i<s.frames.size();++i){auto& frame=s.frames[i];auto& m=frame.metrics;f<<i+1<<','<<csv(utf8(frame.path.filename().wstring()))<<','<<frame.enabled<<','<<m.score<<','<<m.sharpness<<','<<m.brightness<<','<<m.contrast<<','<<m.seam<<','<<frame.confidence<<','<<frame.gain<<','<<csv(m.reason)<<'\n';}if(!f)throw std::runtime_error("Quality report write failed");
}
}
