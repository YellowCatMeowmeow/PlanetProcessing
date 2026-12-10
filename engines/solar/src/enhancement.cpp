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

std::vector<float> colorize(std::span<const float> luminance,std::span<const GradientStop> stops,bool invert,double saturation){
    const std::vector<GradientStop> gradient(stops.begin(),stops.end());
    std::vector<std::array<float,3>> lut(65536);
    for(size_t i=0;i<lut.size();++i){
        const double value=double(i)/65535.;
        const auto rgb=gradientColor(gradient,invert?1-value:value);
        const auto gray=.2126*rgb[0]+.7152*rgb[1]+.0722*rgb[2];
        for(int c=0;c<3;++c)lut[i][c]=float(std::clamp(gray+(rgb[c]-gray)*saturation,0.,1.));
    }
    std::vector<float> output(luminance.size()*3);
    Concurrency::parallel_for(size_t(0),luminance.size(),[&](size_t i){
        const auto v=std::isnan(luminance[i])?0.f:std::clamp(luminance[i],0.f,1.f);
        const auto& color=lut[size_t(v*65535+.5)];
        std::copy(color.begin(),color.end(),output.begin()+3*i);
    });
    return output;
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
