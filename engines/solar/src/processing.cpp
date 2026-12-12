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
    std::fill(mask.begin(),mask.end(),uint8_t(0));for(int p:largest)mask[p]=1;
    std::vector<std::array<double,2>> edge;int border=0;
    for(int p:largest){int x=p%work.w,y=p/work.w;if(x==0||y==0||x==work.w-1||y==work.h-1){++border;continue;}
        if(!mask[p-1]||!mask[p+1]||!mask[p-work.w]||!mask[p+work.w])edge.push_back({double(x),double(y)});}
    if(edge.size()<(smallDisk?14:30)||border>edge.size()*.12)return {};
    // Algebraic least-squares circle fit in centred coordinates.
    double mx=0,my=0;for(auto p:edge){mx+=p[0];my+=p[1];}mx/=edge.size();my/=edge.size();
    double xx=0,xy=0,yy=0,xz=0,yz=0,zz=0;
    for(auto p:edge){double x=p[0]-mx,y=p[1]-my,z=x*x+y*y;xx+=x*x;xy+=x*y;yy+=y*y;xz+=x*z;yz+=y*z;zz+=z;}
    double det=xx*yy-xy*xy;if(det<1)return {};double a=(xz*yy-yz*xy)/(2*det),b=(yz*xx-xz*xy)/(2*det),r=std::sqrt(zz/edge.size()+a*a+b*b),cx=mx+a,cy=my+b;
    double error=0;for(auto p:edge)error+=std::abs(std::hypot(p[0]-cx,p[1]-cy)-r);error/=edge.size();
    if(error/r>.10||r<(smallDisk?4:10)||std::min({cx,cy,work.w-1-cx,work.h-1-cy})<r*.90)return {};
    return {cx*sx,cy*sy,r*(sx+sy)/2,true};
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
    for(size_t i=0;i<fa.size();++i){Complex v=std::conj(fa[i])*fb[i];float magnitude=std::abs(v);fa[i]=magnitude>1e-10f?v/magnitude:Complex{};}
    fft2(fa,w,h,true);size_t peak=0;for(size_t i=1;i<fa.size();++i)if(fa[i].real()>fa[peak].real())peak=i;
    int px=int(peak%w),py=int(peak/w);double sum=0,cx=0,cy=0;
    for(int dy=-2;dy<=2;++dy)for(int dx=-2;dx<=2;++dx){double v=std::max(0.f,fa[size_t((py+dy+h)%h)*w+(px+dx+w)%w].real());sum+=v;cx+=dx*v;cy+=dy*v;}
    double dx=(px>w/2?px-w:px)+(sum>1e-8?cx/sum:0),dy=(py>h/2?py-h:py)+(sum>1e-8?cy/sum:0);
    return {dx*width/ww,dy*height/hh,std::clamp(sum,0.,1.)};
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
Image processLinear(const Image& in,const Image& reference,const Profile& p,const Settings& settings,const Transform& transform,double gain,const Image* localGain){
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
    }else if(!settings.flat.strength&&settings.cloud>.001)work=correctCloud(work,reference,p,settings.cloud,settings.cloudScale);
    const auto multiplier=float(1-settings.match+std::clamp(gain,.35,2.85)*settings.match);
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
