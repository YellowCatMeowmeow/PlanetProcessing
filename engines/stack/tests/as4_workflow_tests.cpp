#ifndef _WIN32
#include "cli_arguments.h"
#endif
#include "core.h"
#include "media.h"
#include "session.h"
#include "workflow.h"
#include "capture_metadata.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

using namespace sms;

static void expect(bool condition,const char* reason){
    if(!condition)throw std::runtime_error(reason);
}
static constexpr uint64_t epoch=638950000000000000ull;
static void writeSer(const fs::path& path,const std::vector<Image>& frames,int color,bool big=false){
    SerInfo info;
    info.w=frames.front().w;info.h=frames.front().h;info.frames=uint32_t(frames.size());
    info.bits=16;info.color=color;info.endian=big;info.observer="Feature test";info.utcTicks=epoch;
    auto header=serHeader(info);
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(header.data()),header.size());
    for(const auto& image:frames)for(float value:image.p){
        uint16_t sample=uint16_t(std::round(std::clamp(value,0.f,1.f)*65535));
        file.put(char(big?sample>>8:sample));
        file.put(char(big?sample:sample>>8));
    }
    for(uint32_t i=0;i<info.frames;++i){
        uint64_t stamp=epoch+1000000ull*i;
        for(int byte=0;byte<8;++byte)file.put(char(stamp>>(byte*8)));
    }
    expect(bool(file),"SER fixture write failed");
}

static int run(int argc,wchar_t** argv){
    try{
        if(argc==4&&std::wstring_view(argv[1])==L"-automatic"&&std::wstring_view(argv[2])==L"-noreprocessing"){
            SerReader input(argv[3]);
            std::ofstream probe("detector-probe.txt");
            probe<<input.info.frames<<' '<<input.timestamp(0)<<' '<<input.info.color;
            return probe?0:1;
        }
        auto root=fs::path("test-output")/("as4-workflow-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
        constexpr int w=96,h=80;
        Image mosaic(w,h);
        constexpr float channels[]{.66f,.38f,.19f};
        for(int y=0;y<h;++y)for(int x=0;x<w;++x)mosaic.at(x,y)=channels[bayerChannel(8,x,y)];
        Image marked=mosaic;marked.at(20,20)=1;
        auto bayerPath=root/L"拜耳.ser";
        writeSer(bayerPath,{mosaic,marked,mosaic},8,true);
        SerReader bayer(bayerPath);
        auto subset=root/"subset.ser";
        bayer.exportSer(subset,{1,2});
        SerReader exported(subset);
        expect(exported.info.color==8&&exported.info.endian==1&&exported.info.frames==2,"Raw export changed source encoding");
        expect(exported.info.observer=="Feature test"&&exported.timestamp(0)==epoch+1000000ull,"SER metadata or timestamps were lost");
        expect(exported.frame(0,-1,true).p==bayer.frame(1,-1,true).p,"SER subset changed photosite values");
        auto program=fs::absolute(argv[0]);
        Options detectOptions;detectOptions.first=1;
        auto detectFolder=root/L"检测 空格";
        expect(exportForDeTeCt(bayer,detectOptions,program,detectFolder)!=0,"The external detector was not started");
        auto evidence=detectFolder/"detector-probe.txt";
        uint32_t probeFrames=0;uint64_t probeTicks=0;int probeColor=0;
        for(int attempt=0;attempt<200;++attempt){
            std::ifstream probe(evidence);
            if(probe>>probeFrames>>probeTicks>>probeColor)break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        expect(probeFrames==2&&probeTicks==epoch+1000000ull&&probeColor==8,
            "The detector did not receive the quoted path and lossless time window");
        bool cancelled=false;
        std::atomic<bool> stop=true;
        try{bayer.exportSer(root/"cancelled.ser",{0},&stop);}catch(const std::runtime_error&){cancelled=true;}
        expect(cancelled&&!fs::exists(root/"cancelled.ser"),"Cancelled SER export published a partial file");
        Options masterOptions;masterOptions.first=0;masterOptions.last=0;
        auto master=Pipeline::makeMaster(bayer,masterOptions,false);
        expect(master.c==1&&master.p==bayer.frame(0,-1,true).p,"Bayer calibration master must preserve its mosaic");
        Image dark(w,h,1,.05f);
        writeTiff(root/"dark.tif",dark);
        masterOptions.dark=root/"dark.tif";
        auto flat=Pipeline::makeMaster(bayer,masterOptions,true);
        expect(flat.c==1&&std::abs(flat.at(10,10)-(.66f-.05f))<.00004f,"Flat master dark subtraction changed CFA encoding");
        Image defects(w,h);defects.at(20,20)=1;
        writeTiff(root/"defects.tif",defects);
        Options repair;repair.defectMap=root/"defects.tif";
        auto repaired=Pipeline(bayer,repair).load(1);
        expect(repaired.p==Pipeline(bayer,repair).load(0).p,"Defect replacement did not use matching photosites");

        Options cfa;cfa.local=false;cfa.drizzle=3;cfa.pixfrac=1;cfa.rawCfaDrizzle=true;cfa.roi={1,3,48,40};
        Analysis known;known.reference=Image(48,40,3);known.frames.push_back({0,1,{},true});
        auto result=Pipeline(bayer,cfa).stack(known,1);
        expect(result.image.w==144&&result.image.h==120&&result.cfaUncoveredSamples>0,"Raw Bayer output geometry or coverage missing");
        for(int y=5;y<8;++y)for(int x=7;x<10;++x){
            int measured=bayerChannel(8,x+1,y+3);
            for(int c=0;c<3;++c){
                float expected=c==measured?channels[c]:0.f;
                expect(std::abs(result.image.at(3*x+1,3*y+1,c)-expected)<.00002f,"Bayer Drizzle assigned a photosite to the wrong channel");
            }
        }
        for(int id=16;id<=19;++id){
            Image complementary(20,20);
            constexpr float colors[]{(.38f+.19f)/2,(.66f+.38f)/2,(.66f+.19f)/2};
            for(int y=0;y<20;++y)for(int x=0;x<20;++x)complementary.at(x,y)=colors[bayerChannel(id,x,y)];
            auto source=root/("complementary-"+std::to_string(id)+".ser");
            writeSer(source,{complementary},id);
            auto rgb=SerReader(source).frame(0);
            for(int c=0;c<3;++c)expect(std::abs(rgb.at(8,8,c)-channels[c])<.00004f,"CMYG channel inversion failed");
        }
        Image striped(w,h);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x)striped.at(x,y)=.2f+.005f*(y%5)+.002f*x;
        writeSer(root/"striped.ser",{striped},0);
        SerReader stripedSource(root/"striped.ser");
        Options background;background.rowNoise=true;
        auto corrected=Pipeline(stripedSource,background).load(0);
        expect(std::abs(corrected.at(60,0)-corrected.at(60,4))<.00004f,"Row calibration left a known constant bias");
        background.backgroundValue=10;
        auto withLevel=Pipeline(stripedSource,background).load(0);
        expect(std::abs(withLevel.at(5,0)-10.f/255)<.00004f&&
            std::abs(withLevel.at(5,4)-10.f/255)<.00004f,"Explicit row background did not set the expected ADU");

        std::vector<Image> textured;
        for(int frame=0;frame<12;++frame){
            Image image(w,h);
            for(int y=0;y<h;++y)for(int x=0;x<w;++x)
                image.at(x,y)=.35f+.11f*std::sin((x+.05f*frame)*.19f)*std::cos(y*.15f);
            textured.push_back(std::move(image));
        }
        writeSer(root/"textured.ser",textured,0);
        SerReader text(root/"textured.ser");
        Options options;options.threads=2;options.apSize=24;options.autoAnchor=true;options.noiseRobust=0;
        options.qualityEstimator=QualityEstimator::Laplacian;options.referenceCenterPercent=50;
        options.referenceMode=Options::ReferenceMode::Percentage;options.referencePercent=50;
        auto analysis=Pipeline(text,options).analyze();
        expect(analysis.referenceIndex>=3&&analysis.referenceIndex<=8&&analysis.referenceFramesUsed==3,
            "The midpoint reference rule did not restrict the actual reference frames");
        expect(analysis.anchor.w>=16&&analysis.effectiveNoise>=1,"Automatic anchor or noise level missing");
        bool registered=false;
        Pipeline referencePipeline(text,options,[&](const std::string& phase,int,int){
            if(phase=="Stabilization and local quality")registered=true;
        });
        const auto fullReference=referencePipeline.buildReference();
        expect(fullReference.reference.p==analysis.reference.p&&fullReference.referenceIndex==analysis.referenceIndex&&!registered,
            "Reference preview must use the actual stack reference without running AP stabilization");
        const auto sparseReference=referencePipeline.buildReference(4);
        expect(sparseReference.frames.size()==4&&!sparseReference.reference.empty()&&!registered,
            "Sampled reference preview must respect its frame budget");
        Options retention=options;
        retention.keepBestPercent=25;
        int stabilized=0,stabilizationTotal=0;
        const auto retained=Pipeline(text,retention,[&](const std::string& phase,int done,int total){
            if(phase=="Stabilization and local quality"){stabilized=done;stabilizationTotal=total;}
        }).analyze();
        expect(stabilized==3&&stabilizationTotal==3&&retained.frames.size()==12&&
            std::count_if(retained.frames.begin(),retained.frames.end(),[](const FrameScore& frame){return frame.valid;})==3,
            "Only retained frames should go through stabilization and local quality");
        Options clips;clips.clips=RecordingClips{1,11,5,3};
        auto clip=recordingClip(text.info,clips,2);
        expect(recordingClipCount(text.info,clips)==3&&clip.first==7&&clip.last==11&&!clip.clips,
            "Recording expansion used incorrect inclusive ranges");
        expect(renderOutputName(L"[bn] AS_[sc] [rs]",text.info,clips,analysis,6,50,false)==L"textured_AS_P50"&&
            renderOutputName(L"[bn] AS_[sc] [rs]",text.info,clips,analysis,6,0,true)==L"textured_AS_F6_conv",
            "Output template did not preserve the requested quota and sharpening labels");
        {
            std::ofstream json(root/"textured.ser.json");
            json<<R"({"target":"Moon","camera":"Camera","gain":15,"exposureMicroseconds":4000,"recordedFrames":99})";
        }
        auto capture=readCaptureMetadata(text.info.source);
        expect(capture.camera==L"Camera"&&capture.exposureMs==4&&capture.frames==99&&text.info.frames==12,
            "JSON capture metadata was lost or replaced authoritative SER dimensions");
        {
            std::ofstream log(root/"striped.txt");
            log<<"Date=2026-11-06\nStart(UT)=12:21:00\nROI=96x80\nShutter=1.250ms\nFPS (avg.)=71\n";
        }
        auto captureText=readCaptureMetadata(stripedSource.info.source);
        expect(captureText.width==96&&captureText.height==80&&captureText.exposureMs==1.25&&
            captureText.fps==71&&captureText.start==L"2026-11-06 12:21:00 UTC","Text capture log was not decoded");
        Image clear=textured.front(),thinCloud=clear;
        for(auto& v:thinCloud.p)v=.12f+.5f*v;
        writeSer(root/"transparency.ser",{clear,thinCloud},0);
        SerReader cloud(root/"transparency.ser");
        Options cloudOptions;cloudOptions.local=false;cloudOptions.threads=2;
        auto ordinary=Pipeline(cloud,cloudOptions).analyze();
        cloudOptions.transparencyRecovery=true;
        auto compensated=Pipeline(cloud,cloudOptions).analyze();
        expect(ordinary.frames.front().quality>3.9*ordinary.frames.back().quality&&
            compensated.frames.front().quality<1.01*compensated.frames.back().quality,
            "Transparency compensation did not remove the multiplicative scoring bias");
        std::vector<Image> burst(9,clear);
        burst.back().at(20,20)=1;
        writeSer(root/"outlier.ser",burst,0);
        SerReader outlier(root/"outlier.ser");
        Options clipOptions;clipOptions.local=false;clipOptions.threads=2;
        Analysis fixed;fixed.reference=outlier.frame(0);
        for(uint32_t i=0;i<burst.size();++i)fixed.frames.push_back({i,1,{},true});
        auto mean=Pipeline(outlier,clipOptions).stack(fixed,int(burst.size()));
        clipOptions.sigmaClip=2.5f;
        auto clipped=Pipeline(outlier,clipOptions).stack(fixed,int(burst.size()));
        expect(clipped.sigmaApplied&&clipped.sigmaRejectedSamples==1&&
            std::abs(clipped.image.at(20,20)-clear.at(20,20))<.00002f&&
            mean.image.at(20,20)>clipped.image.at(20,20)+.04f,
            "Sigma clipping failed to reject a single calibrated pixel outlier");
        ObserverRotation observer{45,45,180,600};
        double expected=std::atan(std::sin(2*pi*600/86164.0905))*180/pi;
        expect(std::abs(observerFieldAngle(observer,600)-observerFieldAngle(observer,0)-expected)<1e-8,
            "Field angle differs from the analytical equatorial transit case");

        Options settings=cfa;settings.percentages={25};settings.counts={2};settings.outputPrefix=L"叠加_";
        settings.drizzleKernel=DrizzleKernel::AutoGaussian;settings.cfaRgbAlign=true;settings.recenterBayer=true;
        settings.excluded={1};settings.step=2;settings.referenceIndex=0;settings.tiffCompression=TiffCompression::Lzw;
        settings.manualAPMode=true;settings.manualAPs={{24,20,16}};settings.apMinCenterBrightness=.032f;
        settings.transparencyRecovery=true;settings.sigmaClip=2.5f;
        settings.ultraSmooth=true;settings.trackingBuffer=false;settings.backgroundValue=12;
        settings.clips=RecordingClips{0,2,2,1};
        settings.naming.file=L"[bn] AS_[sc] [rs]";settings.naming.labels[10]=L"锐";
        settings.showHistogram=true;settings.previewGain=3;
        auto as3=root/"session.as3";writeAs4Session(as3,bayer.info,settings,nullptr);
        auto read=readAs4Session(as3);fitSessionToSource(read,bayer.info);
        expect(read.sources.size()==1&&read.sources[0]==bayer.info.source,"Unicode AS4 session path was lost");
        expect(read.options.rawCfaDrizzle&&read.options.cfaRgbAlign&&read.options.recenterBayer&&read.options.roi.x==1&&read.options.roi.y==3&&
            read.options.outputPrefix==settings.outputPrefix&&read.options.step==2&&read.options.excluded==settings.excluded&&
            read.options.counts==settings.counts&&read.options.percentages==settings.percentages&&
            read.options.manualAPs.size()==1&&read.options.apMinCenterBrightness==settings.apMinCenterBrightness&&
            read.options.tiffCompression==settings.tiffCompression&&
            read.options.transparencyRecovery&&read.options.sigmaClip==settings.sigmaClip&&
            read.options.ultraSmooth&&!read.options.trackingBuffer&&read.options.backgroundValue==12&&
            read.options.clips&&read.options.clips->length==2&&read.options.clips->interval==1&&
            read.options.naming.file==settings.naming.file&&read.options.naming.labels[10]==L"锐"&&
            read.options.showHistogram&&read.options.previewGain==3,
            "AS4 session round trip lost workflow settings");
        for(auto mode:{TiffCompression::Lzw,TiffCompression::Zip}){
            auto file=root/(mode==TiffCompression::Lzw?"compressed-lzw.tif":"compressed-zip.tif");
            writeTiff(file,textured.front(),mode);
            auto loaded=readImage(file);
            expect(loaded.c==1&&std::abs(loaded.at(22,30)-textured.front().at(22,30))<.00002f,"Lossless TIFF compression changed a sample");
        }
        std::cout<<"AS4 workflow regression cases passed\n";
        return 0;
    }catch(const std::exception& error){
        std::cerr<<error.what()<<"\n";
        return 1;
    }
}

#ifdef _WIN32
int wmain(int argc,wchar_t** argv){
    return run(argc,argv);
}
#else
int main(int argc,char** argv){return pp::runWithWideArguments(argc,argv,run);}
#endif
