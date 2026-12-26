#include "menu_processing.h"
#include "sequence.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <QFile>
#include <QFileInfo>
#include <QXmlStreamReader>
#include "observation.h"
#include "rust_post.h"

namespace {
int integer(const Params& p,const char* key,int initial,int low,int high){
    const double value=number(p,key,initial,low,high);
    if(value!=std::floor(value))throw std::runtime_error("像素数和迭代数必须为整数");
    return int(value);
}
}

static Params readMeasurement(const QString& xml){
    QFile file(xml);
    if(!file.open(QIODevice::ReadOnly)||file.size()>4*1024*1024)throw std::runtime_error("请选择相应图像的 WinJUPOS .ims.xml 文件");
    QXmlStreamReader reader(&file);
    if(!reader.readNextStartElement()||reader.name()!=u"WinJUPOS"||!reader.readNextStartElement()||reader.name()!=u"ImageMeasurementSettings")
        throw std::runtime_error("文件缺少 WinJUPOS 图像测量数据");
    QMap<QString,QString> values;
    while(reader.readNextStartElement()){
        const QString key=reader.name().toString();
        values[key]=reader.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
    }
    while(!reader.atEnd())reader.readNext();
    if(reader.hasError())throw std::runtime_error("WinJUPOS 测量 XML 不完整");
    return values;
}
Params measurementGeometry(const QString& input,const Params& original){
    Params p=original;auto path=p.value("preset");if(path.isEmpty())return p;
    if(path.endsWith(".ims",Qt::CaseInsensitive))path+=".xml";
    const auto xml=readMeasurement(path);
    if(sms::isImagePath(input.toStdWString())&&QFileInfo(xml.value("FileName")).fileName().compare(QFileInfo(input).fileName(),Qt::CaseInsensitive))
        throw std::runtime_error("测量记录的原图名称与输入不一致");
    if(xml.value("MirroredInvertedImage").compare("True",Qt::CaseInsensitive)==0||std::abs(xml.value("DistanceRatioXToYOfSensorElements","1").toDouble()-1)>.00001)
        throw std::runtime_error("该测量使用镜像或非方形像素，请在工作台重新拟合轮廓");
    const QMap<QString,QString> fields{{"cx","CenterXPixel"},{"cy","CenterYPixel"},{"radius","EquatorialRadiusPixel"},{"pa","RotationAngleDeg"},{"latitude","DeclinationOfEarthOnPlanetDeg"},{"ratio","q"}};
    for(auto it=fields.begin();it!=fields.end();++it){
        bool ok;const auto value=xml.value(it.value()).toDouble(&ok);if(!ok||!std::isfinite(value))throw std::runtime_error(("测量缺少有效值 "+it.value()).toStdString());
        p[it.key()]=QString::number(value,'g',15);
    }
    return p;
}
void importMeasurementTime(const QString& input,const QString& xml,sms::Observation& obs,QJsonObject* record){
    const QString file=xml.isEmpty()?input+".ims.xml":xml;const auto values=readMeasurement(file);
    if(input.isEmpty()||QFileInfo(values.value("FileName")).fileName().compare(QFileInfo(input).fileName(),Qt::CaseInsensitive)!=0)
        throw std::runtime_error("测量记录的原图名称与输入不一致");
    bool ok=false;const double jd=values.value("JulianDateUT").toDouble(&ok);
    if(!ok||!std::isfinite(jd)||jd<1721425.5||jd>=5373484.5)throw std::runtime_error("无效的儒略日 UT");
    const auto ticks=uint64_t(std::llround((static_cast<long double>(jd)-1721425.5L)*864000000000.L));
    if(!sms::validUtcTicks(ticks))throw std::runtime_error("WinJUPOS 测量时间越界");
    obs=sms::referenceObservation(obs,ticks,"WinJUPOS JulianDateUT");
    if(record){(*record)["measurement"]=QFileInfo(file).absoluteFilePath();(*record)["image"]=values.value("FileName");
        (*record)["body"]=values.value("Body");(*record)["julian_date_ut"]=values.value("JulianDateUT");(*record)["utc"]=QString::fromStdString(sms::utcString(ticks));}
}
namespace {
sms::Image reorient(sms::Image im,const QString& mode){
    const bool right=mode=="右转 90°",left=mode=="左转 90°",half=mode=="旋转 180°";
    const bool flipX=mode=="水平镜像",flipY=mode=="垂直镜像";
    if(!right&&!left&&!half&&!flipX&&!flipY)throw std::runtime_error("无效的图像方向");
    // Mirrors and half turns keep the original buffer. Swap whole pixels
    // so a reversal never reverses the order of their colour channels.
    if(half||flipX||flipY){
        const auto stride=size_t(im.w)*im.c;
        if(flipY){
            for(int y=0;y<im.h/2;++y){
                auto first=im.p.begin()+y*stride;
                std::swap_ranges(first,first+stride,im.p.begin()+(im.h-1-y)*stride);
            }
        }else{
            const int rows=half?1:im.h;
            const auto pixels=half?size_t(im.w)*im.h:size_t(im.w);
            for(int y=0;y<rows;++y){
                auto* row=im.p.data()+y*stride;
                for(size_t x=0;x<pixels/2;++x){
                    auto* leftPixel=row+x*im.c;
                    auto* rightPixel=row+(pixels-1-x)*im.c;
                    for(int c=0;c<im.c;++c)std::swap(leftPixel[c],rightPixel[c]);
                }
            }
        }
        return im;
    }
    sms::Image out(im.h,im.w,im.c);
    for(int y=0;y<out.h;++y)for(int x=0;x<out.w;++x){
        const int sx=right?y:im.w-1-y,sy=right?im.h-1-x:x;
        std::copy_n(&im.p[(size_t(sy)*im.w+sx)*im.c],im.c,&out.at(x,y));
    }
    return out;
}
sms::Image bin(const sms::Image& im,const Params& p){
    const int factor=integer(p,"factor",2,1,16);
    if(im.w<factor||im.h<factor)throw std::runtime_error("素材小于一个合像素单元");
    const auto mode=p.value("mode","平均");if(mode!="平均"&&mode!="求和")throw std::runtime_error("无效的合像素模式");
    sms::Image out(im.w/factor,im.h/factor,im.c);
    const double divisor=mode=="平均"?factor*factor:1;
    #pragma omp parallel for if(im.p.size()>400000)
    for(int y=0;y<out.h;++y)for(int x=0;x<out.w;++x){
        double sum[3]{};
        for(int j=0;j<factor;++j)for(int i=0;i<factor;++i)
            for(int c=0;c<im.c;++c)sum[c]+=im.at(x*factor+i,y*factor+j,c);
        for(int c=0;c<im.c;++c)out.at(x,y,c)=float(sum[c]/divisor);
    }
    return out;
}
sms::Image median(sms::Image im,const Params& p,bool impulse){
    const int radius=integer(p,"radius",1,1,3);
    const float threshold=float(number(p,"threshold",.05,0,1));
#ifdef PP_RUST_SHARPEN
    PpSpatial settings{};
    settings.mode=impulse?PP_SPATIAL_IMPULSE:PP_SPATIAL_MEDIAN;
    settings.radius=radius;
    settings.threshold=threshold;
    return pp::rust::spatial(std::move(im),settings);
#else
    sms::Image out(im.w,im.h,im.c);
    #pragma omp parallel for if(im.p.size()>150000)
    for(int y=0;y<im.h;++y){
        std::array<float,49> neighbors;
        for(int x=0;x<im.w;++x)for(int ch=0;ch<im.c;++ch){
            if(radius==1&&x>0&&x+1<im.w&&y>0&&y+1<im.h){
                // With three sorted rows, take the median of the largest low,
                // the middle median and the smallest high.
                auto order=[](float& a,float& b){if(a>b)std::swap(a,b);};
                float lo[3],mid[3],hi[3];
                for(int j=0;j<3;++j){
                    const float* row=&im.p[(size_t(y+j-1)*im.w+x-1)*im.c+ch];
                    lo[j]=row[0];mid[j]=row[im.c];hi[j]=row[2*im.c];
                    order(lo[j],mid[j]);order(mid[j],hi[j]);order(lo[j],mid[j]);
                }
                order(mid[0],mid[1]);order(mid[1],mid[2]);order(mid[0],mid[1]);
                float a=std::max({lo[0],lo[1],lo[2]}),b=mid[1],c=std::min({hi[0],hi[1],hi[2]});
                order(a,b);order(b,c);order(a,b);
                const float v=im.at(x,y,ch);out.at(x,y,ch)=impulse&&std::abs(v-b)<=threshold?v:b;continue;
            }
            int n=0;
            for(int j=-radius;j<=radius;++j)for(int i=-radius;i<=radius;++i)
                neighbors[n++]=im.at(std::clamp(x+i,0,im.w-1),std::clamp(y+j,0,im.h-1),ch);
            auto mid=neighbors.begin()+n/2;std::nth_element(neighbors.begin(),mid,neighbors.begin()+n);
            const float original=im.at(x,y,ch);
            out.at(x,y,ch)=impulse&&std::abs(original-*mid)<=threshold?original:*mid;
        }
    }
    return out;
#endif
}

sms::Image bilateral(sms::Image image,const Params& p){
    const int radius=integer(p,"radius",2,1,12);
    const float sigma=float(number(p,"sigma",1.5,.1,16)),range=float(number(p,"range",.10,.001,4));
#ifdef PP_RUST_SHARPEN
    PpSpatial settings{};
    settings.mode=PP_SPATIAL_BILATERAL;settings.radius=radius;
    settings.sigma=sigma;settings.range=range;
    return pp::rust::spatial(std::move(image),settings);
#else
    sms::Image result(image.w,image.h,image.c);
    #pragma omp parallel for if(image.p.size()>150000)
    for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x)for(int c=0;c<image.c;++c){
        const double center=image.at(x,y,c);
        double sum=0,total=0;
        for(int dy=-radius;dy<=radius;++dy)for(int dx=-radius;dx<=radius;++dx){
            const double v=image.at(std::clamp(x+dx,0,image.w-1),std::clamp(y+dy,0,image.h-1),c);
            const double delta=(v-center)/range;
            const auto w=std::exp(-.5*((dx*dx+dy*dy)/(double(sigma)*sigma)+delta*delta));
            sum+=w*v;total+=w;
        }
        result.at(x,y,c)=float(sum/total);
    }
    return result;
#endif
}
}

sms::Image menuImage(sms::Image im,const QString& op,const Params& p){
    if(op=="menu-orient")return reorient(std::move(im),p.value("orientation","水平镜像"));
    if(op=="menu-bin")return bin(im,p);
    if(op=="menu-resize"){
        const double scale=number(p,"scale",100,1,800)/100;
        return sms::resize(im,std::max(1,int(std::lround(im.w*scale))),std::max(1,int(std::lround(im.h*scale))));
    }
    if(op=="menu-translate"||op=="menu-rotate"){
        const auto sampling=p.value("sampling","双线性");
        if(sampling!="双线性"&&sampling!="双三次")throw std::runtime_error("无效的重采样方式");
        const auto interp=sampling=="双线性"?sms::Resampling::Linear:sms::Resampling::Cubic;
        return sms::warpRigid(im,{-float(number(p,"x",0,-32000,32000)),-float(number(p,"y",0,-32000,32000))},
                              -float(number(p,"angle",0,-180,180)),interp);
    }
    if(op=="menu-gaussian"){
        const float sigma=float(number(p,"sigma",1,0,12));
#ifdef PP_RUST_SHARPEN
        PpSpatial settings{};
        settings.mode=PP_SPATIAL_GAUSSIAN;settings.sigma=sigma;
        return pp::rust::spatial(std::move(im),settings);
#else
        return sms::blur(im,sigma);
#endif
    }
    if(op=="menu-median"||op=="menu-impulse"||op=="denoise")return median(std::move(im),p,op=="menu-impulse");
    if(op=="bilateral")return bilateral(std::move(im),p);
    if(op=="menu-vancittert"){
        const int iterations=integer(p,"iterations",4,0,40);const double step=number(p,"relax",.6,.01,1);
        const float sigma=float(number(p,"sigma",1,.1,8));sms::Image estimate=im;
        for(int i=0;i<iterations;++i){
            auto blurred=sms::blur(estimate,sigma);
            for(size_t k=0;k<im.p.size();++k)estimate.p[k]+=float(step*(im.p[k]-blurred.p[k]));
        }
        return estimate;
    }
    if(op=="menu-invert"){for(auto& v:im.p)v=1.f-v;return im;}
    if(op=="menu-gamma"){
        const double gamma=number(p,"gamma",1,.05,10),gain=number(p,"gain",1,0,16),offset=number(p,"offset",0,-1,1);
#ifdef PP_RUST_SHARPEN
        PpStretch stretch{};
        stretch.mode=PP_STRETCH_GAMMA;stretch.gamma=gamma;stretch.gain=gain;stretch.offset=offset;
        return pp::rust::stretch(std::move(im),stretch);
#else
        const double exponent=1./gamma;
        for(auto& v:im.p)v=float(gain*std::copysign(std::pow(std::abs(double(v)),exponent),v)+offset);
        return im;
#endif
    }
    if(op=="menu-rgb-gain"||op=="menu-saturation"){
        if(im.c!=3)throw std::runtime_error("此处理需要 RGB 图像");
        const double gains[]={number(p,"red",1,0,8),number(p,"green",1,0,8),number(p,"blue",1,0,8)};
        const double s=number(p,"saturation",1,0,4);
        if(op=="menu-rgb-gain"){
            for(size_t i=0;i<im.p.size();i+=3)for(int c=0;c<3;++c)im.p[i+c]=float(im.p[i+c]*gains[c]);
            return im;
        }
        if(s==1)return im;
        for(size_t i=0;i<im.p.size();i+=3){
            const double l=.2126*im.p[i]+.7152*im.p[i+1]+.0722*im.p[i+2];
            for(int c=0;c<3;++c)im.p[i+c]=float(l+s*(im.p[i+c]-l));
        }
        return im;
    }
    if(op=="menu-threshold"){
        auto mono=sms::gray(std::move(im));const double cutoff=number(p,"cutoff",.25,0,1);
        for(auto& v:mono.p)v=v>=cutoff?1.f:0.f;
        return mono;
    }
    throw std::runtime_error("未知的图像处理程序");
}
