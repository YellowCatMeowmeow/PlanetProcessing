#include "core.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <random>
#include <cstring>
using namespace sms;
static int checks=0;
static void expect(bool value,const char* text){++checks;if(!value)throw std::runtime_error(text);}
static float scene(float x,float y){return .35f+.08f*float(std::sin(2*pi*(.137*x+.081*y)))+.045f*float(std::cos(2*pi*(.223*x-.053*y)))+.15f*std::exp(-((x-51)*(x-51)+(y-49)*(y-49))/210.f);}
static double mse(const Image& a,const Image& b){double value=0;int n=0;for(int y=12;y<a.h-12;++y)for(int x=12;x<a.w-12;++x){double d=a.at(x,y)-b.at(x,y);value+=d*d;++n;}return value/n;}
static void saveSer(const fs::path& path,const std::vector<Image>& frames){std::vector<uint8_t> header(178);std::memcpy(header.data(),"LUCAM-RECORDER",14);auto put=[&](int offset,uint32_t n){for(int i=0;i<4;++i)header[offset+i]=uint8_t(n>>(8*i));};put(26,frames[0].w);put(30,frames[0].h);put(34,16);put(38,uint32_t(frames.size()));std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<char*>(header.data()),header.size());for(auto& frame:frames)for(float v:frame.p){uint16_t n=uint16_t(std::round(std::clamp(v,0.f,1.f)*65535));f.put(char(n));f.put(char(n>>8));}}
int main(){try{
    for(int side:{71,72})for(int channels:{1,3})for(auto method:{Resampling::Linear,Resampling::Cubic}){
        Image square(side,side,channels);
        for(size_t i=0;i<square.p.size();++i)square.p[i]=float(i+1)/32768;
        const auto rotated=warpRigid(square,{},90,method);
        expect(warpRigid(rotated,{},-90,method).p==square.p,"Opposite quarter turns must preserve every border pixel");
        Image rectangle(side,side+3,channels);
        for(size_t i=0;i<rectangle.p.size();++i)rectangle.p[i]=float(i+1)/32768;
        const auto flipped=warpRigid(rectangle,{},180,method);
        expect(warpRigid(flipped,{},180,method).p==rectangle.p,"Half turns must preserve rectangular images exactly");
    }
    auto directory=fs::path("test-output")/("sampling-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));fs::create_directories(directory);
    Image truth(96,96);for(int y=0;y<96;++y)for(int x=0;x<96;++x)truth.at(x,y)=scene(float(x),float(y));
    writeTiff(directory/"truth.tif",truth);
    for(float noise:{0.f,.01f}){
        std::mt19937 generator(45);std::normal_distribution<float> random(0,noise>0?noise:1.f);std::vector<Image> frames;Analysis known;known.reference=truth;
        for(int i=0;i<16;++i){float dx=(i%4)*.25f,dy=(i/4)*.25f;Image frame(96,96);for(int y=0;y<96;++y)for(int x=0;x<96;++x)frame.at(x,y)=scene(x-dx,y-dy)+(noise>0?random(generator):0);frames.push_back(std::move(frame));known.frames.push_back({uint32_t(i),1,{dx,dy,1},true});}
        auto path=directory/(noise==0?"analytic.ser":"analytic-noisy.ser");saveSer(path,frames);SerReader source(path);Options linear;linear.local=false;linear.threads=2;linear.resampling=Resampling::Linear;Options cubic=linear;cubic.resampling=Resampling::Cubic;
        auto a=Pipeline(source,linear).stack(known,16),b=Pipeline(source,cubic).stack(known,16);double ea=mse(truth,a.image),eb=mse(truth,b.image);std::cout<<"noise="<<noise<<" linear_mse="<<ea<<" cubic_mse="<<eb<<" ratio="<<eb/ea<<"\n";
        auto label=noise==0?"clean":"noisy";writeTiff(directory/(std::string(label)+"_linear.tif"),a.image);writeTiff(directory/(std::string(label)+"_cubic.tif"),b.image);
        expect(eb<ea*.8,noise==0?"Cubic preserves independently generated analytic detail":"Cubic improves known-scene MSE with independent Gaussian noise");
        expect(std::abs(mean(a.image)-mean(b.image))<.001,"Sampler switch preserves mean photometry");
        expect(std::all_of(b.image.p.begin(),b.image.p.end(),[](float v){return std::isfinite(v);}),"Cubic stack remains finite");
        {Options area=cubic;area.drizzle=3;Options super=area;super.cubicSupersampling=true;
         auto ar=Pipeline(source,area).stack(known,16),sr=Pipeline(source,super).stack(known,16);Image high(288,288);
         for(int y=0;y<high.h;++y)for(int x=0;x<high.w;++x)high.at(x,y)=scene((x+.5f)/3-.5f,(y+.5f)/3-.5f);
         double ae=mse(high,ar.image),se=mse(high,sr.image);std::cout<<"supersample_noise="<<noise<<" area_mse="<<ae<<" cubic3_mse="<<se<<"\n";
         expect(se<ae,"Cubic 3x coadd improves independently sampled analytic-scene error over square area drops");}
    }
    {Image step(64,64);for(int y=0;y<64;++y)for(int x=0;x<64;++x)step.at(x,y)=x<32?.1f:.9f;float lo=1,hi=0;for(float x=-2;x<66;x+=.03125f){float value=step.sample(x,31.27f,0,Resampling::Cubic);lo=std::min(lo,value);hi=std::max(hi,value);}expect(lo>=.1f-1e-7&&hi<=.9f+1e-7,"Limited cubic prevents dark/bright ringing at a sharp limb");}
    {Image constant(37,41,3,.42f);float maxError=0;for(float y=-1;y<42;y+=.37f)for(float x=-1;x<38;x+=.41f)maxError=std::max(maxError,std::abs(constant.sample(x,y,2,Resampling::Cubic)-.42f));expect(maxError<1e-7,"Constant RGB field is preserved including borders");expect(warpRigid(truth,{},0,Resampling::Cubic).p==truth.p,"Identity cubic warp preserves every input sample");}
    {std::vector<Image> frames;Analysis known;known.reference=Image(24,24);auto ramp=[](float x,float y){return .2f+.009f*x+.006f*y;};
     for(int y=0;y<24;++y)for(int x=0;x<24;++x)known.reference.at(x,y)=ramp(float(x),float(y));
     for(int i=0;i<32;++i){float dx=.19f*std::sin(i*1.7f),dy=.17f*std::cos(i*.9f);Image f(24,24);for(int y=0;y<24;++y)for(int x=0;x<24;++x)f.at(x,y)=ramp(x-dx,y-dy);frames.push_back(f);known.frames.push_back({uint32_t(i),1,{dx,dy,1},true});}
     auto path=directory/"biased-phase-ramp.ser";saveSer(path,frames);SerReader source(path);Options opt;opt.local=false;opt.threads=1;opt.drizzle=3;auto area=Pipeline(source,opt).stack(known,32);opt.cubicSupersampling=true;auto interpolated=Pipeline(source,opt).stack(known,32);double ea=0,ei=0;int n=0;
     for(int y=12;y<60;++y)for(int x=12;x<60;++x){float expected=ramp((x+.5f)/3-.5f,(y+.5f)/3-.5f);ea+=std::pow(area.image.at(x,y)-expected,2);ei+=std::pow(interpolated.image.at(x,y)-expected,2);++n;}
     std::cout<<"biased_phase_ramp_area_rms="<<std::sqrt(ea/n)<<" cubic3_rms="<<std::sqrt(ei/n)<<"\n";
     expect(std::sqrt(ei/n)<2e-5&&ei<ea*.01,"Affine scene with biased subpixel phases is reconstructed without area-drop stair-step grid");}
    {static const int table[4][4]={{0,1,1,2},{1,0,2,1},{1,2,0,1},{2,1,1,0}};for(int color=8;color<=11;++color){Image mosaic(17,19);for(int y=0;y<19;++y)for(int x=0;x<17;++x)mosaic.at(x,y)=.2f+.2f*table[color-8][(y%2)*2+x%2]+.001f*x+.002f*y;auto rgb=demosaic(mosaic,color);float maxError=0;for(int y=1;y<18;++y)for(int x=1;x<16;++x)for(int c=0;c<3;++c)maxError=std::max(maxError,std::abs(rgb.at(x,y,c)-(.2f+.2f*c+.001f*x+.002f*y)));expect(maxError<2e-7,"Fast Bayer reconstruction preserves affine channel fields and CFA parity");}}
    {Image rgb(47,43,3);for(int y=0;y<rgb.h;++y)for(int x=0;x<rgb.w;++x){float base=.4f+.1f*std::sin(x*.6f)*std::cos(y*.4f),color=((x+y)%2?.05f:-.05f);rgb.at(x,y,0)=base+color;rgb.at(x,y,2)=base-.5f*color;rgb.at(x,y,1)=base-(.2126f*color-.0722f*.5f*color)/.7152f;}auto original=gray(rgb);auto disabled=rgb;prefilterChroma(disabled,0);expect(disabled.p==rgb.p,"Zero chroma prefilter preserves pixels exactly");prefilterChroma(rgb,1);auto filtered=gray(rgb);float maximum=0;for(size_t i=0;i<filtered.p.size();++i)maximum=std::max(maximum,std::abs(filtered.p[i]-original.p[i]));expect(maximum<2e-7,"Prestack chroma filter preserves spatial luminance including real texture");expect(std::abs(rgb.at(23,21,0)-rgb.at(23,21,2))<.005f,"Prestack chroma filter suppresses false-color checkerboard");}
    {Image rgb(37,43,3);for(int y=0;y<rgb.h;++y)for(int x=0;x<rgb.w;++x)for(int c=0;c<3;++c)rgb.at(x,y,c)=scene(x+c*7.f,y-c*3.f);for(auto method:{Resampling::Linear,Resampling::Cubic})for(float y=-1;y<44;y+=.73f)for(float x=-1;x<38;x+=.61f){float values[3];rgb.samplePixel(x,y,values,method);for(int c=0;c<3;++c)expect(values[c]==rgb.sample(x,y,c,method),"Shared RGB sampler matches per-channel scalar interpolation exactly including clipped limbs");}}
    std::cout<<"sampling_output="<<utf8(fs::absolute(directory).wstring())<<"\n"<<checks<<" sampling assertions passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAILED: "<<e.what()<<"\n";return 1;}}
