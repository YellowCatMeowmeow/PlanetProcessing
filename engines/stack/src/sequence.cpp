#include "sequence.h"
#include "frame_time_lookup.h"
#include "indexed_avi.h"
#include "media.h"
#include <windows.h>
#include <vfw.h>
#include <mutex>
#include <fstream>
#include <cstring>
namespace sms {
static std::wstring extension(const fs::path& p){auto s=p.extension().wstring();std::transform(s.begin(),s.end(),s.begin(),[](wchar_t c){return wchar_t(towlower(c));});return s;}
bool isImagePath(const fs::path& p){auto e=extension(p);return e==L".tif"||e==L".tiff"||e==L".png"||e==L".bmp"||e==L".jpg"||e==L".jpeg"||e==L".fits"||e==L".fit"||e==L".fts";}
bool isVideoPath(const fs::path& p){
    auto e=extension(p);
    return e==L".ser"||e==L".avi"||e==L".mov"||e==L".mp4"||e==L".mkv"||e==L".m4v"||
        e==L".mpg"||e==L".mpeg"||e==L".wmv"||e==L".webm";
}
static bool naturalLess(const fs::path& a,const fs::path& b){
    auto x=a.filename().wstring(),y=b.filename().wstring();size_t i=0,j=0;
    while(i<x.size()&&j<y.size()){
        if(iswdigit(x[i])&&iswdigit(y[j])){size_t ie=i,je=j;while(ie<x.size()&&iswdigit(x[ie]))++ie;while(je<y.size()&&iswdigit(y[je]))++je;
            size_t iz=i,jz=j;while(iz<ie&&x[iz]==L'0')++iz;while(jz<je&&y[jz]==L'0')++jz;
            if(ie-iz!=je-jz)return ie-iz<je-jz;int cmp=x.compare(iz,ie-iz,y,jz,je-jz);if(cmp)return cmp<0;i=ie;j=je;
        }else {wchar_t xc=wchar_t(towlower(x[i++])),yc=wchar_t(towlower(y[j++]));if(xc!=yc)return xc<yc;}
    }return i==x.size()&&j<y.size();
}
std::vector<fs::path> imageSequencePaths(const fs::path& path){
    std::vector<fs::path> paths;
    if(fs::is_directory(path)){
        for(const auto& item:fs::directory_iterator(path))
            if(item.is_regular_file()&&isImagePath(item.path()))paths.push_back(item.path());
        std::stable_sort(paths.begin(),paths.end(),naturalLess);
    }else if(extension(path)==L".smslist"){
        std::ifstream f(path);if(!f)throw std::runtime_error("Cannot open image-sequence list");std::string line;
        bool firstLine=true;
        while(std::getline(f,line)){if(firstLine&&line.starts_with("\xEF\xBB\xBF"))line.erase(0,3);firstLine=false;
            if(!line.empty()&&line.back()=='\r')line.pop_back();if(line.empty()||line[0]=='#')continue;
            fs::path image=wide(line);if(image.is_relative())image=path.parent_path()/image;
            if(!isImagePath(image))throw std::runtime_error("Sequence list contains unsupported image type");
            paths.push_back(std::move(image));}
    }else if(isImagePath(path))paths.push_back(path);else throw std::runtime_error("Unsupported input; use SER, AVI, an image directory or .smslist");
    if(paths.empty()||paths.size()>0x7fffffff)throw std::runtime_error("No supported images in sequence");
    return paths;
}
FrameTimeMatch FrameTimeLookup::find(const std::string& utc,const std::string& mode,bool refresh,
                                     const std::atomic_bool* cancelled){
    const auto target=parseUtc(utc);
    if(!validUtcTicks(target))throw std::runtime_error("请输入有效的 UTC，例如 2026-12-01T22:15:06.1234567Z");
    const bool before=mode=="before",after=mode=="after";
    if(!before&&!after&&mode!="nearest")throw std::runtime_error("未知的 UTC 查找方式");
    FrameTimeMatch match;
    uint64_t distance=UINT64_MAX,first=UINT64_MAX,last=0;
    auto consider=[&](uint32_t index,uint64_t time){
        if(!validUtcTicks(time))return;
        ++match.valid;first=std::min(first,time);last=std::max(last,time);
        if((before&&time>target)||(after&&time<target))return;
        const auto d=time>=target?time-target:target-time;
        if(d<distance){distance=d;match.frame=index;match.ticks=time;match.ties=1;}
        else if(d==distance)++match.ties;
    };
    if(extension(path)==L".ser"&&!fs::is_directory(path)){
        // Only touch the mapped trailer. SER clocks may reverse and repeat.
        SerReader reader(path);
        if(!reader.info.hasTimestamps)throw std::runtime_error("原录像没有逐帧 UTC");
        match.frames=reader.info.frames;
        for(uint32_t i=0;i<match.frames;++i)consider(i,reader.timestamp(i));
    }else{
        const auto current=fs::last_write_time(path);
        if(refresh||ticks.empty()||version!=current){
            const auto paths=imageSequencePaths(path);
            std::vector<uint64_t> next(paths.size());
            for(size_t i=0;i<paths.size();++i){
                if(cancelled&&cancelled->load())throw std::runtime_error("已取消时间查找");
                try{next[i]=readObservation(paths[i]).ticks;}
                catch(const std::runtime_error&){/* Skip unreadable headers, preserving their frame numbers. */}
            }
            if(fs::last_write_time(path)!=current)throw std::runtime_error("序列列表已更改，请重新查找");
            ticks.swap(next);version=current;
        }
        match.frames=uint32_t(ticks.size());
        for(uint32_t i=0;i<match.frames;++i)consider(i,ticks[i]);
    }
    if(!match.valid)throw std::runtime_error("素材没有有效的逐帧 UTC");
    if(!match.ties)throw std::runtime_error("所选方向没有匹配帧，素材时间范围为 "+utcString(first)+" 至 "+utcString(last));
    match.delta=int64_t(match.ticks)-int64_t(target);
    match.outside=target<first||target>last;
    return match;
}
struct SequenceSource::Impl {
    std::vector<fs::path> paths;
    std::unique_ptr<DecodedVideo> video;
    std::unique_ptr<IndexedAvi> indexed;
    PAVIFILE avi=nullptr;PAVISTREAM stream=nullptr;PGETFRAME decoder=nullptr;bool aviInit=false;
    LONG start=0;
    std::vector<uint8_t> aviFormat;bool rawAvi=false;
    mutable std::mutex mutex;
    ~Impl(){if(decoder)AVIStreamGetFrameClose(decoder);if(stream)AVIStreamRelease(stream);if(avi)AVIFileRelease(avi);if(aviInit)AVIFileExit();}
};
SequenceSource::SequenceSource(const fs::path& path,std::atomic<bool>* cancel,SequenceMetadata metadata):data(std::make_unique<Impl>()){
    info.source=fs::absolute(path);
    if(extension(path)==L".avi"){
        auto& d=*data;d.indexed=IndexedAvi::open(path);
        if(d.indexed){
            d.aviFormat=d.indexed->format;d.rawAvi=true;info.frames=d.indexed->frames;info.nominalFps=d.indexed->fps;
            const auto* h=reinterpret_cast<const BITMAPINFOHEADER*>(d.aviFormat.data());
            info.w=h->biWidth;info.h=std::abs(h->biHeight);info.bits=8;info.color=100;
            info.fileBytes=fs::file_size(path);info.format="OpenDML AVI";return;
        }
    }
    if(extension(path)==L".avi")try{
        auto& d=*data;
        AVIFileInit();d.aviInit=true;
        if(AVIFileOpenW(&d.avi,path.c_str(),OF_READ|OF_SHARE_DENY_WRITE,nullptr)!=AVIERR_OK||AVIFileGetStream(d.avi,&d.stream,streamtypeVIDEO,0)!=AVIERR_OK)throw std::runtime_error("Cannot open AVI video stream");
        AVISTREAMINFOW streamInfo{};if(AVIStreamInfoW(d.stream,&streamInfo,sizeof(streamInfo))!=AVIERR_OK||streamInfo.dwLength==0)throw std::runtime_error("Invalid AVI stream");
        LONG formatSize=0;
        if(AVIStreamReadFormat(d.stream,LONG(streamInfo.dwStart),nullptr,&formatSize)==AVIERR_OK&&formatSize>=LONG(sizeof(BITMAPINFOHEADER))&&formatSize<1048576){
            d.aviFormat.resize(size_t(formatSize));if(AVIStreamReadFormat(d.stream,LONG(streamInfo.dwStart),d.aviFormat.data(),&formatSize)==AVIERR_OK){auto* h=reinterpret_cast<BITMAPINFOHEADER*>(d.aviFormat.data());d.rawAvi=h->biCompression==BI_RGB&&(h->biBitCount==8||h->biBitCount==24||h->biBitCount==32);}}
        if(!d.rawAvi){d.decoder=AVIStreamGetFrameOpen(d.stream,nullptr);if(!d.decoder)throw std::runtime_error("AVI codec unavailable; import with FFmpeg first");}
        if(streamInfo.dwLength>0x7fffffff)throw std::runtime_error("AVI has too many frames");d.start=LONG(streamInfo.dwStart);
        info.frames=streamInfo.dwLength;info.format="AVI";info.bits=8;info.color=100;info.fileBytes=fs::file_size(path);info.nominalFps=streamInfo.dwScale?double(streamInfo.dwRate)/streamInfo.dwScale:0;
        auto first=frame(0);info.w=first.w;info.h=first.h;return;
    }catch(const std::exception&){
        data=std::make_unique<Impl>();
    }
    auto& d=*data;
    if(!fs::is_directory(path)&&isVideoPath(path)){
        d.video=decodeVideo(path,cancel,metadata==SequenceMetadata::VideoPlayback);
        info=d.video->reader->info;
        info.source=fs::absolute(path);
        info.format="FFmpeg video";
        info.nominalFps=d.video->fps;
        info.fileBytes=fs::file_size(path);
        return;
    }
    d.paths=imageSequencePaths(path);
    const auto first=inspectRaster(d.paths.front());
    info.w=first.w;info.h=first.h;info.bits=32;info.color=first.channels==3?100:first.bayer;
    info.frames=uint32_t(d.paths.size());info.format="image sequence";
    // Ordinary browsing needs the list order and the requested image. Ranking, processing
    // and explicit inspection also validate every entry and compute the sequence fingerprint.
    if(metadata!=SequenceMetadata::Full)return;
    info.sourceStamp=14695981039346656037ull;
    for(auto& p:d.paths){
        const auto bytes=fs::file_size(p);info.fileBytes+=bytes;
        info.sourceStamp=sourceFileStamp(p,bytes,info.sourceStamp);
    }
}
SequenceSource::~SequenceSource()=default;
fs::path SequenceSource::imagePath(uint32_t index) const {
    return data->paths.empty()?fs::path{}:data->paths.at(index);
}
std::span<const uint8_t> SequenceSource::rgb8Frame(uint32_t index) const {
    if(!data->video)return {};
    return data->video->reader->rgb8Frame(index);
}
Image SequenceSource::frame(uint32_t index) const {
    auto& d=*data;if(index>=info.frames)throw std::runtime_error("Sequence frame index out of range");
    if(d.video)return d.video->reader->frame(index);
    if(!d.stream&&!d.indexed){
        const auto& path=d.paths.at(index);
        if(isMosaicColor(info.color)&&inspectRaster(path).bayer!=info.color)
            throw std::runtime_error("FITS sequence contains inconsistent BAYERPAT values");
        Image im=readImage(path);
        if(im.w!=info.w||im.h!=info.h||im.c!=info.channels()){
            const auto shape=[](int w,int h,int c){
                return std::to_string(w)+" × "+std::to_string(h)+"，"+std::to_string(c)+" 通道";
            };
            throw std::runtime_error("序列画幅或通道不一致。当前图像 "+shape(im.w,im.h,im.c)+
                "，首帧 "+shape(info.w,info.h,info.channels())+"。请先统一画幅和通道。");
        }
        return im;
    }
    std::lock_guard<std::mutex> guard(d.mutex);std::vector<uint8_t> raw;BITMAPINFOHEADER* header=nullptr;
    if(d.rawAvi){
        if(d.indexed)d.indexed->readFrame(index,raw);
        else{
            LONG size=0,samples=0;
            if(AVIStreamRead(d.stream,LONG(index)+d.start,1,nullptr,0,&size,&samples)!=AVIERR_OK||size<=0)throw std::runtime_error("Cannot read AVI sample size");
            raw.resize(size);
            if(AVIStreamRead(d.stream,LONG(index)+d.start,1,raw.data(),size,&size,&samples)!=AVIERR_OK||samples!=1)throw std::runtime_error("Cannot read AVI frame");
        }
        header=reinterpret_cast<BITMAPINFOHEADER*>(d.aviFormat.data());
    }
    else header=static_cast<BITMAPINFOHEADER*>(AVIStreamGetFrame(d.decoder,LONG(index)+d.start));
    if(!header||header->biCompression!=BI_RGB||(header->biBitCount!=24&&header->biBitCount!=32&&header->biBitCount!=8))throw std::runtime_error("AVI decoder must return 8/24/32-bit BI_RGB; use FFmpeg import for other codecs");
    if(header->biWidth<=0||header->biHeight==0||header->biHeight==LONG_MIN)throw std::runtime_error("Invalid AVI dimensions");
    int w=header->biWidth,h=std::abs(header->biHeight),bpp=header->biBitCount;Image im(w,h,3);
    UINT colors=bpp==8?(header->biClrUsed?header->biClrUsed:256):header->biClrUsed;
    const auto* palette=reinterpret_cast<const RGBQUAD*>(reinterpret_cast<const uint8_t*>(header)+header->biSize);
    const auto* bytes=d.rawAvi?raw.data():reinterpret_cast<const uint8_t*>(palette)+size_t(colors)*sizeof(RGBQUAD);size_t stride=((size_t(w)*bpp+31)/32)*4;
    if(d.rawAvi&&(uint64_t(stride)*h>raw.size()||uint64_t(header->biSize)+uint64_t(colors)*4>d.aviFormat.size()))throw std::runtime_error("Truncated AVI bitmap");
    for(int y=0;y<h;++y){auto* row=bytes+size_t(header->biHeight>0?h-1-y:y)*stride;
        for(int x=0;x<w;++x){if(bpp==8){auto v=palette[row[x]];im.at(x,y,0)=v.rgbRed/255.f;im.at(x,y,1)=v.rgbGreen/255.f;im.at(x,y,2)=v.rgbBlue/255.f;}else{const auto* pixel=row+size_t(x)*(bpp/8);for(int c=0;c<3;++c)im.at(x,y,c)=pixel[2-c]/255.f;}}}
    return im;
}
}
