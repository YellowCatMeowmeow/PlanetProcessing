#include "solar.hpp"
#include "work_progress.h"
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include "cli_arguments.h"
#include <sys/resource.h>
#endif
#include <chrono>
#include <fstream>
#include <iostream>
#include <iomanip>

using namespace solar;
using Clock=std::chrono::steady_clock;
static double seconds(Clock::time_point start){return std::chrono::duration<double>(Clock::now()-start).count();}
static double peakWorkingSetMB(){
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{};
    return GetProcessMemoryInfo(GetCurrentProcess(),&memory,sizeof(memory))?memory.PeakWorkingSetSize/1048576.:0;
#else
    rusage memory{};
    return getrusage(RUSAGE_SELF,&memory)==0?memory.ru_maxrss/1048576.:0;
#endif
}
static int run(int argc,wchar_t** argv){
    try{
        fs::path input,output,report,project,gongCache=L"data/gong";std::string gongUTC;bool stfAuto=false;std::optional<OrientationResult> orientation;Settings settings;int limit=0,stride=1,width=0;double fps=15;size_t reference=0;double threshold=-1;bool benchmark=false,explicitReference=false;ExportFormat format=ExportFormat::Tiff16;
        bool doStack=false;StackOptions stackOptions;size_t stackFirst=1,stackLast=0,stackStep=1,stackCount=0;std::vector<size_t> stackIndices;
        for(int i=1;i<argc;++i){std::wstring arg=argv[i];auto value=[&](){if(++i>=argc)throw std::runtime_error("Missing argument value");return std::wstring(argv[i]);};
            if(arg==L"--input")input=value();else if(arg==L"--export")output=value();else if(arg==L"--report")report=value();else if(arg==L"--limit")limit=std::stoi(value());else if(arg==L"--stride")stride=std::stoi(value());else if(arg==L"--width")width=std::stoi(value());else if(arg==L"--reference"){reference=std::stoull(value())-1;explicitReference=true;}else if(arg==L"--threshold")threshold=std::stod(value());else if(arg==L"--benchmark")benchmark=true;
            else if(arg==L"--mode"){auto v=value();if(v==L"disk")settings.mode=AlignMode::Disk;else if(v==L"hybrid")settings.mode=AlignMode::Hybrid;else if(v==L"texture")settings.mode=AlignMode::Texture;else if(v==L"none")settings.mode=AlignMode::None;else throw std::runtime_error("Unknown alignment mode");}
            else if(arg==L"--format"){auto v=value();if(v==L"png")format=ExportFormat::Png;else if(v==L"tiff")format=ExportFormat::Tiff16;else if(v==L"mp4")format=ExportFormat::Mp4;else if(v==L"gif")format=ExportFormat::Gif;else throw std::runtime_error("Format must be png, tiff, mp4 or gif");}
            else if(arg==L"--fps"){auto text=value();size_t end=0;fps=std::stod(text,&end);if(end!=text.size())throw std::runtime_error("Invalid FPS value");}
            else if(arg==L"--wiener")settings.wienerStrength=std::stod(value());
            else if(arg==L"--psf")settings.psfSize=std::stod(value());
            else if(arg==L"--hf-size")settings.hfSize=std::stod(value());
            else if(arg==L"--hf-strength")settings.hfStrength=std::stod(value());
            else if(arg==L"--lf-size")settings.lfSize=std::stod(value());
            else if(arg==L"--lf-strength")settings.lfStrength=std::stod(value());
            else if(arg==L"--noise-prefilter")settings.noisePrefilter=std::stod(value());
            else if(arg==L"--adaptive-noise")settings.adaptiveNoise=std::stod(value());
            else if(arg==L"--legacy-sharpen")settings.sharpenMode=SharpenMode::Legacy;
            else if(arg==L"--stf-auto")stfAuto=true;
            else if(arg==L"--stf-export")settings.stfExport=true;
            else if(arg==L"--gong-utc")gongUTC=utf8(value());
            else if(arg==L"--gong-cache")gongCache=value();
            else if(arg==L"--save-project")project=value();
            else if(arg==L"--north-up")settings.northUp=true;
            else if(arg==L"--north-angle"){settings.northAngle=std::stod(value());settings.northCalibrated=true;}
            else if(arg==L"--mirror")settings.solarMirror=true;
            else if(arg==L"--stack"){
                doStack=true;auto mode=utf8(value());if(mode=="min")mode="minimum";if(mode=="max")mode="maximum";if(mode=="average")mode="mean";if(mode=="sigma")mode="sigma_clipped_mean";if(mode=="dark-trail")mode="dark_trail";if(mode=="light-trail")mode="light_trail";
                bool found=false;for(int m=0;m<=int(StackMode::LightTrail);++m)if(mode==stackModeName(StackMode(m))){stackOptions.mode=StackMode(m);found=true;break;}if(!found)throw std::runtime_error("Unknown stack mode");
            }
            else if(arg==L"--stack-first")stackFirst=std::stoull(value());else if(arg==L"--stack-last")stackLast=std::stoull(value());else if(arg==L"--stack-step")stackStep=std::stoull(value());
            else if(arg==L"--stack-count"){stackCount=std::stoull(value());if(!stackCount)throw std::runtime_error("Stack count must be positive");}
            else if(arg==L"--stack-frames"){std::wistringstream list(value());std::wstring item;while(std::getline(list,item,L',')){size_t end=0,n=std::stoull(item,&end);if(end!=item.size()||!n)throw std::runtime_error("Stack frame indices must be positive comma-separated integers");stackIndices.push_back(n-1);}}
            else if(arg==L"--stack-align"){auto v=value();if(v==L"none")stackOptions.alignment=StackAlignment::None;else if(v==L"disk")stackOptions.alignment=StackAlignment::Disk;else if(v==L"current")stackOptions.alignment=StackAlignment::Current;else throw std::runtime_error("Stack alignment must be none, disk or current");}
            else if(arg==L"--stack-no-normalize")stackOptions.normalizeBrightness=false;
            else if(arg==L"--stack-percentile")stackOptions.percentile=std::stod(value());else if(arg==L"--stack-trim")stackOptions.trimPercent=std::stod(value());else if(arg==L"--stack-sigma")stackOptions.sigma=std::stod(value());else if(arg==L"--stack-threshold")stackOptions.trailThreshold=std::stod(value())/100;
            else if(arg==L"--cloud")settings.cloud=std::stod(value());else if(arg==L"--mono")settings.palette=Palette::Mono;else if(arg==L"--color")settings.palette=Palette::Original;
            else if(arg==L"--help"){std::cout<<"solar_cli --input DIR [--mode hybrid|disk|texture|none] [--limit N] [--stride N]\n  [--reference N (1 based)] [--threshold 60] [--benchmark] [--report FILE.json]\n  [--export DIR --format tiff|png|mp4|gif --width 0 --fps 15] [--cloud 0.4] [--mono]\n  [--wiener 2 --psf 1 --hf-size 1 --hf-strength 120 --lf-size 12 --lf-strength 25]\n  [--noise-prefilter 0 --adaptive-noise 20] [--legacy-sharpen]\n  [--stf-auto --stf-export] [--gong-utc 2026-10-10T07:52:30Z --north-up]\n  [--gong-cache DIR] [--north-angle 37 --mirror --north-up] [--save-project FILE.sunproj]\n  [--stack min|max|mean|median|percentile|dark-trail|light-trail|...]\n  [--stack-first 1 --stack-last 134 --stack-step 6] [--stack-frames 1,7,13,25] [--stack-count 37]\n  [--stack-align disk|none|current] [--stack-no-normalize]\n  [--stack-percentile 10 --stack-trim 10 --stack-sigma 2.5 --stack-threshold 3]\n";return 0;}
            else throw std::runtime_error("Unknown argument: "+utf8(arg));
        }
        if(input.empty()||stride<1||limit<0||width<0||!std::isfinite(settings.cloud)||settings.cloud<0||settings.cloud>1)throw std::runtime_error("Specify --input DIR; numeric arguments must be valid");
        const double enhancement[]={settings.wienerStrength,settings.psfSize,settings.hfSize,settings.hfStrength,settings.lfSize,settings.lfStrength,settings.noisePrefilter,settings.adaptiveNoise};
        for(double v:enhancement)if(!std::isfinite(v))throw std::runtime_error("Enhancement parameters must be finite");
        if(settings.wienerStrength<0||settings.wienerStrength>6||settings.psfSize<.1||settings.psfSize>6||settings.hfSize<.25||settings.hfSize>64||settings.lfSize<.25||settings.lfSize>64||settings.hfStrength<0||settings.hfStrength>400||settings.lfStrength<0||settings.lfStrength>400||settings.noisePrefilter<0||settings.noisePrefilter>3||settings.adaptiveNoise<0||settings.adaptiveNoise>100)throw std::runtime_error("Enhancement parameters out of range");
        if(!std::isfinite(fps)||fps<.01||fps>1000)throw std::runtime_error("FPS must be 0.01 to 1000; decimals are supported");settings.fps=fps;
        auto start=Clock::now();Sequence seq=loadSequence(input);size_t available=seq.frames.size();std::vector<Frame> subset;
        for(size_t i=0;i<seq.frames.size();i+=stride){subset.push_back(seq.frames[i]);if(limit>0&&subset.size()>=size_t(limit))break;}seq.frames=std::move(subset);if(!explicitReference){auto first=std::find_if(seq.frames.begin(),seq.frames.end(),[](auto& f){return f.readable;});reference=size_t(first-seq.frames.begin());}seq.reference=reference;
        if(reference>=seq.frames.size())throw std::runtime_error("Reference is outside selected sequence");
        auto progress=[last=Clock::time_point{},stage=std::wstring{}](size_t current,size_t total,const std::wstring& message) mutable {
            const auto now=Clock::now();
            if(total<=4||current<=1||current==total||message!=stage||now-last>=std::chrono::milliseconds(120)){
                pp::workProgress(utf8(message),current,total);
                stage=message;
                last=now;
            }
        };
        if(!std::isfinite(settings.northAngle)||std::abs(settings.northAngle)>180)throw std::runtime_error("North angle must be between -180 and 180 degrees");
        if(!gongUTC.empty()){
            auto gong=fetchGong(gongUTC,gongCache,progress);auto image=readImage(seq.frames[reference].path);
            orientation=estimateSolarOrientation(image,detectDisk(image),gong.image,gong.disk);
            settings.observationUtc=formatUtc(*parseUtc(gongUTC));settings.gongUtc=gong.utc;settings.gongId=gong.id;settings.gongPath=utf8(gong.path.wstring());
            if(orientation->accepted){settings.northAngle=signedDegrees(orientation->angleDegrees+gong.rotation);settings.solarMirror=orientation->mirrored;settings.northCalibrated=true;settings.showAxis=true;}
            std::cerr<<"GONG orientation accepted="<<orientation->accepted<<" angle="<<orientation->angleDegrees<<" mirrored="<<orientation->mirrored<<" anchors="<<orientation->matchedAnchorCount<<" correlation="<<orientation->score<<'\n';
        }
        if(settings.northUp&&!settings.northCalibrated)throw std::runtime_error("North-up requested without a reliable or manual solar orientation");
        if(settings.northCalibrated)settings.northReference=utf8(seq.frames[reference].path.wstring());
        if(stfAuto){auto image=readImage(seq.frames[reference].path);autoSTF(image,profile(image,settings.black,settings.white),settings);}
        if(doStack){
            if(stackIndices.empty()){if(!stackFirst)throw std::runtime_error("Stack first frame is 1-based");stackIndices=stackCount?stackFrameCount(seq.frames.size(),stackFirst-1,stackLast?stackLast-1:seq.frames.size()-1,stackCount):stackFrameRange(seq.frames.size(),stackFirst-1,stackLast?stackLast-1:seq.frames.size()-1,stackStep);}
            auto composite=stackSequence(seq,settings,stackIndices,stackOptions,progress);fs::path exported;if(!output.empty())exported=exportStack(composite,settings,output,progress);
            std::ostringstream summary;summary<<std::setprecision(10)<<"{\n\"version\":\"1.4-native\",\n\"mode\":"<<jsonString(stackModeName(stackOptions.mode))<<",\n\"available_frames\":"<<available<<",\n\"stacked_frames\":"<<composite.sources.size()<<",\n\"size\":["<<composite.image.w<<','<<composite.image.h<<"],\n\"elapsed_seconds\":"<<seconds(start)<<",\n\"peak_working_set_mb\":"<<peakWorkingSetMB()<<",\n\"output\":"<<jsonString(utf8(exported.wstring()))<<",\n\"selected_frames_1based\":[";
            for(size_t i=0;i<stackIndices.size();++i){if(i)summary<<',';summary<<stackIndices[i]+1;}summary<<"]\n}\n";std::cout<<summary.str();if(!report.empty()){std::ofstream out(report);out<<summary.str();if(!out)throw std::runtime_error("Cannot write stack report");}
            if(!project.empty()){settings.hasStackRecipe=true;settings.stackOptions=stackOptions;settings.stackIndices=stackIndices;saveProject(project,seq,settings);}return 0;
        }
        auto analysisStart=Clock::now();analyze(seq,settings,progress);double analysisSeconds=seconds(analysisStart);
        if(threshold>=0){for(auto& f:seq.frames)f.enabled=f.readable&&f.metrics.score>=threshold;analyze(seq,settings,progress);}
        analysisSeconds=seconds(analysisStart);
        double processingSeconds=0,readSeconds=0;uint64_t pixels=0;double checksum=0;
        if(benchmark){Image ref=readImage(seq.frames[seq.reference].path);Profile p=profile(ref);for(auto& f:seq.frames){if(!f.enabled||!f.readable)continue;
            auto timer=Clock::now();auto image=readImage(f.path);readSeconds+=seconds(timer);timer=Clock::now();auto rgb=process(image,ref,p,settings,f.transform,f.gain);processingSeconds+=seconds(timer);pixels+=uint64_t(rgb.w)*rgb.h;for(size_t i=0;i<rgb.p.size();i+=997)checksum+=rgb.p[i];}}
        fs::path exported;double exportSeconds=0;
        if(!output.empty()){
            const auto timer=Clock::now();
            const auto enabled=std::count_if(seq.frames.begin(),seq.frames.end(),[](const auto& frame){return frame.enabled&&frame.readable;});
            progress(0,size_t(enabled),L"处理与导出帧");
            exported=exportSequence(seq,settings,output,format,format==ExportFormat::Gif&&width==0?960:width,fps,progress);
            exportSeconds=seconds(timer);
        }
        size_t readable=0,enabled=0,disks=0,reliable=0;std::vector<double> scores;
        for(auto& f:seq.frames){readable+=f.readable;enabled+=f.enabled;disks+=f.metrics.disk.valid;reliable+=f.confidence>.15;scores.push_back(f.metrics.score);}std::sort(scores.begin(),scores.end());
        std::ostringstream json;json<<std::setprecision(10)<<"{\n  \"version\": \"1.4-native\",\n  \"input\": "<<jsonString(utf8(seq.folder.wstring()))<<",\n  \"available_frames\": "<<available<<",\n  \"selected_frames\": "<<seq.frames.size()<<",\n  \"readable_frames\": "<<readable<<",\n  \"enabled_frames\": "<<enabled<<",\n  \"disk_frames\": "<<disks<<",\n  \"confident_alignment_frames\": "<<reliable<<",\n  \"reference_size\": ["<<seq.w<<','<<seq.h<<"],\n  \"analysis_seconds\": "<<analysisSeconds<<",\n  \"read_seconds\": "<<readSeconds<<",\n  \"processing_seconds\": "<<processingSeconds<<",\n  \"processing_megapixels_per_second\": "<<(processingSeconds>0?pixels/processingSeconds/1e6:0)<<",\n  \"export_seconds\": "<<exportSeconds<<",\n  \"elapsed_seconds\": "<<seconds(start)<<",\n  \"peak_working_set_mb\": "<<peakWorkingSetMB()<<",\n  \"quality_min_median_max\": ["<<scores.front()<<','<<scores[scores.size()/2]<<','<<scores.back()<<"],\n  \"output\": "<<jsonString(utf8(exported.wstring()))<<",\n  \"checksum\": "<<checksum<<"\n}\n";
        std::string reportText=json.str();auto end=reportText.rfind("\n}");if(end!=std::string::npos){std::ostringstream solarReport;solarReport<<",\n  \"stf_enabled\": "<<(settings.stfEnabled?"true":"false")<<",\n  \"stf_export\": "<<(settings.stfExport?"true":"false")<<",\n  \"stf\": ["<<settings.stfShadows<<','<<settings.stfMidtones<<','<<settings.stfHighlights<<"],\n  \"solar_north_calibrated\": "<<(settings.northCalibrated?"true":"false")<<",\n  \"north_up\": "<<(settings.northUp?"true":"false")<<",\n  \"north_angle\": "<<settings.northAngle<<",\n  \"solar_mirror\": "<<(settings.solarMirror?"true":"false")<<",\n  \"gong_utc\": "<<jsonString(settings.gongUtc)<<",\n  \"gong_id\": "<<jsonString(settings.gongId);if(orientation)solarReport<<",\n  \"orientation_score\": "<<orientation->score<<",\n  \"orientation_anchors\": "<<orientation->matchedAnchorCount<<",\n  \"orientation_residual\": "<<orientation->anchorResidual<<",\n  \"orientation_uniqueness\": "<<orientation->anchorUniqueness;solarReport<<'\n';reportText.insert(end,solarReport.str());}
        std::cout<<reportText;if(!report.empty()){std::ofstream f(report,std::ios::binary);f<<reportText;if(!f)throw std::runtime_error("Cannot write benchmark report");auto csv=report;csv.replace_extension(L".csv");qualityCSV(csv,seq);}if(!project.empty())saveProject(project,seq,settings);return 0;
    }catch(const std::exception& e){std::cerr<<"ERROR: "<<e.what()<<'\n';return 1;}
}

#ifdef _WIN32
int wmain(int argc,wchar_t** argv){
    SetConsoleOutputCP(CP_UTF8);
    return run(argc,argv);
}
#else
int main(int argc,char** argv){return pp::runWithWideArguments(argc,argv,run);}
#endif
