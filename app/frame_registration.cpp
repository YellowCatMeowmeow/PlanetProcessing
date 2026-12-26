#include "frame_registration.h"
#include "observation.h"
#include "sequence.h"
#include <QFileInfo>

namespace {
sms::Resampling interpolation(const Params& p){
    const auto name=p.value("resampling","限幅双三次");
    if(name=="双线性")return sms::Resampling::Linear;
    if(name=="限幅双三次")return sms::Resampling::Cubic;
    throw std::runtime_error("未知的配准插值方式");
}
// Pearson correlation over corresponding samples, with both strips outside
// the output overlap excluded. Running central moments avoid DC cancellation.
double overlapCorrelation(const sms::Image& reference,const sms::Image& moving,sms::ChannelAlignment alignment){
    const int step=std::max(1,(std::max(reference.w,reference.h)+511)/512);
    const float cx=(reference.w-1)*.5f,cy=(reference.h-1)*.5f;
    double ma=0,mb=0,va=0,vb=0,cov=0;int n=0;
    for(int y=0;y<reference.h;y+=step)for(int x=0;x<reference.w;x+=step){
        const float sx=cx+alignment.scale*(x-cx)+alignment.shift.x;
        const float sy=cy+alignment.scale*(y-cy)+alignment.shift.y;
        if(sx<0||sy<0||sx>moving.w-1||sy>moving.h-1)continue;
        const double a=reference.at(x,y),b=moving.sample(sx,sy,0),da=a-ma,db=b-mb;
        ++n;ma+=da/n;mb+=db/n;va+=da*(a-ma);vb+=db*(b-mb);cov+=da*(b-mb);
    }
    if(n<8||!(va>0)||!(vb>0))throw std::runtime_error("交叠区域纹理不足，无法测量位移");
    return std::clamp(cov/std::sqrt(va*vb),-1.,1.);
}
void sameSize(const sms::Image& a,const sms::Image& b){
    if(a.w!=b.w||a.h!=b.h)throw std::runtime_error("图像尺寸不一致，请先裁切到相同画幅");
}
}
sms::Image registerImage(sms::Image moving,const sms::Image& reference,const Params& p,QJsonObject* record,bool correctScale,const QString& channel){
    sameSize(moving,reference);
    const auto maximum=number(p,"max-shift",32,0,1024),minimum=number(p,"min-correlation",.25,0,1);
    const auto method=interpolation(p);
    sms::Image grayMoving,grayReference;
    const auto& a=reference.c==1?reference:(grayReference=sms::gray(reference));
    const auto& b=moving.c==1?moving:(grayMoving=sms::gray(moving));
    const bool identical=a.p==b.p;
    const auto shift=identical?sms::Shift{}:sms::GlobalRegistration(a,512,{},true).match(b);
    const auto alignment=correctScale&&!identical?sms::refineChannelAlignment(a,b,shift):sms::ChannelAlignment{shift};
    const double scale=1./alignment.scale;
    const double dx=-alignment.shift.x*scale,dy=-alignment.shift.y*scale;
    const auto length=std::hypot(dx,dy);
    const auto label=channel.isEmpty()?QString():channel+" · ";
    if(!(length<=maximum))throw std::runtime_error((label+QString("测得位移 %1 px，超过允许的最大位移 %2 px。请先核对通道和目标位置。")
        .arg(length,0,'f',2).arg(maximum,0,'f',2)).toStdString());
    const auto correlation=overlapCorrelation(a,b,alignment);
    if(correlation<minimum)throw std::runtime_error((label+QString("交叠区域相关系数 %1 低于阈值 %2")
        .arg(correlation,0,'f',3).arg(minimum,0,'f',3)).toStdString());
    if(record){
        *record={{"translation_x",dx},{"translation_y",dy},{"correlation",correlation},
            {"units","display pixels, right/down positive"},{"border","zero"}};
        if(correctScale)record->insert("scale_factor",scale);
    }
    if(dx==0&&dy==0&&alignment.scale==1.f)return moving;
    return sms::warpChannel(moving,alignment,method);
}
ChannelFrame readChannelFrame(const Params& p,const QString& key,const ChannelFrames* frames){
    if(frames)if(const auto frame=frames->constFind(key);frame!=frames->cend())return frame.value();
    const auto path=p.value(key).toStdWString();
    if(!sms::isImagePath(path))throw std::runtime_error("合成静态图像时，请选择对应的单色图像");
    ChannelFrame channel;channel.image=sms::readImage(path,&channel.observation);return channel;
}
sms::Image combineRgb(sms::Image red,const Params& p,sms::Observation& observation,QJsonObject* record,const ChannelFrames* frames){
    auto [green,gt]=readChannelFrame(p,"green",frames);
    auto [blue,bt]=readChannelFrame(p,"blue",frames);
    sameSize(red,green);sameSize(blue,green);
    if(red.c!=1||green.c!=1||blue.c!=1)throw std::runtime_error("RGB 合成需要三幅单色图，红色图像作为主输入");
    const auto mode=p.value("registration","已对齐");QJsonObject r,b;
    const bool correctScale=mode=="平移与微小倍率校正";
    if(mode=="平移到绿色"||correctScale){
        red=registerImage(std::move(red),green,p,&r,correctScale,"R → G");
        blue=registerImage(std::move(blue),green,p,&b,correctScale,"B → G");
    }else if(mode!="已对齐")throw std::runtime_error("未知的通道配准方式");
    if(record)*record={{"reference","green"},{"green",p.value("green")},{"blue",p.value("blue")},{"red_alignment",r},{"blue_alignment",b},
        {"red_utc",QString::fromStdString(sms::utcString(observation.ticks))},{"green_utc",QString::fromStdString(sms::utcString(gt.ticks))},{"blue_utc",QString::fromStdString(sms::utcString(bt.ticks))}};
    observation=std::move(gt);std::erase_if(observation.cards,[](const auto& card){return card.starts_with("FILTER  ");});
    sms::Image out(red.w,red.h,3);
    const auto rGain=float(number(p,"red-gain",1,0,4)),gGain=float(number(p,"green-gain",1,0,4)),bGain=float(number(p,"blue-gain",1,0,4));
    if(record)(*record)["rgb_gains"]=QJsonObject{{"R",rGain},{"G",gGain},{"B",bGain}};
    for(size_t i=0;i<red.p.size();++i){out.p[3*i]=red.p[i]*rGain;out.p[3*i+1]=green.p[i]*gGain;out.p[3*i+2]=blue.p[i]*bGain;}
    return out;
}
