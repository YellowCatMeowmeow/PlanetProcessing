#include "core.h"
#include <fstream>
#include <numeric>
#include <omp.h>
namespace sms {
static Image warpSimilarity(const Image& image,Shift shift,float angle,float scale,Resampling resampling){
    if(std::abs(angle)<1e-8f&&scale==1.f){if(shift.x==0&&shift.y==0)return image;if(resampling==Resampling::Linear)return translate(image,shift);}
    Image out(image.w,image.h,image.c);
    const float cx=(image.w-1)*.5f,cy=(image.h-1)*.5f;
    // At exact quarter turns a tiny nonzero cosine can move an edge pixel
    // outside the source and turn an otherwise valid row or column black.
    const float degrees=std::remainder(angle,360.f);
    float cs,sn;
    if(degrees==0){cs=scale;sn=0;}
    else if(std::abs(degrees)==90){cs=0;sn=std::copysign(scale,degrees);}
    else if(std::abs(degrees)==180){cs=-scale;sn=0;}
    else{cs=scale*float(std::cos(degrees*pi/180));sn=scale*float(std::sin(degrees*pi/180));}
    #pragma omp parallel for if(image.w*image.h>200000)
    for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){float sx=cx+cs*(x-cx)-sn*(y-cy)+shift.x,sy=cy+sn*(x-cx)+cs*(y-cy)+shift.y;
        if(sx>=0&&sy>=0&&sx<=image.w-1&&sy<=image.h-1){if(image.c==1)out.at(x,y)=image.sample(sx,sy,0,resampling);else image.samplePixel(sx,sy,out.p.data()+(size_t(y)*image.w+x)*image.c,resampling);}}
    return out;
}
Image warpRigid(const Image& image,Shift shift,float angle,Resampling resampling){
    return warpSimilarity(image,shift,angle,1.f,resampling);
}
Image warpChannel(const Image& image,ChannelAlignment alignment,Resampling resampling){
    return warpSimilarity(image,alignment.shift,0,alignment.scale,resampling);
}
Image gray(Image&& a){if(a.c==1)return std::move(a);return gray(static_cast<const Image&>(a));}
Image::Image(int width,int height,int channels,float value):w(width),h(height),c(channels) {
    if(w<=0||h<=0||c<1||c>3||uint64_t(w)*h*c>2000000000ULL) throw std::runtime_error("Invalid or excessively large image");
    p.assign(size_t(w)*h*c,value);
}
float Image::sample(float x,float y,int ch) const {
    x=std::clamp(x,0.f,float(w-1)); y=std::clamp(y,0.f,float(h-1));
    int x0=int(x),y0=int(y),x1=std::min(x0+1,w-1),y1=std::min(y0+1,h-1);
    float a=x-x0,b=y-y0;
    return (1-b)*((1-a)*at(x0,y0,ch)+a*at(x1,y0,ch))+b*((1-a)*at(x0,y1,ch)+a*at(x1,y1,ch));
}
float Image::sample(float x,float y,int ch,Resampling method) const {
    if(method==Resampling::Linear)return sample(x,y,ch);
    x=std::clamp(x,0.f,float(w-1));y=std::clamp(y,0.f,float(h-1));int ix=int(x),iy=int(y);
    float fx=x-ix,fy=y-iy;if(fx==0&&fy==0)return at(ix,iy,ch);
    auto weights=[](float t,float* v){float t2=t*t,t3=t2*t;v[0]=-.5f*t+t2-.5f*t3;v[1]=1-2.5f*t2+1.5f*t3;v[2]=.5f*t+2*t2-1.5f*t3;v[3]=-.5f*t2+.5f*t3;};
    float wx[4],wy[4];weights(fx,wx);weights(fy,wy);float value=0;
    int xs[4]={std::max(0,ix-1),ix,std::min(w-1,ix+1),std::min(w-1,ix+2)};
    for(int j=0;j<4;++j){int yy=std::clamp(iy+j-1,0,h-1);const float* row=p.data()+size_t(yy)*w*c+ch;float line=0;for(int i=0;i<4;++i)line+=wx[i]*row[size_t(xs[i])*c];value+=wy[j]*line;}
    // Limit overshoot at high-contrast limbs without an unsharp-mask operation.
    float a=at(ix,iy,ch),b=at(xs[2],iy,ch),d=at(ix,std::min(h-1,iy+1),ch),e=at(xs[2],std::min(h-1,iy+1),ch);
    return std::clamp(value,std::min({a,b,d,e}),std::max({a,b,d,e}));
}
Image gray(const Image& a) {
    if(a.c==1)return a;
    Image b(a.w,a.h);
    #pragma omp parallel for if(a.w*a.h>200000)
    for(int i=0;i<a.w*a.h;++i)b.p[i]=.2126f*a.p[i*3]+.7152f*a.p[i*3+1]+.0722f*a.p[i*3+2];
    return b;
}
void Image::samplePixel(float x,float y,float* values,Resampling method) const {
    if(method==Resampling::Linear){
        x=std::clamp(x,0.f,float(w-1));y=std::clamp(y,0.f,float(h-1));int ix=int(x),iy=int(y),jx=std::min(ix+1,w-1),jy=std::min(iy+1,h-1);float a=x-ix,b=y-iy;
        const float *p00=p.data()+(size_t(iy)*w+ix)*c,*p10=p.data()+(size_t(iy)*w+jx)*c,*p01=p.data()+(size_t(jy)*w+ix)*c,*p11=p.data()+(size_t(jy)*w+jx)*c;
        for(int ch=0;ch<c;++ch)values[ch]=(1-b)*((1-a)*p00[ch]+a*p10[ch])+b*((1-a)*p01[ch]+a*p11[ch]);return;
    }
    if(c==1){values[0]=sample(x,y,0,method);return;}
    x=std::clamp(x,0.f,float(w-1));y=std::clamp(y,0.f,float(h-1));int ix=int(x),iy=int(y);float fx=x-ix,fy=y-iy;
    if(fx==0&&fy==0){for(int ch=0;ch<c;++ch)values[ch]=at(ix,iy,ch);return;}
    auto weights=[](float t,float* v){float t2=t*t,t3=t2*t;v[0]=-.5f*t+t2-.5f*t3;v[1]=1-2.5f*t2+1.5f*t3;v[2]=.5f*t+2*t2-1.5f*t3;v[3]=-.5f*t2+.5f*t3;};
    float wx[4],wy[4];weights(fx,wx);weights(fy,wy);int xs[4]={std::max(0,ix-1),ix,std::min(w-1,ix+1),std::min(w-1,ix+2)};float result[3]{};
    for(int j=0;j<4;++j){int yy=std::clamp(iy+j-1,0,h-1);const float* row=p.data()+size_t(yy)*w*c;float line[3]{};
        for(int i=0;i<4;++i){const float* pixel=row+size_t(xs[i])*c;line[0]+=wx[i]*pixel[0];if(c==3){line[1]+=wx[i]*pixel[1];line[2]+=wx[i]*pixel[2];}else if(c==2)line[1]+=wx[i]*pixel[1];}
        for(int ch=0;ch<c;++ch)result[ch]+=wy[j]*line[ch];}
    for(int ch=0;ch<c;++ch){float a=at(ix,iy,ch),b=at(xs[2],iy,ch),d=at(ix,std::min(h-1,iy+1),ch),e=at(xs[2],std::min(h-1,iy+1),ch);values[ch]=std::clamp(result[ch],std::min({a,b,d,e}),std::max({a,b,d,e}));}
}
Image crop(const Image& a,Rect r) {
    if(r.w==0&&r.h==0)return a;
    if(r.x<0||r.y<0||r.w<=0||r.h<=0||r.x+r.w>a.w||r.y+r.h>a.h)throw std::runtime_error("ROI outside image");
    Image b(r.w,r.h,a.c);
    for(int y=0;y<r.h;++y)std::copy_n(a.p.data()+(size_t(y+r.y)*a.w+r.x)*a.c,size_t(r.w)*a.c,b.p.data()+size_t(y)*r.w*a.c);
    return b;
}
Image resize(const Image& a,int w,int h) {
    Image b(w,h,a.c);
    #pragma omp parallel for if(w*h>200000)
    for(int y=0;y<h;++y)for(int x=0;x<w;++x)for(int c=0;c<a.c;++c)b.at(x,y,c)=a.sample((x+.5f)*a.w/w-.5f,(y+.5f)*a.h/h-.5f,c);
    return b;
}
Image blur(const Image& a,float sigma) {
    if(sigma<=.05f)return a;
    int r=std::max(1,int(std::ceil(3*sigma)));
    std::vector<float> k(2*r+1);float sum=0;
    for(int i=-r;i<=r;++i)sum+=(k[i+r]=std::exp(-.5f*i*i/(sigma*sigma)));
    for(auto& v:k)v/=sum;
    Image b(a.w,a.h,a.c),d(a.w,a.h,a.c);
    #pragma omp parallel for if(a.w*a.h>200000)
    for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x)for(int c=0;c<a.c;++c){float v=0;for(int i=-r;i<=r;++i)v+=k[i+r]*a.at(std::clamp(x+i,0,a.w-1),y,c);b.at(x,y,c)=v;}
    #pragma omp parallel for if(a.w*a.h>200000)
    for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x)for(int c=0;c<a.c;++c){float v=0;for(int i=-r;i<=r;++i)v+=k[i+r]*b.at(x,std::clamp(y+i,0,a.h-1),c);d.at(x,y,c)=v;}
    return d;
}
Image translate(const Image& a,Shift s) {
    Image b(a.w,a.h,a.c);
    #pragma omp parallel for if(a.w*a.h>200000)
    for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x){float sx=x+s.x,sy=y+s.y;if(sx>=0&&sx<=a.w-1&&sy>=0&&sy<=a.h-1){if(a.c==1)b.at(x,y)=a.sample(sx,sy);else a.samplePixel(sx,sy,b.p.data()+(size_t(y)*a.w+x)*a.c,Resampling::Linear);}}
    return b;
}
double mean(const Image& a) { return std::accumulate(a.p.begin(),a.p.end(),0.0)/a.p.size(); }
double quality(const Image& a,int robust,QualityEstimator estimator) {
    Image g=gray(a);if(robust>1)g=blur(g,.20f*(robust-1));
    double q=0;int n=0;
    for(int y=1;y<g.h-1;++y)for(int x=1;x<g.w-1;++x){
        if(estimator==QualityEstimator::Laplacian){
            double lap=g.at(x-1,y)+g.at(x+1,y)+g.at(x,y-1)+g.at(x,y+1)-4.0*g.at(x,y);
            q+=lap*lap;
        }else{
            double dx=g.at(x+1,y)-g.at(x-1,y),dy=g.at(x,y+1)-g.at(x,y-1);
            q+=dx*dx+(estimator==QualityEstimator::Horizontal?0:dy*dy);
        }
        ++n;
    }
    return n?q/n:0;
}
void normalize(Image& a,float target) {
    auto v=gray(a).p;size_t n=size_t(.995*(v.size()-1));std::nth_element(v.begin(),v.begin()+n,v.end());
    float scale=target/std::max(v[n],1e-8f);
    for(auto& x:a.p)x*=scale;
}
SharpenKernel readSharpenKernel(const fs::path& path){
    std::ifstream file(path,std::ios::binary);
    std::array<unsigned char,54> bytes{};
    if(!file.read(reinterpret_cast<char*>(bytes.data()),bytes.size())||file.peek()!=std::char_traits<char>::eof())
        throw std::runtime_error("An ACF filter must contain 54 bytes");
    auto value=[&](size_t index){
        int word=(int(bytes[2*index])<<8)|bytes[2*index+1];
        return word>=32768?word-65536:word;
    };
    int scale=value(25),offset=value(26);
    if(scale<1||scale>9999||std::abs(offset)>9999)throw std::runtime_error("Invalid ACF scale or offset");
    SharpenKernel kernel;
    for(size_t index=0;index<kernel.weights.size();++index){
        int weight=value(index);
        if(std::abs(weight)>999)throw std::runtime_error("ACF weights must be between -999 and 999");
        kernel.weights[index]=float(weight)/scale;
    }
    kernel.offset=float(offset)/255;
    return kernel;
}
void sharpen(Image& image,const SharpenKernel& kernel){
    Image output(image.w,image.h,image.c);
    #pragma omp parallel for schedule(static)
    for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){
        for(int channel=0;channel<image.c;++channel){
            double sum=kernel.offset;
            for(int dy=-2;dy<=2;++dy)for(int dx=-2;dx<=2;++dx){
                int sx=std::clamp(x+dx,0,image.w-1),sy=std::clamp(y+dy,0,image.h-1);
                sum+=double(kernel.weights[(dy+2)*5+dx+2])*image.at(sx,sy,channel);
            }
            output.at(x,y,channel)=float(std::clamp(sum,0.,1.));
        }
    }
    image=std::move(output);
}
void sharpen(Image& a,float amount) {
    Image b=blur(a,1.1f);for(size_t i=0;i<a.p.size();++i)a.p[i]=std::max(0.f,a.p[i]+amount*(a.p[i]-b.p[i]));
}
void prefilterChroma(Image& a,float sigma){
    if(a.c!=3||sigma<=0)return;
    if(!std::isfinite(sigma)||sigma>3)throw std::runtime_error("Invalid chroma prefilter sigma");
    Image luminance=gray(a),chroma(a.w,a.h,2);
    for(size_t i=0;i<luminance.p.size();++i){chroma.p[2*i]=a.p[3*i]-luminance.p[i];chroma.p[2*i+1]=a.p[3*i+2]-luminance.p[i];}
    chroma=blur(chroma,sigma);
    for(size_t i=0;i<luminance.p.size();++i){float y=luminance.p[i],r=chroma.p[2*i],b=chroma.p[2*i+1];a.p[3*i]=y+r;a.p[3*i+2]=y+b;a.p[3*i+1]=y-(.2126f*r+.0722f*b)/.7152f;}
}
void alignRGB(Image& a,Resampling resampling,bool coupled,bool correctScale,
              std::array<std::optional<ChannelAlignment>,2>* measured){
    if(measured)*measured={};
    if(a.c!=3)return;
    Image green(a.w,a.h);
    for(size_t i=0;i<green.p.size();++i)green.p[i]=a.p[i*3+1];
    GlobalRegistration matcher(green,512,{},coupled);
    for(int c:{0,2}){
        Image channel(a.w,a.h);
        for(size_t i=0;i<channel.p.size();++i)channel.p[i]=a.p[i*3+c];
        if(correctScale&&channel.p==green.p){if(measured)(*measured)[c/2]=ChannelAlignment{};continue;}
        const Shift shift=matcher.match(channel);
        if(!(std::hypot(shift.x,shift.y)<12))continue;
        auto alignment=correctScale?refineChannelAlignment(green,channel,shift,coupled):ChannelAlignment{shift};
        if(!(std::hypot(alignment.shift.x,alignment.shift.y)<12))alignment={shift};
        if(measured)(*measured)[c/2]=alignment;
        channel=warpChannel(channel,alignment,resampling);
        for(size_t i=0;i<channel.p.size();++i)a.p[i*3+c]=channel.p[i];
    }
}
}
