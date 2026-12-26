#include "panel_filters.h"
#include "rust_post.h"
#include "fourier.hpp"
#include <QPolygonF>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QTransform>
#include <bit>
#include <numeric>

namespace {
sms::Image perspective(const sms::Image& image,const Params& p){
    if(image.w<2||image.h<2)throw std::runtime_error("透视校正至少需要 2×2 图像");
    QPolygonF src{{0,0},{double(image.w-1),0},{double(image.w-1),double(image.h-1)},{0,double(image.h-1)}},dst=src;
    for(int i=0;i<4;++i){
        dst[i]+=QPointF(number(p,"x"+QString::number(i+1),0,-9999,9999),number(p,"y"+QString::number(i+1),0,-9999,9999));
    }
    for(int i=0;i<4;++i){
        const QPointF a=dst[(i+1)%4]-dst[i],b=dst[(i+2)%4]-dst[(i+1)%4];
        if(a.x()*b.y()-a.y()*b.x()<=1e-8)throw std::runtime_error("四角必须保持原顺序并形成有面积的凸四边形");
    }
    QTransform back;if(!QTransform::quadToQuad(dst,src,back))throw std::runtime_error("无法计算透视变换");
    sms::Image out(image.w,image.h,image.c);
    #pragma omp parallel for if(image.p.size()>350000)
    for(int y=0;y<out.h;++y)for(int x=0;x<out.w;++x){
        const QPointF q=back.map(QPointF(x,y));
        if(q.x()>=-1e-8&&q.x()<=image.w-1+1e-8&&q.y()>=-1e-8&&q.y()<=image.h-1+1e-8)
            image.samplePixel(float(std::clamp(q.x(),0.,double(image.w-1))),float(std::clamp(q.y(),0.,double(image.h-1))),&out.at(x,y),sms::Resampling::Linear);
    }
    return out;
}
enum class Kernel {Mitchell,Spline,Lanczos,Bell};
double weight(Kernel k,double d){
    const double x=std::abs(d);
    if(k==Kernel::Lanczos){
        if(x>=3)return 0;if(x<1e-10)return 1;
        const double t=sms::pi*x;return 3*std::sin(t)*std::sin(t/3)/(t*t);
    }
    if(k==Kernel::Bell)return x<.5?.75-x*x:x<1.5?.5*(x-1.5)*(x-1.5):0;
    const double b=k==Kernel::Spline?1.:1./3,c=k==Kernel::Spline?0.:1./3;
    if(x<1)return ((12-9*b-6*c)*x*x*x+(-18+12*b+6*c)*x*x+6-2*b)/6;
    if(x<2)return ((-b-6*c)*x*x*x+(6*b+30*c)*x*x+(-12*b-48*c)*x+8*b+24*c)/6;
    return 0;
}
struct Tap{int index;double weight;};
std::vector<std::vector<Tap>> taps(int src,int dst,Kernel k){
    std::vector<std::vector<Tap>> result(dst);const double step=double(src)/dst,stretch=std::max(1.,step);
    const double extent=(k==Kernel::Lanczos?3:k==Kernel::Bell?1.5:2)*stretch;
    for(int i=0;i<dst;++i){
        const double center=(i+.5)*step-.5;double sum=0;
        for(int j=int(std::ceil(center-extent));j<=int(std::floor(center+extent));++j){
            const double w=weight(k,(j-center)/stretch);if(w==0)continue;
            result[i].push_back({std::clamp(j,0,src-1),w});sum+=w;
        }
        for(auto& t:result[i])t.weight/=sum;
    }
    return result;
}
sms::Image resample(const sms::Image& im,const Params& p,bool dimensions,bool unified=false){
    const QMap<QString,Kernel> modes{{"Mitchell",Kernel::Mitchell},{"Lanczos 3",Kernel::Lanczos},{"B-Spline",Kernel::Spline},{"Bell",Kernel::Bell}};
    const QString name=p.value("kernel","Mitchell");
    const double factor=number(p,"scale",100,1,unified?800:400)/100.;
    int w=std::max(1,int(std::lround(im.w*factor))),h=std::max(1,int(std::lround(im.h*factor)));
    if(dimensions){
        w=int(number(p,"width",0,0,32768));if(!w)w=im.w;
        h=int(number(p,"height",0,0,32768));if(!h)h=im.h;
        if(p.value("aspect","保持宽高比")=="保持宽高比"){
            const double scaled=double(im.h)*w/im.w;
            if(scaled>=32768.5)throw std::runtime_error("按比例输出的高度超过 32768 px");
            h=std::max(1,int(std::lround(scaled)));
        }
    }
    if(unified&&name=="双线性")return sms::resize(im,w,h);
    if((dimensions||unified)&&name=="最近邻（复制像素）"){
        sms::Image out(w,h,im.c);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            const int sx=int((2LL*x+1)*im.w/(2LL*w)),sy=int((2LL*y+1)*im.h/(2LL*h));
            for(int c=0;c<im.c;++c)out.at(x,y,c)=im.at(sx,sy,c);
        }
        return out;
    }
    if(!modes.contains(name))throw std::runtime_error("未知重采样核");
    const auto k=modes[name];
    const auto xs=taps(im.w,w,k),ys=taps(im.h,h,k);sms::Image tmp(w,im.h,im.c),out(w,h,im.c);
    #pragma omp parallel for if(tmp.p.size()>350000)
    for(int y=0;y<im.h;++y)for(int x=0;x<w;++x)for(int c=0;c<im.c;++c){
        double sum=0;for(auto t:xs[x])sum+=t.weight*im.at(t.index,y,c);tmp.at(x,y,c)=float(sum);
    }
    #pragma omp parallel for if(out.p.size()>350000)
    for(int y=0;y<h;++y)for(int x=0;x<w;++x)for(int c=0;c<im.c;++c){
        double sum=0;for(auto t:ys[y])sum+=t.weight*tmp.at(x,t.index,c);out.at(x,y,c)=float(sum);
    }
    return out;
}
sms::Image levels(sms::Image im,const Params& p){
    const double black=number(p,"black",0,0,1),white=number(p,"white",1,0,1);
    if(black>=white)throw std::runtime_error("白点必须大于黑点");
    const double inverseGamma=1/number(p,"gamma",1,.05,10);
    const QString channel=p.value("channel","全部");
    const int index=QStringList{"R","G","B"}.indexOf(channel);
    if(channel!="全部"&&(index<0||im.c!=3))throw std::runtime_error("分通道处理需要 RGB 图像和有效的通道名称");
#ifdef PP_RUST_SHARPEN
    PpStretch stretch{};
    stretch.mode=PP_STRETCH_LEVELS;
    stretch.black=black;stretch.white=white;
    stretch.gamma=1/inverseGamma;stretch.channel=index;
    im=pp::rust::stretch(std::move(im),stretch);
#else
    const int step=index<0?1:im.c;
    for(size_t i=std::max(0,index);i<im.p.size();i+=step){
        const double v=std::clamp((im.p[i]-black)/(white-black),0.,1.);
        im.p[i]=float(inverseGamma==1?v:std::pow(v,inverseGamma));
    }
#endif
    const double low=number(p,"out-black",0,0,1),high=number(p,"out-white",1,0,1);
    if(low!=0||high!=1){
        const int stride=index<0?1:im.c;
        for(size_t i=std::max(0,index);i<im.p.size();i+=stride)
            im.p[i]=float(std::lerp(low,high,double(im.p[i])));
    }
    return im;
}
sms::Image canvas(const sms::Image& im,const Params& p){
    const auto margin=[&](const char* key){return int(number(p,key,0,0,2500));};
    const int left=margin("left"),top=margin("top");
    const bool replicate=p.value("fill")=="复制边缘";
    sms::Image out(im.w+left+margin("right"),im.h+top+margin("bottom"),im.c,float(number(p,"adu",0,0,65535)/65535));
    for(int y=0;y<out.h;++y){
        if(!replicate&&(y<top||y>=top+im.h))continue;
        const auto* row=im.p.data()+size_t(std::clamp(y-top,0,im.h-1))*im.w*im.c;
        auto* dest=&out.at(0,y);
        std::copy_n(row,size_t(im.w)*im.c,dest+size_t(left)*im.c);
        if(replicate){
            for(int x=0;x<left;++x)std::copy_n(row,im.c,dest+size_t(x)*im.c);
            for(int x=left+im.w;x<out.w;++x)std::copy_n(row+(im.w-1)*im.c,im.c,dest+size_t(x)*im.c);
        }
    }
    return out;
}
sms::Image arithmetic(sms::Image im,const Params& p){
    const int op=QStringList{"加","减","乘","除","绝对差"}.indexOf(p.value("operation","加"));
    if(op<0)throw std::runtime_error("未知图像运算");
    sms::Image operand;
    const bool fromFile=p.value("operand","常数")=="图像文件";
    const double value=number(p,"value",0,-1000,1000),factor=number(p,"factor",1,0,100000);
    if(fromFile){
        operand=sms::readImage(p.value("operand-file").toStdWString());
        if(operand.w!=im.w||operand.h!=im.h||(operand.c!=1&&operand.c!=im.c))
            throw std::runtime_error("右操作数须与当前图同尺寸，并具有相同通道数或为单色图");
    }else if(op==3&&value==0)throw std::runtime_error("除数不能为零");
    std::vector<double> scale(im.c,factor);
    if(op==3&&p.value("flat")=="乘以除数通道均值"){
        for(int c=0;c<im.c;++c){
            double mean=value;
            if(fromFile){
                double sum=0;for(size_t i=operand.c==1?0:c;i<operand.p.size();i+=operand.c)sum+=operand.p[i];
                mean=sum/(size_t(im.w)*im.h);
            }
            scale[c]*=mean;
        }
    }
    for(size_t i=0;i<im.p.size();++i){
        const double a=im.p[i],b=fromFile?operand.p[operand.c==im.c?i:i/im.c]:value;
        double v=0;
        switch(op){
        case 0:v=a+b;break;
        case 1:v=a-b;break;
        case 2:v=a*b;break;
        case 3:v=b==0?0:a/b;break;
        case 4:v=std::abs(a-b);break;
        }
        im.p[i]=float(v*scale[i%im.c]);
    }
    return im;
}

// Fit I(theta) = a + b*cos(2 theta) + c*sin(2 theta) by QR.
// The design matrix is shared by every pixel, including irregular angle sets.
sms::Image polarization(sms::Image first,const Params& p){
    std::array<sms::Image,6> planes;
    planes[0]=std::move(first);
    const int w=planes[0].w,h=planes[0].h;
    double q[3][6]{},r[3][3]{},design[3][6]{};
    for(int i=0;i<6;++i){
        const QString n=QString::number(i+1);
        if(i)planes[i]=sms::readImage(p.value("plane"+n).toStdWString());
        if(planes[i].w!=w||planes[i].h!=h||planes[i].c!=1)
            throw std::runtime_error("六幅图须为同尺寸、已配准、同曝光标度的单色图");
        const double t=number(p,"angle"+n,i*30,-360,360)*sms::pi/90;
        design[0][i]=1;design[1][i]=std::cos(t);design[2][i]=std::sin(t);
    }
    for(int j=0;j<3;++j){
        std::copy_n(design[j],6,q[j]);
        for(int k=0;k<j;++k){
            r[k][j]=std::inner_product(q[k],q[k]+6,q[j],0.);
            for(int i=0;i<6;++i)q[j][i]-=r[k][j]*q[k][i];
        }
        r[j][j]=std::sqrt(std::inner_product(q[j],q[j]+6,q[j],0.));
        if(r[j][j]<1.e-5)throw std::runtime_error("检偏角过于集中，无法独立求解偏振分量");
        for(auto& v:q[j])v/=r[j][j];
    }
    const double floor=number(p,"floor",.001,0,1);
    const int mode=QStringList{"线偏振度（比例）","偏振角（半周归一化）","总强度 I","拟合残差 RMS"}.indexOf(p.value("map","线偏振度（比例）"));
    if(mode<0)throw std::runtime_error("未知偏振输出量");
    sms::Image out(w,h,1);
    #pragma omp parallel for if(w*h>350000)
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        double fit[3]{},data[6];
        for(int i=0;i<6;++i)data[i]=planes[i].at(x,y);
        for(int j=2;j>=0;--j){
            double t=std::inner_product(q[j],q[j]+6,data,0.);
            for(int k=j+1;k<3;++k)t-=r[j][k]*fit[k];
            fit[j]=t/r[j][j];
        }
        const auto [a,b,c]=fit;
        if(!(a>floor))continue;
        const double polarized=std::hypot(b,c);
        double result=0;
        if(mode==0)result=polarized/a;
        else if(mode==1&&polarized>a*1e-7){
            const double phase=std::atan2(c,b)/(2*sms::pi);
            result=phase-std::floor(phase);
        }else if(mode==2)result=2*a;
        else if(mode==3){
            for(int i=0;i<6;++i){const double d=data[i]-a-b*design[1][i]-c*design[2][i];result+=d*d;}
            result=std::sqrt(result/6);
        }
        out.at(x,y)=float(result);
    }
    return out;
}
int fftSize(int n){return int(std::bit_ceil(unsigned(n)));}
int reflect(int x,int n){if(n==1)return 0;const int period=2*n-2;x%=period;if(x<0)x+=period;return x<n?x:period-x;}
sms::Image fourier(sms::Image im,bool spectrum,const Params& p){
    if(spectrum)im=sms::gray(std::move(im));
    const double fx=number(p,"fx",.125,-.5,.5),fy=number(p,"fy",0,-.5,.5);
    const double sigma=number(p,"band",.01,.0001,.25),strength=number(p,"strength",1,0,1);
    struct Peak {double fx,fy,sigma,amount;};
    std::vector<Peak> peaks;
    auto add=[&](double x,double y,double width,double amount){
        if(!amount)return;
        if(x==0&&y==0)throw std::runtime_error("请选择直流中心以外的噪声频率");
        for(const auto& a:peaks)for(double sign:{-1.,1.})
            if(std::hypot(std::remainder(x-sign*a.fx,1.),std::remainder(y-sign*a.fy,1.))<1e-7)return;
        peaks.push_back({x,y,width,amount});
    };
    if(!spectrum){
        const auto text=p.value("notches");
        if(!text.isEmpty()){
            const auto doc=QJsonDocument::fromJson(text.toUtf8());
            if(!doc.isArray())throw std::runtime_error("请重新选择频谱中的噪声峰");
            for(auto element:doc.array()){
                auto item=element.toObject();
                if(!item.value("on").toBool(true))continue;
                double x=item.value("fx").toDouble(2),y=item.value("fy").toDouble(2);
                double width=item.value("band").toDouble(),amt=item.value("strength").toDouble(-1);
                if(std::abs(x)>.5||std::abs(y)>.5||width<.0001||width>.25||amt<0||amt>1)
                    throw std::runtime_error("噪声峰参数超出范围，请重新选择");
                add(x,y,width,amt);
            }
        }
        add(fx,fy,sigma,strength);
        if(peaks.empty()){
            if(p.value("show-removed")=="1")std::fill(im.p.begin(),im.p.end(),.5f);
            return im;
        }
    }
    // Preserve the existing frequency grid for saved recipes. With reflection
    // enabled, extend both sides by about three spatial standard deviations.
    const auto boundary=p.value("boundary","native");
    if(boundary!="native"&&boundary!="reflect")throw std::runtime_error("未知傅里叶边界处理方式");
    int margin=0;
    if(!spectrum&&boundary=="reflect"){
        for(const auto& peak:peaks)margin=std::max(margin,std::clamp(int(std::ceil(.48/peak.sigma)),8,128));
    }
    const int w=fftSize(im.w+2*margin),h=fftSize(im.h+2*margin);
    const int left=margin?(w-im.w)/2:0,top=margin?(h-im.h)/2:0;
    std::vector<solar::Complex> bins(size_t(w)*h);
    std::vector<float> gain;
    if(!spectrum){
        gain.resize(bins.size());
        // Squared wrapped distances are separable. Compute them once per
        // row/column instead of four remainder calls per peak and pixel.
        auto axis=[](int count,double frequency){
            std::vector<std::array<double,2>> distances(count);
            for(int i=0;i<count;++i){
                const double a=std::remainder(double(i)/count-frequency,1.);
                const double b=std::remainder(double(i)/count+frequency,1.);
                distances[i]={a*a,b*b};
            }
            return distances;
        };
        struct Kernel {std::vector<std::array<double,2>> x,y;double scale,amount;};
        std::vector<Kernel> kernels;
        for(const auto& peak:peaks)
            kernels.push_back({axis(w,peak.fx),axis(h,peak.fy),2*peak.sigma*peak.sigma,peak.amount});
        #pragma omp parallel for if(w*h>350000)
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            double k=1;
            for(const auto& kernel:kernels){
                const auto& dx=kernel.x[x];const auto& dy=kernel.y[y];
                const double d=std::min(dx[0]+dy[0],dx[1]+dy[1]);
                if(d<40*kernel.scale)k*=1-kernel.amount*std::exp(-d/kernel.scale);
            }
            gain[size_t(y)*w+x]=float(k);
        }
        gain[0]=1;
    }
    for(int c=0;c<im.c;++c){
        for(int y=0;y<h;++y)for(int x=0;x<w;++x)bins[size_t(y)*w+x]=im.at(reflect(x-left,im.w),reflect(y-top,im.h),c);
        solar::fft2(bins,w,h,false);
        if(spectrum){
            sms::Image out(w,h,1);float peak=0;
            for(int y=0;y<h;++y)for(int x=0;x<w;++x){const float v=float(std::log1p(std::norm(std::complex<double>(bins[size_t(y)*w+x]))));
                out.at((x+w/2)%w,(y+h/2)%h)=v;peak=std::max(peak,v);}
            if(peak>0)for(auto& v:out.p)v/=peak;
            return out;
        }
        bool residual=p.value("show-removed")=="1";
        for(size_t i=0;i<bins.size();++i)bins[i]*=residual?1-gain[i]:gain[i];
        solar::fft2(bins,w,h,true);
        for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x){
            const auto value=bins[size_t(y+top)*w+x+left].real();
            im.at(x,y,c)=residual?.5f+value*4:value;
        }
    }
    return im;
}
sms::Image psf(const Params& p){
    const int r=int(number(p,"radius",12,1,64));sms::Image out(2*r+1,2*r+1);
    const double aperture=number(p,"aperture",250,10,9999)*.001,lambda=number(p,"wave",550,300,20000)*1e-9;
    const double scale=number(p,"sampling",.15,.01,10)*sms::pi/(180.*3600),e=number(p,"obstruction",.30,0,.95);
    double sum=0;
    for(int y=-r;y<=r;++y)for(int x=-r;x<=r;++x){
        const double q=sms::pi*aperture*scale*std::hypot(x,y)/lambda;
        const double a=q==0?1:2*(std::cyl_bessel_j(1.,q)-e*std::cyl_bessel_j(1.,e*q))/(q*(1-e*e));
        sum+=out.at(x+r,y+r)=float(a*a);
    }
    for(auto& v:out.p)v=float(v/sum);return out;
}
sms::Image convolve(const sms::Image& src,const QString& path){
    const auto k=sms::readImage(path.toStdWString());
    if(k.c!=1||k.w>129||k.h>129||!(k.w%2)||!(k.h%2))throw std::runtime_error("PSF 需要奇数宽高的单通道图像，每边最多 129 px");
    const double sum=std::accumulate(k.p.begin(),k.p.end(),0.);
    if(!std::isfinite(sum)||sum<=0||*std::min_element(k.p.begin(),k.p.end())<0)throw std::runtime_error("PSF 应为非负强度且总和大于零");
    const int side=fftSize(std::max(k.w,k.h)+96),tw=side-k.w+1,th=side-k.h+1;
    std::vector<solar::Complex> transfer(size_t(side)*side);
    for(int y=0;y<k.h;++y)for(int x=0;x<k.w;++x)transfer[size_t(y)*side+x]=float(k.at(x,y)/sum);
    solar::fft2(transfer,side,side,false,false);sms::Image out(src.w,src.h,src.c);
    #pragma omp parallel for if(src.p.size()>350000)
    for(int tile=0;tile<(src.h+th-1)/th;++tile){
        const int top=tile*th;std::vector<solar::Complex> buf(transfer.size());
        for(int left=0;left<src.w;left+=tw)for(int c=0;c<src.c;++c){
            for(int y=0;y<side;++y)for(int x=0;x<side;++x)buf[size_t(y)*side+x]=src.at(std::clamp(left+x-k.w/2,0,src.w-1),std::clamp(top+y-k.h/2,0,src.h-1),c);
            solar::fft2(buf,side,side,false,false);for(size_t i=0;i<buf.size();++i)buf[i]*=transfer[i];solar::fft2(buf,side,side,true,false);
            for(int y=0;y<std::min(th,src.h-top);++y)for(int x=0;x<std::min(tw,src.w-left);++x)
                out.at(left+x,top+y,c)=buf[size_t(y+k.h-1)*side+x+k.w-1].real();
        }
    }
    return out;
}
}
sms::Image panelFilter(sms::Image image,const QString& op,const Params& p){
    if(op=="resize"){
        const auto mode=p.value("resize-mode","scale");
        if(mode!="scale"&&mode!="dimensions")throw std::runtime_error("未知缩放尺寸方式");
        return resample(image,p,mode=="dimensions",true);
    }
    if(op=="panel-perspective")return perspective(image,p);
    if(op=="panel-resample"||op=="panel-dimensions")return resample(image,p,op=="panel-dimensions");
    if(op=="panel-levels")return levels(std::move(image),p);
    if(op=="panel-canvas")return canvas(image,p);
    if(op=="panel-clone"){
        const int sx=int(number(p,"x1",0,0,image.w-1)),sy=int(number(p,"y1",0,0,image.h-1));
        const int dx=int(number(p,"x2",1,0,image.w-1)),dy=int(number(p,"y2",0,0,image.h-1));
        const double r=number(p,"radius",8,.5,2048),edge=r*number(p,"feather",30,0,100)/100;
        const double opacity=number(p,"opacity",100,0,100)/100;
        if(opacity==0||(sx==dx&&sy==dy))return image;
        const int reach=int(std::ceil(r));
        const int l=std::max({-reach,-sx,-dx}),u=std::max({-reach,-sy,-dy});
        const int right=std::min({reach,image.w-1-sx,image.w-1-dx}),bottom=std::min({reach,image.h-1-sy,image.h-1-dy});
        // Snapshot only the sampled region so overlapping strokes cannot feed back.
        const auto patch=sms::crop(image,{sx+l,sy+u,right-l+1,bottom-u+1});
        for(int y=u;y<=bottom;++y)for(int x=l;x<=right;++x){
            const double dist=std::hypot(x,y);if(dist>r)continue;
            const double alpha=opacity*(edge>0?std::min(1.,(r-dist)/edge):1.);
            for(int c=0;c<image.c;++c){
                auto& v=image.at(dx+x,dy+y,c);
                const float sampled=patch.at(x-l,y-u,c);
                v=alpha==1?sampled:float(v+(double(sampled)-v)*alpha);
            }
        }
        return image;
    }
    if(op=="panel-arithmetic")return arithmetic(std::move(image),p);
    if(op=="panel-swap"){
        const auto order=p.value("order","RGB");
        if(image.c!=3||!QStringList{"RGB","RBG","GRB","GBR","BRG","BGR"}.contains(order))
            throw std::runtime_error("通道交换需要 RGB 图像和有效的三个通道顺序");
        const QString rgb="RGB";const int r=rgb.indexOf(order[0]),g=rgb.indexOf(order[1]),b=rgb.indexOf(order[2]);
        for(size_t i=0;i<image.p.size();i+=3){
            const float v[]={image.p[i],image.p[i+1],image.p[i+2]};
            image.p[i]=v[r];image.p[i+1]=v[g];image.p[i+2]=v[b];
        }
        return image;
    }
    if(op=="panel-polarization")return polarization(std::move(image),p);
    if(op=="panel-spectrum"||op=="panel-notch")return fourier(std::move(image),op=="panel-spectrum",p);
    if(op=="panel-psf")return psf(p);
    if(op=="panel-psf-apply")return convolve(image,p.value("psf-file"));
    if(op=="panel-kernel"){
        sms::SharpenKernel k;const double divisor=number(p,"divisor",1,.001,99999);k.offset=float(number(p,"offset",0,-1,1));
        for(int y=0;y<5;++y)for(int x=0;x<5;++x)k.weights[y*5+x]=float(number(p,QString("k%1%2").arg(y).arg(x),x==2&&y==2?1:0,-999,999)/divisor);
#ifdef PP_RUST_SHARPEN
        PpSpatial settings{};
        settings.mode=PP_SPATIAL_KERNEL;
        settings.offset=k.offset;
        std::copy_n(std::begin(k.weights),25,settings.weights);
        return pp::rust::spatial(std::move(image),settings);
#else
        sms::sharpen(image,k);return image;
#endif
    }
    throw std::runtime_error("未知的滤镜");
}
