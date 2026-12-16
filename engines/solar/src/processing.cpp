#include "solar.hpp"
#include "fourier.hpp"
#include <ppl.h>
#include <complex>
#include <numeric>
#include <numbers>

namespace solar {
static Image box(const Image& in,int r){
    if(r<1)return in;Image temp(in.w,in.h),out(in.w,in.h);float div=1.f/(2*r+1);
    Concurrency::parallel_for(0,in.h,[&](int y){double sum=0;for(int k=-r;k<=r;++k)sum+=in.at(std::clamp(k,0,in.w-1),y);
        for(int x=0;x<in.w;++x){temp.at(x,y)=float(sum*div);sum+=in.at(std::clamp(x+r+1,0,in.w-1),y)-in.at(std::clamp(x-r,0,in.w-1),y);}});
    Concurrency::parallel_for(0,in.w,[&](int x){double sum=0;for(int k=-r;k<=r;++k)sum+=temp.at(x,std::clamp(k,0,in.h-1));
        for(int y=0;y<in.h;++y){out.at(x,y)=float(sum*div);sum+=temp.at(x,std::clamp(y+r+1,0,in.h-1))-temp.at(x,std::clamp(y-r,0,in.h-1));}});return out;
}
Image blur(const Image& in,double sigma){
    if(sigma<.1)return in;
    if(sigma>6){int ideal=int(std::floor(std::sqrt(4*sigma*sigma+1)));if(ideal%2==0)--ideal;int upper=ideal+2;
        int count=int(std::round((12*sigma*sigma-3*ideal*ideal-12*ideal-9)/(-4.*ideal-4)));count=std::clamp(count,0,3);
        Image out=in;for(int i=0;i<3;++i)out=box(out,((i<count?ideal:upper)-1)/2);return out;
    }
    int radius=std::max(1,int(std::ceil(sigma*3)));std::vector<float> kernel(2*radius+1);double sum=0;
    for(int i=-radius;i<=radius;++i){kernel[i+radius]=float(std::exp(-i*i/(2*sigma*sigma)));sum+=kernel[i+radius];}for(auto& k:kernel)k/=float(sum);
    Image temp(in.w,in.h),out(in.w,in.h);
    Concurrency::parallel_for(0,in.h,[&](int y){for(int x=0;x<in.w;++x){float v=0;for(int k=-radius;k<=radius;++k)v+=in.at(std::clamp(x+k,0,in.w-1),y)*kernel[k+radius];temp.at(x,y)=v;}});
    Concurrency::parallel_for(0,in.h,[&](int y){for(int x=0;x<in.w;++x){float v=0;for(int k=-radius;k<=radius;++k)v+=temp.at(x,std::clamp(y+k,0,in.h-1))*kernel[k+radius];out.at(x,y)=v;}});return out;
}
static double percentile(std::vector<float> values,double p){
    if(values.empty())return 0;size_t i=size_t(std::clamp(p/100.,0.,1.)*(values.size()-1));std::nth_element(values.begin(),values.begin()+i,values.end());return values[i];
}
namespace {
using EdgePoint=std::array<double,2>;

// Only the silhouette constrains the disk. A transit can also cut into
// the limb, so reject outlying arcs after the initial circle fit.
Disk fitLimb(std::vector<EdgePoint> points){
    const size_t minimum=std::max<size_t>(12,points.size()*3/5);
    for(int pass=0;pass<5;++pass){
        if(points.size()<minimum)return {};
        double mx=0,my=0;
        for(auto p:points){mx+=p[0];my+=p[1];}
        mx/=points.size();my/=points.size();
        double xx=0,xy=0,yy=0,xz=0,yz=0,zz=0;
        for(auto p:points){
            const double x=p[0]-mx,y=p[1]-my,z=x*x+y*y;
            xx+=x*x;xy+=x*y;yy+=y*y;xz+=x*z;yz+=y*z;zz+=z;
        }
        const double det=xx*yy-xy*xy;
        if(det<1)return {};
        const double a=(xz*yy-yz*xy)/(2*det),b=(yz*xx-xz*xy)/(2*det);
        const Disk d{mx+a,my+b,std::sqrt(zz/points.size()+a*a+b*b),true};
        auto residual=[&](EdgePoint p){return std::abs(std::hypot(p[0]-d.x,p[1]-d.y)-d.r);};
        std::vector<float> distances;distances.reserve(points.size());
        for(auto p:points)distances.push_back(float(residual(p)));
        const double median=percentile(std::move(distances),50);
        const double limit=std::max(.8,3.5*median);
        if(pass==4||!std::erase_if(points,[&](EdgePoint p){return residual(p)>limit;}))
            return median<=std::max(.8,d.r*.065)?d:Disk{};
    }
    return {};
}

Disk refineLimb(const Image& in,Disk seed,double contrast){
    // Sample at the original resolution. Local half-height suppresses
    // radius changes from limb darkening, exposure and threshold rounding.
    const int n=std::clamp(int(seed.r*2),96,512);
    const int span=std::clamp(int(std::ceil(seed.r*.025)),5,64);
    std::vector<EdgePoint> points;points.reserve(n);
    for(int i=0;i<n;++i){
        const double angle=i*2*std::numbers::pi/n,dx=std::cos(angle),dy=std::sin(angle);
        auto inside=[&](double r){
            const double x=seed.x+dx*r,y=seed.y+dy*r;
            return x>=0&&x<=in.w-1&&y>=0&&y<=in.h-1;
        };
        if(!inside(seed.r+span))continue;
        auto value=[&](double r){return sample(in,seed.x+dx*r,seed.y+dy*r);};
        const double low=seed.r-span,high=seed.r+span;
        const double inner=(value(low)+value(low+1)+value(low+2))/3.;
        const double outer=(value(high)+value(high-1)+value(high-2))/3.;
        if(inner-outer<contrast*.12)continue;
        const double cut=(inner+outer)*.5;
        double prev=value(high);
        for(double r=high-1;r>=low;r-=1){
            const double cur=value(r);
            if(cur>cut&&prev<=cut){
                const double radius=r+(cur-cut)/(cur-prev);
                points.push_back({seed.x+dx*radius,seed.y+dy*radius});
                break;
            }
            prev=cur;
        }
    }
    if(points.size()<size_t(n*2/3))return seed;
    const Disk fit=fitLimb(std::move(points));
    if(!fit.valid||std::hypot(fit.x-seed.x,fit.y-seed.y)>span||std::abs(fit.r-seed.r)>span)return seed;
    return fit;
}
}

Disk detectDisk(const Image& in,bool smallDisk){
    if(in.empty())return {};Image work=blur(thumbnail(in,512),1.5);double sx=double(in.w)/work.w,sy=double(in.h)/work.h;
    double lo=percentile(work.p,.5),hi=percentile(work.p,smallDisk?99.95:99.5);if(hi-lo<1e-8)return {};
    std::array<int,256> hist{};for(float v:work.p)++hist[size_t(std::clamp(int((v-lo)/(hi-lo)*255),0,255))];
    double total=double(work.p.size()),weighted=0;for(int i=0;i<256;++i)weighted+=i*double(hist[i]);
    double weight=0,first=0,best=-1;int threshold=24;
    for(int i=0;i<255;++i){weight+=hist[i];first+=i*double(hist[i]);if(weight<1||total-weight<1)continue;double d=first/weight-(weighted-first)/(total-weight),v=weight*(total-weight)*d*d;if(v>best){best=v;threshold=i;}}
    // The limb must be distinguishable from the sky; reject full-frame closeups.
    double cut=lo+(hi-lo)*std::max(threshold,12)/255.;std::vector<uint8_t> mask(work.p.size());for(size_t i=0;i<mask.size();++i)mask[i]=work.p[i]>cut;
    std::vector<int> component,largest;component.reserve(work.p.size());
    for(size_t start=0;start<mask.size();++start){if(mask[start]!=1)continue;component.clear();component.push_back(int(start));mask[start]=2;
        for(size_t i=0;i<component.size();++i){int pos=component[i],x=pos%work.w,y=pos/work.w;
            for(int next:{x>0?pos-1:-1,x<work.w-1?pos+1:-1,y>0?pos-work.w:-1,y<work.h-1?pos+work.w:-1})if(next>=0&&mask[next]==1){mask[next]=2;component.push_back(next);}}
        if(component.size()>largest.size())largest=component;
    }
    if(largest.size()<std::max(24.,work.p.size()*(smallDisk?.00035:.03))||largest.size()>work.p.size()*.90)return {};
    std::vector<int> left(work.h,work.w),right(work.h,-1),top(work.w,work.h),bottom(work.w,-1);
    for(int p:largest){
        const int x=p%work.w,y=p/work.w;
        left[y]=std::min(left[y],x);right[y]=std::max(right[y],x);
        top[x]=std::min(top[x],y);bottom[x]=std::max(bottom[x],y);
    }
    std::vector<std::array<double,2>> edge;int border=0;
    for(int p:largest){int x=p%work.w,y=p/work.w;if(x==0||y==0||x==work.w-1||y==work.h-1){++border;continue;}
        if(x==left[y]||x==right[y]||y==top[x]||y==bottom[x])edge.push_back({double(x),double(y)});}
    if(edge.size()<(smallDisk?14:30)||border>edge.size()*.12)return {};
    const auto d=fitLimb(std::move(edge));
    if(!d.valid||d.r<(smallDisk?4:10)||std::min({d.x,d.y,work.w-1-d.x,work.h-1-d.y})<d.r*.90)return {};
    const Disk seed{(d.x+.5)*sx-.5,(d.y+.5)*sy-.5,d.r*(sx+sy)/2,true};
    return seed.r>=20?refineLimb(in,seed,hi-lo):seed;
}
Profile profile(const Image& in,double black,double white){
    return profile(in,black,white,nullptr);
}
Profile profile(const Image& in,double black,double white,const Disk* measuredDisk){
    Image work=thumbnail(in,640);Profile p;p.disk=measuredDisk?*measuredDisk:detectDisk(in);p.low=percentile(work.p,black);p.high=percentile(work.p,white);p.high=std::max(p.high,p.low+1e-6);
    std::vector<float> values;values.reserve(work.p.size());double sx=double(in.w)/work.w,sy=double(in.h)/work.h;
    if(p.disk.valid){double rr=p.disk.r*.85;for(int y=0;y<work.h;++y)for(int x=0;x<work.w;++x)if(std::hypot(x*sx-p.disk.x,y*sy-p.disk.y)<rr)values.push_back(work.at(x,y));}
    if(values.size()<100)values=work.p;p.mid=(percentile(values,20)+percentile(values,80))/2;return p;
}
Transform diskTransform(const Image& source,const Image& reference,Disk src,Disk ref){
    Transform t;t.tx=(reference.w-source.w)/2.;t.ty=(reference.h-source.h)/2.;
    if(src.valid&&ref.valid){t.a=t.d=std::clamp(ref.r/src.r,.75,1.33);t.tx=ref.x-t.a*src.x;t.ty=ref.y-t.d*src.y;}return t;
}
static void fft(std::vector<Complex>& a,bool inverse){
    size_t n=a.size();for(size_t i=1,j=0;i<n;++i){size_t bit=n>>1;for(;j&bit;bit>>=1)j^=bit;j^=bit;if(i<j)std::swap(a[i],a[j]);}
    for(size_t length=2;length<=n;length<<=1){float angle=float(2*std::numbers::pi/length*(inverse?1:-1));Complex wl(std::cos(angle),std::sin(angle));
        for(size_t start=0;start<n;start+=length){Complex w(1,0);for(size_t j=0;j<length/2;++j){auto u=a[start+j],v=a[start+j+length/2]*w;a[start+j]=u+v;a[start+j+length/2]=u-v;w*=wl;}}}
    if(inverse)for(auto& v:a)v/=float(n);
}
void fft2(std::vector<Complex>& a,int w,int h,bool inverse,bool parallel){
    auto row=[&](int y){std::vector<Complex> line(w);std::copy_n(a.begin()+size_t(y)*w,w,line.begin());fft(line,inverse);std::copy(line.begin(),line.end(),a.begin()+size_t(y)*w);};
    auto column=[&](int x){std::vector<Complex> line(h);for(int y=0;y<h;++y)line[y]=a[size_t(y)*w+x];fft(line,inverse);for(int y=0;y<h;++y)a[size_t(y)*w+x]=line[y];};
    if(parallel){Concurrency::parallel_for(0,h,row);Concurrency::parallel_for(0,w,column);}
    else{for(int y=0;y<h;++y)row(y);for(int x=0;x<w;++x)column(x);}
}
Shift phaseShift(const Image& reference,const Image& source){
    int width=std::min(reference.w,source.w),height=std::min(reference.h,source.h);if(width<16||height<16)return {};
    // Preserve aspect ratio; zero padding is solely for radix-2 FFT.
    double s=std::min(1.,512./std::max(width,height));int ww=std::max(16,int(width*s)),hh=std::max(16,int(height*s));int w=1,h=1;while(w<ww)w*=2;while(h<hh)h*=2;
    Image a=resize(reference,ww,hh),b=resize(source,ww,hh),alow=blur(a,3),blow=blur(b,3);
    std::vector<Complex> fa(size_t(w)*h),fb(fa.size());double energy=0;
    for(int y=0;y<hh;++y)for(int x=0;x<ww;++x){float window=float((.5-.5*std::cos(2*std::numbers::pi*x/(ww-1)))*(.5-.5*std::cos(2*std::numbers::pi*y/(hh-1))));
        float av=(a.at(x,y)-alow.at(x,y))*window,bv=(b.at(x,y)-blow.at(x,y))*window;fa[size_t(y)*w+x]=av;fb[size_t(y)*w+x]=bv;energy+=std::abs(av)+std::abs(bv);}
    if(energy<1e-6)return {};fft2(fa,w,h,false);fft2(fb,w,h,false);
    // Partial whitening keeps weak noise and stationary Bayer structure
    // from outvoting the surface. Downweight the highest frequencies.
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        const size_t i=size_t(y)*w+x;
        const float fx=float(std::min(x,w-x))/w,fy=float(std::min(y,h-y))/h;
        const Complex v=std::conj(fa[i])*fb[i];
        const float magnitude=std::abs(v);
        fa[i]=magnitude>1e-10f?v*(std::exp(-40.f*(fx*fx+fy*fy))/std::pow(magnitude,.82f)):Complex{};
    }
    fft2(fa,w,h,true);size_t peak=0;for(size_t i=1;i<fa.size();++i)if(fa[i].real()>fa[peak].real())peak=i;
    const int px=int(peak%w),py=int(peak/w);
    const double heightPeak=fa[peak].real();
    double power=0,runnerUp=0;
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        const double v=fa[size_t(y)*w+x].real();
        power+=v*v;
        const int dx=std::abs(x-px),dy=std::abs(y-py);
        if(std::min(dx,w-dx)>5||std::min(dy,h-dy)>5)runnerUp=std::max(runnerUp,v);
    }
    if(heightPeak<=0||heightPeak<5*std::sqrt(power/fa.size()))return {};
    auto at=[&](int x,int y){return fa[size_t((py+y+h)%h)*w+(px+x+w)%w].real();};
    auto sub=[&](double l,double r){return .5*(r-l)/std::max(1e-12,2*heightPeak-l-r);};
    const double dx=(px>w/2?px-w:px)+sub(at(-1,0),at(1,0));
    const double dy=(py>h/2?py-h:py)+sub(at(0,-1),at(0,1));
    return {dx*width/ww,dy*height/hh,1-runnerUp/heightPeak};
}
std::vector<double> smooth(const std::vector<double>& values,int window){
    if(values.empty())return {};window=std::clamp(window,1,501);if(window%2==0)++window;int r=window/2;std::vector<double> median(values.size()),out(values.size());
    for(size_t i=0;i<values.size();++i){std::vector<double> v;for(int j=std::max(0,int(i)-r);j<=std::min(int(values.size())-1,int(i)+r);++j)if(std::isfinite(values[j]))v.push_back(values[j]);
        if(v.empty())median[i]=0;else{std::sort(v.begin(),v.end());median[i]=(v[(v.size()-1)/2]+v[v.size()/2])/2;}}
    double sigma=std::max(1.,window/5.);for(size_t i=0;i<values.size();++i){double sum=0,weight=0;for(int d=-r;d<=r;++d){int j=std::clamp(int(i)+d,0,int(values.size())-1);double k=std::exp(-d*d/(2*sigma*sigma));sum+=k*median[j];weight+=k;}out[i]=sum/weight;}return out;
}
std::vector<double> jitterCorrections(const std::vector<double>& positions,size_t anchor,int window){
    std::vector<double> p=positions,out(p.size());if(p.size()<3)return out;std::vector<size_t> valid;for(size_t i=0;i<p.size();++i)if(std::isfinite(p[i]))valid.push_back(i);if(valid.size()<3)return out;
    size_t right=0;for(size_t i=0;i<p.size();++i){while(right<valid.size()&&valid[right]<i)++right;if(std::isfinite(p[i]))continue;if(right==0)p[i]=p[valid.front()];else if(right==valid.size())p[i]=p[valid.back()];else{size_t l=valid[right-1],r=valid[right];p[i]=p[l]+(p[r]-p[l])*double(i-l)/(r-l);}}
    auto trend=smooth(p,std::max(5,window));anchor=std::min(anchor,p.size()-1);double offset=p[anchor]-trend[anchor];for(size_t i=0;i<p.size();++i)out[i]=-(p[i]-trend[i]-offset);return out;
}
Image correctCloud(const Image& in,const Image& ref,const Profile& p,double amount,double scale){
    if(amount<=.001||!p.disk.valid)return in;Image a=thumbnail(in,420),b=resize(ref,a.w,a.h);double sx=double(in.w)/a.w,sy=double(in.h)/a.h;double r=p.disk.r/sx,cx=p.disk.x/sx,cy=p.disk.y/sy;
    Image mask(a.w,a.h),ratio(a.w,a.h);double am=0,bm=0,n=0;
    for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x)if(std::hypot(x-cx,y-cy)<r*.82){am+=a.at(x,y);bm+=b.at(x,y);++n;}
    if(n<100||am<1e-8||bm<1e-8)return in;double norm=bm/am;Image ab=blur(a,std::max(1.2,r*.025)),bb=blur(b,std::max(1.2,r*.025));
    for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x){bool core=std::hypot(x-cx,y-cy)<r*.82;mask.at(x,y)=core?1.f:0.f;ratio.at(x,y)=core?float(std::clamp(std::log((ab.at(x,y)*norm+1e-6)/(bb.at(x,y)+1e-6)),-1.,1.)):0;}
    double sigma=std::max(3.,r*scale);mask=blur(mask,sigma);ratio=blur(ratio,sigma);Image field(a.w,a.h);std::vector<float> central;
    for(size_t i=0;i<field.p.size();++i)field.p[i]=ratio.p[i]/std::max(.001f,mask.p[i]);
    for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x)if(std::hypot(x-cx,y-cy)<r*.7)central.push_back(field.at(x,y));double offset=percentile(central,50);
    Image out=in;Concurrency::parallel_for(0,in.h,[&](int y){for(int x=0;x<in.w;++x){double dist=std::hypot(x-p.disk.x,y-p.disk.y)/p.disk.r;double feather=std::clamp((.98-dist)/.16,0.,1.);feather=feather*feather*(3-2*feather);
        double logGain=std::clamp(double(sample(field,std::min(x/sx,double(field.w-1)),std::min(y/sy,double(field.h-1))))-offset,-.65,.65);float gain=float(std::exp(-logGain*amount*feather));out.at(x,y)*=gain;
        if(out.color())for(int c=0;c<3;++c)out.rgb[(size_t(y)*out.w+x)*3+c]*=gain;
    }});return out;
}
// Measure the same quiet pixels in both aligned disks. The local flat is centered
// on unity, so it cannot by itself remove a whole-frame change in transmission.
static double recoveredDiskGain(const Image& work,const Image& reference,Disk disk,const FlatSettings& cfg,double fallback){
    const int step=std::max(1,std::max(work.w,work.h)/192);
    std::vector<float> current,target;
    for(int y=0;y<work.h;y+=step)for(int x=0;x<work.w;x+=step){
        const double u=(x+.5)/work.w,v=(y+.5)/work.h;
        if(std::hypot(x-disk.x,y-disk.y)>.82*disk.r||cfg.protect.contains(u,v)||
           (cfg.meter.enabled()&&!cfg.meter.contains(u,v)))continue;
        const float a=work.at(x,y),b=reference.at(x,y);
        if(!(a>1.e-6f&&a<.9995f&&b>1.e-6f&&b<.9995f))continue;
        current.push_back(a);target.push_back(b);
    }
    if(current.size()<32)return fallback;
    const auto ratio=percentile(std::move(target),50)/percentile(std::move(current),50);
    return std::clamp(ratio,fallback/cfg.limit,fallback*cfg.limit);
}

Image processLinear(const Image& in,const Image& reference,const Profile& p,const Settings& settings,const Transform& transform,double gain,
                    const Image* localGain,double* appliedGain){
    const bool identity=transform.a==1&&transform.d==1&&transform.b==0&&transform.c==0&&transform.tx==0&&transform.ty==0;
    Image work=identity&&in.w==reference.w&&in.h==reference.h?in:warp(in,reference.w,reference.h,transform);
    if(localGain&&!localGain->empty()){
        // One scalar per pixel keeps RGB ratios intact. Do not lift the black floor.
        Concurrency::parallel_for(0,work.h,[&](int y){
            const double sy=std::clamp((y+.5)*localGain->h/work.h-.5,0.,double(localGain->h-1));
            for(int x=0;x<work.w;++x){
                size_t i=size_t(y)*work.w+x;
                const double sx=std::clamp((x+.5)*localGain->w/work.w-.5,0.,double(localGain->w-1));
                float k=1+(sample(*localGain,sx,sy)-1)*std::clamp(work.p[i]/float(std::max(.00001,p.mid*.15)),0.f,1.f);
                work.p[i]*=k;
                if(work.color())for(int c=0;c<3;++c)work.rgb[i*3+c]*=k;
            }
        });
        if(settings.flat.recoverDisk&&settings.match>0&&p.disk.valid)
            gain=recoveredDiskGain(work,reference,p.disk,settings.flat,gain);
    }else if(!settings.flat.strength&&settings.cloud>.001)work=correctCloud(work,reference,p,settings.cloud,settings.cloudScale);
    const auto multiplier=float(1-settings.match+std::clamp(gain,.35,2.85)*settings.match);
    if(appliedGain)*appliedGain=multiplier;
    if(multiplier!=1){
        Concurrency::parallel_for(size_t(0),work.p.size(),[&](size_t i){work.p[i]*=multiplier;});
        Concurrency::parallel_for(size_t(0),work.rgb.size(),[&](size_t i){work.rgb[i]*=multiplier;});
    }
    if(settings.northUp){
        const Disk center=p.disk.valid?p.disk:Disk{(work.w-1)/2.,(work.h-1)/2.,0,true};
        work=warp(work,work.w,work.h,northTransform(center,settings.northAngle,settings.solarMirror));
    }
    return work;
}

RGB pixelCodes(const Image& image){
    RGB output{image.w,image.h,std::vector<uint16_t>(image.p.size()*3)};
    const bool color=image.color();
    Concurrency::parallel_for(size_t(0),output.p.size(),[&](size_t i){
        output.p[i]=uint16_t(std::clamp(color?image.rgb[i]:image.p[i/3],0.f,1.f)*65535+.5);
    });
    return output;
}

RGB process(const Image& in,const Image& reference,const Profile& p,const Settings& settings,const Transform& transform,double gain){
    if(settings.passthrough)return pixelCodes(in);
    if(settings.linear)return pixelCodes(processLinear(in,reference,p,settings,transform,gain));
    Image work=warp(in,reference.w,reference.h,transform),chroma;
    if(settings.palette==Palette::Original&&work.color()){chroma.w=work.w;chroma.h=work.h;chroma.p=work.p;chroma.rgb=std::move(work.rgb);}else work.rgb.clear();
    work=correctCloud(work,reference,p,settings.cloud,settings.cloudScale);
    double multiplier=(1-settings.match)+std::clamp(gain,.35,2.85)*settings.match,span=std::max(1e-8,p.high-p.low),exposure=std::exp2(settings.exposure);
    Concurrency::parallel_for(size_t(0),work.p.size(),[&](size_t i){double v=std::clamp((work.p[i]*multiplier-p.low)/span,0.,1.);work.p[i]=float(std::clamp((v*exposure-.5)*settings.contrast+.5,0.,1.));});
    if(settings.denoise>.001){Image filtered(work.w,work.h);double range=.025+settings.denoise*.10;
        Concurrency::parallel_for(0,work.h,[&](int y){for(int x=0;x<work.w;++x){double sum=0,weight=0,centre=work.at(x,y);for(int dy=-2;dy<=2;++dy)for(int dx=-2;dx<=2;++dx){double v=work.at(std::clamp(x+dx,0,work.w-1),std::clamp(y+dy,0,work.h-1)),d=v-centre,k=std::exp(-(dx*dx+dy*dy)/8.-d*d/(2*range*range));sum+=v*k;weight+=k;}filtered.at(x,y)=float(centre*(1-settings.denoise)+sum/weight*settings.denoise);}});work=std::move(filtered);}
    if(settings.localContrast>.001){Image low=blur(work,24);for(size_t i=0;i<work.p.size();++i)work.p[i]=float(std::clamp(work.p[i]+settings.localContrast*.6*(work.p[i]-low.p[i]),0.,1.));}
    if(settings.prominence>.001&&p.disk.valid){Concurrency::parallel_for(0,work.h,[&](int y){for(int x=0;x<work.w;++x){double f=std::clamp((std::hypot(x-p.disk.x,y-p.disk.y)/p.disk.r-.94)/.1,0.,1.);f=f*f*(3-2*f);work.at(x,y)*=float(1+settings.prominence*f);}});}
    work=enhance(work,settings);
    if(settings.northUp&&settings.northCalibrated){Disk center=p.disk.valid?p.disk:Disk{(work.w-1)/2.,(work.h-1)/2.,0,true};auto north=northTransform(center,settings.northAngle,settings.solarMirror);work=warp(work,work.w,work.h,north);if(chroma.color())chroma=warp(chroma,work.w,work.h,north);}
    std::vector<std::array<uint16_t,3>> lut(65536);auto curve=settings.curve;std::sort(curve.begin(),curve.end());
    for(size_t i=0;i<lut.size();++i){double v=double(i)/65535;if(settings.stfEnabled&&settings.stfExport)v=stfTransfer(v,settings);v=std::pow(v,1/std::max(.05,settings.gamma));
        if(curve.size()>=2){auto hi=std::upper_bound(curve.begin(),curve.end(),v,[](double x,auto p){return x<p[0];});if(hi==curve.begin())v=(*hi)[1];else if(hi==curve.end())v=curve.back()[1];else{auto lo=hi-1;v=(*lo)[1]+((*hi)[1]-(*lo)[1])*(v-(*lo)[0])/std::max(1e-9,(*hi)[0]-(*lo)[0]);}}
        v=std::clamp(v,0.,1.);if(settings.invert)v=1-v;double r=v,g=v,b=v;
        switch(settings.palette){case Palette::Mono:case Palette::Original:break;case Palette::Halpha:r=std::pow(v,.62);g=.48*std::pow(v,.95);b=.12*std::pow(v,1.30);break;case Palette::Gold:r=std::pow(v,.65);g=.78*std::pow(v,.92);b=.2*std::pow(v,1.3);break;case Palette::Red:r=std::pow(v,.68);g=.3*std::pow(v,1.10);b=.16*std::pow(v,1.35);break;case Palette::CaK:r=.58*std::pow(v,1.12);g=.68*std::pow(v,.95);b=std::pow(v,.70);break;case Palette::Custom:{auto c=gradientColor(settings.gradient,v);r=c[0];g=c[1];b=c[2];break;}}
        double gray=.2126*r+.7152*g+.0722*b;lut[i]={uint16_t(std::clamp(gray+(r-gray)*settings.saturation,0.,1.)*65535+.5),uint16_t(std::clamp(gray+(g-gray)*settings.saturation,0.,1.)*65535+.5),uint16_t(std::clamp(gray+(b-gray)*settings.saturation,0.,1.)*65535+.5)};
    }
    RGB out{work.w,work.h,std::vector<uint16_t>(work.p.size()*3)};
    Concurrency::parallel_for(size_t(0),work.p.size(),[&](size_t i){auto color=lut[size_t(std::clamp(work.p[i],0.f,1.f)*65535.f+.5f)];
        if(chroma.color()&&chroma.p[i]>1e-10f){
            // Process luminance once, then scale RGB together into gamut.
            // A stretched solar disk must retain its source hue even at white.
            double v=color[0]/65535.,maximum=1;std::array<double,3> rgb;
            for(int c=0;c<3;++c){rgb[c]=std::max(0.,v+(chroma.rgb[i*3+c]/chroma.p[i]-1)*v*settings.saturation);maximum=std::max(maximum,rgb[c]);}
            for(int c=0;c<3;++c)color[c]=uint16_t(std::clamp(rgb[c]/maximum,0.,1.)*65535+.5);
        }
        out.p[i*3]=color[0];out.p[i*3+1]=color[1];out.p[i*3+2]=color[2];});return out;
}
}
