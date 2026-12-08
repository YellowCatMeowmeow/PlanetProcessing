#ifndef _WIN32
#include "cli_arguments.h"
#endif
#include "core.h"
#include <fstream>
#include <iostream>
#include <iomanip>
#include <random>
#include <cstring>
#include <chrono>
using namespace sms;
static int run(int argc,wchar_t** argv){try{
    fs::path out=argc>1?fs::path(argv[1]):fs::path("test-output")/("grid-precision-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));int count=argc>2?std::stoi(argv[2]):50000;fs::create_directories(out);
    auto path=out/L"constant_rgb.ser";std::vector<uint8_t> header(178);std::memcpy(header.data(),"LUCAM-RECORDER",14);auto put=[&](int offset,uint32_t value){for(int i=0;i<4;++i)header[offset+i]=uint8_t(value>>(8*i));};put(18,100);put(26,16);put(30,12);put(34,16);put(38,1);
    {std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<char*>(header.data()),header.size());for(int i=0;i<16*12;++i)for(float v:{.23f,.51f,.73f}){uint16_t q=uint16_t(std::round(v*65535));f.put(char(q));f.put(char(q>>8));}}
    SerReader ser(path);Analysis a;a.reference=ser.frame(0);std::mt19937 rng(177);std::uniform_real_distribution<float> random(-.8f,.8f);for(int i=0;i<count;++i)a.frames.push_back({0,1,{random(rng),random(rng),1},true});
    Options o;o.local=false;o.threads=1;o.drizzle=3;auto r=Pipeline(ser,o).stack(a,count);writeTiff(out/L"constant_stack.tif",r.image);
    double error=0,phase[3][3][3]{};int samples[3][3]{};
    for(int y=6;y<r.image.h-6;++y)for(int x=6;x<r.image.w-6;++x){++samples[y%3][x%3];for(int c=0;c<3;++c){double d=r.image.at(x,y,c)-a.reference.at(4,4,c);phase[y%3][x%3][c]+=d;error=std::max(error,std::abs(d));}}
    double phaseError=0;for(int c=0;c<3;++c){double lo=1,hi=-1;for(int y=0;y<3;++y)for(int x=0;x<3;++x){double v=phase[y][x][c]/samples[y][x];lo=std::min(lo,v);hi=std::max(hi,v);}phaseError=std::max(phaseError,hi-lo);}
    std::cout<<std::setprecision(17)<<"{\"frames\":"<<count<<",\"maximum_constant_field_error\":"<<error<<",\"period3_peak_to_peak\":"<<phaseError<<",\"stack_seconds\":"<<r.seconds<<"}\n";
    if(error>2e-7||phaseError>2e-7)throw std::runtime_error("Large-stack accumulation introduced a phase-dependent error into a constant RGB field");return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}}

#ifdef _WIN32
int wmain(int argc,wchar_t** argv){
    return run(argc,argv);
}
#else
int main(int argc,char** argv){return pp::runWithWideArguments(argc,argv,run);}
#endif
