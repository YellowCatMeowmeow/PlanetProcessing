#include "solar.hpp"
#include "fourier.hpp"
#include <ppl.h>
#include <numbers>

namespace solar {
std::array<double,3> gradientColor(const std::vector<GradientStop>& stops,double value){
    if(stops.empty())return {value,value,value};
    value=std::clamp(value,0.,1.);
    if(value<=stops.front().position)return stops.front().color;
    auto hi=std::upper_bound(stops.begin(),stops.end(),value,
        [](double x,const GradientStop& stop){return x<stop.position;});
    if(hi==stops.end())return stops.back().color;
    const auto& low=*(hi-1);
    double t=(value-low.position)/std::max(1e-9,hi->position-low.position);
    const double midpoint=std::clamp(low.midpoint,.01,.99);
    t=t<midpoint?.5*t/midpoint:.5+.5*(t-midpoint)/(1-midpoint);
    std::array<double,3> rgb;
    for(int channel=0;channel<3;++channel)
        rgb[channel]=std::clamp(low.color[channel]*(1-t)+hi->color[channel]*t,0.,1.);
    return rgb;
}

// Display colors inspired by the red filaments, orange disk and pale plages
// in CHASE H-alpha imagery. The input is color-mapped after levels.
std::vector<GradientStop> xiheGradient(){
    const auto stop=[](double position,int r,int g,int b){
        return GradientStop{position,{r/255.,g/255.,b/255.},.5};
    };
    return {stop(0,0,0,0),stop(.06,64,0,0),stop(.16,132,1,1),stop(.26,178,2,1),
            stop(.312,198,12,2),stop(.36,222,40,3),stop(.40,238,68,4),
            stop(.44,251,98,7),stop(.476,252,132,16),stop(.512,253,168,63),
            stop(.564,254,209,136),stop(.64,255,241,202),stop(1,255,255,255)};
}

std::vector<GradientStop> haFourPointGradient(){
    // Bracket the disk level targeted by "Match disk" (0.38) with the
    // two interior stops. Leave room above the disk for plages and flares.
    return {{0.,{0.,0.,0.},.38},
            {.26,{169/255.,38/255.,3/255.},.46},
            {.46,{1.,177/255.,18/255.},.18},
            {1.,{1.,241/255.,206/255.},.5}};
}

std::vector<GradientStop> haCrimsonGradient(){
    return {{0.,{0.,0.,0.},.2887323943661972},
            {.26055045871559634,{.6470588445663452,0.,0.},.46},
            {.47155963302752296,{1.,177/255.,18/255.},.1874999999999999},
            {1.,{1.,1.,1.},.5}};
}

DiskTones diskTones(std::span<const float> pixels,int w,int h,int channels){
    if(w<32||h<32||(channels!=1&&channels!=3)||pixels.size()/channels!=size_t(w)*h)return {};
    const double scale=std::min(1.,640./std::max(w,h));
    Image sample(int(std::round(w*scale)),int(std::round(h*scale)));
    if(sample.w<32||sample.h<32)return {};
    for(int y=0;y<sample.h;++y)for(int x=0;x<sample.w;++x){
        const int sx=int((x+.5)*w/sample.w),sy=int((y+.5)*h/sample.h);
        const auto i=(size_t(sy)*w+sx)*channels;
        const float v=channels==1?pixels[i]:.2126f*pixels[i]+.7152f*pixels[i+1]+.0722f*pixels[i+2];
        sample.at(x,y)=std::isfinite(v)?std::clamp(v,0.f,1.f):0.f;
    }
    const auto disk=detectDisk(sample);
    if(!disk.valid||disk.r<18||std::min({disk.x,disk.y,sample.w-1-disk.x,sample.h-1-disk.y})<.98*disk.r)return {};
    std::vector<float> pool;
    size_t count=0;
    for(int y=0;y<sample.h;++y)for(int x=0;x<sample.w;++x){
        if(std::hypot(x-disk.x,y-disk.y)>.82*disk.r)continue;
        ++count;
        const float v=sample.at(x,y);
        if(v>1.e-6f&&v<.9995f)pool.push_back(v);
    }
    if(pool.size()<512||pool.size()<count*.85)return {};
    auto percentile=[&](int n){
        auto pos=pool.begin()+(pool.size()-1)*n/100;
        std::nth_element(pool.begin(),pos,pool.end());
        return double(*pos);
    };
    DiskTones result{percentile(10),percentile(50),percentile(90)};
    return result.valid()?result:DiskTones{};
}

std::vector<GradientStop> paletteGradient(Palette palette){
    if(palette==Palette::Custom)return Settings{}.gradient;
    std::vector<GradientStop> result;
    for(double v:{0.,.15,.30,.50,.70,.85,1.}){
        std::array<double,3> color={v,v,v};
        if(palette==Palette::Halpha)color={std::pow(v,.62),.48*std::pow(v,.95),.12*std::pow(v,1.30)};
        if(palette==Palette::Gold)color={std::pow(v,.65),.78*std::pow(v,.92),.20*std::pow(v,1.30)};
        if(palette==Palette::Red)color={std::pow(v,.68),.30*std::pow(v,1.10),.16*std::pow(v,1.35)};
        if(palette==Palette::CaK)color={.58*std::pow(v,1.12),.68*std::pow(v,.95),std::pow(v,.70)};
        result.push_back({v,color,.5});
    }
    return result;
}

// Interpolate the two halves with a monotone cubic. Beyond the robust anchors
// keep a proportional response, so a flare cannot set the exposure or turn into a plateau.
static double matchTones(double v,const DiskTones& a,const DiskTones& b){
    if(v<=a.low)return v*(b.low/a.low);
    if(v>=a.high)return v*(b.high/a.high);
    const double left=(b.mid-b.low)/(a.mid-a.low),right=(b.high-b.mid)/(a.high-a.mid);
    const double middle=2*left*right/(left+right);
    auto cubic=[v](double x0,double x1,double y0,double y1,double s0,double s1){
        const double t=(v-x0)/(x1-x0),u=1-t;
        return y0+(y1-y0)*t*t*(3-2*t)+(x1-x0)*t*u*(s0*u-s1*t);
    };
    return v<a.mid?cubic(a.low,a.mid,b.low,b.mid,std::min(b.low/a.low,2*left),middle):
                   cubic(a.mid,a.high,b.mid,b.high,middle,std::min(b.high/a.high,2*right));
}
static std::vector<std::array<float,3>> gradientTable(std::span<const GradientStop> stops,bool invert,double saturation,GradientLevels levels){
    if(!(levels.black>=0&&levels.white<=1&&levels.white>levels.black&&levels.gamma>=.05&&levels.gamma<=10&&
         levels.outputBlack>=0&&levels.outputBlack<=1&&levels.outputWhite>=0&&levels.outputWhite<=1))
        throw std::invalid_argument("上色色阶的输入白场必须大于黑场，输出端点必须在有效范围内");
    const std::vector<GradientStop> gradient(stops.begin(),stops.end());
    const auto& a=levels.source;
    const auto& b=levels.target;
    const bool adapt=a.valid()&&b.valid()&&a!=b;
    // Sharpening can legitimately leave float highlights above 1. Map these
    // before clipping when fitting a bright capture to a dimmer reference.
    const double range=adapt?std::clamp(a.high/b.high,1.,4.):1.;
    std::vector<std::array<float,3>> lut(size_t(std::ceil(range*65535))+1);
    for(size_t i=0;i<lut.size();++i){
        const double light=adapt?matchTones(double(i)/65535.,a,b):double(i)/65535.;
        double value=std::clamp((light-levels.black)/(levels.white-levels.black),0.,1.);
        if(levels.gamma!=1)value=std::pow(value,1./levels.gamma);
        value=std::lerp(levels.outputBlack,levels.outputWhite,value);
        const auto rgb=gradientColor(gradient,invert?1-value:value);
        const auto gray=.2126*rgb[0]+.7152*rgb[1]+.0722*rgb[2];
        for(int c=0;c<3;++c)lut[i][c]=float(std::clamp(gray+(rgb[c]-gray)*saturation,0.,1.));
    }
    return lut;
}
static size_t gradientIndex(float v,size_t length){
    if(!(v>0))return 0;
    return size_t(std::min(v*65535,float(length-1))+.5);
}
std::vector<float> colorize(std::span<const float> luminance,std::span<const GradientStop> stops,bool invert,double saturation,GradientLevels levels){
    const auto lut=gradientTable(stops,invert,saturation,levels);
    std::vector<float> output(luminance.size()*3);
    Concurrency::parallel_for(size_t(0),luminance.size(),[&](size_t i){
        const auto& color=lut[gradientIndex(luminance[i],lut.size())];
        std::copy(color.begin(),color.end(),output.begin()+3*i);
    });
    return output;
}

// The final palette of a movie is constant. Quantize the exact same float
// values as pixelCodes() once, without allocating a full float RGB per frame.
GradientCodes gradientCodes(std::span<const GradientStop> stops,bool invert,double saturation,GradientLevels levels){
    const auto lut=gradientTable(stops,invert,saturation,levels);
    GradientCodes codes(lut.size());
    for(size_t i=0;i<lut.size();++i)
        for(int c=0;c<3;++c)codes[i][c]=uint16_t(lut[i][c]*65535+.5);
    return codes;
}
RGB applyGradientCodes(const Image& image,const GradientCodes& codes){
    if(codes.size()<65536||codes.size()>4*65535+1)throw std::invalid_argument("Invalid movie gradient");
    RGB out{image.w,image.h,std::vector<uint16_t>(image.p.size()*3)};
    Concurrency::parallel_for(size_t(0),image.p.size(),[&](size_t i){
        const auto& color=codes[gradientIndex(image.p[i],codes.size())];
        std::copy(color.begin(),color.end(),out.p.begin()+3*i);
    });
    return out;
}

static int reflected(int coordinate,int length){
    if(length<=1)return 0;
    const int period=2*(length-1);
    coordinate%=period;
    if(coordinate<0)coordinate+=period;
    return coordinate<length?coordinate:period-coordinate;
}

// Undecimated a-trous B3-spline scaling: [1 4 6 4 1] / 16.
// Fractional steps also allow the same original-pixel scales in fast previews.
static Image splineSmooth(const Image& input,double step){
    Image horizontal(input.w,input.h),output(input.w,input.h);
    constexpr float weights[]={1/16.f,4/16.f,6/16.f,4/16.f,1/16.f};
    const int offsets[5]={int(std::floor(-2*step)),int(std::floor(-step)),0,
                          int(std::floor(step)),int(std::floor(2*step))};
    if(step==std::floor(step)){
        std::vector<std::array<int,5>> xs(input.w);
        for(int x=0;x<input.w;++x)for(int t=0;t<5;++t)xs[x][t]=reflected(x+offsets[t],input.w);
        Concurrency::parallel_for(0,input.h,[&](int y){
            const auto* row=input.p.data()+size_t(y)*input.w;
            for(int x=0;x<input.w;++x){
                double value=0;
                for(int t=0;t<5;++t)value+=double(weights[t])*row[xs[x][t]];
                horizontal.at(x,y)=float(value);
            }
        });
        Concurrency::parallel_for(0,input.h,[&](int y){
            std::array<const float*,5> rows;
            for(int t=0;t<5;++t)rows[t]=horizontal.p.data()+size_t(reflected(y+offsets[t],input.h))*input.w;
            for(int x=0;x<input.w;++x){
                double value=0;
                for(int t=0;t<5;++t)value+=double(weights[t])*rows[t][x];
                output.at(x,y)=float(value);
            }
        });
        return output;
    }
    const double fractions[5]={-2*step-offsets[0],-step-offsets[1],0,
                               step-offsets[3],2*step-offsets[4]};
    std::vector<std::array<int,5>> xa(input.w),xb(input.w),ya(input.h),yb(input.h);
    for(int x=0;x<input.w;++x)for(int tap=0;tap<5;++tap){xa[x][tap]=reflected(x+offsets[tap],input.w);xb[x][tap]=reflected(x+offsets[tap]+1,input.w);}
    for(int y=0;y<input.h;++y)for(int tap=0;tap<5;++tap){ya[y][tap]=reflected(y+offsets[tap],input.h);yb[y][tap]=reflected(y+offsets[tap]+1,input.h);}
    Concurrency::parallel_for(0,input.h,[&](int y){
        for(int x=0;x<input.w;++x){
            double value=0;
            for(int tap=0;tap<5;++tap){
                int a=xa[x][tap],b=xb[x][tap];
                value+=weights[tap]*(input.at(a,y)*(1-fractions[tap])+input.at(b,y)*fractions[tap]);
            }
            horizontal.at(x,y)=float(value);
        }
    });
    Concurrency::parallel_for(0,input.h,[&](int y){
        for(int x=0;x<input.w;++x){
            double value=0;
            for(int tap=0;tap<5;++tap){
                int a=ya[y][tap],b=yb[y][tap];
                value+=weights[tap]*(horizontal.at(x,a)*(1-fractions[tap])+horizontal.at(x,b)*fractions[tap]);
            }
            output.at(x,y)=float(value);
        }
    });
    return output;
}

static Image enhanceWaveletBands(const Image& input,double base,std::span<const double> gains,double adaptiveNoise){
    int levels=int(gains.size());
    while(levels>0&&gains[levels-1]==0)--levels;
    if(!levels)return input;
    Image current=input,output=input;
    double noiseSigma=0;
    for(int level=0;level<levels;++level){
        Image next=splineSmooth(current,base*std::exp2(level));
        if(level==0&&adaptiveNoise>0){
            std::vector<float> deviations;
            size_t stride=std::max<size_t>(1,input.p.size()/65536);
            for(size_t i=0;i<input.p.size();i+=stride)
                deviations.push_back(std::abs(current.p[i]-next.p[i]));
            auto middle=deviations.begin()+deviations.size()/2;
            std::nth_element(deviations.begin(),middle,deviations.end());
            noiseSigma=*middle/.67448975;
        }
        const double gain=gains[level];
        if(gain!=0){
            // Soft threshold only the added wavelet coefficients. The original
            // image is retained, so this control suppresses noise amplification.
            const double threshold=gain>0?noiseSigma*adaptiveNoise/100*3:0.;
            Concurrency::parallel_for(size_t(0),input.p.size(),[&](size_t i){
                double detail=current.p[i]-next.p[i];
                detail=std::copysign(std::max(0.,std::abs(detail)-threshold),detail);
                output.p[i]+=float(gain*detail);
            });
        }
        current=std::move(next);
    }
    return output;
}

Image waveletSharpen(const Image& input,double hfSize,double hfStrength,
                    double lfSize,double lfStrength,double adaptiveNoise){
    if(hfStrength<=0&&lfStrength<=0)return input;
    hfSize=std::clamp(hfSize,.05,64.);lfSize=std::clamp(lfSize,.05,64.);
    const double base=std::min({1.,hfSize,lfSize});
    const double hfLevel=std::log2(hfSize/base),lfLevel=std::log2(lfSize/base);
    std::array<double,12> gains{};
    for(int i=0;i<int(gains.size());++i){
        auto weight=[i](double target){return std::max(0.,1-std::abs(i-target));};
        gains[i]=std::max(0.,hfStrength/100*weight(hfLevel)+lfStrength/100*weight(lfLevel));
    }
    return enhanceWaveletBands(input,base,gains,adaptiveNoise);
}

Image waveletLayers(const Image& input,const std::array<double,6>& gainPercent,double adaptiveNoise){
    auto gains=gainPercent;
    for(auto& gain:gains)gain/=100;
    return enhanceWaveletBands(input,1.,gains,adaptiveNoise);
}

Image wienerDeconvolve(const Image& input,double strength,double psfSize){
    if(strength<=.0001)return input;
    constexpr int side=256,padding=32,core=side-2*padding;
    strength=std::clamp(strength,0.,6.);
    psfSize=std::clamp(psfSize,.05,6.);
    const double regularization=.08/(1+strength*strength);
    const double blend=std::min(1.,strength);
    std::vector<float> response(size_t(side)*side);
    for(int y=0;y<side;++y)for(int x=0;x<side;++x){
        double fx=double(std::min(x,side-x))/side,fy=double(std::min(y,side-y))/side;
        double h=std::exp(-2*std::numbers::pi*std::numbers::pi*psfSize*psfSize*(fx*fx+fy*fy));
        // H*/(|H|^2+K), normalised to unit DC response. A Gaussian PSF is
        // symmetric, hence H is real. Regularisation limits noise amplification.
        double filter=h*(1+regularization)/(h*h+regularization);
        response[size_t(y)*side+x]=float(1-blend+blend*filter);
    }
    Image output(input.w,input.h);
    const int columns=(input.w+core-1)/core,rows=(input.h+core-1)/core;
    Concurrency::parallel_for(0,columns*rows,[&](int tile){
        int left=(tile%columns)*core,top=(tile/columns)*core;
        std::vector<Complex> spectrum(size_t(side)*side);
        for(int y=0;y<side;++y)for(int x=0;x<side;++x)
            spectrum[size_t(y)*side+x]=input.at(reflected(left+x-padding,input.w),
                                               reflected(top+y-padding,input.h));
        // Parallelise independent tiles, not the FFT rows inside each tile.
        fft2(spectrum,side,side,false,false);
        for(size_t i=0;i<spectrum.size();++i)spectrum[i]*=response[i];
        fft2(spectrum,side,side,true,false);
        for(int y=0;y<core&&top+y<input.h;++y)
            for(int x=0;x<core&&left+x<input.w;++x)
                output.at(left+x,top+y)=spectrum[size_t(y+padding)*side+x+padding].real();
    });
    return output;
}

Image enhance(const Image& input,const Settings& settings){
    if(settings.sharpenMode==SharpenMode::Legacy){
        if(settings.sharpen<=.001)return input;
        Image fine=blur(input,settings.radius),coarse,output=input;
        if(settings.multiscale)coarse=blur(input,settings.radius*2.4);
        Concurrency::parallel_for(size_t(0),input.p.size(),[&](size_t i){
            output.p[i]+=float(settings.sharpen*(input.p[i]-fine.p[i]+
                               (settings.multiscale?.45*(fine.p[i]-coarse.p[i]):0)));
        });
        return output;
    }
    Image result=settings.noisePrefilter>.001?blur(input,settings.noisePrefilter):input;
    result=wienerDeconvolve(result,settings.wienerStrength,settings.psfSize);
    return waveletSharpen(result,settings.hfSize,settings.hfStrength,
                          settings.lfSize,settings.lfStrength,settings.adaptiveNoise);
}
}
