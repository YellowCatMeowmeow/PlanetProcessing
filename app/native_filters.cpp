#include "native_filters.h"
#include "panel_filters.h"
#include "rust_post.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <numeric>

namespace {
float unit(double x){return float(std::clamp(x,0.,1.));}

sms::Image equalize(sms::Image image,double strength){
    auto light=sms::gray(image);
    std::array<size_t,4096> cdf{};
    auto index=[](float pixel){return int(unit(pixel)*4095);};
    for(float x:light.p)++cdf[index(x)];
    std::partial_sum(cdf.begin(),cdf.end(),cdf.begin());
    const auto floor=*std::find_if(cdf.begin(),cdf.end(),[](size_t x){return x>0;});
    if(floor==light.p.size()||strength==0)return image;
    for(size_t i=0;i<light.p.size();++i){
        double target=double(cdf[index(light.p[i])]-floor)/(light.p.size()-floor);
        for(int c=0;c<image.c;++c)image.p[i*image.c+c]+=float(strength*(target-light.p[i]));
    }
    return image;
}

sms::Image curve(sms::Image image,const QJsonArray& points,bool smooth){
    std::vector<std::pair<double,double>> knots;
    for(const auto& point:points){
        const auto xy=point.toArray();
        if(xy.size()!=2||!xy[0].isDouble()||!xy[1].isDouble())throw std::runtime_error("曲线点需要一对数值");
        const double x=xy[0].toDouble(),y=xy[1].toDouble();
        if(x<0||x>1||y<0||y>1||(!knots.empty()&&x<=knots.back().first))throw std::runtime_error("曲线输入须递增，坐标须在 0–1");
        knots.emplace_back(x,y);
    }
    if(knots.size()<2)throw std::runtime_error("曲线至少需要两个控制点");
#ifdef PP_RUST_SHARPEN
    std::vector<PpCurvePoint> pointsForEngine;
    pointsForEngine.reserve(knots.size());
    for(const auto& [x,y]:knots)pointsForEngine.push_back({x,y});
    const auto io=pp::rust::pixels(image);
    pp::rust::checked(pp_curve(&io,pointsForEngine.data(),pointsForEngine.size(),smooth),"曲线处理失败");
#else
    std::vector<double> slopes(knots.size());
    if(smooth){
        auto secant=[&](size_t i){return (knots[i+1].second-knots[i].second)/(knots[i+1].first-knots[i].first);};
        slopes.front()=secant(0);slopes.back()=secant(knots.size()-2);
        for(size_t i=1;i+1<knots.size();++i){
            const double left=secant(i-1),right=secant(i);
            slopes[i]=left*right>0?2*left*right/(left+right):0.;
        }
    }
    for(auto& v:image.p){
        auto hi=std::upper_bound(knots.begin(),knots.end(),double(v),[](double x,const auto& pt){return x<pt.first;});
        if(hi==knots.begin())v=float(hi->second);
        else if(hi==knots.end())v=float(knots.back().second);
        else{
            const auto lo=hi-1;const double w=hi->first-lo->first,t=(v-lo->first)/w;
            if(smooth){const auto i=lo-knots.begin();v=float((1+2*t)*(1-t)*(1-t)*lo->second+t*(1-t)*(1-t)*w*slopes[i]
                +t*t*(3-2*t)*hi->second+t*t*(t-1)*w*slopes[i+1]);}
            else v=float(std::lerp(lo->second,hi->second,t));
        }
    }
#endif
    return image;
}

sms::Image motion(sms::Image image,double length,double angle,double noise){
    // The inverse filter extends well beyond the length of the original trail.
    // Keep the periodic seam away from both edges of the returned image.
    const int padding=std::max(24,int(std::ceil(length*3))),w=sms::nextPow2(image.w+2*padding),h=sms::nextPow2(image.h+2*padding);
    const int left=(w-image.w)/2,top=(h-image.h)/2;
    const double dx=length*std::cos(angle*sms::pi/180),dy=length*std::sin(angle*sms::pi/180),k=noise/10000.;
    std::vector<float> inverse(size_t(w)*h);
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        double t=sms::pi*(dx*(x<=w/2?x:x-w)/w+dy*(y<=h/2?y:y-h)/h);
        double psf=std::abs(t)<1e-8?1.:std::sin(t)/t;
        inverse[size_t(y)*w+x]=float((1+k)*psf/(psf*psf+k));
    }
    std::vector<sms::Complex> spectrum(inverse.size());
    for(int c=0;c<image.c;++c){
        for(int y=0;y<h;++y)for(int x=0;x<w;++x)
            spectrum[size_t(y)*w+x]=image.at(std::clamp(x-left,0,image.w-1),std::clamp(y-top,0,image.h-1),c);
        sms::fft2(spectrum,w,h);for(size_t i=0;i<spectrum.size();++i)spectrum[i]*=inverse[i];
        sms::fft2(spectrum,w,h,true);
        for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x)image.at(x,y,c)=spectrum[size_t(y+top)*w+x+left].real();
    }
    return image;
}
}

sms::Image nativeFilter(sms::Image im,const QString& id,const Params& p){
    auto n=[&](const char* key,double def,double lo,double hi){return number(p,key,def,lo,hi);};
    if(id=="astro-motion")return motion(std::move(im),n("distance",2,2,20),n("angle",0,-90,90),n("noise",100,1,500));
    if(id=="astro-equalize")return equalize(std::move(im),n("strength",10,0,20)/20.);
    if(id=="astro-hsl"){
        if(im.c!=3)throw std::runtime_error("色相与饱和度需要 RGB 图像");
        const double hue=n("hue",0,-180,180)/360,sat=n("sat",0,-50,50)/100,light=n("light",0,-50,50)/100;
        if(hue||sat||light)for(size_t i=0;i<im.p.size();i+=3){
            // Keep the HSL round trip in floating point, including faint FITS values.
            const double r=unit(im.p[i]),g=unit(im.p[i+1]),b=unit(im.p[i+2]);
            const double hi=std::max({r,g,b}),lo=std::min({r,g,b}),chroma=hi-lo;
            if(chroma==0){
                if(light)im.p[i]=im.p[i+1]=im.p[i+2]=unit(r+light);
                continue;
            }
            const double l=(hi+lo)*.5;
            const double h=hi==r?(g-b)/chroma:hi==g?2+(b-r)/chroma:4+(r-g)/chroma;
            const double s=std::clamp((1+sat)*chroma/(l<=.5?hi+lo:2-hi-lo),0.,1.);
            const double level=std::clamp(l+light,0.,1.);
            const double amplitude=s*std::min(level,1-level);
            auto component=[&](double offset){
                const double k=std::fmod(h+6*hue+offset+6.,6.);
                // k is measured in six hue sectors. Only one channel changes
                // within each sector, the other two stay at high and low.
                return unit(level-amplitude*std::clamp(std::min(2*k-3.,9.-2*k),-1.,1.));
            };
            im.p[i]=component(0);im.p[i+1]=component(4);im.p[i+2]=component(2);
        }
    }else if(id=="astro-noise"||id=="astro-local"||id=="astro-hdr"){
        const bool chroma=id=="astro-noise",hdr=id=="astro-hdr";
        const double scale=chroma?n("radius",1,0,8):hdr?8+n("range",0,0,40000)/1000:8;
#ifdef PP_RUST_SHARPEN
        if(chroma){
            PpSpatial settings{};
            settings.mode=PP_SPATIAL_COLOR_DENOISE;
            settings.sigma=float(scale);
            settings.saturation=1+n("sat",0,-20,140)/100;
            settings.gain=n("gain",100,50,200)/100;
            n("strength",4,0,20);
            return pp::rust::spatial(std::move(im),settings);
        }
#endif
        const auto blurred=scale>0?sms::blur(im,float(scale)):im;
        const auto gray=sms::gray(im),smooth=sms::gray(blurred);
        const double detail=hdr?n("reveal",15,10,40)/10.-1:n("strength",4,0,20)/5.;
        const double sat=1+n("sat",0,-20,140)/100,gain=n("gain",100,50,200)/100;
        for(size_t i=0;i<gray.p.size();++i)for(int c=0;c<im.c;++c){
            auto& x=im.p[i*im.c+c];
            if(chroma)x=float(gain*(gray.p[i]+sat*(blurred.p[i*im.c+c]-smooth.p[i])));
            else x=float(gray.p[i]+detail*(gray.p[i]-smooth.p[i])+sat*(x-gray.p[i]));
        }
    }else if(id=="imppg-exposure"){const float gain=float(n("factor",1.25,0,64));for(auto& x:im.p)x*=gain;}
    else if(id=="imppg-awb"){
        if(im.c==3){
            double red=0,green=0,blue=0;
            for(size_t i=0;i<im.p.size();i+=3){
                red+=im.p[i];green+=im.p[i+1];blue+=im.p[i+2];
            }
            // Gray-world estimation is undefined for an absent channel. A missing
            // green reference used to erase both remaining planes. Use a relative
            // floor so faint exposures with three usable channels still balance.
            const double floor=std::max({red,green,blue})*1e-6;
            if(!(red>floor&&green>floor&&blue>floor))return im;
            const auto r=float(green/red),b=float(green/blue);
            for(size_t i=0;i<im.p.size();i+=3){im.p[i]*=r;im.p[i+2]*=b;}
        }
    }else if(id=="imppg-align-rgb"){if(im.c!=3)throw std::runtime_error("RGB 对齐需要彩色图像");sms::alignRGB(im,sms::Resampling::Cubic);}
    else if(id=="imppg-channel"){
        const int c=QStringList{"R","G","B"}.indexOf(p.value("channel","R"));
        if(c<0||im.c!=3)throw std::runtime_error("请选择彩色图像和有效通道");
        sms::Image result(im.w,im.h);for(size_t i=0;i<result.p.size();++i)result.p[i]=im.p[3*i+c];return result;
    }else if(id=="imppg-normal"){
        const double low=n("low",0,0,1),high=n("high",1,0,1);if(high<=low)throw std::runtime_error("目标白点须高于黑点");
#ifdef PP_RUST_SHARPEN
        PpStretch stretch{};
        stretch.mode=PP_STRETCH_NORMALIZE;
        stretch.low=low;stretch.high=high;
        return pp::rust::stretch(std::move(im),stretch);
#else
        const auto ends=std::minmax_element(im.p.begin(),im.p.end());const double a=*ends.first,b=*ends.second;
        if(b>a)for(auto& x:im.p)x=float(low+(x-a)*(high-low)/(b-a));
#endif
    }else if(id=="imppg-usm"||id=="imppg-fixed-usm"){
        const auto blurred=sms::blur(im,float(n("sigma",1.5,.2,8)));
        const bool adaptive=id=="imppg-usm";const double lo=n("min",1,0,5),hi=n("max",1.5,0,5),pivot=n("threshold",.25,0,1),width=n("width",.1,.001,1),amount=n("amount",1.5,0,5);
        for(size_t i=0;i<im.p.size();++i){
            double t=unit(.5+(blurred.p[i]-pivot)/width);t=t*t*(3-2*t);
            im.p[i]+=float(((adaptive?std::lerp(lo,hi,t):amount)-1)*(im.p[i]-blurred.p[i]));
        }
    }else if(id=="imppg-rl"){
        const float sigma=float(n("sigma",1.3,.2,8));const int iter=int(n("iterations",5,0,100));
        const bool damp=p.value("deringing","启用")=="启用";const auto data=im;
        for(int j=0;j<iter;++j){
            auto ratio=sms::blur(im,sigma);
            for(size_t i=0;i<ratio.p.size();++i)ratio.p[i]=std::max(0.f,data.p[i])/std::max(1e-7f,ratio.p[i]);
            const auto corr=sms::blur(ratio,sigma);
            for(size_t i=0;i<im.p.size();++i)im.p[i]*=damp?std::clamp(corr.p[i],.5f,2.f):corr.p[i];
        }
    }else if(id=="imppg-points"||id=="imppg-curve"){
        auto points=id=="imppg-curve"?QJsonArray{QJsonArray{0,0},QJsonArray{n("x",.5,.001,.999),n("y",.55,0,1)},QJsonArray{1,1}}:
            QJsonDocument::fromJson(p.value("curve-points","[[0,0],[0.5,0.55],[1,1]]").toUtf8()).array();
        return curve(std::move(im),points,p.value("smooth")=="1");
    }else if(id=="registax-filter"){
        std::array<int,25> taps{};int sum=0;const auto rsf=p.value("rsf");
        std::unique_ptr<QSettings> settings;if(!rsf.isEmpty())settings=std::make_unique<QSettings>(rsf,QSettings::IniFormat);
        for(int y=0;y<5;++y)for(int x=0;x<5;++x){
            const auto key=QString("k%1%2").arg(y).arg(x);
            const int def=x==2&&y==2?50:x>=1&&x<=3&&y>=1&&y<=3?6:0;
            bool ok;int v=(settings?settings->value(QString("TMainForm/Filter%1%2_Value").arg(x).arg(y)).toString():p.value(key,QString::number(def))).toInt(&ok);
            if(!ok||std::abs(v)>999)throw std::runtime_error("滤波核需要 25 个有效系数");
            taps[y*5+x]=v;sum+=v;
        }
        if(sum<=0)throw std::runtime_error("平滑核的系数总和必须为正");
        const double gain=n("gain-1",5,-.5,10);
#ifdef PP_RUST_SHARPEN
        PpSpatial filter{};
        filter.mode=PP_SPATIAL_KERNEL;
        filter.detail_gain=gain;
        filter.use_detail_gain=1;
        for(size_t i=0;i<taps.size();++i)filter.weights[i]=float(double(taps[i])/sum);
        return pp::rust::spatial(std::move(im),filter);
#else
        Params matrix;
        for(int y=0;y<5;++y)for(int x=0;x<5;++x)matrix[QString("k%1%2").arg(y).arg(x)]=QString::number(taps[y*5+x]);
        matrix["divisor"]=QString::number(sum);
        const auto smooth=panelFilter(im,"panel-kernel",matrix);
        for(size_t i=0;i<im.p.size();++i)im.p[i]+=float(gain*(im.p[i]-smooth.p[i]));
#endif
    }else throw std::runtime_error(("未知的内部滤镜 "+id).toStdString());
    return im;
}
