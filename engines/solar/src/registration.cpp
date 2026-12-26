#include "registration.hpp"
#include <numbers>

namespace solar {
namespace {
// A common disk scale makes the comparison insensitive to pointing and crop.
// Reject the limb and background, band-pass the texture, and bound the
// influence of an individual flare. A linear brightness ramp cancels out.
Image diskDetail(const Image& image,Disk disk){
    if(!disk.valid||disk.r<32||image.empty())return {};
    constexpr int half=48,pad=6,n=2*(half+pad)+1;
    const double step=disk.r/56;
    Image sums(n+1,n+1);
    for(int y=0;y<n;++y){
        double line=0;
        for(int x=0;x<n;++x){
            const double cx=disk.x+(x-half-pad)*step,cy=disk.y+(y-half-pad)*step;
            double v=0;
            for(int j=-1;j<=1;++j)for(int i=-1;i<=1;++i)
                v+=sample(image,cx+i*step/3,cy+j*step/3);
            line+=v/9;
            sums.at(x+1,y+1)=float(line+sums.at(x+1,y));
        }
    }
    Image detail(half*2+1,half*2+1);
    double energy=0,level=0;int count=0;
    for(int y=-half;y<=half;++y)for(int x=-half;x<=half;++x){
        if(x*x+y*y>half*half)continue;
        auto mean=[&](int r){
            int l=x+half+pad-r,t=y+half+pad-r,w=r*2+1;
            return (sums.at(l+w,t+w)+sums.at(l,t)-sums.at(l+w,t)-sums.at(l,t+w))/(w*w);
        };
        const double low=mean(5),v=mean(1)-low;
        detail.at(x+half,y+half)=float(v);
        level+=low;energy+=v*v;++count;
    }
    const auto rms=std::sqrt(energy/count);
    if(!std::isfinite(rms)||rms<std::max(1.e-7,.002*level/count))return {};
    for(auto& v:detail.p)v=float(std::clamp(v/rms,-3.,3.));
    return detail;
}

// Test both hypotheses with the same small translation tolerance. Prefer
// continuity if both correlations are poor or the disk is nearly symmetric.
std::pair<double,double> diskCorrelations(const Image& previous,const Image& current){
    double same=-1,opposite=-1;
    for(int dy=-2;dy<=2;++dy)for(int dx=-2;dx<=2;++dx){
        double aa=0,bb=0,ab=0,rev=0;
        for(int y=2;y<current.h-2;++y)for(int x=2;x<current.w-2;++x){
            const double a=previous.at(x,y),b=current.at(x+dx,y+dy);
            aa+=a*a;bb+=b*b;ab+=a*b;
            rev+=previous.at(previous.w-1-x,previous.h-1-y)*b;
        }
        const auto denom=std::max(1e-10,std::sqrt(aa*bb));
        same=std::max(same,ab/denom);opposite=std::max(opposite,rev/denom);
    }
    return {same,opposite};
}

// A patch covers a small part of the disk. Sample in limb-relative
// coordinates so that changes of scale do not appear as translations.
std::vector<Image> patches(const Image& image,Disk disk,double radius){
    const double step=std::clamp(radius/460.,1.,3.)*disk.r/radius;
    const int half=std::clamp(int(radius*.16),8,28);
    std::vector<Image> result;
    result.reserve(9);
    for(int j=-1;j<=1;++j)for(int i=-1;i<=1;++i){
        const double cx=disk.x+i*.43*disk.r,cy=disk.y+j*.43*disk.r;
        const double margin=(half+3)*step;
        if(cx<margin||cy<margin||cx+margin>image.w-1||cy+margin>image.h-1){
            result.emplace_back();continue;
        }
        Image raw(2*half+7,2*half+7),detail(2*half+1,2*half+1);
        for(int y=0;y<raw.h;++y)for(int x=0;x<raw.w;++x)
            raw.at(x,y)=sample(image,cx+(x-half-3)*step,cy+(y-half-3)*step);
        // Remove local gradients and attenuate single-pixel noise.
        for(int y=3;y<raw.h-3;++y)for(int x=3;x<raw.w-3;++x)
            detail.at(x-3,y-3)=.5f*raw.at(x,y)+.125f*(raw.at(x-1,y)+raw.at(x+1,y)+raw.at(x,y-1)+raw.at(x,y+1))
                -.25f*(raw.at(x-3,y)+raw.at(x+3,y)+raw.at(x,y-3)+raw.at(x,y+3));
        result.push_back(std::move(detail));
    }
    return result;
}

template<int m=3> Shift correlate(const Image& a,const Image& b){
    if(a.empty()||b.empty())return {};
    const double count=(a.w-2*m)*(a.h-2*m);
    double peak=-1,score[2*m+1][2*m+1]{};
    int px=0,py=0;
    for(int dy=-m;dy<=m;++dy)for(int dx=-m;dx<=m;++dx){
        double aa=0,ab=0,bb=0,sa=0,sb=0;
        for(int y=m;y<a.h-m;++y)for(int x=m;x<a.w-m;++x){
            const double u=a.at(x,y),v=b.at(x+dx,y+dy);
            sa+=u;sb+=v;aa+=u*u;ab+=u*v;bb+=v*v;
        }
        aa-=sa*sa/count;bb-=sb*sb/count;
        const double v=aa>1e-10&&bb>1e-10?(ab-sa*sb/count)/std::sqrt(aa*bb):0;
        score[m+dy][m+dx]=v;
        if(v>peak){peak=v;px=m+dx;py=m+dy;}
    }
    if(peak<.45||px==0||py==0||px==2*m||py==2*m)return {};
    auto sub=[&](double left,double right){
        return .5*(right-left)/std::max(1e-9,2*peak-left-right);
    };
    return {px-m+sub(score[py][px-1],score[py][px+1]),
            py-m+sub(score[py-1][px],score[py+1][px]),peak};
}

Shift consensus(const std::vector<Image>& a,const std::vector<Image>& b,double radius){
    std::vector<Shift> votes;
    for(size_t i=0;i<a.size();++i){
        auto v=correlate(a[i],b[i]);
        if(v.confidence>0)votes.push_back(v);
    }
    if(votes.size()<3)return {};
    auto median=[&](auto axis){
        std::sort(votes.begin(),votes.end(),[&](auto x,auto y){return axis(x)<axis(y);});
        return .5*(axis(votes[(votes.size()-1)/2])+axis(votes[votes.size()/2]));
    };
    const double x=median([](Shift v){return v.x;}),y=median([](Shift v){return v.y;});
    double sx=0,sy=0,w=0;size_t good=0;
    for(const auto& v:votes)if(std::hypot(x-v.x,y-v.y)<.85){
        sx+=v.confidence*v.x;sy+=v.confidence*v.y;w+=v.confidence;++good;
    }
    if(good<3||good*2<=votes.size())return {};
    const double scale=std::clamp(radius/460.,1.,3.);
    return {sx*scale/w,sy*scale/w,w/good};
}
}

Shift textureShift(const Image& reference,const Image& source){
    if(reference.w!=source.w||reference.h!=source.h)return {};
    const auto coarse=phaseShift(reference,source);
    const double r=.45*std::min(reference.w,reference.h);
    if(r<16||std::hypot(coarse.x,coarse.y)>.66*r)return {};
    const Disk area{(reference.w-1)*.5,(reference.h-1)*.5,r,true};
    Disk moved=area;moved.x+=coarse.x;moved.y+=coarse.y;
    const auto fine=consensus(patches(reference,area,r),patches(source,moved,r),r);
    if(fine.confidence>0){
        // On a near-native FFT the whole field is more stable than a few
        // small patches affected by seeing. Refine more on downsampled data.
        const double weight=std::clamp(std::max(reference.w,reference.h)/512.-1.,.15,1.);
        return {coarse.x+weight*fine.x,coarse.y+weight*fine.y,fine.confidence};
    }
    return coarse.confidence>.06?coarse:Shift{};
}

MeridianTracker::Match MeridianTracker::observe(const Image& image,Disk disk){
    auto current=diskDetail(image,disk);
    if(current.empty())return {rotated_,false,0,0,false};
    if(previous_.empty()){
        previous_=std::move(current);
        return {rotated_,false,0,0,true};
    }
    const auto [same,opposite]=diskCorrelations(previous_,current);
    const bool change=opposite>.38&&opposite>same+.20;
    if(change)rotated_=!rotated_;
    const bool accepted=change||same>.38;
    if(accepted)previous_=std::move(current);
    return {rotated_,change,same,opposite,accepted};
}

MeridianRoll meridianRoll(const Image& before,Disk a,const Image& after,Disk b){
    if(!a.valid||!b.valid||std::min(a.r,b.r)<96)return {};
    // Work on a common disk scale only at a confirmed transition. The
    // reversed sampling of the later frame accounts for the nominal 180°.
    constexpr int radius=360,search=22,half=21+search;
    auto patch=[](const Image& im,Disk d,double cx,double cy,int sign){
        const double step=sign*d.r/radius;
        Image result(2*half+1,2*half+1);
        for(int y=-half;y<=half;++y)for(int x=-half;x<=half;++x){
            const double u=d.x+(cx+x)*step,v=d.y+(cy+y)*step;
            const double h=step*.25;
            result.at(x+half,y+half)=.25f*(sample(im,u-h,v-h)+sample(im,u+h,v-h)
                                        +sample(im,u-h,v+h)+sample(im,u+h,v+h));
        }
        return result;
    };
    auto displacement=[&](double x,double y){
        return correlate<search>(patch(before,a,x,y,1),patch(after,b,x,y,-1));
    };
    // Opposite patches at the same projected radius share the bulk drift
    // from solar rotation. Subtract their motions before measuring roll.
    struct Vote {double angle;int axis;};
    std::vector<Vote> votes;
    constexpr int axes=12;
    for(int i=0;i<axes;++i){
        double phi=i*std::numbers::pi/axes;
        for(double r:{.50,.67,.80}){
            double x=r*radius*std::cos(phi),y=r*radius*std::sin(phi);
            auto p=displacement(x,y);
            if(!p.confidence)continue;
            auto q=displacement(-x,-y);
            if(!q.confidence)continue;
            const double u=x+.5*(p.x-q.x),v=y+.5*(p.y-q.y);
            if(std::abs(std::hypot(u,v)-r*radius)>2.)continue;
            double theta=std::atan2(y*u-x*v,x*u+y*v)*180/std::numbers::pi;
            if(std::abs(theta)<=3.)votes.push_back({theta,i});
        }
    }
    if(votes.size()<6)return {};
    std::sort(votes.begin(),votes.end(),[](auto p,auto q){return p.angle<q.angle;});
    const double mid=.5*(votes[(votes.size()-1)/2].angle+votes[votes.size()/2].angle);
    double sum=0;int count=0;
    std::bitset<axes> directions;
    for(auto v:votes)if(std::abs(v.angle-mid)<.16){
        sum+=v.angle;++count;directions.set(v.axis);
    }
    if(count<6||directions.count()<4||count*2<=int(votes.size()))return {};
    const double degrees=sum/count;
    return {std::abs(degrees)<.03?0.:degrees,count};
}

void AdjacentDiskTracker::observe(size_t index,const Image& source,Disk disk,bool breakBefore){
    if(!disk.valid||radius_<24||disk.r<16)return;
    auto current=patches(source,disk,radius_);
    Shift delta;
    if(!breakBefore&&!segments_.empty()&&segments_.back().start+segments_.back().x.size()==index)
        delta=consensus(previous_,current,radius_);
    previous_=std::move(current);
    if(delta.confidence==0){
        segments_.push_back({index,{0},{0}});
        return;
    }
    auto& segment=segments_.back();
    segment.x.push_back(segment.x.back()+delta.x);
    segment.y.push_back(segment.y.back()+delta.y);
}

std::vector<Shift> AdjacentDiskTracker::corrections(size_t count,size_t anchor,int window) const{
    std::vector<Shift> result(count);
    // Remove fast residuals only. A steady drift (e.g. solar rotation)
    // must survive even at the ends of a sequence or next to a gap.
    const int half=std::clamp(window/2,1,250);
    const double cap=std::clamp(radius_*.001,.25,.8);
    for(const auto& s:segments_){
        const auto n=s.x.size();
        if(n<3||s.start+n>count)continue;
        for(size_t i=0;i<n;++i){
            double xx=0,x=0,w=0,u=0,v=0,ux=0,vx=0;
            for(int j=std::max(0,int(i)-half);j<=std::min(int(n)-1,int(i)+half);++j){
                const double t=j-double(i),weight=std::exp(-3*t*t/(half*half));
                xx+=weight*t*t;x+=weight*t;w+=weight;
                u+=weight*s.x[j];v+=weight*s.y[j];ux+=weight*t*s.x[j];vx+=weight*t*s.y[j];
            }
            const double det=w*xx-x*x;
            if(det>1e-9)result[s.start+i]={(u*xx-ux*x)/det-s.x[i],(v*xx-vx*x)/det-s.y[i],1};
        }
        Shift offset;
        if(anchor>=s.start&&anchor<s.start+n)offset=result[anchor];
        // If most offsets would saturate, the residual is not small
        // jitter. Do not bias the entire segment towards a poor anchor.
        size_t clipped=0;
        for(size_t i=0;i<n;++i){
            auto& d=result[s.start+i];d.x-=offset.x;d.y-=offset.y;
            const double scale=cap/std::max(cap,std::hypot(d.x,d.y));
            if(scale<1)++clipped;
            d.x*=scale;d.y*=scale;
        }
        if(clipped*2>n)std::fill_n(result.begin()+s.start,n,Shift{});
    }
    return result;
}
}
