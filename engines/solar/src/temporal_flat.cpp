#include "temporal_flat.hpp"
#include "core.h"
#include "sequence.h"
#include "observation.h"
#include <algorithm>
#include <cmath>

namespace solar {
bool FlatSettings::valid() const{
    return meter.valid()&&protect.valid()&&strength>=0&&strength<=1&&radius>=1&&radius<=15&&scale>=.03&&scale<=.5&&
           limit>=1&&limit<=2&&anchor>=0&&anchor<=1&&gap>=0&&gap<=86400;
}

namespace {
template<class T> T median(std::vector<T>& v){
    if(v.empty())return T{};
    auto it=v.begin()+v.size()/2;
    std::nth_element(v.begin(),it,v.end());
    return v.size()%2?*it:(*it+*std::max_element(v.begin(),it))/2;
}
double border(int x,int y,const Image& im,const Disk& d){
    if(d.valid)return std::clamp((.985-std::hypot(x-d.x,y-d.y)/d.r)/.095,0.,1.);
    return std::clamp(std::min({x,y,im.w-1-x,im.h-1-y})/(.05*std::min(im.w,im.h)),0.,1.);
}
bool usable(float v){return v>1e-6f&&v<.9995f;}
float level(const Image& im,const Disk& disk){
    std::vector<float> pool;
    for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x)
        if(usable(im.at(x,y))&&border(x,y,im,disk)>.5)pool.push_back(im.at(x,y));
    return pool.size()<32?0:median(pool);
}
}

FlatResult estimateFlat(const Image& now,const std::vector<const Image*>& adjacent,const Image* anchor,
                        Disk disk,const FlatSettings& cfg){
    FlatResult result;
    if(now.empty()||!cfg.valid()||!cfg.strength)return result;
    const float base=level(now,disk);
    if(!base)return result;
    std::vector<std::pair<const Image*,float>> neighbors;
    for(auto* im:adjacent){
        if(!im||im->w!=now.w||im->h!=now.h)continue;
        float m=level(*im,disk);
        if(m>0)neighbors.emplace_back(im,m);
    }
    result.neighbors=int(neighbors.size());
    if(neighbors.size()<2){result.issue="neighbors";return result;}
    const float fixed=anchor&&anchor->w==now.w&&anchor->h==now.h?level(*anchor,disk):0;
    Image delta(now.w,now.h),weight(now.w,now.h),mask(now.w,now.h);
    std::vector<float> pool;
    int possible=0,accepted=0;
    for(int y=0;y<now.h;++y)for(int x=0;x<now.w;++x){
        size_t i=size_t(y)*now.w+x;
        const double edge=border(x,y,now,disk);
        if(edge<=0)continue;
        ++possible;
        if(cfg.protect.contains((x+.5)/now.w,(y+.5)/now.h))continue;
        float v=now.p[i];
        if(!usable(v)||v<base*.12f)continue;
        pool.clear();
        for(auto [im,m]:neighbors){
            float a=im->p[i];
            if(usable(a)&&a>m*.12f)pool.push_back(a/m);
        }
        if(pool.size()<2)continue;
        double target=median(pool);
        if(fixed&&usable(anchor->p[i])&&anchor->p[i]>.12*fixed)
            target=std::lerp(target,double(anchor->p[i]/fixed),cfg.anchor);
        // Log transmittance is additive. Reject abrupt bright events and opaque shadows
        // before smoothing; never blend any neighboring texture into the result.
        double r=std::log((v/base)/target);
        double trust=std::clamp((.34-r)/.14,0.,1.)*std::clamp((.82+r)/.32,0.,1.);
        // Keep the conservative fit weights near the limb. In disk recovery
        // mode carry the smooth correction farther out, still fading to zero.
        mask.p[i]=float(cfg.recoverDisk&&disk.valid?std::min(1.,edge*4):edge);
        weight.p[i]=float(trust*edge);
        delta.p[i]=float(r*weight.p[i]);
        if(weight.p[i]>.2)++accepted;
    }
    result.coverage=double(accepted)/std::max(1,possible);
    if(result.coverage<.4||accepted<32){result.issue="coverage";return result;}
    const double sigma=std::max(1.2,cfg.scale*(disk.valid?disk.r:.5*std::min(now.w,now.h)));
    auto num=blur(delta,sigma),den=blur(weight,sigma);
    pool.clear();
    for(size_t i=0;i<num.p.size();++i){
        num.p[i]/=std::max(den.p[i],.01f);
        if(den.p[i]>.4f&&weight.p[i]>.5f)pool.push_back(num.p[i]);
    }
    if(pool.empty()){result.issue="coverage";return result;}
    double center=median(pool);
    if(cfg.meter.enabled()){
        pool.clear();
        for(int y=0;y<now.h;++y)for(int x=0;x<now.w;++x){
            if(cfg.meter.contains((x+.5)/now.w,(y+.5)/now.h)&&weight.at(x,y)>.5f)
                pool.push_back(num.at(x,y));
        }
        result.meterSamples=int(pool.size());
        if(result.meterSamples<12){result.issue="meter";return result;}
        center=median(pool);
    }
    double bound=std::log(cfg.limit),sq=0;
    result.gain=Image(now.w,now.h);
    if(cfg.protect.enabled()){
        auto smoothMask=blur(mask,1.7);
        for(size_t i=0;i<mask.p.size();++i)mask.p[i]=std::min(mask.p[i],smoothMask.p[i]);
    }
    for(size_t i=0;i<num.p.size();++i){
        // Keep the smooth field across small excluded events. Larger holes decay to unity.
        const double support=cfg.recoverDisk&&disk.valid?(den.p[i]-.06)/.24:(den.p[i]-.12)/.5;
        double confidence=mask.p[i]*std::clamp(support,0.,1.);
        double diff=confidence*cfg.strength*(center-num.p[i]);
        if(std::abs(diff)>0&&std::abs(diff)>=bound)++result.limited;
        double k=std::exp(std::clamp(diff,-bound,bound));
        result.gain.p[i]=float(k);
        result.peak=std::max({result.peak,k,1/k});
        sq+=diff*diff;
    }
    result.rms=std::sqrt(sq/possible);
    // Even a small shadow may exhaust the correction range near the limb.
    result.issue=result.limited?"limit":result.coverage<.7?"coverage":"";
    result.review=*result.issue!=0;
    return result;
}

TemporalFlat::TemporalFlat(const Sequence& s,const Settings& config,const std::vector<size_t>& frames)
    :sequence(s),settings(config),enabled(frames){
    if(!settings.flat.strength)return;
    std::vector<double> times,intervals;
    for(size_t i:enabled){
        const auto& f=s.frames[i];
        uint64_t ticks=0;
        try{
            if(s.recording){
                if(s.recording->info.hasTimestamps)ticks=s.recording->timestamp(f.recordingIndex);
            }else{
                ticks=sms::readObservation(f.path).ticks;
                if(!ticks)if(auto stamp=captureTime(f.path,0))ticks=sms::parseUtc(*stamp);
            }
        }catch(const std::exception&){}
        double t=ticks/1.e7;
        if(!times.empty()&&times.back()>0&&t>times.back())intervals.push_back(t-times.back());
        times.push_back(t);
    }
    double gap=settings.flat.gap>0?settings.flat.gap:2.5*median(intervals);
    size_t segment=0;
    for(size_t i=0;i<times.size();++i){
        if(i&&times[i]&&times[i-1]&&(times[i]<times[i-1]||(gap>0&&times[i]-times[i-1]>gap)))++segment;
        segments.push_back(segment);
        if(enabled[i]==s.reference&&settings.flat.anchor>0){
            anchorSegment=segment;
            try{anchor=proxy(s.reference);}catch(const std::exception&){}
        }
    }
}

std::shared_ptr<const Image> sampleFlatSource(const Image& source){
    if(source.empty()||source.color())return {};
    auto size=sms::RasterSize{source.w,source.h}.fit({flatSampleSize,flatSampleSize});
    auto sample=std::make_shared<Image>(size.w,size.h);
    for(int y=0;y<size.h;++y){
        const int sy=int(int64_t(y)*source.h/size.h);
        for(int x=0;x<size.w;++x)
            sample->at(x,y)=source.at(int(int64_t(x)*source.w/size.w),sy);
    }
    return sample;
}

Image TemporalFlat::proxy(size_t i) const{
    const auto& f=sequence.frames[i];
    if((settings.mode==AlignMode::Disk||settings.mode==AlignMode::Hybrid)&&!f.metrics.disk.valid)return {};
    if(settings.mode==AlignMode::Texture&&f.confidence<=0)return {};
    constexpr sms::RasterSize limit{flatSampleSize,flatSampleSize};
    sms::RasterSize full{f.metrics.w,f.metrics.h};
    Image decoded;
    if(!f.flatSample){
        sms::Image raw;
        if(auto& reader=sequence.recording){
            full={reader->info.w,reader->info.h};auto size=full.fit(limit);
            raw=reader->sampledFrame(f.recordingIndex,size.w,size.h);
        }else raw=sms::readImageSampled(f.path,nullptr,limit,full);
        if(raw.empty())return {};
        auto gray=sms::gray(std::move(raw));
        decoded.w=gray.w;decoded.h=gray.h;decoded.p=std::move(gray.p);
    }
    const auto& small=f.flatSample?*f.flatSample:decoded;
    auto target=sms::RasterSize{sequence.w,sequence.h}.fit(limit);
    double sx=double(full.w)/small.w,sy=double(full.h)/small.h;
    double tx=double(target.w)/sequence.w,ty=double(target.h)/sequence.h;
    Transform t=f.transform;
    t.tx=(t.tx+.5+t.a*(sx-1)*.5+t.b*(sy-1)*.5)*tx-.5;
    t.ty=(t.ty+.5+t.c*(sx-1)*.5+t.d*(sy-1)*.5)*ty-.5;
    t.a*=tx*sx;t.b*=tx*sy;t.c*=ty*sx;t.d*=ty*sy;
    return warp(small,target.w,target.h,t);
}

FlatResult TemporalFlat::estimate(size_t position){
    if(!settings.flat.strength)return {};
    size_t radius=settings.flat.radius,first=position>radius?position-radius:0;
    cache.erase(cache.begin(),cache.lower_bound(first));
    std::vector<const Image*> neighbors;
    const Image* fixed=nullptr;
    for(size_t j=first;j<std::min(enabled.size(),position+radius+1);++j){
        if(segments[j]!=segments[position])continue;
        if(!cache.contains(j)){
            try{cache[j]=proxy(enabled[j]);}
            catch(const std::exception&){cache[j]={};}
        }
        if(j!=position)neighbors.push_back(&cache[j]);
    }
    if(!anchor.empty()&&anchorSegment==segments[position])fixed=&anchor;
    const auto& current=cache.at(position);
    Disk d=sequence.profile.disk;
    d.x*=double(current.w)/sequence.w;d.y*=double(current.h)/sequence.h;d.r*=double(current.w)/sequence.w;
    return estimateFlat(current,neighbors,fixed,d,settings.flat);
}
}
