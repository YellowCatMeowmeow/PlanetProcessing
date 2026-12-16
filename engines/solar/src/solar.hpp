#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <span>
#include <vector>

namespace sms {class SerReader;}
namespace solar {
namespace fs = std::filesystem;
struct Image {
    int w=0,h=0;
    std::vector<float> p;
    std::vector<float> rgb; // Optional interleaved RGB; p is always luminance for analysis.
    Image()=default;
    Image(int width,int height):w(width),h(height),p(size_t(width)*height){}
    float& at(int x,int y){return p[size_t(y)*w+x];}
    float at(int x,int y) const {return p[size_t(y)*w+x];}
    bool empty() const{return p.empty();}
    bool color() const{return !p.empty()&&rgb.size()==p.size()*3;}
    void updateLuminance(){if(color())for(size_t i=0;i<p.size();++i)p[i]=.2126f*rgb[i*3]+.7152f*rgb[i*3+1]+.0722f*rgb[i*3+2];}
};
struct Disk {double x=0,y=0,r=0; bool valid=false;};
struct Transform {
    double a=1,b=0,c=0,d=1,tx=0,ty=0;
};
enum class AlignMode {None,Disk,Hybrid,Texture};
enum class Palette {Mono,Halpha,Gold,Red,CaK,Custom,Original};
enum class SharpenMode {Legacy,WaveletsWiener};
struct GradientStop {
    double position=0;
    std::array<double,3> color={0,0,0};
    double midpoint=0.5; // Interpolation midpoint of the following segment.
};
enum class ExportFormat {Tiff16,Png,Mp4,Gif,Fits};
enum class StackMode {Mean,Maximum,Minimum,Median,Percentile,TrimmedMean,SigmaClippedMean,
    RMS,GeometricMean,HarmonicMean,Sum,Multiply,Screen,Range,StandardDeviation,DarkTrail,LightTrail};
enum class StackAlignment {None,Disk,Current};
struct StackOptions {
    StackMode mode=StackMode::Minimum;
    StackAlignment alignment=StackAlignment::Disk;
    bool normalizeBrightness=true;
    double percentile=10,trimPercent=10,sigma=2.5,trailThreshold=.03;
};
struct FlatRegion {
    double x=0,y=0,w=0,h=0;
    bool enabled()const{return w>0&&h>0;}
    bool valid()const{return x>=0&&y>=0&&w>=0&&h>=0&&x+w<=1.000001&&y+h<=1.000001&&((w==0&&h==0)||enabled());}
    bool contains(double u,double v)const{return u>=x&&v>=y&&u<x+w&&v<y+h;}
};
struct FlatSettings {
    FlatRegion meter,protect;
    double strength=0,scale=.16,limit=1.35,anchor=0,gap=0;
    int radius=3;
    bool recoverDisk=false;
    bool valid() const;
};
struct Settings {
    FlatSettings flat;
    AlignMode mode=AlignMode::Hybrid;
    bool meridianFlip=false;
    int jitterWindow=21, brightnessWindow=5;
    double match=0.85,cloud=0,cloudScale=0.2;
    double black=0.25,white=99.75,exposure=0,gamma=1,contrast=1;
    double denoise=0,localContrast=0,prominence=0,sharpen=0.8,radius=1.4,saturation=1;
    bool multiscale=true,invert=false;
    Palette palette=Palette::Original;
    double fps=10;
    SharpenMode sharpenMode=SharpenMode::WaveletsWiener;
    double noisePrefilter=0,wienerStrength=0,psfSize=1;
    double hfSize=1,hfStrength=80,lfSize=12,lfStrength=0,adaptiveNoise=0;
    bool stfEnabled=false,stfExport=false;
    double stfShadows=0,stfMidtones=.5,stfHighlights=1;
    bool northCalibrated=false,northUp=false,solarMirror=false;
    bool linear=false,passthrough=false,flatOutput=false,autoCrop=false;
    bool showAxis=false,showGrid=false,showGong=false;
    double northAngle=0,gongOpacity=.35;
    int captureUtcOffset=480;
    std::string observationUtc,gongUtc,gongId,gongPath,northReference;
    bool hasStackRecipe=false;StackOptions stackOptions;std::vector<size_t> stackIndices;
    std::vector<GradientStop> gradient={
        {0,{0,0,0},.5},{.3,{.36,.015,0},.5},
        {.67,{.95,.30,.015},.5},{1,{1,.88,.56},.5}};
    // Piecewise-linear luminance curve; endpoints are always included.
    std::vector<std::array<double,2>> curve={{0,0},{1,1}};
};
struct Profile {double low=0,high=1,mid=0.5; Disk disk;};
// Disk-relative tile levels, normalized to the frame's median. Zero means no sample.
using DiskTiles=std::array<uint8_t,81>;
using ShadowCells=std::bitset<81>;
DiskTiles diskTiles(const Image&,Disk);
double localizedShadow(const DiskTiles&,std::span<const DiskTiles* const> neighbors,ShadowCells* cells=nullptr);
inline constexpr double shadowThreshold=.20;
struct Metrics {
    double sharpness=0,brightness=0,contrast=0,clipped=0,seam=0,asQuality=-1,score=0;
    int w=0,h=0;
    Disk disk;
    std::string reason;
    DiskTiles tiles{};
};
struct Frame {
    fs::path path;
    bool enabled=true,readable=true;
    Transform transform;
    Metrics metrics;
    double gain=1,confidence=0;
    uint32_t recordingIndex=0;
    std::shared_ptr<const Image> flatSample;
    bool halfTurn=false,meridianTransition=false;
    double sameScore=0,oppositeScore=0;
    double meridianStep=0,meridianExtra=0;
    int meridianPairs=0;
};
struct Sequence {
    fs::path folder;
    std::vector<Frame> frames;
    size_t reference=0;
    bool analyzed=false;
    uint64_t signature=0;
    Profile profile;
    int w=0,h=0;
    std::shared_ptr<sms::SerReader> recording;
};

Image readFrame(const Sequence&,size_t);
std::vector<fs::path> sequenceImagePaths(const fs::path&);
// Signed deviation from both sides of a short excursion. Negative samples are unavailable.
double brightnessJumpPercent(std::span<const double> levels,size_t index);
fs::path screenSequence(Sequence&,const fs::path&,double threshold,bool requireDisk,
    std::function<void(size_t,size_t,const std::wstring&)> progress={},bool automatic=true,double brightnessJump=0);
fs::path writePreviewSequence(const Sequence&,const fs::path&,size_t reference,size_t frameLimit,
    std::function<void(size_t,size_t,const std::wstring&)> progress={});
std::vector<GradientStop> parseGradient(std::string_view);
std::string gradientJson(std::span<const GradientStop>);
// Pre-gradient linear luminance, sampled inside the solar disk (P10, P50, P90).
struct DiskTones {
    double low=0,mid=0,high=0;
    bool valid()const{return low>0&&low+.0001<mid&&mid+.0001<high&&high<.9995;}
    bool operator==(const DiskTones&)const=default;
};
DiskTones diskTones(std::span<const float> pixels,int w,int h,int channels=1);
std::vector<GradientStop> haCrimsonGradient();
struct GradientLevels {
    double black=0,white=1,gamma=1,outputBlack=0,outputWhite=1;
    DiskTones source{},target{};
};
std::vector<float> colorize(std::span<const float> luminance,std::span<const GradientStop>,bool invert,double saturation,GradientLevels levels={});
Image processLinear(const Image&,const Image&,const Profile&,const Settings&,const Transform&,double gain,
                    const Image* localGain=nullptr,double* appliedGain=nullptr);
struct StackSource {
    size_t index=0;fs::path path;uintmax_t bytes=0;int64_t writeTicks=0;
    Transform transform;double gain=1;
};
struct StackResult {
    Image image,reference;Profile referenceProfile;StackOptions options;
    fs::path referencePath;std::vector<StackSource> sources;
};
struct RGB {
    int w=0,h=0;
    std::vector<uint16_t> p; // RGB, 16 bits per channel throughout export.
};
using GradientCodes=std::vector<std::array<uint16_t,3>>;
GradientCodes gradientCodes(std::span<const GradientStop>,bool invert,double saturation,GradientLevels levels={});
RGB applyGradientCodes(const Image&,const GradientCodes&);
struct ExportOptions {
    // Secondary outputs, in addition to the primary ExportFormat.
    bool png=false,tiff=false,gif=false;
    int gifWidth=0; // 0 inherits the legacy export width
    double gifMB=0,gifFps=0;
    bool gifAutoFps=false;
    ExportFormat selectFormats(std::string_view csv);
};
struct ExportEffects {
    const Image* reference=nullptr;
    std::function<Image(Image,size_t)> beforeGeometry,afterGeometry;
    GradientCodes outputGradient;
    ExportOptions outputs;
};
RGB pixelCodes(const Image&);
struct Shift {double x=0,y=0,confidence=0;};
struct Point {
    double px=0,py=0;
    Point()=default;Point(double x,double y):px(x),py(y){}
    double x()const{return px;}double y()const{return py;}
    void setX(double value){px=value;}
    Point operator-(const Point& other)const{return {px-other.px,py-other.py};}
};
struct SolarMatch {Point local,reference;std::wstring label;bool prominence=false;};
struct OrientationResult {
    double angleDegrees=0,score=-1,runnerUpScore=-1,ambiguityMargin=0;
    double anchorResidual=1,anchorUniqueness=0;
    int localAnchorCount=0,referenceAnchorCount=0,matchedAnchorCount=0,matchedProminenceCount=0;
    bool mirrored=false,usedAnchors=false,accepted=false,partialFrame=false;
    std::vector<SolarMatch> matches;
};
struct SolarEphemeris {double pAngleDegrees=0,b0Degrees=0,l0Degrees=0;};
struct GongReference {fs::path path;std::string id,utc;double rotation=0;Image image;Disk disk;};
using Progress=std::function<void(size_t,size_t,const std::wstring&)>;
struct Cancelled:std::runtime_error {Cancelled():runtime_error("Operation cancelled") {}};
void checkCancel(const std::atomic_bool* cancel);
std::string utf8(const std::wstring& s);
std::wstring wide(const std::string& s);
std::string jsonString(const std::string& s);
Image readImage(const fs::path& path);
void writeRGB(const fs::path& path,const RGB& rgb,bool tiff16);
void writeGray16(const fs::path& path,const Image& image);
Image resize(const Image& in,int w,int h);
Image thumbnail(const Image& in,int maximum=640);
float sample(const Image& in,double x,double y);
Image blur(const Image& in,double sigma);
Disk detectDisk(const Image& in,bool smallDisk=false);
Profile profile(const Image& in,double black=0.25,double white=99.75);
Profile profile(const Image& in,double black,double white,const Disk* measuredDisk);
Transform diskTransform(const Image& source,const Image& reference,Disk src,Disk ref);
Image warp(const Image& in,int w,int h,const Transform& transform);
Shift phaseShift(const Image& reference,const Image& source);
std::vector<double> smooth(const std::vector<double>& values,int window);
std::vector<double> jitterCorrections(const std::vector<double>& positions,size_t anchor,int window);
Image correctCloud(const Image& in,const Image& ref,const Profile& p,double amount,double scale);
std::array<double,3> gradientColor(const std::vector<GradientStop>& stops,double position);
std::vector<GradientStop> paletteGradient(Palette palette);
// A display gradient inspired by CHASE H-alpha composites, not a radiometric scale.
std::vector<GradientStop> xiheGradient();
std::vector<GradientStop> haFourPointGradient();
Image wienerDeconvolve(const Image& input,double strength,double psfSize);
Image waveletSharpen(const Image& input,double hfSize,double hfStrength,double lfSize,double lfStrength,double adaptiveNoise);
Image waveletLayers(const Image& input,const std::array<double,6>& gainPercent,double adaptiveNoise);
Image enhance(const Image& input,const Settings& settings);
double midtonesTransfer(double midtones,double value);
double stfTransfer(double value,const Settings& settings);
void autoSTF(const Image& image,const Profile& profile,Settings& settings);
double signedDegrees(double angle);
Transform northTransform(Disk disk,double angle,bool mirrored);
OrientationResult estimateSolarOrientation(const Image& local,Disk localDisk,const Image& reference,Disk referenceDisk,const std::atomic_bool* cancel=nullptr);
std::optional<int64_t> parseUtc(const std::string& text);
std::string formatUtc(int64_t seconds);
std::optional<std::string> captureTime(const fs::path& path,int utcOffsetMinutes=480);
SolarEphemeris solarEphemeris(int64_t utc);
GongReference fetchGong(const std::string& utc,const fs::path& cache,Progress progress={},const std::atomic_bool* cancel=nullptr);
OrientationResult calibrateNorth(Settings&,const Image&,const std::string& utc,const fs::path& cache,Progress progress={});
RGB process(const Image& in,const Image& reference,const Profile& p,const Settings& settings,
            const Transform& transform,double gain);
std::vector<uint32_t> bgra(const RGB& rgb,int maximum=1400);
struct PreviewPixels {
    int w=0,h=0;
    std::vector<uint32_t> pixels;
};
PreviewPixels renderPreview(const Image& source,const Image& reference,const Profile& fullProfile,
                           const Settings& settings,const Transform& transform,double gain,
                           int maximum,bool compare);
// Complete preview frames live in a temporary delete-on-close file. Only a
// single display frame is read into memory, regardless of sequence length.
class PlaybackCache {
public:
    PlaybackCache(int width,int height,std::vector<size_t> indices);
    ~PlaybackCache();
    void append(const PreviewPixels& frame);
    PreviewPixels read(size_t slot) const;
    size_t count()const;
    size_t sourceIndex(size_t slot)const;
    int maximum()const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
std::shared_ptr<PlaybackCache> preparePlayback(const Sequence& sequence,const Settings& settings,
    int maximum,bool compare,Progress progress={},const std::atomic_bool* cancel=nullptr);
uint64_t playbackOrdinal(double elapsedSeconds,double fps);
Sequence loadSequence(const fs::path& folder,bool measureReference=true);
Metrics measure(const Image& image,const fs::path& path={});
void scoreQuality(std::vector<Frame>& frames);
uint64_t analysisSignature(const Sequence& sequence,const Settings& settings);
void analyze(Sequence& sequence,const Settings& settings,Progress progress={},const std::atomic_bool* cancel=nullptr);
void saveProject(const fs::path& path,const Sequence& sequence,const Settings& settings);
void loadProject(const fs::path& path,Sequence& sequence,Settings& settings);
fs::path exportSequence(const Sequence& sequence,const Settings& settings,const fs::path& output,
                        bool tiff16,int maximumWidth=0,Progress progress={},const std::atomic_bool* cancel=nullptr);
fs::path exportSequence(const Sequence& sequence,const Settings& settings,const fs::path& output,
                        ExportFormat format,int maximumWidth=0,double fps=15,Progress progress={},const std::atomic_bool* cancel=nullptr,
                        const ExportEffects& effects={});
class VideoWriter {
public:
    VideoWriter(const fs::path& path,int w,int h,double fps,bool gif,const std::atomic_bool* cancel=nullptr);
    ~VideoWriter();
    void write(const RGB& rgb);
    void finish();
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
void qualityCSV(const fs::path& path,const Sequence& sequence);
std::string stackModeName(StackMode mode);
std::wstring stackModeLabel(StackMode mode);
std::vector<size_t> stackFrameRange(size_t frameCount,size_t first,size_t last,size_t step);
std::vector<size_t> stackFrameCount(size_t frameCount,size_t first,size_t last,size_t count);
float stackSamples(std::span<const float> values,const StackOptions& options);
StackResult stackSequence(const Sequence& sequence,const Settings& settings,const std::vector<size_t>& indices,
    const StackOptions& options,Progress progress={},const std::atomic_bool* cancel=nullptr);
RGB renderStack(const StackResult& result,const Settings& settings,bool preview=false);
fs::path exportStack(const StackResult& result,const Settings& settings,const fs::path& folder,
    Progress progress={},const std::atomic_bool* cancel=nullptr);
}
