#include "core.h"

namespace sms {
namespace {
struct PatchShift {
    double x,y,dx,dy;
};

struct ScaleFit {
    double dx,dy,slope,xx,yy,xd,yd;
};

double median(std::vector<double> values){
    auto middle=values.begin()+values.size()/2;
    std::nth_element(values.begin(),middle,values.end());
    return *middle;
}

std::optional<ScaleFit> fitScale(const std::vector<PatchShift>& patches){
    if(patches.size()<6)return {};
    const auto [left,right]=std::minmax_element(patches.begin(),patches.end(),
        [](const auto& a,const auto& b){return a.x<b.x;});
    const auto [top,bottom]=std::minmax_element(patches.begin(),patches.end(),
        [](const auto& a,const auto& b){return a.y<b.y;});
    if(right->x-left->x<32||bottom->y-top->y<32)return {};

    double mx=0,my=0,mdx=0,mdy=0;
    for(const auto& p:patches){mx+=p.x;my+=p.y;mdx+=p.dx;mdy+=p.dy;}
    const double n=double(patches.size());
    mx/=n;my/=n;mdx/=n;mdy/=n;
    double xx=0,yy=0,xd=0,yd=0;
    for(const auto& p:patches){
        const double x=p.x-mx,y=p.y-my;
        xx+=x*x;yy+=y*y;xd+=x*(p.dx-mdx);yd+=y*(p.dy-mdy);
    }

    // Local inverse sampling offsets follow d(p) = shift + (scale - 1) * p.
    const double slope=(xd+yd)/(xx+yy);
    return ScaleFit{mdx-slope*mx,mdy-slope*my,slope,xx,yy,xd,yd};
}

double residual(const PatchShift& p,const ScaleFit& fit){
    return std::hypot(p.dx-fit.dx-fit.slope*p.x,p.dy-fit.dy-fit.slope*p.y);
}

Image channelDetail(const Image& image){
    auto detail=blur(image,1.2f);
    const auto background=blur(detail,4.f);
    for(size_t i=0;i<detail.p.size();++i)detail.p[i]-=background.p[i];
    return detail;
}

double blurredMatch(const Image& reference,const Image& moving,Shift shift,int psfMargin){
    // Exclude the clipped convolution border and keep both transforms on the
    // same overlap. Correlation removes gain and background differences.
    const int margin=psfMargin+int(std::ceil(std::max(std::abs(shift.x),std::abs(shift.y))));
    double a=0,b=0,aa=0,bb=0,ab=0;
    int count=0;
    for(int y=margin;y<reference.h-margin;y+=2)
        for(int x=margin;x<reference.w-margin;x+=2){
            const double u=reference.at(x,y),v=moving.sample(x+shift.x,y+shift.y);
            a+=u;b+=v;aa+=u*u;bb+=v*v;ab+=u*v;++count;
        }
    if(count<16)return 0;
    const double norm=(aa-a*a/count)*(bb-b*b/count);
    return norm>1e-20?(ab-a*b/count)/std::sqrt(norm):0.;
}

double relativeBlur(const Image& reference,const Image& moving,Shift initial){
    constexpr double maxSigma=8;
    const double scale=std::min(1.,192./std::max(reference.w,reference.h));
    const int w=std::max(1,int(std::round(reference.w*scale))),h=std::max(1,int(std::round(reference.h*scale)));
    const auto a=resize(reference,w,h),b=resize(moving,w,h);
    const Shift shift{initial.x*w/reference.w,initial.y*h/reference.h,0};
    const int margin=int(std::ceil(3*maxSigma*scale))+2;
    const auto baseline=blurredMatch(a,b,shift,margin);
    const auto score=[&](double variance){
        const float sigma=float(std::sqrt(std::abs(variance))*scale);
        return variance>=0?blurredMatch(blur(a,sigma),b,shift,margin):blurredMatch(a,blur(b,sigma),shift,margin);
    };
    // Fit only a relative Gaussian PSF here. Compare local positions after
    // bringing both channels to the same resolution, leaving the pixels used
    // for the final geometric warp untouched.
    constexpr double fraction=.6180339887498949;
    double lo=-maxSigma*maxSigma,hi=maxSigma*maxSigma;
    double left=hi-(hi-lo)*fraction,right=lo+(hi-lo)*fraction;
    double leftScore=score(left),rightScore=score(right);
    for(int i=0;i<16;++i){
        if(leftScore<rightScore){
            lo=left;left=right;leftScore=rightScore;
            right=lo+(hi-lo)*fraction;rightScore=score(right);
        }else{
            hi=right;right=left;rightScore=leftScore;
            left=hi-(hi-lo)*fraction;leftScore=score(left);
        }
    }
    if(std::max(leftScore,rightScore)-baseline<std::max(1e-8,.01*(1-baseline)))return 0;
    const double variance=leftScore>rightScore?left:right;
    return std::copysign(std::sqrt(std::abs(variance)),variance);
}
}

ChannelAlignment refineChannelAlignment(const Image& reference,const Image& moving,Shift initial,bool coupled){
    const ChannelAlignment fallback{initial,1.f};
    if(reference.c!=1||moving.c!=1||reference.w!=moving.w||reference.h!=moving.h)
        throw std::runtime_error("Channel alignment needs equally sized grayscale planes");
    const int w=reference.w,h=reference.h;
    if(std::min(w,h)<64||!(std::abs(initial.x)<w*.25f&&std::abs(initial.y)<h*.25f))return fallback;
    constexpr double maxScaleError=.01;
    const int size=std::clamp(std::min(w,h)/5,24,64)&~1;
    const int radius=std::clamp(int(std::ceil(maxScaleError*std::max(w,h)))+2,4,48);
    const double blurDifference=relativeBlur(reference,moving,initial);
    const int margin=std::max(radius+2,int(std::ceil(3*std::abs(blurDifference)))+4);
    const int marginX=size/2+margin+int(std::ceil(std::abs(initial.x)));
    const int marginY=size/2+margin+int(std::ceil(std::abs(initial.y)));
    if(w-1-2*marginX<32||h-1-2*marginY<32)return fallback;

    constexpr int grid=5;
    const double cx=(w-1)*.5,cy=(h-1)*.5;
    std::vector<PatchShift> patches;
    patches.reserve(grid*grid);
    const auto referenceDetail=blurDifference>0?channelDetail(blur(reference,float(blurDifference))):channelDetail(reference);
    const auto movingDetail=blurDifference<0?channelDetail(blur(moving,float(-blurDifference))):channelDetail(moving);
    for(int row=0;row<grid;++row)for(int col=0;col<grid;++col){
        const int x=marginX+int(int64_t(w-1-2*marginX)*col/(grid-1));
        const int y=marginY+int(int64_t(h-1-2*marginY)*row/(grid-1));
        const auto shift=LocalRegistration(referenceDetail,x,y,size,radius,coupled).match(movingDetail,initial);
        if(shift.confidence>=.90f&&std::max(std::abs(shift.x),std::abs(shift.y))<radius)
            patches.push_back({x-.5-cx,y-.5-cy,double(initial.x)+shift.x,double(initial.y)+shift.y});
    }
    auto fit=fitScale(patches);
    if(!fit)return fallback;
    std::vector<double> errors;
    errors.reserve(patches.size());
    for(const auto& patch:patches)errors.push_back(residual(patch,*fit));
    const double center=median(errors);
    for(auto& error:errors)error=std::abs(error-center);
    const double limit=center+std::max(.05,4*median(std::move(errors)));
    std::erase_if(patches,[&](const auto& patch){return residual(patch,*fit)>limit;});
    fit=fitScale(patches);
    if(!fit)return fallback;

    double squaredError=0;
    for(const auto& patch:patches){
        const double error=residual(patch,*fit);
        squaredError+=error*error;
    }
    // Accept a measurable isotropic scale only when both axes support it.
    const double noise=std::max(.025,std::sqrt(squaredError/(2*patches.size()-3)));
    const double significance=3*noise/std::sqrt(fit->xx+fit->yy);
    const double axisDifference=std::abs(fit->xd/fit->xx-fit->yd/fit->yy);
    const double axisUncertainty=3*noise*std::sqrt(1/fit->xx+1/fit->yy);
    if(!(std::abs(fit->slope)>significance&&std::abs(fit->slope)<=maxScaleError&&axisDifference<=axisUncertainty))
        return fallback;
    return {{float(fit->dx),float(fit->dy),initial.confidence},float(1+fit->slope)};
}

std::array<ChannelAlignment,3> estimateCfaAlignment(const Image& raw,int color,Rect roi,bool coupled,
                                                     const std::atomic<bool>* cancel){
    std::array<ChannelAlignment,3> result{};
    if(raw.c!=1||!isBayerColor(color)||std::min(raw.w,raw.h)<64)return result;

    // Measure geometry on the four independent CFA lattices. A plane pixel
    // is two input pixels apart, and each lattice has a different origin.
    const int w=raw.w/2,h=raw.h/2;
    std::array<Image,4> planes;
    std::array<int,3> sites{};
    std::array<int,2> greens{};
    int greenCount=0;
    for(int site=0;site<4;++site){
        const int px=site%2,py=site/2;
        const int channel=bayerChannel(color,px+roi.x,py+roi.y);
        if(channel==1)greens[greenCount++]=site;else sites[channel]=site;
        auto& plane=planes[site];
        plane=Image(w,h);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x)plane.at(x,y)=raw.at(2*x+px,2*y+py);
    }

    const float cx=(raw.w-1)*.5f,cy=(raw.h-1)*.5f;
    const auto inputCoordinates=[&](ChannelAlignment a,int green,int site){
        const float scale=a.scale;
        a.shift.x=2*a.shift.x+site%2-scale*(green%2)+(1-scale)*(w-1-cx);
        a.shift.y=2*a.shift.y+site/2-scale*(green/2)+(1-scale)*(h-1-cy);
        return a;
    };
    std::array<std::array<ChannelAlignment,2>,3> translations{},fitted{};
    std::array<bool,3> usable{true,false,true};
    for(int g=0;g<2;++g){
        const auto& reference=planes[greens[g]];
        const GlobalRegistration matcher(reference,512,{},coupled);
        for(int channel:{0,2}){
            if(cancel&&cancel->load())throw std::runtime_error("Cancelled");
            if(!usable[channel])continue;
            const int site=sites[channel];
            const auto& moving=planes[site];
            const Shift shift=matcher.match(moving);
            translations[channel][g]=inputCoordinates(ChannelAlignment{shift},greens[g],site);
            const auto& initial=translations[channel][g].shift;
            if(!(std::hypot(initial.x,initial.y)<12.f&&blurredMatch(reference,moving,shift,3)>=.85)){
                usable[channel]=false;
                continue;
            }
            fitted[channel][g]=inputCoordinates(refineChannelAlignment(reference,moving,shift,coupled),greens[g],site);
        }
    }

    const float radius=std::hypot(cx,cy);
    const auto agrees=[&](ChannelAlignment a,ChannelAlignment b){
        // Require agreement throughout the ROI, including any scale difference.
        return std::hypot(a.shift.x-b.shift.x,a.shift.y-b.shift.y)+radius*std::abs(a.scale-b.scale)<=.45f;
    };
    for(int channel:{0,2}){
        if(!usable[channel])continue;
        auto [a,b]=fitted[channel];
        if(a.scale==1.f||b.scale==1.f||!agrees(a,b)){
            a=translations[channel][0];b=translations[channel][1];
            if(!agrees(a,b))continue;
        }
        const Shift shift{(a.shift.x+b.shift.x)*.5f,(a.shift.y+b.shift.y)*.5f};
        const float scale=(a.scale+b.scale)*.5f;
        if(std::hypot(shift.x,shift.y)<12.f&&(scale!=1.f||std::hypot(shift.x,shift.y)>=.05f))
            result[channel]={shift,scale};
    }
    return result;
}
}
