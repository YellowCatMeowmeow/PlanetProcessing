#include "compat_processing.h"
#include "work_progress.h"
#include "media.h"
#include "sequence.h"
#include "menu_processing.h"
#include "observation.h"
#include <QSaveFile>
#include <QtEndian>

namespace {
sms::Image transform(sms::Image im,const QString& op,const Params& p){
    if(op=="pipp-resize"){
        const int w=int(number(p,"width",300,1,32768));
        const int h=p.value("aspect")=="指定宽高"?int(number(p,"height",300,1,32768)):std::max(1,int(std::lround(double(im.h)*w/im.w)));
        return sms::resize(im,w,h);
    }
    if(op=="pipp-orient"){
        auto orient=[&](QString mode){im=menuImage(std::move(im),"menu-orient",{{"orientation",mode}});};
        if(p.value("flip-x")=="启用")orient("水平镜像");if(p.value("flip-y")=="启用")orient("垂直镜像");
        const auto rotation=p.value("rotate","0°");
        if(rotation=="90°")orient("右转 90°");else if(rotation=="180°")orient("旋转 180°");else if(rotation=="270°")orient("左转 90°");
    }else if(op=="pipp-bin")return menuImage(std::move(im),"menu-bin",p);
    else if(op=="pipp-exposure"){
        const double gain=number(p,"gain",1,.5,64),power=1./number(p,"gamma",1,.1,5);
        for(auto& pixel:im.p)pixel=float(std::pow(std::max(0.,gain*pixel),power));
    }else if(op=="pipp-mono"){
        if(im.c==1)return im;const auto channels=p.value("channels","RGB");
        QVector<int> indices;for(const auto ch:channels){int c=QString("RGB").indexOf(ch);if(c<0||indices.contains(c))throw std::runtime_error("单色转换通道无效");indices<<c;}
        if(indices.isEmpty())throw std::runtime_error("请选择参与转换的通道");
        sms::Image result(im.w,im.h);
        for(size_t i=0;i<result.p.size();++i){float value=0;for(int c:indices)value+=im.p[i*3+c];result.p[i]=value/indices.size();}
        return result;
    }else if(op=="pipp-histogram"){
        const bool independent=p.value("rgb")=="独立拉伸";
        const int groups=independent?im.c:1;const auto target=number(p,"white",75,1,100)/100.;
        for(int c=0;c<groups;++c){
            float a=im.p[c],b=a;for(size_t i=c;i<im.p.size();i+=groups){a=std::min(a,im.p[i]);b=std::max(b,im.p[i]);}
            if(p.value("black")!="启用")a=0;
            const double gain=p.value("white-on","启用")=="启用"&&b>a?target/(b-a):1;
            for(size_t i=c;i<im.p.size();i+=groups)im.p[i]=float((im.p[i]-a)*gain);
        }
    }else throw std::runtime_error("未知的序列变换");
    return im;
}

sms::Image trackedCrop(const sms::Image& im,int x,int y,int w,int h){
    if(x>=0&&y>=0&&x+w<=im.w&&y+h<=im.h)return sms::crop(im,{x,y,w,h});
    sms::Image out(w,h,im.c);
    for(int j=std::max(0,-y);j<std::min(h,im.h-y);++j)for(int i=std::max(0,-x);i<std::min(w,im.w-x);++i)
        for(int c=0;c<im.c;++c)out.at(i,j,c)=im.at(i+x,j+y,c);
    return out;
}
}

QJsonObject writeProcessedSer(const sms::SerReader& reader,const QString& output,
                             const std::function<sms::Image(uint32_t)>& frameAt,const std::string& phase){
    auto info=reader.info;
    QSaveFile out(output);if(!out.open(QIODevice::WriteOnly))throw std::runtime_error(out.errorString().toStdString());
    QVector<quint64> times;quint32 count=0;
    std::vector<quint16> samples;
    // SER has no absolute timestamps for ordinary videos. Preserve the
    // original trailer, or use embedded image UTC only when all retained frames have it.
    bool hasImageTimes=!info.hasTimestamps&&!reader.imagePath(0).empty();
    auto write=[&](const void* ptr,qint64 bytes){if(out.write(static_cast<const char*>(ptr),bytes)!=bytes)throw std::runtime_error("无法写入 SER");};
    for(uint32_t i=0;i<reader.info.frames;++i){
        if(pp::progressSample(i,reader.info.frames))pp::workProgress(phase,i,reader.info.frames);
        const auto frame=frameAt(i);
        if(frame.empty())continue;
        if(!count){
            info.w=frame.w;info.h=frame.h;info.bits=16;info.color=frame.c==3?100:0;info.endian=0;
            if(info.hasTimestamps)info.utcTicks=reader.timestamp(i);
            const auto header=sms::serHeader(info);write(header.data(),header.size());
        }
        if(info.w!=frame.w||info.h!=frame.h||info.channels()!=frame.c)throw std::runtime_error("序列各帧的尺寸或通道不一致");
        samples.resize(frame.p.size());
        for(size_t j=0;j<samples.size();++j){
            const auto value=std::isfinite(frame.p[j])?std::clamp(frame.p[j],0.f,1.f):0.f;
            // Non-negative, bounded input. Use double precision for the
            // product to preserve ties without a per-sample call to lround.
            samples[j]=qToLittleEndian(quint16(65535.*value+.5));
        }
        write(samples.data(),samples.size()*2);
        if(info.hasTimestamps)times<<qToLittleEndian(quint64(reader.timestamp(i)));
        if(hasImageTimes){
            const auto ticks=sms::readObservation(reader.imagePath(i)).ticks;
            if(sms::validUtcTicks(ticks))times<<qToLittleEndian(quint64(ticks));
            else{hasImageTimes=false;times.clear();}
        }
        ++count;
    }
    if(!count)throw std::runtime_error("当前条件剔除了所有帧");
    if(!times.empty())write(times.constData(),times.size()*8);
    if(hasImageTimes)info.utcTicks=qFromLittleEndian(times.front());
    if(!out.seek(0))throw std::runtime_error("无法更新 SER 文件头");
    info.frames=count;const auto header=sms::serHeader(info);write(header.data(),header.size());
    if(!out.commit())throw std::runtime_error(out.errorString().toStdString());
    pp::workProgress(phase,reader.info.frames,reader.info.frames);
    return {{"file",output},{"frames",qint64(count)},{"rejected",qint64(reader.info.frames-count)}};
}

QJsonObject processSequence(const QString& input,const QString& output,const Params& p,const QString& op){
    sms::SerReader reader(input.toStdWString());
    if(sms::isFitsPath(output.toStdWString())&&sms::isImagePath(input.toStdWString())){
        auto obs=sms::isFitsPath(input.toStdWString())?sms::readObservation(input.toStdWString()):sms::Observation{};
        sms::writeFits(output.toStdWString(),transform(reader.frame(0),op,p),obs);return {{"file",output},{"frames",1}};
    }
    const bool tracking=op=="pipp-anchor"||op=="pipp-aoi";
    std::unique_ptr<sms::GlobalRegistration> registration;sms::Shift shift;
    return writeProcessedSer(reader,output,[&](uint32_t i)->sms::Image{
        auto frame=reader.frame(i);
        if(op=="pipp-center"){
            const auto gray=sms::gray(frame);
            const auto extremes=std::minmax_element(gray.p.begin(),gray.p.end());
            if(*extremes.first==*extremes.second)return {};
            // centroidShift with a single bright origin returns coordinates in the moving frame.
            sms::Image origin(2,2);origin.at(0,0)=1;
            const auto center=sms::centroidShift(origin,gray,.25f);
            return trackedCrop(frame,int(std::lround(center.x-.5*(frame.w-1))),
                int(std::lround(center.y-.5*(frame.h-1))),frame.w,frame.h);
        }
        if(tracking){
            const int aw=int(number(p,"width",128,1,frame.w)),ah=int(number(p,"height",128,1,frame.h));
            const int ax=int(number(p,"x",150,1,frame.w))-1,ay=int(number(p,"y",150,1,frame.h))-1;
            if(ax+aw>frame.w||ay+ah>frame.h)throw std::runtime_error("锚点框超出画面");
            auto gray=sms::gray(frame);
            if(!registration)registration=std::make_unique<sms::GlobalRegistration>(gray,512,sms::Rect{ax,ay,aw,ah});
            else{
                const auto match=registration->match(gray);
                const auto levels=std::minmax_element(gray.p.begin(),gray.p.end());
                if(*levels.first==*levels.second||match.confidence<=0){if(p.value("reject","启用")=="启用")return {};}
                else shift=match;
            }
            if(op=="pipp-aoi"){
                const int x=int(number(p,"aoi-x",10,1,frame.w))-1,y=int(number(p,"aoi-y",10,1,frame.h))-1;
                const int w=int(number(p,"aoi-width",300,1,32768)),h=int(number(p,"aoi-height",300,1,32768));
                if(x+shift.x<0||y+shift.y<0||x+shift.x+w>frame.w||y+shift.y+h>frame.h){if(p.value("aoi-reject","启用")=="启用")return {};}
                if(p.value("aoi-crop","启用")=="启用")frame=trackedCrop(frame,x+int(std::round(shift.x)),y+int(std::round(shift.y)),w,h);
                else if(p.value("stabilise","启用")=="启用")frame=sms::warpRigid(frame,shift,0,sms::Resampling::Cubic);
            }else if(p.value("stabilise","启用")=="启用")frame=sms::warpRigid(frame,shift,0,sms::Resampling::Cubic);
        }else if(op=="pipp-original"){
            auto gray=sms::gray(frame);const int pixel=int(number(p,"minpixel",-1,-1,255));
            const auto ends=std::minmax_element(gray.p.begin(),gray.p.end());const float threshold=pixel<0?*ends.first+.2f*(*ends.second-*ends.first):float(pixel)/255;
            int x0=frame.w,y0=frame.h,x1=-1,y1=-1,clipped=0;double xs=0,ys=0,weight=0;
            for(int y=0;y<frame.h;++y)for(int x=0;x<frame.w;++x){
                const auto v=gray.at(x,y);clipped+=v>=.999f;if(v<=threshold)continue;
                x0=std::min(x0,x);y0=std::min(y0,y);x1=std::max(x1,x);y1=std::max(y1,y);xs+=x*(v-threshold);ys+=y*(v-threshold);weight+=v-threshold;
            }
            const int limit=int(number(p,"overexposed",20,-1,1000000000)),diameter=int(number(p,"minsize",25,1,65535));
            if(limit>=0&&clipped>limit)return {};
            if(p.value("check-disk","启用")=="启用"&&(std::min(x1-x0+1,y1-y0+1)<diameter||x0==0||y0==0||x1==frame.w-1||y1==frame.h-1))return {};
            const int w=p.value("cx").toInt(),h=p.value("cy").toInt();const bool center=p.value("centre")=="启用"&&weight>0;
            if(center||w||h){
                const int width=w?w:frame.w,height=h?h:frame.h;if(width<1||height<1||width>64000||height>64000)throw std::runtime_error("裁切尺寸无效");
                const auto cx=center?xs/weight:(frame.w-1)*.5,cy=center?ys/weight:(frame.h-1)*.5;
                frame=trackedCrop(frame,int(std::round(cx-(width-1)*.5)),int(std::round(cy-(height-1)*.5)),width,height);
            }
        }else frame=transform(std::move(frame),op,p);
        return frame;
    });
}
