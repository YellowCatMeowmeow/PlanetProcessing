#include "core.h"
#include <iostream>
#include <random>
#include <fstream>
#include <cstring>
#include <chrono>
#include <omp.h>
using namespace sms;
static int assertions=0;
static void expect(bool value,const char* text){++assertions;if(!value)throw std::runtime_error(text);}
static double mse(const Image& a,const Image& b,int border=16){double s=0;size_t n=0;for(int y=border;y<a.h-border;++y)for(int x=border;x<a.w-border;++x)for(int c=0;c<a.c;++c){double d=a.at(x,y,c)-b.at(x,y,c);s+=d*d;++n;}return s/n;}
static Image average(const std::vector<Image>& frames){Image out(frames[0].w,frames[0].h,frames[0].c);for(const auto& f:frames)for(size_t i=0;i<out.p.size();++i)out.p[i]+=f.p[i]/float(frames.size());return out;}
static void writeSer(const fs::path& path,const std::vector<Image>& frames){std::vector<uint8_t> header(178);std::memcpy(header.data(),"LUCAM-RECORDER",14);auto put=[&](int offset,uint32_t v){for(int k=0;k<4;++k)header[offset+k]=uint8_t(v>>(8*k));};put(26,frames[0].w);put(30,frames[0].h);put(34,16);put(38,uint32_t(frames.size()));std::ofstream file(path,std::ios::binary);file.write(reinterpret_cast<char*>(header.data()),header.size());for(const auto& f:frames)for(float v:f.p){uint16_t q=uint16_t(std::round(std::clamp(v,0.f,1.f)*65535));file.put(char(q));file.put(char(q>>8));}}
int main(){try{
    {
        // Scalar radix-2 reference, using the original twiddle lookup.
        std::mt19937 engine(274);
        std::uniform_real_distribution<float> sample(-1,1);
        for(int n=1;n<=4096;n*=2)for(bool inverse:{false,true}){
            std::vector<Complex> data(n);
            for(auto& value:data)value={sample(engine),sample(engine)};
            auto expected=data;
            for(int i=1,j=0;i<n;++i){
                int bit=n/2;
                while(j&bit){j^=bit;bit>>=1;}
                j^=bit;
                if(i<j)std::swap(expected[i],expected[j]);
            }
            for(int len=2;len<=n;len*=2){
                for(int k=0;k<len/2;++k){
                    const auto angle=-2*pi*(k*(n/len))/n;
                    Complex root{float(std::cos(angle)),float(std::sin(angle))};
                    if(inverse)root=std::conj(root);
                    for(int i=k;i<n;i+=len){
                        const auto x=expected[i],y=expected[i+len/2]*root;
                        expected[i]=x+y;expected[i+len/2]=x-y;
                    }
                }
            }
            if(inverse)for(auto& value:expected)value/=float(n);
            fft1(data.data(),n,inverse);
            expect(data==expected,"FFT differs from scalar reference");
        }
    }
    omp_set_num_threads(4);Options opt;
    Image constant(161,137,3);for(int y=0;y<constant.h;++y)for(int x=0;x<constant.w;++x)for(int c=0;c<3;++c)constant.at(x,y,c)=.2f+.25f*c;
    auto same=fourierReconstruct({constant,constant,constant},opt);float worst=0;for(size_t i=0;i<same.p.size();++i)worst=std::max(worst,std::abs(same.p[i]-constant.p[i]));expect(worst<2e-6f,"RGB constants and odd-size image borders preserve photometry");
    std::mt19937 rng(7033);std::normal_distribution<float> normal;
    std::vector<Image> random;
    for(int j=0;j<8;++j){Image f(161,137);for(auto& v:f.p)v=.4f+.02f*normal(rng);random.push_back(std::move(f));}
    opt.fourierPower=0;auto equal=fourierReconstruct(random,opt);expect(mse(equal,average(random),0)<1e-12,"Zero power equals the direct arithmetic average, including edges");
    opt.fourierPower=4;auto flat=fourierReconstruct(random,opt);Image truthFlat(161,137,1,.4f);double flatRatio=mse(flat,truthFlat)/mse(average(random),truthFlat);expect(flatRatio<1.3,"Frequency weighting stays bounded on noise-only data");
    struct Mode{double kx,ky,amplitude,phase;};std::vector<Mode> modes;
    for(int k=0;k<14;++k){double angle=.71*k,frequency=.045+.013*k;modes.push_back({2*pi*frequency*std::cos(angle),2*pi*frequency*std::sin(angle),.035+.01*(k%3),.47*k});}
    Image truth(192,160);for(int y=0;y<truth.h;++y)for(int x=0;x<truth.w;++x){double value=.48;for(auto mode:modes)value+=mode.amplitude*std::cos(mode.kx*x+mode.ky*y+mode.phase);truth.at(x,y)=float(value);}
    std::cout<<"{\"cases\":[";bool first=true;
    for(float noise:{.004f,.015f,.035f}){std::vector<Image> frames;
        // Analytic Gaussian PSF attenuation of continuous sinusoidal modes.
        // No tested resampler or reconstruction is used to create the inputs.
        for(int k=0;k<24;++k){Image frame(truth.w,truth.h);double angle=k*.83,cs=std::cos(angle),sn=std::sin(angle),major=1.7+.4*std::sin(k*.3),minor=.35+.2*(k%3);
            for(int y=0;y<frame.h;++y)for(int x=0;x<frame.w;++x){double value=.48;for(auto mode:modes){double u=cs*mode.kx+sn*mode.ky,v=-sn*mode.kx+cs*mode.ky;double transfer=std::exp(-.5*(major*major*u*u+minor*minor*v*v));value+=mode.amplitude*transfer*std::cos(mode.kx*x+mode.ky*y+mode.phase);}frame.at(x,y)=float(value)+noise*normal(rng);}frames.push_back(std::move(frame));}
        auto avg=average(frames),reconstruction=fourierReconstruct(frames,opt);double baseline=mse(avg,truth),restored=mse(reconstruction,truth);expect(restored<baseline*.9,"Frequency selection reduces error under varying anisotropic blur");
        fs::path directory=fs::path("test-output")/("fourier-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));fs::create_directories(directory);writeSer(directory/"analytic.ser",frames);SerReader source(directory/"analytic.ser");Options pipelineOptions;pipelineOptions.method=Options::Method::Fourier;pipelineOptions.local=false;pipelineOptions.threads=4;Analysis known;known.reference=truth;for(int k=0;k<24;++k)known.frames.push_back({uint32_t(k),1,{0,0,1},true});Pipeline pipeline(source,pipelineOptions);auto actual=pipeline.stack(known,24);double pipelineError=mse(actual.image,truth);expect(actual.fourierFrames==24&&pipelineError<baseline*.9,"Released residual-fusion pipeline reduces independent analytic PSF error");
        if(!first)std::cout<<",";first=false;std::cout<<"{\"noise\":"<<noise<<",\"average_mse\":"<<baseline<<",\"fourier_mse\":"<<restored<<",\"ratio\":"<<restored/baseline<<",\"pipeline_mse\":"<<pipelineError<<",\"pipeline_ratio\":"<<pipelineError/baseline<<"}";
        if(noise==.004f){omp_set_num_threads(1);auto serial=fourierReconstruct(frames,opt);omp_set_num_threads(4);expect(serial.p==reconstruction.p,"Fourier overlap-add is deterministic across thread counts");}
    }
    {std::atomic<bool> stop=true;bool threw=false;try{fourierReconstruct(random,opt,{},&stop);}catch(const std::exception& e){threw=std::string(e.what())=="Cancelled";}expect(threw,"Fourier cancellation propagates");}
    {bool threw=false;try{fourierReconstruct({constant,Image(32,32)},opt);}catch(...){threw=true;}expect(threw,"Mixed Fourier input dimensions rejected");}
    std::cout<<"],\"flat_noise_mse_ratio\":"<<flatRatio<<",\"assertions\":"<<assertions<<"}\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAILED: "<<e.what()<<"\n";return 1;}}
