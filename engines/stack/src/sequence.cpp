#include "sequence.h"
#include "frame_time_lookup.h"
#include "indexed_avi.h"
#include "media.h"
#include <QtEndian>
#ifdef _WIN32
#include <windows.h>
#include <vfw.h>
#endif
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
struct AviBitmap {
    uint32_t size,compression,colors;
    int32_t width,height;
    int bits;
    explicit AviBitmap(const uint8_t* header)
        :size(qFromLittleEndian<uint32_t>(header)),compression(qFromLittleEndian<uint32_t>(header+16)),
         colors(qFromLittleEndian<uint32_t>(header+32)),width(qFromLittleEndian<int32_t>(header+4)),
         height(qFromLittleEndian<int32_t>(header+8)),bits(qFromLittleEndian<uint16_t>(header+14)){}

    uint32_t paletteEntries() const {return bits==8&&!colors?256:colors;}

    bool hasGrayPalette(const std::vector<uint8_t>& format) const {
        const auto count=paletteEntries();
        if(compression!=0||bits!=8||size<40||count>256||uint64_t(size)+uint64_t(count)*4>format.size())return false;
        const auto* palette=format.data()+size;
        for(uint32_t i=0;i<count;++i){
            const auto* entry=palette+i*4;
            if(entry[0]!=entry[1]||entry[0]!=entry[2])return false;
        }
        return true;
    }
};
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
#ifdef _WIN32
    PAVIFILE avi=nullptr;PAVISTREAM stream=nullptr;PGETFRAME decoder=nullptr;bool aviInit=false;
    LONG start=0;
    ~Impl(){if(decoder)AVIStreamGetFrameClose(decoder);if(stream)AVIStreamRelease(stream);if(avi)AVIFileRelease(avi);if(aviInit)AVIFileExit();}
#endif
    std::vector<uint8_t> aviFormat;bool rawAvi=false;
    mutable std::mutex mutex;
};
SequenceSource::SequenceSource(const fs::path& path,std::atomic<bool>* cancel,SequenceMetadata metadata):data(std::make_unique<Impl>()){
    info.source=fs::absolute(path);
    bool grayAviPalette=false;
    if(extension(path)==L".avi"){
        std::vector<uint8_t> fallbackBitmap;
        auto& d=*data;d.indexed=IndexedAvi::open(path,&fallbackBitmap);
        if(d.indexed){
            d.aviFormat=d.indexed->format;d.rawAvi=true;info.frames=d.indexed->frames;info.nominalFps=d.indexed->fps;
            const AviBitmap bitmap(d.aviFormat.data());
            info.w=bitmap.width;info.h=std::abs(bitmap.height);info.bits=8;info.color=bitmap.hasGrayPalette(d.aviFormat)?0:100;
            info.fileBytes=fs::file_size(path);info.format="OpenDML AVI";return;
        }
        grayAviPalette=!fallbackBitmap.empty()&&AviBitmap(fallbackBitmap.data()).hasGrayPalette(fallbackBitmap);
    }
#ifdef _WIN32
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
        if(d.rawAvi&&!(streamInfo.dwFlags&AVISTREAMINFO_FORMATCHANGES)&&AviBitmap(d.aviFormat.data()).hasGrayPalette(d.aviFormat))info.color=0;
        auto first=frame(0);info.w=first.w;info.h=first.h;return;
    }catch(const std::exception&){
        data=std::make_unique<Impl>();
    }
#endif
    auto& d=*data;
    if(!fs::is_directory(path)&&isVideoPath(path)){
        if(metadata==SequenceMetadata::FormatOnly)info=inspectVideoFormat(path,cancel,grayAviPalette);
        else{
            d.video=decodeVideo(path,cancel,grayAviPalette,metadata==SequenceMetadata::VideoPlayback);
            info=d.video->reader->info;
            info.nominalFps=d.video->fps;
        }
        info.source=fs::absolute(path);
        info.format="FFmpeg video";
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
Image SequenceSource::frame(uint32_t index) const {
    auto& d=*data;if(index>=info.frames)throw std::runtime_error("Sequence frame index out of range");
    if(d.video)return d.video->reader->frame(index);
    if(!d.paths.empty()){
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
    std::lock_guard<std::mutex> guard(d.mutex);std::vector<uint8_t> raw;const uint8_t* header=nullptr;
    if(d.rawAvi){
        if(d.indexed)d.indexed->readFrame(index,raw);
#ifdef _WIN32
        else{
            LONG size=0,samples=0;
            if(AVIStreamRead(d.stream,LONG(index)+d.start,1,nullptr,0,&size,&samples)!=AVIERR_OK||size<=0)throw std::runtime_error("Cannot read AVI sample size");
            raw.resize(size);
            if(AVIStreamRead(d.stream,LONG(index)+d.start,1,raw.data(),size,&size,&samples)!=AVIERR_OK||samples!=1)throw std::runtime_error("Cannot read AVI frame");
        }
#endif
        header=d.aviFormat.data();
    }
#ifdef _WIN32
    else header=static_cast<const uint8_t*>(AVIStreamGetFrame(d.decoder,LONG(index)+d.start));
#endif
    if(!header)throw std::runtime_error("AVI decoder returned no frame");
    const AviBitmap bitmap(header);
    if(bitmap.compression!=0||(bitmap.bits!=24&&bitmap.bits!=32&&bitmap.bits!=8))
        throw std::runtime_error("AVI decoder must return 8/24/32-bit BI_RGB; use FFmpeg import for other codecs");
    if(bitmap.width<=0||bitmap.height==0||bitmap.height==INT32_MIN||bitmap.size<40)
        throw std::runtime_error("Invalid AVI dimensions or bitmap header");
    const int w=bitmap.width,h=std::abs(bitmap.height),bpp=bitmap.bits;
    const uint32_t colors=bitmap.paletteEntries();
    const size_t stride=((size_t(w)*bpp+31)/32)*4;
    if(d.rawAvi&&(uint64_t(stride)*h>raw.size()||uint64_t(bitmap.size)+uint64_t(colors)*4>d.aviFormat.size()))
        throw std::runtime_error("Truncated AVI bitmap");
    const auto* palette=header+bitmap.size;
    const auto* bytes=d.rawAvi?raw.data():palette+size_t(colors)*4;
    Image im(w,h,info.channels());
    for(int y=0;y<h;++y){
        const auto* row=bytes+size_t(bitmap.height>0?h-1-y:y)*stride;
        for(int x=0;x<w;++x){
            if(bpp==8&&row[x]>=colors)throw std::runtime_error("Invalid AVI palette index");
            const auto* pixel=bpp==8?palette+size_t(row[x])*4:row+size_t(x)*(bpp/8);
            for(int c=0;c<im.c;++c)im.at(x,y,c)=pixel[2-c]/255.f;
        }
    }
    return im;
}
}
