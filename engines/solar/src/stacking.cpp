#include "solar.hpp"
#include <windows.h>
#include <ppl.h>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <set>
#include <sstream>
#include <bit>

namespace solar {
std::string stackModeName(StackMode mode){
    static const char* names[]={"mean","maximum","minimum","median","percentile","trimmed_mean","sigma_clipped_mean","rms","geometric_mean","harmonic_mean","sum","multiply","screen","range","standard_deviation","dark_trail","light_trail"};
    int i=int(mode);if(i<0||i>=int(std::size(names)))throw std::runtime_error("Unknown stack mode");return names[i];
}
std::wstring stackModeLabel(StackMode mode){
    static const wchar_t* labels[]={L"平均值",L"最大值 · 保留亮轨迹",L"最小值 · 暗色凌日轨迹推荐",L"中位数",L"百分位数",L"去极值平均",L"Sigma 剔除平均",L"均方根 RMS",L"几何平均",L"调和平均",L"加法 · 饱和截断",L"正片叠底 · 连乘",L"滤色 Screen",L"极差 · 最大减最小",L"标准差 · 变化强度",L"暗轨迹 · 中位背景 + 暗部",L"亮轨迹 · 中位背景 + 亮部"};
    stackModeName(mode);return labels[int(mode)];
}
std::vector<size_t> stackFrameRange(size_t count,size_t first,size_t last,size_t step){
    if(!count||first>last||last>=count||!step)throw std::runtime_error("Invalid stack frame range or step");
    std::vector<size_t> result;for(size_t i=first;;){result.push_back(i);if(last-i<step)break;i+=step;}return result;
}
std::vector<size_t> stackFrameCount(size_t total,size_t first,size_t last,size_t count){
    if(!total||first>last||last>=total||!count||count>last-first+1)throw std::runtime_error("选帧数量须在 1 和范围内总帧数之间");
    std::vector<size_t> result;result.reserve(count);if(count==1)return {first};
    for(size_t i=0;i<count;++i)result.push_back(first+size_t(std::llround(double(last-first)*i/(count-1))));return result;
}
namespace {
void validate(const StackOptions& o){
    stackModeName(o.mode);if(int(o.alignment)<0||int(o.alignment)>2||!std::isfinite(o.percentile)||o.percentile<0||o.percentile>100||!std::isfinite(o.trimPercent)||o.trimPercent<0||o.trimPercent>45||!std::isfinite(o.sigma)||o.sigma<.5||o.sigma>10||!std::isfinite(o.trailThreshold)||o.trailThreshold<0||o.trailThreshold>1)throw std::runtime_error("Stack parameters out of range");
}
bool distribution(StackMode mode){return mode==StackMode::Median||mode==StackMode::Percentile||mode==StackMode::TrimmedMean||mode==StackMode::SigmaClippedMean||mode==StackMode::DarkTrail||mode==StackMode::LightTrail;}
float combine(std::vector<float>& v,const StackOptions& o){
    if(v.empty())return std::numeric_limits<float>::quiet_NaN();
    if(o.mode==StackMode::SigmaClippedMean){
        for(int iteration=0;iteration<3&&v.size()>2;++iteration){
            double mean=0,m2=0;size_t n=0;for(float x:v){double d=x-mean;mean+=d/++n;m2+=d*(x-mean);}double sd=std::sqrt(std::max(0.,m2/n));if(sd<1e-12)break;
            auto last=std::remove_if(v.begin(),v.end(),[&](float x){return std::abs(x-mean)>o.sigma*sd;});if(last==v.begin()||last==v.end())break;v.erase(last,v.end());
        }return float(std::accumulate(v.begin(),v.end(),0.)/v.size());
    }
    std::sort(v.begin(),v.end());auto quantile=[&](double q){double pos=q*(v.size()-1);size_t i=size_t(pos),j=std::min(i+1,v.size()-1);return v[i]+(v[j]-v[i])*(pos-i);};
    if(o.mode==StackMode::Median)return float(quantile(.5));
    if(o.mode==StackMode::Percentile)return float(quantile(o.percentile/100));
    if(o.mode==StackMode::TrimmedMean){size_t trim=std::min((v.size()-1)/2,size_t(v.size()*o.trimPercent/100));return float(std::accumulate(v.begin()+trim,v.end()-trim,0.)/(v.size()-2*trim));}
    double median=quantile(.5),extreme=o.mode==StackMode::DarkTrail?v.front():v.back(),difference=std::abs(extreme-median);
    double mix=o.trailThreshold<=0?1:std::clamp((difference-o.trailThreshold*.8)/(o.trailThreshold*.4),0.,1.);mix=mix*mix*(3-2*mix);return float(median+(extreme-median)*mix);
}
struct Accumulator {
    double a=0,b=0;uint32_t count=0;
    void add(float value,StackMode mode){
        double x=value;uint32_t n=++count;
        switch(mode){
        case StackMode::Minimum:a=n==1?x:std::min(a,x);break;
        case StackMode::Maximum:a=n==1?x:std::max(a,x);break;
        case StackMode::Range:if(n==1)a=b=x;else{a=std::min(a,x);b=std::max(b,x);}break;
        case StackMode::StandardDeviation:{double delta=x-a;a+=delta/n;b+=delta*(x-a);break;}
        case StackMode::RMS:a+=(x*x-a)/n;break;
        case StackMode::GeometricMean:case StackMode::Multiply:a+=std::log(std::max(0.,x));break;
        case StackMode::HarmonicMean:a+=x>0?1/x:std::numeric_limits<double>::infinity();break;
        case StackMode::Screen:a+=std::log1p(-std::clamp(x,0.,1.));break;
        case StackMode::Sum:a+=std::clamp(x,0.,1.);break;
        default:a+=(x-a)/n;break;
        }
    }
    float finish(StackMode mode)const{
        if(!count)return std::numeric_limits<float>::quiet_NaN();
        switch(mode){case StackMode::Range:return float(b-a);case StackMode::StandardDeviation:return float(std::sqrt(std::max(0.,b/count)));
        case StackMode::RMS:return float(std::sqrt(std::max(0.,a)));case StackMode::GeometricMean:return float(std::exp(a/count));case StackMode::Multiply:return float(std::exp(a));
        case StackMode::HarmonicMean:return float(count/a);case StackMode::Screen:return float(-std::expm1(a));case StackMode::Sum:return float(std::clamp(a,0.,1.));default:return float(a);}
    }
};
class FloatStore {
    HANDLE file=INVALID_HANDLE_VALUE;uint64_t pixels=0;size_t frames=0;
public:
    FloatStore(size_t pixelCount,size_t frameCount):pixels(pixelCount){
        wchar_t folder[MAX_PATH+1],name[MAX_PATH+1];if(!GetTempPathW(MAX_PATH,folder))throw std::runtime_error("Cannot locate stack TEMP directory");
        ULARGE_INTEGER free{};if(GetDiskFreeSpaceExW(folder,&free,nullptr,nullptr)&&free.QuadPart<uint64_t(pixelCount)*frameCount*4+64*1024*1024)throw std::runtime_error("Not enough TEMP disk space for statistical stacking; select fewer frames or a streaming mode such as minimum/maximum/mean");
        if(!GetTempFileNameW(folder,L"SST",0,name))throw std::runtime_error("Cannot create stack TEMP file");
        file=CreateFileW(name,GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE,nullptr);
        if(file==INVALID_HANDLE_VALUE){DeleteFileW(name);throw std::runtime_error("Cannot open stack TEMP file");}
    }
    ~FloatStore(){if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}
    void append(std::span<const float> values){
        if(values.size()!=pixels||pixels*4>MAXDWORD)throw std::runtime_error("Stack frame is too large");LARGE_INTEGER offset;offset.QuadPart=LONGLONG(frames*pixels*4);
        DWORD wrote=0;if(!SetFilePointerEx(file,offset,nullptr,FILE_BEGIN)||!WriteFile(file,values.data(),DWORD(pixels*4),&wrote,nullptr)||wrote!=pixels*4)throw std::runtime_error("Cannot write statistical stack cache");++frames;
    }
    void read(size_t frame,size_t first,size_t count,float* data){
        LARGE_INTEGER offset;offset.QuadPart=LONGLONG((uint64_t(frame)*pixels+first)*4);DWORD got=0;
        if(frame>=frames||first+count>pixels||count*4>MAXDWORD||!SetFilePointerEx(file,offset,nullptr,FILE_BEGIN)||!ReadFile(file,data,DWORD(count*4),&got,nullptr)||got!=count*4)throw std::runtime_error("Cannot read statistical stack cache");
    }
};
void writeFits(const fs::path& path,const Image& image){
    std::ofstream out(path,std::ios::binary);if(!out)throw std::runtime_error("Cannot create linear stack FITS");size_t cards=0;
    auto card=[&](std::string s){s.resize(80,' ');out.write(s.data(),80);++cards;};
    card("SIMPLE  =                    T");card("BITPIX  =                  -32");card(image.color()?"NAXIS   =                    3":"NAXIS   =                    2");
    auto dimension=[&](const char* key,int n){std::ostringstream s;s<<key<<"= "<<std::setw(20)<<n;card(s.str());};dimension("NAXIS1  ",image.w);dimension("NAXIS2  ",image.h);
    if(image.color())dimension("NAXIS3  ",3);
    card("BSCALE  =                  1.0");card("BZERO   =                  0.0");card("COMMENT Linear stack; RGB planes R,G,B if NAXIS3=3; before postprocessing");card("END");
    std::string pad((2880-cards*80%2880)%2880,' ');out.write(pad.data(),std::streamsize(pad.size()));
    int channels=image.color()?3:1;std::vector<unsigned char> row(size_t(image.w)*4);for(int c=0;c<channels;++c)for(int y=image.h-1;y>=0;--y){for(int x=0;x<image.w;++x){auto value=std::bit_cast<uint32_t>(channels==3?image.rgb[(size_t(y)*image.w+x)*3+c]:image.at(x,y));for(int b=0;b<4;++b)row[size_t(x)*4+b]=BYTE(value>>(24-8*b));}out.write(reinterpret_cast<const char*>(row.data()),std::streamsize(row.size()));}
    pad.assign((2880-image.p.size()*4*channels%2880)%2880,'\0');out.write(pad.data(),std::streamsize(pad.size()));out.close();if(!out)throw std::runtime_error("Cannot finish linear stack FITS");
}
}
float stackSamples(std::span<const float> values,const StackOptions& o){
    validate(o);if(distribution(o.mode)){std::vector<float> valid;for(float x:values)if(std::isfinite(x))valid.push_back(x);return combine(valid,o);}
    Accumulator a;for(float v:values)if(std::isfinite(v))a.add(v,o.mode);return a.finish(o.mode);
}
StackResult stackSequence(const Sequence& sequence,const Settings& settings,const std::vector<size_t>& indices,const StackOptions& options,Progress progress,const std::atomic_bool* cancel){
    validate(options);if(indices.empty()||sequence.frames.empty()||sequence.reference>=sequence.frames.size())throw std::runtime_error("Select at least one stack frame");
    std::set<size_t> unique;for(size_t i:indices)if(i>=sequence.frames.size()||!unique.insert(i).second)throw std::runtime_error("Invalid or duplicate stack frame index");
    checkCancel(cancel);StackResult result;result.options=options;result.referencePath=sequence.frames[sequence.reference].path;result.reference=readFrame(sequence,sequence.reference);result.referenceProfile=profile(result.reference,settings.black,settings.white);
    auto& ref=result.reference;auto& p=result.referenceProfile;double span=std::max(1e-8,p.high-p.low);
    if(options.alignment==StackAlignment::Disk&&!p.disk.valid)throw std::runtime_error("No full reference solar disk detected; select no alignment or the current alignment mode");
    Sequence analyzed;const Sequence* aligned=&sequence;
    if(options.alignment==StackAlignment::Current&&!(sequence.analyzed&&sequence.signature==analysisSignature(sequence,settings))){analyzed=sequence;for(size_t i=0;i<analyzed.frames.size();++i)analyzed.frames[i].enabled=unique.contains(i);analyze(analyzed,settings,progress,cancel);aligned=&analyzed;}
    result.image=Image(ref.w,ref.h);const int channels=ref.color()?3:1;if(channels==3)result.image.rgb.resize(ref.rgb.size());
    auto& output=channels==3?result.image.rgb:result.image.p;const size_t pixelCount=output.size();bool cached=distribution(options.mode);
    std::unique_ptr<FloatStore> store;if(cached)store=std::make_unique<FloatStore>(pixelCount,indices.size());
    // Allocate only mode-specific streaming state, rather than N full frames.
    std::vector<Accumulator> accumulators;if(!cached)accumulators.resize(pixelCount);
    if(progress)progress(0,indices.size(),L"叠加预处理");
    for(size_t ordinal=0;ordinal<indices.size();++ordinal){
        checkCancel(cancel);size_t index=indices[ordinal];const auto& f=sequence.frames[index];std::error_code ec;
        StackSource record;record.index=index;record.path=f.path;record.bytes=fs::file_size(f.path);record.writeTicks=fs::last_write_time(f.path).time_since_epoch().count();
        Image source;bool isReference=index==sequence.reference;if(!isReference)source=readFrame(sequence,index);const Image& input=isReference?ref:source;
        if(input.color()!=ref.color())throw std::runtime_error("叠加帧与参考帧须同为彩色或同为灰度，请分别叠加");
        Profile current;
        if(isReference)current=p;
        else if(options.normalizeBrightness)current=profile(input);
        else if(options.alignment==StackAlignment::Disk)current.disk=detectDisk(input);
        Transform transform=diskTransform(input,ref,{},{});
        if(options.alignment==StackAlignment::Disk){if(!current.disk.valid)throw std::runtime_error("Cannot fit full solar disk: "+utf8(f.path.filename().wstring())+"; uncheck this frame or change stack alignment");transform=diskTransform(input,ref,current.disk,p.disk);}
        else if(options.alignment==StackAlignment::Current){if(!aligned->frames[index].readable)throw std::runtime_error("Unreadable stack source: "+utf8(f.path.filename().wstring()));transform=aligned->frames[index].transform;}
        record.transform=transform;record.gain=options.normalizeBrightness&&!isReference?std::clamp(p.mid/std::max(1e-8,current.mid),.35,2.85):1.;
        Image work=warp(input,ref.w,ref.h,transform);if(settings.cloud>.001)work=correctCloud(work,ref,p,settings.cloud,settings.cloudScale);
        auto& values=channels==3?work.rgb:work.p;
        double det=transform.a*transform.d-transform.b*transform.c;
        Concurrency::parallel_for(0,work.h,[&](int y){for(int x=0;x<work.w;++x){size_t i=size_t(y)*work.w+x;double dx=x-transform.tx,dy=y-transform.ty,sx=(transform.d*dx-transform.b*dy)/det,sy=(-transform.c*dx+transform.a*dy)/det;
            bool valid=sx>=0&&sy>=0&&sx<=input.w-1&&sy<=input.h-1;
            for(int c=0;c<channels;++c){size_t j=i*channels+c;float value=valid?float((values[j]*record.gain-p.low)/span):std::numeric_limits<float>::quiet_NaN();
                if(cached)values[j]=value;else if(std::isfinite(value))accumulators[j].add(value,options.mode);}
        }});
        checkCancel(cancel);if(cached)store->append(values);
        if(fs::file_size(f.path)!=record.bytes||fs::last_write_time(f.path).time_since_epoch().count()!=record.writeTicks)throw std::runtime_error("Stack input changed while reading: "+utf8(f.path.filename().wstring()));result.sources.push_back(record);
        if(progress)progress(ordinal+1,indices.size(),L"叠加预处理");
    }
    if(cached){
        if(progress)progress(0,pixelCount,L"统计合成");
        size_t block=std::max<size_t>(1,std::min(pixelCount,48*1024*1024/(indices.size()*sizeof(float))));
        for(size_t first=0;first<pixelCount;first+=block){checkCancel(cancel);size_t count=std::min(block,pixelCount-first);std::vector<float> data(indices.size()*count);
            for(size_t frame=0;frame<indices.size();++frame){checkCancel(cancel);store->read(frame,first,count,data.data()+frame*count);}
            size_t chunks=(count+255)/256;Concurrency::parallel_for(size_t(0),chunks,[&](size_t chunk){checkCancel(cancel);std::vector<float> values;values.reserve(indices.size());
                for(size_t j=chunk*256;j<std::min(count,(chunk+1)*256);++j){values.clear();for(size_t frame=0;frame<indices.size();++frame){float x=data[frame*count+j];if(std::isfinite(x))values.push_back(x);}float v=combine(values,options);output[first+j]=std::isfinite(v)?float(p.low+span*v):0;}
            });
            if(progress)progress(first+count,pixelCount,L"统计合成");
        }
    }else{Concurrency::parallel_for(size_t(0),pixelCount,[&](size_t i){float v=accumulators[i].finish(options.mode);output[i]=std::isfinite(v)?float(p.low+span*v):0;});}
    result.image.updateLuminance();checkCancel(cancel);return result;
}
RGB renderStack(const StackResult& result,const Settings& settings,bool preview){
    Settings s=settings;s.match=0;s.cloud=0;if(preview)s.stfExport=true;
    auto p=profile(result.reference,s.black,s.white);return process(result.image,result.reference,p,s,{},1);
}
fs::path exportStack(const StackResult& result,const Settings& settings,const fs::path& folder,Progress progress,const std::atomic_bool* cancel){
    if(result.sources.empty()||result.image.empty())throw std::runtime_error("Generate a stack before exporting");checkCancel(cancel);
    auto base=fs::weakly_canonical(fs::absolute(folder));for(auto& source:result.sources){auto parent=fs::canonical(source.path.parent_path());if(base==parent||(fs::exists(base)&&fs::equivalent(base,parent)))throw std::runtime_error("Stack output must be different from the source folder");if(fs::file_size(source.path)!=source.bytes||fs::last_write_time(source.path).time_since_epoch().count()!=source.writeTicks)throw std::runtime_error("Stack input changed; regenerate the composite");}
    fs::create_directories(base);SYSTEMTIME now;GetLocalTime(&now);wchar_t stamp[80];swprintf_s(stamp,L"SolarStack_%04u%02u%02u_%02u%02u%02u_%03u",now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond,now.wMilliseconds);
    auto run=base/stamp;for(int i=1;!fs::create_directory(run);++i)run=base/(std::wstring(stamp)+L"_"+std::to_wstring(i));
    std::ofstream manifest(run/L"stack.json",std::ios::binary);if(!manifest)throw std::runtime_error("Cannot create stack manifest");
    auto writeManifest=[&](bool complete,const std::string& error){manifest.seekp(0);manifest<<std::setprecision(17)<<"{\n\"application\":\"SolarTimeLab Native 1.4\",\n\"complete\":"<<(complete?"true":"false")<<",\n\"mode\":"<<jsonString(stackModeName(result.options.mode))<<",\n\"alignment\":"<<int(result.options.alignment)<<",\n\"normalize_brightness\":"<<(result.options.normalizeBrightness?"true":"false")<<",\n\"percentile\":"<<result.options.percentile<<",\n\"trim_percent\":"<<result.options.trimPercent<<",\n\"sigma\":"<<result.options.sigma<<",\n\"trail_threshold\":"<<result.options.trailThreshold<<",\n\"width\":"<<result.image.w<<",\n\"height\":"<<result.image.h<<",\n\"reference\":"<<jsonString(utf8(result.referencePath.wstring()))<<",\n\"stf_export\":"<<(settings.stfEnabled&&settings.stfExport?"true":"false")<<",\n\"north_up\":"<<(settings.northCalibrated&&settings.northUp?"true":"false")<<",\n\"error\":"<<jsonString(error)<<",\n\"frames\":[";
        for(size_t i=0;i<result.sources.size();++i){auto& f=result.sources[i];if(i)manifest<<',';manifest<<"\n{\"index\":"<<f.index+1<<",\"path\":"<<jsonString(utf8(f.path.wstring()))<<",\"bytes\":"<<f.bytes<<",\"write_ticks\":"<<f.writeTicks<<",\"gain\":"<<f.gain<<",\"transform\":["<<f.transform.a<<','<<f.transform.b<<','<<f.transform.c<<','<<f.transform.d<<','<<f.transform.tx<<','<<f.transform.ty<<"]}";}manifest<<"\n]}\n";manifest.flush();};
    writeManifest(false,"");
    try{
        if(progress)progress(0,3,L"写入叠加结果");auto rgb=renderStack(result,settings,false);checkCancel(cancel);
        writeRGB(run/L"trajectory.partial.tif",rgb,true);checkCancel(cancel);fs::rename(run/L"trajectory.partial.tif",run/L"trajectory.tif");if(progress)progress(1,3,L"写入叠加结果");
        writeRGB(run/L"trajectory.partial.png",rgb,false);checkCancel(cancel);fs::rename(run/L"trajectory.partial.png",run/L"trajectory.png");if(progress)progress(2,3,L"写入叠加结果");
        writeFits(run/L"stack_linear.partial.fits",result.image);checkCancel(cancel);fs::rename(run/L"stack_linear.partial.fits",run/L"stack_linear.fits");if(progress)progress(3,3,L"写入叠加结果");
        writeManifest(true,"");
    }catch(const std::exception& e){writeManifest(false,e.what());throw;}
    return run;
}
}
