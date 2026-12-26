#pragma once
#include "preview_service.h"
#include "solar.hpp"
#include <functional>

// C++ port of rl(), mask_for() and the luminance blend in SunMoonPlanetStack's
// scripts/saturn_20261106_sharpen.py. The Gaussian uses SciPy's reflect boundary
// and default four-sigma truncation. All radii are in original image pixels.
namespace pp {
using PsfOperator=std::function<solar::Image(const solar::Image&,bool)>;
inline int reflected(int x,int length) {
    int value=x%(2*length);
    if(value<0)value+=2*length;
    return value<length?value:2*length-1-value;
}
inline PsfOperator customPsf(const sms::Image& image){
    if(image.c!=1||image.w%2==0||image.h%2==0||image.w>129||image.h>129)
        throw std::runtime_error("自定义 PSF 须是奇数宽高的单色图，最多 129×129");
    struct Tap { int dx,dy;double weight; };
    std::vector<Tap> taps;
    double total=0;
    for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){
        const auto weight=image.at(x,y);
        if(!std::isfinite(weight)||weight<0)throw std::runtime_error("PSF 不可包含负值或非有限值");
        if(weight>0){taps.push_back({x-image.w/2,y-image.h/2,weight});total+=weight;}
    }
    if(total<=0)throw std::runtime_error("PSF 权重之和必须大于 0");
    for(auto& tap:taps)tap.weight/=total;
    return [taps=std::move(taps)](const solar::Image& input,bool transpose){
        solar::Image output(input.w,input.h);
        auto indices=[](int site,int delta,int length){
            auto wrap=[length](int x){
                const int remainder=x%(2*length);
                return remainder<0?remainder+2*length:remainder;
            };
            return std::array<int,2>{wrap(site+delta),wrap(2*length-1-site+delta)};
        };
        const auto* stop=previewCancelFlag;
        #pragma omp parallel for if(input.p.size()>20000)
        for(int y=0;y<input.h;++y){
            if(stop&&stop->load(std::memory_order_relaxed))continue;
            for(int x=0;x<input.w;++x){
                double sum=0;
                for(const auto& tap:taps){
                    if(transpose){
                        // Reflection can map two source positions onto an edge
                        // pixel. Both contributions belong in the adjoint.
                        for(int yy:indices(y,tap.dy,input.h))if(yy<input.h)
                            for(int xx:indices(x,tap.dx,input.w))if(xx<input.w)sum+=tap.weight*input.at(xx,yy);
                    }else sum+=tap.weight*input.at(reflected(x-tap.dx,input.w),reflected(y-tap.dy,input.h));
                }
                output.at(x,y)=float(sum);
            }
        }
        checkPreviewCancellation();
        return output;
    };
}
inline solar::Image gaussian(const solar::Image& image,double sigma) {
    const int radius=int(std::floor(4*sigma+.5));
    std::vector<double> taps(2*radius+1);
    double sum=0;
    for(int k=-radius;k<=radius;++k){taps[k+radius]=std::exp(-.5*k*k/(sigma*sigma));sum+=taps[k+radius];}
    for(auto& tap:taps)tap/=sum;
    solar::Image temp(image.w,image.h),result(image.w,image.h);
    for(int y=0;y<image.h;++y){
        checkPreviewCancellation();
        for(int x=0;x<image.w;++x){
            double v=0;for(int k=-radius;k<=radius;++k)v+=taps[k+radius]*image.at(reflected(x+k,image.w),y);
            temp.at(x,y)=float(v);
        }
    }
    for(int y=0;y<image.h;++y){
        checkPreviewCancellation();
        for(int x=0;x<image.w;++x){
            double v=0;for(int k=-radius;k<=radius;++k)v+=taps[k+radius]*temp.at(x,reflected(y+k,image.h));
            result.at(x,y)=float(v);
        }
    }
    return result;
}
inline solar::Image richardsonLucy(const solar::Image& input,double sigma,int iterations,double blend,
                                  const std::function<void(int,int)>& progress={},const PsfOperator& psf={},
                                  bool darkMask=true,bool deringing=false) {
    solar::Image observed=input;
    for(auto& v:observed.p)v=std::max(v,1e-8f);
    auto estimate=observed;
    if(progress)progress(0,iterations);
    solar::Image support;
    if(psf){
        solar::Image unit(input.w,input.h);
        std::fill(unit.p.begin(),unit.p.end(),1.f);
        support=psf(unit,true);
    }
    for(int step=0;step<iterations;++step){
        auto ratio=psf?psf(estimate,false):gaussian(estimate,sigma);
        for(size_t i=0;i<ratio.p.size();++i)ratio.p[i]=observed.p[i]/std::max(ratio.p[i],1e-8f);
        auto correction=psf?psf(ratio,true):gaussian(ratio,sigma);
        for(size_t i=0;i<estimate.p.size();++i){
            const auto factor=psf?(support.p[i]>1e-8f?correction.p[i]/support.p[i]:1.f):correction.p[i];
            estimate.p[i]*=deringing?std::clamp(factor,.5f,2.f):factor;
        }
        if(progress)progress(step+1,iterations);
    }
    if(darkMask){
        auto mask=gaussian(input,2);
        for(auto& v:mask.p){float t=std::clamp((v-.006f)/.024f,0.f,1.f);v=t*t*(3-2*t);}
        mask=gaussian(mask,1);
        for(size_t i=0;i<estimate.p.size();++i)estimate.p[i]=input.p[i]+float(blend)*mask.p[i]*(estimate.p[i]-input.p[i]);
    }else for(size_t i=0;i<estimate.p.size();++i)estimate.p[i]=input.p[i]+float(blend)*(estimate.p[i]-input.p[i]);
    return estimate;
}
}
