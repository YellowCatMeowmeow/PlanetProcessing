#include "core.h"
#include "work_progress.h"
#include "sequence.h"
#include "session.h"
#include "workflow.h"
#include "media.h"
#include "capture_metadata.h"
#include "observation.h"
#include "native_paths.h"
#include "frame_exclusions.h"
#ifdef _WIN32
#include <windows.h>
#else
#include "cli_arguments.h"
#endif
#include <iostream>
#include <fstream>
#include <sstream>
#include <chrono>
using namespace sms;
static bool hasExtension(const fs::path& path,const char* extension) {
    return pp::fileName(path.extension()).compare(QLatin1String(extension),Qt::CaseInsensitive)==0;
}
static std::vector<float> floats(const std::string& s){std::vector<float> out;std::stringstream stream(s);std::string t;while(std::getline(stream,t,',')){size_t n=0;float v=std::stof(t,&n);if(n!=t.size()||!std::isfinite(v))throw std::runtime_error("Invalid numeric list");out.push_back(v);}return out;}
static int integer(const std::string& s){size_t n=0;int v=std::stoi(s,&n);if(n!=s.size())throw std::runtime_error("Expected integer");return v;}
static void help(){std::cout<<"SunMoonStack "<<version<<R"( - C++20 astronomical stacking
Usage:
  sms_cli inspect <input.ser>
  sms_cli describe-stack <input> [stack options]
  sms_cli locate-time <input.ser> <ISO-8601 UTC> [nearest|before|after]
  sms_cli analyze <input.ser> --output <new-folder> [options]
  sms_cli stack <input.ser> --output <new-folder> [options]
  sms_cli batch <root-folder> --output <new-folder> [options]
  sms_cli stack <session.as3> --output <new-folder> [overrides]
  sms_cli save-as3 <input> --output <new.as3> [options]
  sms_cli make-dark|make-flat <input> --output <master.tif> [frame limits]
  sms_cli export-ser <input> --output <new.ser> [--top N] [frame limits]
  sms_cli export-frames <input> --output <new-folder> [--top N] [--stabilized]
  sms_cli detect <input> --detector <DeTeCt.exe> --output <new-folder> [frame limits]
Options:
  --as3 <session.as3>       (immediately after the input; later options override)
  --method lucky|speckle|fourier --target surface|planet
  --percent 20,50,80         --count 100,200 (replaces percentages)
  --first 0 --last 999 --step 1 --max-frames 0 (0=all)
  --ap-size 64 --search 8 --noise 4 --reference 16 --threads 0
  --ap-brightness .04 --ap-contrast .002 --ap-center-brightness 0 --aps <x,y,size-per-line.csv>
  --global-only --global-quality --single-scale
  --drizzle 1|1.5|2|2.5|3|4 --pixfrac .8 --roi x,y,width,height
  --drizzle-kernel auto-gaussian|auto-square|gaussian|square --drizzle-sigma .45
  --drizzle-quality-weights --drizzle-flux-normalize
  --raw-cfa-drizzle          (integrate original Bayer photosites)
  --cfa-rgb-align            (correct shift and scale during raw Bayer AstroDrizzle)
  --resample-2x             (2x cubic output grid)
  --supersample-cubic       (use interpolated enlarged-frame coadd instead of area Drizzle)
  --chroma-prefilter 0      (optional per-frame color smoothing, sigma 0..3 input pixels)
  --normalize .75 --rgb-align --crop-valid --sharpen .5
  --color auto|mono|rggb|grbg|gbrg|bggr|rgb|bgr --invert-endian
  --dark <master.tif> --flat <master.tif> --fits --no-png
  --defect-map <mask.tif> --blur-x <sigma> --blur-y <sigma>
  --quality gradient|laplacian --noise 0 (automatic) --auto-anchor
  --reference-auto --reference-percent 20 --reference-center 75
  --keep-best 99 --reject-abrupt --edge-aps --no-planet-centroid
  --transparency-recovery --sigma-clip 2.5 (0 disables clipping)
  --planet-threshold .25
  --row-noise --column-noise --background-percentile 6 --exhaustive-search
  --background-adu 10 --ultra-smooth --no-tracking-buffer
  --clips <length,interval> or <first,last,length,interval> (source frames)
  --tiff-compression none|lzw|zip --no-tiff --png --force-rgb
  --normalize-rgb --sharp-raw-blend .1 --prefix <text> --stack-folders
  --sharpen-filter <filter.acf> (5x5 convolution for the sharpened copy)
  --save-session --open-result-with <installed.exe>
  --filename-template "[bn] AS_[sc] [qe] [ac] [rs]"
  --folder-template "AS_[sc]" --folder-filename-template "[bn] [qe] [rs]"
  --name-separator "_" --keep-empty-name-fields
  --speckle-strength .45 --speckle-cutoff .7 --speckle-gain 2
  --fourier-power 4 --fourier-strength .65 (experimental local Fourier accumulation)
  --derotate --max-rotation 3   --rotation-rate <degrees/min> --fps 100
  --field-rotation latitude,altitude,azimuth,duration-seconds[,first,last] [--reverse-field-rotation]
  --anchor x,y,width,height    --reference-index 0 --exclude 3,8,12
  --exclude-file <file>       (one zero-based source frame index per line)
  --expand --no-coverage
  --double-reference
  --resample linear|cubic     (default: limited cubic; Drizzle uses area drops)
  --subpixel coupled|axis    (2D peak fit or legacy independent-axis fit)

Inputs: SER, AVI, FFmpeg video, TIFF/PNG/BMP/JPEG/FITS,
an image-sequence directory or a UTF-8 .smslist (one path per line).
Positive rotation is clockwise in image coordinates. Auto and known-rate
rotation are mutually exclusive. Anchor coordinates are relative to the ROI.

All frame indexes are zero-based. Outputs never replace existing files.
Speckle is an experimental tiled Knox-Thompson estimator without calibrated STF.
)";}
static int locateTime(const fs::path& path,const std::string& utc,const std::string& mode){
    const auto target=parseUtc(utc);
    if(!validUtcTicks(target))throw std::runtime_error("请输入有效的 UTC，例如 2026-12-01T22:15:06.1234567Z");
    if(mode!="nearest"&&mode!="before"&&mode!="after")throw std::runtime_error("未知的 UTC 查找方式");
    if(!hasExtension(path,".ser"))throw std::runtime_error("按 UTC 查找需要原始 SER 录像");
    SerReader reader(path);
    if(!reader.info.hasTimestamps)throw std::runtime_error("原录像没有逐帧 UTC");
    uint64_t bestDistance=UINT64_MAX,bestTime=0,first=UINT64_MAX,last=0,matches=0,valid=0;
    uint32_t found=0;
    // Visit only the timestamp trailer. Clock reversals and duplicated stamps occur in actual captures.
    for(uint64_t n=0;n<reader.info.frames;++n){
        const auto time=reader.timestamp(uint32_t(n));if(!validUtcTicks(time))continue;
        ++valid;first=std::min(first,time);last=std::max(last,time);
        if((mode=="before"&&time>target)||(mode=="after"&&time<target))continue;
        const auto distance=time>=target?time-target:target-time;
        if(distance<bestDistance){bestDistance=distance;found=uint32_t(n);bestTime=time;matches=1;}
        else if(distance==bestDistance)++matches;
    }
    if(!valid)throw std::runtime_error("原录像没有有效的逐帧 UTC");
    if(matches==0)throw std::runtime_error(("所选方向没有匹配帧，录像时间范围为 "+utcString(first)+" 至 "+utcString(last)).c_str());
    std::cout<<"{\"frame_zero_based\":"<<found<<",\"utc\":\""<<utcString(bestTime)<<"\",\"delta_ticks\":"<<(int64_t(bestTime)-int64_t(target))
        <<",\"equally_close\":"<<matches<<",\"valid\":"<<valid<<",\"frames\":"<<reader.info.frames<<",\"outside_range\":"<<(target<first||target>last?"true":"false")<<"}\n";
    return 0;
}
static int run(int argc,wchar_t** argv){
    try{
        if(argc<3){help();return argc==2?0:2;}std::string command=utf8(argv[1]);fs::path source=argv[2];Options o;
        if(command=="locate-time"){
            if(argc<4||argc>5)throw std::runtime_error("Use: sms_cli locate-time input.ser UTC [nearest|before|after]");
            return locateTime(source,utf8(argv[3]),argc==5?utf8(argv[4]):"nearest");
        }
        std::unique_ptr<SerReader> opened;
        fs::path sessionPath,detector;
        std::vector<fs::path> applications;
        int startOptions=3,top=0;
        int referenceSampleLimit=0;
        bool reverseFieldRotation=false;
        bool stabilized=false,explicitOutput=false;
        if(hasExtension(source,".as3"))sessionPath=source;
        if(argc>3&&std::wstring_view(argv[3])==L"--as3"){
            if(argc<5||!sessionPath.empty())throw std::runtime_error("Specify one AS4 session");
            sessionPath=argv[4];
            startOptions=5;
        }
        if(!sessionPath.empty()){
            if(command=="batch")throw std::runtime_error("Use stack <session.as3> or specify a single input with --as3");
            auto session=readAs4Session(sessionPath);
            if(hasExtension(source,".as3")){
                if(session.sources.size()!=1)throw std::runtime_error("Choose a recording explicitly with <input> --as3 <session>");
                source=session.sources.front();
            }
            opened=std::make_unique<SerReader>(source);
            fitSessionToSource(session,opened->info);
            for(const auto& notice:session.notices)std::cerr<<"AS4 import: "<<notice<<"\n";
            o=std::move(session.options);
        }
        for(int i=startOptions;i<argc;++i){std::string key=utf8(argv[i]);auto value=[&](){if(++i>=argc)throw std::runtime_error("Missing value for "+key);return utf8(argv[i]);};
            if(key=="--output"){o.output=fs::path(wide(value()));explicitOutput=true;}
            else if(command=="reference-preview"&&key=="--reference-samples"){
                referenceSampleLimit=integer(value());
                if(referenceSampleLimit<1||referenceSampleLimit>100000)throw std::runtime_error("Invalid reference sample limit");
            }
            else if(key=="--method"){auto v=value();if(v!="lucky"&&v!="speckle"&&v!="fourier")throw std::runtime_error("Unknown method");o.method=v=="fourier"?Options::Method::Fourier:v=="speckle"?Options::Method::Speckle:Options::Method::Lucky;}
            else if(key=="--target"){auto v=value();if(v!="surface"&&v!="planet")throw std::runtime_error("Unknown target");o.target=v=="planet"?Options::Target::Planet:Options::Target::Surface;}
            else if(key=="--percent"){o.percentages=floats(value());o.counts.clear();}
            else if(key=="--count"||key=="--also-count"){if(key=="--count")o.percentages.clear();o.counts.clear();for(auto n:floats(value())){if(n!=std::floor(n))throw std::runtime_error("Frame count must be integer");o.counts.push_back(int(n));}}
            else if(key=="--first")o.first=integer(value());else if(key=="--last")o.last=integer(value());else if(key=="--step")o.step=integer(value());else if(key=="--max-frames")o.maxFrames=integer(value());
            else if(key=="--ap-size")o.apSize=integer(value());else if(key=="--search")o.searchRadius=integer(value());else if(key=="--noise")o.noiseRobust=integer(value());else if(key=="--reference"){o.referenceFrames=integer(value());o.referenceMode=Options::ReferenceMode::Fixed;}else if(key=="--threads")o.threads=integer(value());
            else if(key=="--quality"){
                auto kind=value();
                if(kind=="gradient")o.qualityEstimator=QualityEstimator::Gradient;
                else if(kind=="horizontal")o.qualityEstimator=QualityEstimator::Horizontal;
                else if(kind=="laplacian")o.qualityEstimator=QualityEstimator::Laplacian;
                else throw std::runtime_error("Quality estimator must be gradient or laplacian");
            }
            else if(key=="--reference-auto")o.referenceMode=Options::ReferenceMode::Automatic;
            else if(key=="--reference-percent"){o.referencePercent=std::stof(value());o.referenceMode=Options::ReferenceMode::Percentage;}
            else if(key=="--reference-center")o.referenceCenterPercent=std::stof(value());
            else if(key=="--auto-anchor")o.autoAnchor=true;
            else if(key=="--keep-best")o.keepBestPercent=std::stof(value());
            else if(key=="--reject-abrupt")o.rejectAbrupt=true;
            else if(key=="--transparency-recovery")o.transparencyRecovery=true;
            else if(key=="--sigma-passes"){o.sigmaPasses=integer(value());if(o.sigmaPasses<1||o.sigmaPasses>2)throw std::runtime_error("Sigma passes must be 1 or 2");}
            else if(key=="--pre-gain"){o.preGain=std::stof(value());if(!(o.preGain>=1&&o.preGain<=5))throw std::runtime_error("Pre-gain must be 1 to 5");}
            else if(key=="--rotation-endpoints"){
                const auto a=floats(value());if(a.size()!=2||!std::isfinite(a[0])||!std::isfinite(a[1]))throw std::runtime_error("Expected first,last angles");
                o.rotationEndpoints=std::pair{a[0],a[1]};o.observerRotation.reset();o.rotationRate=0;o.autoRotation=false;
            }
            else if(key=="--local-quality")o.localQuality=true;
            else if(key=="--single-reference")o.doubleReference=false;
            else if(key=="--normalize-joint")o.normalizeRgb=false;
            else if(key=="--no-rgb-align")o.rgbAlign=false;
            else if(key=="--no-row-noise")o.rowNoise=false;
            else if(key=="--no-column-noise")o.columnNoise=false;
            else if(key=="--sigma-clip")o.sigmaClip=std::stof(value());
            else if(key=="--sharpen-filter")o.sharpenFilter=wide(value());
            else if(key=="--edge-aps")o.apCloseToEdge=true;
            else if(key=="--no-planet-centroid")o.planetCentroid=false;
            else if(key=="--planet-threshold")o.planetThreshold=std::stof(value());
            else if(key=="--row-noise")o.rowNoise=true;
            else if(key=="--column-noise")o.columnNoise=true;
            else if(key=="--background-percentile")o.backgroundPercentile=std::stof(value());
            else if(key=="--background-adu")o.backgroundValue=std::stof(value());
            else if(key=="--ultra-smooth")o.ultraSmooth=true;
            else if(key=="--no-tracking-buffer")o.trackingBuffer=false;
            else if(key=="--clips"){
                std::istringstream fields(value());
                std::vector<int> args;
                for(std::string field;std::getline(fields,field,',');)args.push_back(integer(field));
                if(args.size()==2)o.clips=RecordingClips{0,-1,args[0],args[1]};
                else if(args.size()==4)o.clips=RecordingClips{args[0],args[1],args[2],args[3]};
                else throw std::runtime_error("Clips require length,interval or first,last,length,interval");
            }
            else if(key=="--exhaustive-search")o.exhaustiveSearch=true;
            else if(key=="--ap-brightness")o.apMinBrightness=std::stof(value());else if(key=="--ap-contrast")o.apMinContrast=std::stof(value());
            else if(key=="--ap-center-brightness")o.apMinCenterBrightness=std::stof(value());
            else if(key=="--drizzle")o.drizzle=std::stof(value());else if(key=="--pixfrac")o.pixfrac=std::stof(value());else if(key=="--normalize")o.normalizeTo=std::stof(value());else if(key=="--sharpen")o.sharpenAmount=std::stof(value());
            else if(key=="--drizzle-kernel")o.drizzleKernel=parseDrizzleKernel(value());
            else if(key=="--drizzle-sigma")o.drizzleSigma=std::stof(value());
            else if(key=="--drizzle-quality-weights")o.drizzleQualityWeights=true;
            else if(key=="--drizzle-flux-normalize")o.drizzleFluxNormalize=true;
            else if(key=="--chroma-prefilter")o.chromaPrefilter=std::stof(value());
            else if(key=="--supersample-cubic")o.cubicSupersampling=true;
            else if(key=="--resample-2x"){o.drizzle=2;o.cubicSupersampling=true;}
            else if(key=="--raw-cfa-drizzle")o.rawCfaDrizzle=true;
            else if(key=="--cfa-rgb-align")o.cfaRgbAlign=true;
            else if(key=="--speckle-strength")o.speckleStrength=std::stof(value());else if(key=="--speckle-cutoff")o.speckleCutoff=std::stof(value());else if(key=="--speckle-gain")o.speckleMaxGain=std::stof(value());
            else if(key=="--fourier-power")o.fourierPower=std::stof(value());else if(key=="--fourier-strength")o.fourierStrength=std::stof(value());
            else if(key=="--derotate")o.autoRotation=true;else if(key=="--max-rotation")o.maxRotation=std::stof(value());else if(key=="--rotation-rate")o.rotationRate=std::stof(value());else if(key=="--fps")o.fps=std::stof(value());
            else if(key=="--field-rotation"){
                auto geometry=floats(value());
                if(geometry.size()!=4&&geometry.size()!=6)throw std::runtime_error("Expected latitude,altitude,azimuth,duration-seconds[,first,last]");
                o.observerRotation=ObserverRotation{geometry[0],geometry[1],geometry[2],geometry[3]};
                if(geometry.size()==6){
                    for(float frame:{geometry[4],geometry[5]})
                        if(frame< -1||double(frame)>INT_MAX||frame!=std::floor(frame))throw std::runtime_error("Invalid field rotation frame index");
                    o.observerRotation->firstFrame=int(geometry[4]);o.observerRotation->lastFrame=int(geometry[5]);
                }
            }
            else if(key=="--reverse-field-rotation")reverseFieldRotation=true;
            else if(key=="--expand")o.expand=true;else if(key=="--no-coverage")o.saveCoverage=false;else if(key=="--reference-index")o.referenceIndex=integer(value());
            else if(key=="--double-reference")o.doubleReference=true;
            else if(key=="--resample"){auto v=value();if(v!="linear"&&v!="cubic")throw std::runtime_error("Resampling must be linear or cubic");o.resampling=v=="cubic"?Resampling::Cubic:Resampling::Linear;}
            else if(key=="--subpixel"){auto v=value();if(v!="coupled"&&v!="axis")throw std::runtime_error("Subpixel fit must be coupled or axis");o.coupledSubpixel=v=="coupled";}
            else if(key=="--exclude"){for(float v:floats(value())){if(v<0||v!=std::floor(v)||v>2147483647.f)throw std::runtime_error("Excluded frame indexes must be nonnegative integers");o.excluded.push_back(uint32_t(v));}}
            else if(key=="--exclude-file"){
                const auto excluded=pp::readExcludedFrames(fs::path(wide(value())));
                o.excluded.insert(o.excluded.end(),excluded.begin(),excluded.end());
            }
            else if(key=="--anchor"){auto v=floats(value());if(v.size()!=4)throw std::runtime_error("Anchor expects x,y,width,height");for(float t:v)if(t!=std::floor(t))throw std::runtime_error("Anchor coordinates must be integers");o.anchor={int(v[0]),int(v[1]),int(v[2]),int(v[3])};}
            else if(key=="--roi"){auto v=floats(value());if(v.size()!=4)throw std::runtime_error("ROI expects x,y,width,height");for(float t:v)if(t!=std::floor(t))throw std::runtime_error("ROI coordinates must be integers");o.roi={int(v[0]),int(v[1]),int(v[2]),int(v[3])};}
            else if(key=="--color"){
                auto v=value();
                bool matched=false;
                for(auto [name,id]:{std::pair{"auto",-1},std::pair{"mono",0},std::pair{"rggb",8},std::pair{"grbg",9},
                    std::pair{"gbrg",10},std::pair{"bggr",11},std::pair{"rgb",100},std::pair{"bgr",101},
                    std::pair{"cyym",16},std::pair{"ycmy",17},std::pair{"ymcy",18},std::pair{"myyc",19}})
                    if(v==name){o.colorOverride=id;matched=true;break;}
                if(!matched)throw std::runtime_error("Unknown color format");
            }
            else if(key=="--dark")o.dark=fs::path(wide(value()));else if(key=="--flat")o.flat=fs::path(wide(value()));
            else if(key=="--defect-map")o.defectMap=fs::path(wide(value()));
            else if(key=="--blur-x")o.blurHorizontal=std::stof(value());
            else if(key=="--blur-y")o.blurVertical=std::stof(value());
            else if(key=="--sharp-raw-blend")o.sharpRawBlend=std::stof(value());
            else if(key=="--force-rgb")o.forceRgb=true;
            else if(key=="--normalize-rgb")o.normalizeRgb=true;
            else if(key=="--tiff-compression"){
                auto kind=value();
                if(kind=="none")o.tiffCompression=TiffCompression::None;
                else if(kind=="lzw")o.tiffCompression=TiffCompression::Lzw;
                else if(kind=="zip")o.tiffCompression=TiffCompression::Zip;
                else throw std::runtime_error("TIFF compression must be none, lzw or zip");
            }
            else if(key=="--prefix")o.outputPrefix=wide(value());
            else if(key=="--stack-folders")o.outputSubfolders=true;
            else if(key=="--save-session")o.saveSession=true;
            else if(key=="--open-result-with")applications.emplace_back(wide(value()));
            else if(key=="--detector")detector=wide(value());
            else if(key=="--filename-template")o.naming.file=wide(value());
            else if(key=="--folder-template")o.naming.folder=wide(value());
            else if(key=="--folder-filename-template")o.naming.folderFile=wide(value());
            else if(key=="--name-separator")o.naming.separator=wide(value());
            else if(key=="--keep-empty-name-fields")o.naming.omitEmpty=false;
            else if(key=="--top"){top=integer(value());if(top<=0)throw std::runtime_error("Top frame count must be positive");}
            else if(key=="--stabilized")stabilized=true;
            else if(key=="--aps"){o.manualAPMode=true;o.manualAPs=readAPs(fs::path(wide(value())));}
            else if(key=="--global-only")o.local=false;else if(key=="--global-quality")o.localQuality=false;else if(key=="--single-scale")o.multiScale=false;
            else if(key=="--rgb-align")o.rgbAlign=true;else if(key=="--crop-valid")o.cropValid=true;else if(key=="--invert-endian")o.invertEndian=true;
            else if(key=="--fits")o.outputFits=true;else if(key=="--no-png")o.outputPng=false;else if(key=="--png")o.outputPng=true;
            else if(key=="--no-tiff")o.outputTiff=false;else if(key=="--tiff")o.outputTiff=true;else throw std::runtime_error("Unknown option: "+key);
        }
        if(reverseFieldRotation){
            if(!o.observerRotation)throw std::runtime_error("Set observer geometry before reversing field rotation");
            o.observerRotation->reverse=true;
        }
        if(command=="describe-stack"){
            const SerReader reader(source,nullptr,SequenceMetadata::FormatOnly);
            const int color=o.colorOverride<0?reader.info.color:o.colorOverride;
            if(isMosaicColor(color)&&reader.info.channels()!=1)throw std::runtime_error("Cannot reinterpret RGB data as Bayer");
            const bool candidate=usesBayerDrizzle(o,color,0,0);
            const int darkChannels=candidate&&!o.dark.empty()?readStackCalibration(o.dark).c:0;
            const int flatChannels=candidate&&!o.flat.empty()?readStackCalibration(o.flat).c:0;
            const bool raw=usesBayerDrizzle(o,color,darkChannels,flatChannels);
            if(o.rawCfaDrizzle&&!raw)throw std::runtime_error("Raw CFA Drizzle is unavailable for these settings");
            std::cout<<"{\"scale\":"<<o.drizzle<<",\"color\":"<<color<<",\"color_override\":"<<o.colorOverride
                <<",\"raw_bayer\":"<<(raw?"true":"false")<<"}\n";
            return 0;
        }
        auto progress=[](const std::string& stage,int done,int total){pp::workProgress(stage,done,total);};
        auto serProgress=[](size_t done,size_t total){pp::workProgress("Exporting SER",done,total);};
        pp::workProgress("Preparing source");
        auto input=[&]()->SerReader&{if(!opened)opened=std::make_unique<SerReader>(source);return *opened;};
        if(command=="detect"){
            if(!explicitOutput||detector.empty())throw std::runtime_error("Specify --detector and --output");
            uint32_t pid=exportForDeTeCt(input(),o,detector,o.output);
            std::cout<<"{\"process_id\":"<<pid<<"}\n";
            return 0;
        }
        if(command=="make-dark"||command=="make-flat"||command=="export-ser"||command=="export-frames"||command=="save-as3"){
            if(!explicitOutput)throw std::runtime_error("Specify --output for this operation");
            auto& s=input();
            if(command=="export-ser"&&!top){
                if(stabilized)throw std::runtime_error("Use export-frames --stabilized for registered images");
                s.exportSer(o.output,frameIndices(s.info,o),nullptr,false,serProgress);
                return 0;
            }
            if(command=="make-dark"||command=="make-flat"){
                writeTiff(o.output,Pipeline::makeMaster(s,o,command=="make-flat",progress),o.tiffCompression);
                return 0;
            }
            Pipeline p(s,o,progress);
            if(command=="save-as3"){
                auto a=p.analyze();
                if(!o.output.parent_path().empty())fs::create_directories(o.output.parent_path());
                writeAs4Session(o.output,s.info,o,&a);
            }else{
                if(command=="export-ser"&&stabilized)throw std::runtime_error("Use export-frames --stabilized for registered images");
                Analysis a;
                if(top||stabilized)a=p.analyze();
                auto indices=top?bestFrameIndices(a,top):frameIndices(s.info,o);
                if(command=="export-ser")s.exportSer(o.output,indices,nullptr,false,serProgress);
                else exportImages(p,o.output,indices,stabilized?&a:nullptr,o.resampling,progress);
            }
            return 0;
        }
        if(command=="inspect"){auto& x=input().info;std::cout<<"{\"width\":"<<x.w<<",\"height\":"<<x.h<<",\"bits\":"<<x.bits<<",\"color\":"<<x.color<<",\"endian\":"<<x.endian<<",\"frames\":"<<x.frames<<",\"bytes\":"<<x.fileBytes<<",\"format\":\""<<jsonEscape(x.format)<<"\",\"nominal_fps\":"<<x.nominalFps<<",\"timestamps\":"<<(x.hasTimestamps?"true":"false")<<",\"observer\":\""<<jsonEscape(x.observer)<<"\",\"instrument\":\""<<jsonEscape(x.instrument)<<"\",\"capture_metadata\":"<<captureMetadataJson(readCaptureMetadata(x.source))<<"}\n";return 0;}
        if(command=="reference-preview"){
            if(!explicitOutput)throw std::runtime_error("Specify --output for the reference preview");
            auto& s=input();
            const auto a=Pipeline(s,o,progress).buildReference(referenceSampleLimit);
            fs::create_directories(o.output);
            const auto path=o.output/"reference.fits";
            writeFits(path,a.reference);
            std::cout<<"{\"outputs\":[{\"file\":\""<<jsonEscape(utf8(path.wstring()))
                <<"\"}],\"evaluated_frames\":"<<a.frames.size()<<",\"reference_frames\":"<<a.referenceFramesUsed
                <<",\"reference_index\":"<<a.referenceIndex<<",\"initial_reference_only\":"<<(o.doubleReference?"true":"false")<<"}\n";
            return 0;
        }
        if(command=="stack"||command=="analyze"){auto& s=input();Pipeline p(s,o,progress);
            if(command=="analyze"){
                fs::create_directories(o.output);
                auto a=p.analyze();
                progress("Writing analysis",0,2);
                writeAnalysis(o.output/"analysis.json",a,o,s.info);
                progress("Writing analysis",1,2);
                writeTiff(o.output/"reference.tif",a.reference);
                progress("Writing analysis",2,2);
            }
            else {auto start=std::chrono::steady_clock::now();auto results=p.run();double sec=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();std::cout<<"{\"seconds\":"<<sec<<",\"outputs\":[";for(size_t i=0;i<results.size();++i){if(i)std::cout<<",";std::cout<<"{\"file\":\""<<jsonEscape(utf8(results[i].file.wstring()))<<"\",\"frames\":"<<results[i].used<<",\"stack_seconds\":"<<results[i].seconds<<"}";}std::cout<<"]}\n";for(const auto& app:applications)openWithApplication(app,results.back().file);if(!detector.empty())exportForDeTeCt(s,o,detector,o.output/"detect");}return 0;
        }
        if(command=="batch"){std::vector<fs::path> paths;for(auto it=fs::recursive_directory_iterator(source);it!=fs::recursive_directory_iterator();++it){if(it->is_directory()&&it->path().filename().wstring().starts_with(L".")){it.disable_recursion_pending();continue;}if(it->is_regular_file()&&isVideoPath(it->path()))paths.push_back(it->path());}
            std::sort(paths.begin(),paths.end());fs::create_directories(o.output);if(fs::exists(o.output/"batch.jsonl"))throw std::runtime_error("Batch output already exists");std::ofstream log(o.output/"batch.jsonl");int failures=0;
            for(size_t i=0;i<paths.size();++i){
                Options job=o;
                auto relative=fs::relative(paths[i],source);
                if(hasExtension(relative,".ser")){
                    auto stem=relative;
                    stem.replace_extension();
                    if(!fs::exists(source/stem))relative=std::move(stem);
                }
                job.output=o.output/relative;
                auto name=jsonEscape(utf8(paths[i].wstring()));
                try{
                    SerReader s(paths[i]);
                    auto results=Pipeline(s,job,progress).run();
                    for(const auto& app:applications)openWithApplication(app,results.back().file);
                    if(!detector.empty())exportForDeTeCt(s,job,detector,job.output/"detect");
                    log<<"{\"source\":\""<<name<<"\",\"ok\":true}\n";
                }catch(const std::exception& e){
                    ++failures;
                    log<<"{\"source\":\""<<name<<"\",\"ok\":false,\"error\":\""<<jsonEscape(e.what())<<"\"}\n";
                }
                log.flush();
                std::cerr<<"Batch "<<i+1<<"/"<<paths.size()<<"\n";
            }
            std::cout<<"{\"recordings\":"<<paths.size()<<",\"failures\":"<<failures<<"}\n";
            return failures?1:0;
        }
        throw std::runtime_error("Unknown command: "+command);
    }catch(const std::exception& e){std::cerr<<"ERROR: "<<e.what()<<"\n";return 1;}
}

#ifdef _WIN32
int wmain(int argc,wchar_t** argv){
    SetConsoleOutputCP(CP_UTF8);
    return run(argc,argv);
}
#else
int main(int argc,char** argv){return pp::runWithWideArguments(argc,argv,run);}
#endif
