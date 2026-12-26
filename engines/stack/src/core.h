#pragma once
#include "drizzle.h"
#include "observation.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace sms {
namespace fs = std::filesystem;
inline constexpr const char* version="0.3.9";
constexpr double pi = 3.14159265358979323846;
enum class Resampling { Linear,Cubic };
enum class QualityEstimator { Gradient, Laplacian, Horizontal };
enum class TiffCompression { None, Lzw, Zip };
struct Image {
    int w=0,h=0,c=0;
    std::vector<float> p;
    Image()=default;
    Image(int width,int height,int channels=1,float value=0);
    float& at(int x,int y,int ch=0) { return p[(size_t(y)*w+x)*c+ch]; }
    float at(int x,int y,int ch=0) const { return p[(size_t(y)*w+x)*c+ch]; }
    float sample(float x,float y,int ch=0) const;
    float sample(float x,float y,int ch,Resampling) const;
    void samplePixel(float x,float y,float* channels,Resampling) const;
    bool empty() const { return p.empty(); }
};
struct Rect { int x=0,y=0,w=0,h=0; };
struct Shift { float x=0,y=0,confidence=1; };
Image gray(const Image&);
Image gray(Image&&);
Image crop(const Image&,Rect);
Image resize(const Image&,int,int);
Image blur(const Image&,float sigma);
Image translate(const Image&,Shift);
Image warpRigid(const Image&,Shift,float angleDegrees,Resampling=Resampling::Linear);
Image demosaic(const Image&,int color);
int bayerChannel(int color,int x,int y);
inline bool isBayerColor(int color){return color>=8&&color<=11;}
inline bool isMosaicColor(int color){return isBayerColor(color)||(color>=16&&color<=19);}
double mean(const Image&);
double quality(const Image&,int noiseRobust=4,QualityEstimator=QualityEstimator::Gradient);
void normalize(Image&,float target);
void sharpen(Image&,float amount);
struct SharpenKernel {
    std::array<float,25> weights{};
    float offset=0;
};
SharpenKernel readSharpenKernel(const fs::path&);
void sharpen(Image&,const SharpenKernel&);
// Inverse transform from the reference grid into the source channel.
struct ChannelAlignment { Shift shift; float scale=1.f; };
ChannelAlignment refineChannelAlignment(const Image& reference,const Image& moving,Shift initial,bool coupled=true);
std::array<ChannelAlignment,3> estimateCfaAlignment(const Image& raw,int color,Rect roi,bool coupled,
                                                    const std::atomic<bool>* cancel);
Image warpChannel(const Image&,ChannelAlignment,Resampling);
void alignRGB(Image&,Resampling=Resampling::Linear,bool coupled=true,bool correctScale=false,
              std::array<std::optional<ChannelAlignment>,2>* measured=nullptr);
void prefilterChroma(Image&,float sigma);

struct SerInfo {
    fs::path source;
    std::string format="SER";
    int w=0,h=0,bits=0,color=0;
    uint32_t frames=0,endian=0;
    uint64_t frameBytes=0,fileBytes=0,utcTicks=0;
    uint64_t sourceStamp=0;
    double nominalFps=0;
    bool hasTimestamps=false;
    std::string observer,instrument,telescope;
    int channels() const { return color==100||color==101 ? 3:1; }
};
class SequenceSource;
// Format-only readers inspect the recorded pixel layout without decoding a video.
enum class SequenceMetadata { Full, Preview, FormatOnly, VideoPlayback };
class SerReader {
    struct Mapping;
    std::unique_ptr<Mapping> mapping;
    std::unique_ptr<SequenceSource> sequence;
public:
    SerInfo info;
    explicit SerReader(const fs::path&,std::atomic<bool>* cancel=nullptr,SequenceMetadata metadata=SequenceMetadata::Full);
    ~SerReader();
    SerReader(const SerReader&)=delete;
    Image frame(uint32_t index,int colorOverride=-1,bool raw=false,bool invertEndian=false,Rect region={}) const;
    Image sampledFrame(uint32_t index,int width,int height) const;
    uint64_t timestamp(uint32_t index) const;
    fs::path imagePath(uint32_t index) const;
    void exportSer(const fs::path&,const std::vector<uint32_t>&,std::atomic<bool>* cancel=nullptr,bool updateStartTime=false,
                   const std::function<void(size_t,size_t)>& progress={}) const;
};
using Complex=std::complex<float>;
int nextPow2(int);
void fft1(Complex*,int,bool inverse=false);
void fft2(std::vector<Complex>&,int,int,bool inverse=false);
std::vector<Complex> spectrum(const Image&,int width,int height,bool window=false);
Shift phaseCorrelate(const Image& reference,const Image& moving,int maxSize=512);
Shift localRegister(const Image& reference,const Image& moving,int cx,int cy,int size,int radius);
Shift centroidShift(const Image& reference,const Image& moving,float threshold=.25f);
class LocalRegistration {
    struct Impl;
    std::shared_ptr<const Impl> data;
public:
    LocalRegistration(const Image&,int cx,int cy,int size,int radius,bool coupled=true,bool exhaustive=false);
    Shift match(const Image&,Shift initial={}) const;
};
class GlobalRegistration {
    struct Impl;
    std::shared_ptr<const Impl> data;
public:
    explicit GlobalRegistration(const Image&,int maxSize=512,Rect anchor={},bool coupled=true);
    Shift match(const Image&) const;
};
struct RigidShift { Shift shift;float angle=0; };
class RigidRegistration {
    struct Impl;
    std::shared_ptr<const Impl> data;
public:
    RigidRegistration(const Image&,bool autoRotation=false,float maxAngle=3,Rect anchor={},bool coupled=true);
    RigidShift match(const Image&,float knownAngle=0) const;
};

struct AP { int x=0,y=0,size=64; float contrast=0; };
struct ObserverRotation {
    float latitude=0,altitude=0,azimuth=0,durationSeconds=0;
    bool reverse=false;
    int firstFrame=0,lastFrame=-1;
};
double observerFieldAngle(const ObserverRotation&,double secondsFromStart);
struct FrameScore { uint32_t index=0; double quality=0; Shift shift; bool valid=true; float angle=0; float level=0; bool rejected=false; float contrast=0; };
struct RecordingClips {
    int first=0,last=-1,length=20,interval=5;
};
struct OutputNaming {
    std::wstring file,folder=L"AS_[sc]",folderFile,separator=L"_";
    bool omitEmpty=true;
    std::array<std::wstring,17> labels{
        L"F",L"P",L"grad",L"lapl",L"ap",L"",L"Drizzle15",L"Drizzle30",
        L"Resample20",L"",L"conv",L"",L"expand",L"",L"limit",L"local",L"global"
    };
};
struct Options {
    enum class Method { Lucky,Speckle,Fourier } method=Method::Lucky;
    enum class Target { Surface,Planet } target=Target::Surface;
    enum class ReferenceMode { Fixed, Percentage, Automatic } referenceMode=ReferenceMode::Fixed;
    QualityEstimator qualityEstimator=QualityEstimator::Gradient;
    std::vector<float> percentages{20,50,80};
    std::vector<int> counts;
    int first=0,last=-1,step=1,maxFrames=0;
    int noiseRobust=4,apSize=64,searchRadius=8,referenceFrames=16,threads=0;
    int colorOverride=-1;
    int referenceIndex=-1;
    std::optional<std::pair<float,float>> rotationEndpoints;
    int sigmaPasses=1;float preGain=1;
    float rotationRate=0,fps=0,maxRotation=3;
    float apMinBrightness=.04f,apMinContrast=.002f,drizzle=1,pixfrac=.8f;
    float apMinCenterBrightness=0;
    DrizzleKernel drizzleKernel=DrizzleKernel::Legacy;
    float drizzleSigma=.45f;
    bool drizzleQualityWeights=false,drizzleFluxNormalize=false,cfaRgbAlign=false;
    bool recenterBayer=false;
    float normalizeTo=0,sharpenAmount=0,speckleStrength=.45f,speckleCutoff=.7f,speckleMaxGain=2;
    float fourierPower=4,fourierStrength=.65f;
    float chromaPrefilter=0;
    float referencePercent=20,referenceCenterPercent=100,keepBestPercent=100;
    float blurHorizontal=0,blurVertical=0,sharpRawBlend=0,planetThreshold=.25f;
    float backgroundPercentile=6,backgroundValue=-1,sigmaClip=0;
    bool cubicSupersampling=false;
    bool autoAnchor=false,planetCentroid=true,rejectAbrupt=false,apCloseToEdge=false,rawCfaDrizzle=false;
    bool rowNoise=false,columnNoise=false,exhaustiveSearch=false,transparencyRecovery=false;
    bool ultraSmooth=false,trackingBuffer=true;
    bool showHistogram=false,showAlignmentPoints=true;
    int previewGain=0;
    std::optional<ObserverRotation> observerRotation;
    bool local=true,multiScale=true,rgbAlign=false,cropValid=false,invertEndian=false,manualAPMode=false;
    bool outputFits=false,outputPng=true,localQuality=true;
    bool outputTiff=true,forceRgb=false,normalizeRgb=false,outputSubfolders=false,saveSession=false;
    TiffCompression tiffCompression=TiffCompression::None;
    std::wstring outputPrefix;
    OutputNaming naming;
    std::optional<RecordingClips> clips;
    bool autoRotation=false,expand=false,saveCoverage=true,doubleReference=false;
    Resampling resampling=Resampling::Cubic;
    bool coupledSubpixel=true;
    Rect roi,anchor;
    fs::path dark,flat,defectMap,sharpenFilter,output="results";
    std::vector<AP> manualAPs;
    std::vector<uint32_t> excluded;
};
Image readStackCalibration(const fs::path& path);
bool usesBayerDrizzle(const Options& options,int color,int darkChannels,int flatChannels);
using Progress=std::function<void(const std::string&,int,int)>;
struct TrackingFrame {
    uint32_t index=0;
    Shift shift;
    float angle=0;
    Image gray;
};
struct Analysis {
    Image reference;
    std::vector<FrameScore> frames;
    std::vector<AP> aps;
    double seconds=0;
    Rect roi;
    std::vector<float> localScores; // frame-major, same order as frames
    uint32_t referenceIndex=0;
    int referencePasses=1,bootstrapFrames=0;
    int effectiveNoise=4,referenceFramesUsed=0;
    float transparencyFloor=0;
    Rect anchor;
    // Bounded, optional reuse of already computed matching images. The
    // full selected stack still reads its original calibrated colour frames.
    std::vector<TrackingFrame> trackingCache;
    uint64_t trackingCacheTag=0,trackingCacheBytes=0;
    fs::file_time_type trackingCacheStamp{};
};
struct StackResult {
    Image image; int used=0; double seconds=0; fs::path file;
    fs::path samplingReference,samplingSource;
    uint32_t samplingFrame=0;int samplingWidth=0,samplingHeight=0;
    double outputPixelsPerInputPixel=1;
    std::vector<AP> usedPoints;
    int evaluatedFrames=0,alignmentPoints=0;
    float requestedPercent=0;
    std::optional<DrizzleProfile> drizzleProfile;
    bool drizzleBayer=false,bayerRecentered=false;
    std::optional<std::array<ChannelAlignment,3>> cfaAlignment;
    int speckleFrames=0; uint64_t uncoveredPixels=0,uncoveredTotal=0;
    double readSeconds=0,matchSeconds=0,accumulationSeconds=0,speckleSeconds=0;
    std::string speckleStatus="not_requested";
    int fourierFrames=0;
    double fourierSeconds=0;
    std::string fourierStatus="not_requested";
    Image coverage;
    float originX=0,originY=0;
    uint32_t trackingCacheHits=0,trackingCacheMisses=0;
    uint64_t cfaUncoveredSamples=0;
    uint64_t sigmaRejectedSamples=0;
    bool sigmaApplied=false;
    uint32_t contributingFrames=0,timedFrames=0;
    uint64_t earliestTicks=0,latestTicks=0;
    Observation observation;
};
class Pipeline {
    const SerReader& ser;
    Options opt;
    Image dark,flat,defects;
    std::optional<SharpenKernel> sharpenKernel;
    float flatMean=1;
    uint64_t trackingTag=0;
    std::atomic<bool>* cancel;
    Progress progress;
    float rotationFor(uint32_t index,uint32_t referenceIndex) const;
    void alignFrames(Analysis&) const;
    Image loadFrame(uint32_t,bool rawCfa) const;
public:
    Pipeline(const SerReader&,Options,Progress={},std::atomic<bool>* cancel=nullptr);
    Image load(uint32_t) const;
    Analysis buildReference(int sampleLimit=0) const;
    Analysis analyze();
    StackResult stack(const Analysis&,int count,const std::string& progressPrefix={});
    std::vector<StackResult> run(const Analysis* existing=nullptr);
    static Image makeMaster(const SerReader&,const Options&,bool subtractDark,Progress={},std::atomic<bool>* cancel=nullptr);
    void checkCancel() const;
};
std::vector<AP> makeAPs(const Image&,const Options&);
std::vector<AP> readAPs(const fs::path&);
Image speckleReconstruct(const std::vector<Image>&,const Options&,Progress={},std::atomic<bool>* cancel=nullptr);
Image fourierReconstruct(const std::vector<Image>&,const Options&,Progress={},std::atomic<bool>* cancel=nullptr);
Image readImage(const fs::path&);
Image readImage(const fs::path&,Observation*);
struct RasterSize {
    int w=0,h=0;
    RasterSize fit(RasterSize limit) const{
        if(limit.w==0&&limit.h==0)return *this;
        if(w<=0||h<=0||limit.w<=0||limit.h<=0)throw std::runtime_error("Invalid raster bounds");
        if(w<=limit.w&&h<=limit.h)return *this;
        const int64_t width=int64_t(limit.h)*w/h;
        return width<=limit.w?RasterSize{int(std::max<int64_t>(1,width)),limit.h}:
            RasterSize{limit.w,std::max(1,int(int64_t(limit.w)*h/w))};
    }
};
Image readImageSampled(const fs::path&,Observation*,RasterSize limit,RasterSize& original);
struct RasterInfo {int w,h,channels,bayer=0;};
RasterInfo inspectRaster(const fs::path&);
RasterInfo inspectFits(const fs::path&);
Image readFits(const fs::path&);
Image readFits(const fs::path&,Observation*);
Image readFitsSampled(const fs::path&,Observation*,RasterSize limit,RasterSize& original);
void writeTiff(const fs::path&,const Image&,TiffCompression=TiffCompression::None);
void writePng(const fs::path&,const Image&);
void writeFitsRows(const fs::path&,int w,int h,int channels,const Observation&,
                   const std::function<void(int channel,int y,float* pixels)>&);
void writeFits(const fs::path&,const Image&);
void writeFits(const fs::path&,const Image&,const std::string& observationUtc);
void writeFits(const fs::path&,const Image&,const Observation&);
void writeAnalysis(const fs::path&,const Analysis&,const Options&,const SerInfo&);
void writeStackReport(const fs::path&,const StackResult&);
std::vector<uint32_t> frameIndices(const SerInfo&,const Options&);
std::string utf8(const std::wstring&);
uint64_t sourceFileStamp(const fs::path&,uint64_t bytes,uint64_t previous=14695981039346656037ull);
std::wstring wide(const std::string&);
std::string jsonEscape(const std::string&);
}
