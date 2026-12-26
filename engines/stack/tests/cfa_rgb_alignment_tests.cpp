#include "core.h"
#include <chrono>
#include <fstream>
#include <iostream>

using namespace sms;

namespace {
constexpr Rect roi{9,11,240,224};
constexpr int width=260,height=248,color=10;
constexpr std::array<float,3> scales{1.006f,1.f,.995f},dx{1.3f,0.f,-.7f},dy{-.8f,0.f,1.2f};
constexpr std::array<float,3> gains{1.15f,1.f,.82f},backgrounds{.02f,0.f,.016f};

float scene(float x,float y){
    const double u=x-(roi.w-1)*.5,v=y-(roi.h-1)*.5;
    return float(.35+.064*std::sin(.165*u+.099*v)+.052*std::cos(.059*u-.208*v)
                 +.047*std::sin(.209*u-.047*v)+.033*std::cos(.067*u+.269*v));
}

void writeRecording(const fs::path& path,const Analysis& a,bool flat=false){
    std::array<uint8_t,178> header{};
    const std::string_view magic="LUCAM-RECORDER";
    std::copy(magic.begin(),magic.end(),header.begin());
    const auto put=[&](size_t offset,uint32_t value){
        for(int i=0;i<4;++i)header[offset+i]=uint8_t(value>>(8*i));
    };
    put(18,color);put(26,width);put(30,height);put(34,16);put(38,uint32_t(a.frames.size()));
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(header.data()),header.size());
    const float cx=(roi.w-1)*.5f,cy=(roi.h-1)*.5f;
    for(const auto& frame:a.frames){
        const float c=float(std::cos(frame.angle*pi/180)),s=float(std::sin(frame.angle*pi/180));
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            const int ch=bayerChannel(color,x,y);
            const float ux=(x-roi.x-cx-dx[ch])/scales[ch]-frame.shift.x;
            const float uy=(y-roi.y-cy-dy[ch])/scales[ch]-frame.shift.y;
            const float value=backgrounds[ch]+gains[ch]*(flat?.35f:scene(cx+c*ux+s*uy,cy-s*ux+c*uy));
            const auto sample=uint16_t(std::lround(value*65535.f));
            file.put(char(sample));file.put(char(sample>>8));
        }
    }
    if(!file)throw std::runtime_error("Cannot write the Bayer test fixture");
}

double rms(const StackResult& result,int channel,const StackResult* overlap){
    double error=0;
    size_t samples=0;
    const auto& image=result.image;
    for(int y=32;y<image.h-32;++y)for(int x=32;x<image.w-32;++x){
        if(overlap&&(result.coverage.at(x,y)<=0||overlap->coverage.at(x,y)<=0))continue;
        const double value=(image.at(x,y,channel)-backgrounds[channel])/gains[channel];
        const double expected=scene(result.originX+x/2.f,result.originY+y/2.f);
        const double residual=value-expected;error+=residual*residual;++samples;
    }
    return std::sqrt(error/samples);
}

void expect(bool ok,const char* message){
    if(!ok)throw std::runtime_error(message);
}
}

int main(){try{
    const auto dir=fs::path("test-output")/("cfa-rgb-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    Analysis analysis;
    for(int i=0;i<16;++i){
        FrameScore frame;
        frame.index=uint32_t(i);
        frame.quality=16-i;
        frame.shift={float(i%4)*.5f-.75f,float(i/4)*.5f-.75f};
        frame.angle=float(i-7)*.14f;
        analysis.frames.push_back(frame);
    }
    writeRecording(dir/"offset.ser",analysis);
    SerReader reader(dir/"offset.ser");
    analysis.reference=reader.frame(0,-1,false,false,roi);
    Options options;
    options.roi=roi;options.threads=2;options.local=false;options.drizzle=2;
    options.drizzleKernel=DrizzleKernel::Gaussian;options.drizzleSigma=.48f;
    const auto original=Pipeline(reader,options).stack(analysis,16);
    options.cfaRgbAlign=true;
    const auto corrected=Pipeline(reader,options).stack(analysis,16);
    const auto measured=corrected.cfaAlignment.value();
    for(int ch:{0,2}){
        std::cout<<(ch==0?"R":"B")<<" shift=("<<measured[ch].shift.x<<", "<<measured[ch].shift.y
                 <<"), input magnification="<<measured[ch].scale<<'\n';
        expect(std::abs(measured[ch].scale-scales[ch])<.0015f,"Incorrect Bayer magnification");
        expect(std::hypot(measured[ch].shift.x-dx[ch],measured[ch].shift.y-dy[ch])<.2f,"Incorrect Bayer translation");
    }
    const auto compare=[&](const StackResult& original,const StackResult& corrected,const char* kernel,bool commonCoverage){
        for(int ch:{0,2}){
            const double before=rms(original,ch,commonCoverage?&corrected:nullptr);
            const double after=rms(corrected,ch,commonCoverage?&original:nullptr);
            std::cout<<(ch==0?"R":"B")<<' '<<kernel<<" scene RMS "<<before<<" -> "<<after<<'\n';
            expect(after<.60*before,"Raw Bayer projection left the known channel geometry uncorrected");
        }
        for(size_t i=1;i<original.image.p.size();i+=3)
            expect(original.image.p[i]==corrected.image.p[i],"The green reference projection changed");
    };
    compare(original,corrected,"Gaussian",false);
    auto refine=options;refine.recenterBayer=true;
    const auto refined=Pipeline(reader,refine).stack(analysis,16);
    expect(refined.coverage.p==corrected.coverage.p,"Recentered a coverage weight");
    for(int ch:{0,2}){
        const double before=rms(corrected,ch,nullptr),after=rms(refined,ch,nullptr);
        std::cout<<(ch==0?"R":"B")<<" aligned + recentered RMS "<<before<<" -> "<<after<<'\n';
        expect(after<before,"Recentering lost the measured colour geometry");
    }

    auto square=options;
    square.drizzleKernel=DrizzleKernel::Square;square.pixfrac=1.f;square.sigmaClip=4;
    square.cfaRgbAlign=false;
    const auto originalSquare=Pipeline(reader,square).stack(analysis,16);
    square.cfaRgbAlign=true;
    const auto correctedSquare=Pipeline(reader,square).stack(analysis,16);
    expect(correctedSquare.sigmaApplied,"Expected the clipping pass to reuse corrected channel weights");
    // A narrow drop can leave gaps after correcting the lattice. Compare the
    // shared coverage and keep genuinely missing samples visible in its map.
    compare(originalSquare,correctedSquare,"Square",true);
    for(size_t i=0;i<correctedSquare.coverage.p.size();++i){
        const auto* color=correctedSquare.image.p.data()+3*i;
        if(color[0]==0||color[1]==0||color[2]==0)
            expect(correctedSquare.coverage.p[i]==0,"An uncovered colour was reported as fully covered");
    }

    auto cropOptions=options;
    cropOptions.cropValid=true;
    const auto cropped=Pipeline(reader,cropOptions).stack(analysis,16);
    expect(cropped.image.w<corrected.image.w&&cropped.image.h<corrected.image.h,"Expected cropped overlap");
    const auto lens=cropped.cfaAlignment.value();
    const float cx=(roi.w-1)*.5f,cy=(roi.h-1)*.5f;
    for(const auto& frame:analysis.frames){
        const float cs=float(std::cos(frame.angle*pi/180)),sn=float(std::sin(frame.angle*pi/180));
        for(int yy:{0,cropped.image.h-1})for(int xx:{0,cropped.image.w-1}){
            const float x=cropped.originX+xx/2.f-cx,y=cropped.originY+yy/2.f-cy;
            const float u=cs*x-sn*y+frame.shift.x,v=sn*x+cs*y+frame.shift.y;
            for(const auto& channel:lens){
                const float sx=cx+u*channel.scale+channel.shift.x,sy=cy+v*channel.scale+channel.shift.y;
                expect(sx>=0&&sx<=roi.w-1&&sy>=0&&sy<=roi.h-1,"The common crop included out-of-frame colour");
            }
        }
    }

    Analysis flatAnalysis;
    flatAnalysis.frames.push_back({});
    writeRecording(dir/"flat.ser",flatAnalysis,true);
    SerReader flatReader(dir/"flat.ser");
    flatAnalysis.reference=flatReader.frame(0,-1,false,false,roi);
    const auto flatCorrected=Pipeline(flatReader,options).stack(flatAnalysis,1);
    options.cfaRgbAlign=false;
    const auto flatOriginal=Pipeline(flatReader,options).stack(flatAnalysis,1);
    expect(flatOriginal.image.p==flatCorrected.image.p&&flatOriginal.coverage.p==flatCorrected.coverage.p,
           "A textureless Bayer sequence must retain its original samples and weights");
    return 0;
}catch(const std::exception& error){
    std::cerr<<error.what()<<'\n';
    return 1;
}}
