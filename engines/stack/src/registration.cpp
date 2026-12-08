#include "core.h"
#include <limits>
#include <array>
#include <climits>
#include <fstream>
#include <sstream>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define SMS_REGISTRATION_SSE2
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define SMS_REGISTRATION_NEON
#endif
namespace sms {
namespace {
// Match the same four double-precision accumulators and reduction order on
// each architecture. Remainders from each row always accumulate in lane 0.
struct PatchDotProduct {
#if defined(SMS_REGISTRATION_SSE2)
    __m128d low=_mm_setzero_pd(),high=_mm_setzero_pd();

    void addFour(const float* reference,const float* moving,int step){
        const __m128 a=_mm_loadu_ps(reference);
        // Explicit gathers avoid reading past clipped or odd-width patches.
        const __m128 b=step==1?_mm_loadu_ps(moving):_mm_set_ps(moving[6],moving[4],moving[2],moving[0]);
        low=_mm_add_pd(low,_mm_mul_pd(_mm_cvtps_pd(a),_mm_cvtps_pd(b)));
        high=_mm_add_pd(high,_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a,a)),_mm_cvtps_pd(_mm_movehl_ps(b,b))));
    }
    void addOne(float reference,float moving){
        low=_mm_add_sd(low,_mm_set_sd(double(reference)*moving));
    }
    double sum() const {
        double l[2],h[2];_mm_storeu_pd(l,low);_mm_storeu_pd(h,high);
        return (l[0]+l[1])+(h[0]+h[1]);
    }
#elif defined(SMS_REGISTRATION_NEON)
    float64x2_t low=vdupq_n_f64(0),high=vdupq_n_f64(0);

    void addFour(const float* reference,const float* moving,int step){
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        const float32x4_t a=vld1q_f32(reference);
        const float32x4_t b=step==1?vld1q_f32(moving):float32x4_t{moving[0],moving[2],moving[4],moving[6]};
        low=vaddq_f64(low,vmulq_f64(vcvt_f64_f32(vget_low_f32(a)),vcvt_f64_f32(vget_low_f32(b))));
        high=vaddq_f64(high,vmulq_f64(vcvt_high_f64_f32(a),vcvt_high_f64_f32(b)));
    }
    void addOne(float reference,float moving){
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        low=vsetq_lane_f64(vgetq_lane_f64(low,0)+double(reference)*moving,low,0);
    }
    double sum() const {
        return (vgetq_lane_f64(low,0)+vgetq_lane_f64(low,1))+(vgetq_lane_f64(high,0)+vgetq_lane_f64(high,1));
    }
#else
    std::array<double,4> lanes{};

    void addFour(const float* reference,const float* moving,int step){
        for(int lane=0;lane<4;++lane){
            const double product=double(reference[lane])*moving[lane*step];
            lanes[lane]+=product;
        }
    }
    void addOne(float reference,float moving){
        const double product=double(reference)*moving;
        lanes[0]+=product;
    }
    double sum() const {
        return (lanes[0]+lanes[1])+(lanes[2]+lanes[3]);
    }
#endif
};
}
static float parabola(float a,float b,float c){
    float curvature=2*b-a-c;
    return curvature>1e-8f?std::clamp(.5f*(c-a)/curvature,-.75f,.75f):0;
}
struct LocalRegistration::Impl {
    int w,h,radius,step,x0,x1,y0,y1,n=0;bool coupled,exhaustive;
    std::vector<float> centered;
    double variance=0,centeredSum=0;
    Impl(const Image& ref,int cx,int cy,int size,int r,bool coupled,bool exhaustive):
        w(ref.w),h(ref.h),radius(r),step(size>=48?2:1),coupled(coupled),exhaustive(exhaustive){
        if(ref.c!=1||size<4||r<1||r>48)throw std::runtime_error("Local registration expects a grayscale image and valid search window");
        int half=size/2;
        // Clip the patch, retaining the requested AP centre instead of moving it.
        x0=std::max(r,cx-half);x1=std::min(w-r,cx+half);
        y0=std::max(r,cy-half);y1=std::min(h-r,cy+half);
        double sum=0;
        for(int y=y0;y<y1;y+=step)for(int x=x0;x<x1;x+=step){float v=ref.at(x,y);centered.push_back(v);sum+=v;}
        n=int(centered.size());if(n<16)return;
        float avg=float(sum/n);
        for(float& v:centered){v-=avg;centeredSum+=v;variance+=double(v)*v;}
        variance-=centeredSum*centeredSum/n;
    }
};
LocalRegistration::LocalRegistration(const Image& ref,int cx,int cy,int size,int radius,bool coupled,bool exhaustive)
    :data(std::make_shared<Impl>(ref,cx,cy,size,radius,coupled,exhaustive)){}
Shift LocalRegistration::match(const Image& moving,Shift initial) const {
    const auto& p=*data;
    if(moving.c!=1||moving.w!=p.w||moving.h!=p.h)throw std::runtime_error("Local registration dimensions differ");
    if(p.n<16||p.variance/p.n<1e-12)return {0,0,0};
    Image region;
    const float* base=moving.p.data();int stride=moving.w,ox=0,oy=0;
    if(initial.x!=0||initial.y!=0){
        ox=p.x0-p.radius;oy=p.y0-p.radius;
        region=Image(p.x1-p.x0+2*p.radius,p.y1-p.y0+2*p.radius);
        for(int y=0;y<region.h;++y)for(int x=0;x<region.w;++x)
            region.at(x,y)=moving.sample(x+ox+initial.x,y+oy+initial.y);
        base=region.p.data();stride=region.w;
    }
    int side=p.radius*2+1;
    // Checkerboard integral statistics follow the patch sampling stride. Each
    // moving pixel is visited once; candidate windows get mean/variance in O(1).
    struct Stats {int stride=0;std::vector<double> sum,square;};thread_local std::array<Stats,4> stats;
    int rw=p.x1-p.x0+2*p.radius,rh=p.y1-p.y0+2*p.radius,rx=p.x0-p.radius-ox,ry=p.y0-p.radius-oy;
    for(int py=0;py<p.step;++py)for(int px=0;px<p.step;++px){int w=(rw-px+p.step-1)/p.step,h=(rh-py+p.step-1)/p.step;auto& integral=stats[size_t(py)*p.step+px];integral.stride=w+1;size_t cells=size_t(w+1)*(h+1);integral.sum.resize(cells);integral.square.resize(cells);std::fill_n(integral.sum.begin(),w+1,0.);std::fill_n(integral.square.begin(),w+1,0.);
        for(int y=0;y<h;++y){double sum=0,square=0;size_t first=size_t(y+1)*(w+1);integral.sum[first]=integral.square[first]=0;const float* row=base+size_t(ry+py+y*p.step)*stride+rx+px;
            for(int x=0;x<w;++x){double v=row[x*p.step];sum+=v;square+=v*v;size_t k=size_t(y+1)*(w+1)+x+1;integral.sum[k]=integral.sum[k-(w+1)]+sum;integral.square[k]=integral.square[k-(w+1)]+square;}}
    }
    std::vector<float> cached(size_t(side)*side,std::numeric_limits<float>::quiet_NaN());
    auto score=[&](int dx,int dy){
        float& cachedScore=cached[size_t(dy+p.radius)*side+dx+p.radius];
        if(!std::isnan(cachedScore))return cachedScore;
        int sx=dx+p.radius,sy=dy+p.radius;auto& stat=stats[size_t(sy%p.step)*p.step+sx%p.step];int left=sx/p.step,top=sy/p.step,nx=(p.x1-p.x0+p.step-1)/p.step,ny=(p.y1-p.y0+p.step-1)/p.step;
        auto rectangle=[&](const std::vector<double>& v){size_t a=size_t(top)*stat.stride+left,b=a+nx,c=a+size_t(ny)*stat.stride,d=c+nx;return v[d]-v[b]-v[c]+v[a];};
        double sb=rectangle(stat.sum),sbb=rectangle(stat.square);int i=0;
        PatchDotProduct dot;
        for(int y=p.y0;y<p.y1;y+=p.step){
            const float* row=base+size_t(y+dy-oy)*stride+p.x0+dx-ox;
            const float* ref=p.centered.data()+i;int x=0;
            for(;x+3<nx;x+=4)dot.addFour(ref+x,row+x*p.step,p.step);
            for(;x<nx;++x)dot.addOne(ref[x],row[x*p.step]);
            i+=nx;
        }
        double vb=sbb-sb*sb/p.n;
        cachedScore=vb>1e-16?float((dot.sum()-p.centeredSum*sb/p.n)/std::sqrt(p.variance*vb)):0;
        return cachedScore;
    };
    // Equal peaks prefer the smallest displacement, protecting featureless patches.
    int bx=0,by=0;float best=score(0,0);
    auto consider=[&](int dx,int dy){float q=score(dx,dy);
        if(q>best+1e-7f||(q>=best-1e-7f&&dx*dx+dy*dy<bx*bx+by*by)){best=q;bx=dx;by=dy;}};
    int coarse=p.radius>=6&&!p.exhaustive?3:1;
    for(int dy=-p.radius;dy<=p.radius;dy+=coarse)for(int dx=-p.radius;dx<=p.radius;dx+=coarse)consider(dx,dy);
    int px=bx,py=by;
    for(int dy=std::max(-p.radius,py-coarse);dy<=std::min(p.radius,py+coarse);++dy)
        for(int dx=std::max(-p.radius,px-coarse);dx<=std::min(p.radius,px+coarse);++dx)consider(dx,dy);
    float dx=float(bx),dy=float(by);
    // An exact match has no subpixel residual. Asymmetric neighbour scores can
    // otherwise move even a frame matched to itself and blur a single-frame stack.
    if(best<.9999999f){
        if(std::abs(bx)<p.radius)dx+=parabola(score(bx-1,by),best,score(bx+1,by));
        if(std::abs(by)<p.radius)dy+=parabola(score(bx,by-1),best,score(bx,by+1));
        if(p.coupled&&std::abs(bx)<p.radius&&std::abs(by)<p.radius){
            double gx=.5*(score(bx+1,by)-score(bx-1,by)),gy=.5*(score(bx,by+1)-score(bx,by-1));
            double xx=score(bx+1,by)+score(bx-1,by)-2*best,yy=score(bx,by+1)+score(bx,by-1)-2*best;
            double xy=.25*(score(bx+1,by+1)-score(bx+1,by-1)-score(bx-1,by+1)+score(bx-1,by-1)),det=xx*yy-xy*xy;
            if(xx< -1e-8&&yy< -1e-8&&det>std::max(1e-16,xx*yy*1e-4)){double ux=(xy*gy-yy*gx)/det,uy=(xy*gx-xx*gy)/det;
                if(std::abs(ux)<=.75&&std::abs(uy)<=.75){dx=float(bx+ux);dy=float(by+uy);}}
            // One photometrically normalized Gauss-Newton correction. Project
            // gradients off reference intensity and DC, fitting gain/offset
            // without mistaking exposure changes for geometric displacement.
            struct Fine {double q=0,hxx=0,hyy=0,hxy=0,gx=0,gy=0;};
            auto fine=[&](float sx,float sy){int ix=int(std::floor(sx)),iy=int(std::floor(sy));float fx=sx-ix,fy=sy-iy;double sb=0,sbb=0,ab=0,gx=0,gy=0,agx=0,agy=0,bgx=0,bgy=0,xx=0,yy=0,xy=0;int k=0;
                for(int y=p.y0;y<p.y1;y+=p.step)for(int x=p.x0;x<p.x1;x+=p.step){const float* row=base+size_t(y+iy-oy)*stride+x+ix-ox;float a0=row[0],a1=row[1],b0=row[stride],b1=row[stride+1];double b=(1-fy)*((1-fx)*a0+fx*a1)+fy*((1-fx)*b0+fx*b1),u=(1-fy)*(a1-a0)+fy*(b1-b0),v=(1-fx)*(b0-a0)+fx*(b1-a1),a=p.centered[k++]-p.centeredSum/p.n;sb+=b;sbb+=b*b;ab+=a*b;gx+=u;gy+=v;agx+=a*u;agy+=a*v;bgx+=b*u;bgy+=b*v;xx+=u*u;yy+=v*v;xy+=u*v;}
                double inv=1./p.n,gain=ab/p.variance;Fine f;f.q=ab/std::sqrt(std::max(1e-24,p.variance*(sbb-sb*sb*inv)));f.hxx=xx-gx*gx*inv-agx*agx/p.variance;f.hyy=yy-gy*gy*inv-agy*agy/p.variance;f.hxy=xy-gx*gy*inv-agx*agy/p.variance;f.gx=bgx-gx*sb*inv-gain*agx;f.gy=bgy-gy*sb*inv-gain*agy;return f;};
            auto f=fine(dx,dy);double determinant=f.hxx*f.hyy-f.hxy*f.hxy;
            if(f.hxx>1e-12&&f.hyy>1e-12&&determinant>std::max(1e-20,f.hxx*f.hyy*1e-4)){double ux=(f.hxy*f.gy-f.hyy*f.gx)/determinant,uy=(f.hxy*f.gx-f.hxx*f.gy)/determinant;float nx=dx+float(ux),ny=dy+float(uy);
                if(std::abs(ux)<.5&&std::abs(uy)<.5&&std::abs(nx)<p.radius&&std::abs(ny)<p.radius&&fine(nx,ny).q>f.q+1e-7){dx=nx;dy=ny;}}
        }
    }
    return {dx,dy,std::clamp(best,0.f,1.f)};
}
Shift localRegister(const Image& ref,const Image& mov,int cx,int cy,int size,int radius){
    return LocalRegistration(ref,cx,cy,size,radius).match(mov);
}
struct GlobalRegistration::Impl {
    Image small;
    std::vector<Complex> referenceSpectrum;
    std::unique_ptr<LocalRegistration> smallPatch,fullPatch;
    int fw,fh,width,height;Rect domain;
    static std::unique_ptr<LocalRegistration> patch(const Image& ref,Rect anchor,bool coupled){
        constexpr int radius=4;int size=std::min({128,ref.w-2*radius-4,ref.h-2*radius-4});
        if(anchor.w)return std::make_unique<LocalRegistration>(ref,anchor.x+anchor.w/2,anchor.y+anchor.h/2,std::min({128,anchor.w,anchor.h}),radius,coupled);
        if(size<12)return {};
        int bx=ref.w/2,by=ref.h/2;double best=-1;
        for(int gy=1;gy<=3;++gy)for(int gx=1;gx<=3;++gx){
            int x=std::clamp(ref.w*gx/4,size/2+radius+1,ref.w-size/2-radius-1);
            int y=std::clamp(ref.h*gy/4,size/2+radius+1,ref.h-size/2-radius-1);
            double q=quality(crop(ref,{x-size/2,y-size/2,size,size}),1);
            if(q>best){best=q;bx=x;by=y;}
        }
        return std::make_unique<LocalRegistration>(ref,bx,by,size,radius,coupled);
    }
    Impl(const Image& ref,int maxSize,Rect anchor,bool coupled):width(ref.w),height(ref.h),domain(anchor.w?anchor:Rect{0,0,ref.w,ref.h}){
        if(ref.empty()||maxSize<8)throw std::runtime_error("Invalid registration reference");
        Image converted;const Image& full=ref.c==1?ref:(converted=gray(ref));
        float scale=std::min(1.f,float(maxSize)/std::max(domain.w,domain.h));
        Image cropped;const Image& view=domain.x==0&&domain.y==0&&domain.w==full.w&&domain.h==full.h?full:(cropped=crop(full,domain));
        small=resize(view,std::max(8,int(domain.w*scale)),std::max(8,int(domain.h*scale)));
        fw=nextPow2(small.w);fh=nextPow2(small.h);
        referenceSpectrum=spectrum(small,fw,fh,true);smallPatch=patch(small,{},coupled);
        if(anchor.w||full.w!=small.w||full.h!=small.h)fullPatch=patch(full,anchor,coupled);
    }
};
GlobalRegistration::GlobalRegistration(const Image& ref,int maxSize,Rect anchor,bool coupled):data(std::make_shared<Impl>(ref,maxSize,anchor,coupled)){}
Shift GlobalRegistration::match(const Image& moving) const {
    const auto& d=*data;
    if(moving.w!=d.width||moving.h!=d.height)throw std::runtime_error("Registration dimensions differ");
    Image converted,cropped;const Image& g=moving.c==1?moving:(converted=gray(moving));const Image& view=d.domain.x==0&&d.domain.y==0&&d.domain.w==g.w&&d.domain.h==g.h?g:(cropped=crop(g,d.domain));Image small=resize(view,d.small.w,d.small.h);
    auto cross=spectrum(small,d.fw,d.fh,true);float peakPower=0;
    for(size_t i=0;i<cross.size();++i)peakPower=std::max(peakPower,std::abs(d.referenceSpectrum[i])*std::abs(cross[i]));
    for(size_t i=0;i<cross.size();++i){Complex v=std::conj(d.referenceSpectrum[i])*cross[i];float mag=std::abs(v);cross[i]=mag>1e-10f?v/std::sqrt(mag+peakPower*.0001f):Complex{};}
    fft2(cross,d.fw,d.fh,true);int bx=0,by=0;float best=-1;double sum=0;
    for(int y=0;y<d.fh;++y)for(int x=0;x<d.fw;++x){float v=cross[size_t(y)*d.fw+x].real();sum+=v*v;if(v>best){best=v;bx=x;by=y;}}
    auto val=[&](int x,int y){return cross[size_t((y+d.fh)%d.fh)*d.fw+(x+d.fw)%d.fw].real();};
    Shift result{float(bx>d.fw/2?bx-d.fw:bx)+parabola(val(bx-1,by),best,val(bx+1,by)),
                 float(by>d.fh/2?by-d.fh:by)+parabola(val(bx,by-1),best,val(bx,by+1)),
                 float(best/std::sqrt(sum/(d.fw*d.fh)+1e-15))};
    if(d.smallPatch){auto s=d.smallPatch->match(small,result);if(s.confidence>.3f){result.x+=s.x;result.y+=s.y;}}
    result.x*=float(d.domain.w)/d.small.w;result.y*=float(d.domain.h)/d.small.h;
    if(d.fullPatch){auto s=d.fullPatch->match(g,result);if(s.confidence>.3f){result.x+=s.x;result.y+=s.y;}}
    return result;
}
Shift phaseCorrelate(const Image& ref,const Image& mov,int maxSize){return GlobalRegistration(ref,maxSize).match(mov);}
Shift centroidShift(const Image& ref,const Image& mov,float fraction){
    auto center=[fraction](const Image& im){Image a=gray(im);float lo=*std::min_element(a.p.begin(),a.p.end()),hi=*std::max_element(a.p.begin(),a.p.end());float threshold=lo+fraction*(hi-lo);double sx=0,sy=0,s=0;
        for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x){double v=std::max(0.f,a.at(x,y)-threshold);s+=v;sx+=x*v;sy+=y*v;}return Shift{float(sx/std::max(s,1e-10)),float(sy/std::max(s,1e-10)),1};};
    Shift a=center(ref),b=center(mov);return {b.x-a.x,b.y-a.y,1};
}
static std::vector<int> apCenters(int extent, int radius, int spacing, bool includeEdges){
    std::vector<int> centers;
    const int margin = radius + 1;
    for (int pos = margin; pos < extent - margin; pos += spacing) centers.push_back(pos);
    if (!includeEdges) return centers;
    if (centers.empty()) return {extent / 2};

    // Retain the interior grid and extend it at both ends. The outer patches
    // overlap the image substantially while covering the strips at the border.
    const int inset = std::max(1, radius / 2);
    if (centers.front() - inset >= spacing / 3) centers.insert(centers.begin(), inset);
    const int last = extent - 1 - inset;
    if (last - centers.back() >= spacing / 3) centers.push_back(last);
    return centers;
}
std::vector<AP> readAPs(const fs::path& path){
    std::ifstream input(path);
    if(!input)throw std::runtime_error("Cannot read AP list");
    std::vector<AP> points;
    std::string line;
    while(std::getline(input,line)){
        if(line.starts_with("\xef\xbb\xbf"))line.erase(0,3);
        if(line.empty()||line[0]=='#')continue;
        std::istringstream row(line);
        std::array<int,3> fields{};
        std::string token;
        for(auto& field:fields){
            if(!std::getline(row,token,','))throw std::runtime_error("AP CSV requires x,y,size");
            size_t end=0;
            const float value=std::stof(token,&end);
            if(end!=token.size()||!std::isfinite(value)||double(value)<INT_MIN||double(value)>INT_MAX)
                throw std::runtime_error("Invalid AP coordinate or size");
            field=int(value);
        }
        if(std::getline(row,token,','))throw std::runtime_error("AP CSV requires x,y,size");
        points.push_back({fields[0],fields[1],fields[2]});
    }
    return points;
}
std::vector<AP> makeAPs(const Image& im,const Options& opt){
    if(opt.manualAPMode||!opt.manualAPs.empty()){
        for(auto ap:opt.manualAPs){
            if(ap.size<8||ap.size>1024||ap.x<0||ap.x>=im.w||ap.y<0||ap.y>=im.h)
                throw std::runtime_error("Manual AP outside reference");
            int half=ap.size/2;
            if(!opt.apCloseToEdge&&(ap.x<half||ap.y<half||ap.x+half>=im.w||ap.y+half>=im.h))
                throw std::runtime_error("Manual AP crosses the edge; enable edge APs");
        }
        return opt.manualAPs;
    }
    Image grayReference;
    const Image& g = im.c == 1 ? im : (grayReference = gray(im));
    std::vector<AP> out;
    const int maxSize = std::min(g.w, g.h) - 2;
    const int size = std::min(opt.apSize, maxSize);
    if (size < 12) return out;
    const int largeSize = std::min(size * 2, maxSize);
    for (int s : {size, largeSize}) {
        const int radius = s / 2, spacing = std::max(8, radius);
        const auto xs = apCenters(g.w, radius, spacing, opt.apCloseToEdge);
        const auto ys = apCenters(g.h, radius, spacing, opt.apCloseToEdge);
        for (int y : ys) for (int x : xs) {
            if (opt.apMinCenterBrightness > 0) {
                double centerSum = 0;
                int centerSamples = 0;
                for (int yy = std::max(0, y - 1); yy <= std::min(g.h - 1, y + 1); ++yy)
                    for (int xx = std::max(0, x - 1); xx <= std::min(g.w - 1, x + 1); ++xx) {
                        centerSum += g.at(xx, yy);
                        ++centerSamples;
                    }
                if (centerSum / centerSamples < opt.apMinCenterBrightness) continue;
            }
            double sum = 0, squares = 0;
            int samples = 0;
            for (int yy = std::max(0, y - radius); yy < std::min(g.h, y + radius); yy += 3) {
                for (int xx = std::max(0, x - radius); xx < std::min(g.w, x + radius); xx += 3) {
                    const float value = g.at(xx, yy);
                    sum += value;
                    squares += value * value;
                    ++samples;
                }
            }
            const double mean = sum / samples;
            const float contrast = float(std::sqrt(std::max(0., squares / samples - mean * mean)));
            if (mean >= opt.apMinBrightness && contrast >= opt.apMinContrast) out.push_back({x, y, s, contrast});
        }
        if (!opt.multiScale || size == largeSize) break;
    }
    return out;
}
}
