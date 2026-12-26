#include "solar.hpp"
#include <windows.h>
#include <chrono>

namespace solar {
PreviewPixels renderPreview(const Image& source,const Image& reference,const Profile& fullProfile,
                            const Settings& settings,const Transform& transform,double gain,
                            int maximum,bool compare){
    const double scale=maximum>0?std::min(1.,double(maximum)/std::max(reference.w,reference.h)):1;
    Image ref=scale<1?resize(reference,std::max(1,int(std::round(reference.w*scale))),
                                     std::max(1,int(std::round(reference.h*scale)))):reference;
    Image input=scale<1?resize(source,std::max(1,int(std::round(source.w*scale))),
                                    std::max(1,int(std::round(source.h*scale)))):source;
    const double rx=double(ref.w)/reference.w,ry=double(ref.h)/reference.h;
    const double sx=double(input.w)/source.w,sy=double(input.h)/source.h;
    Transform t=transform;
    t.a*=rx/sx;t.b*=rx/sy;t.c*=ry/sx;t.d*=ry/sy;t.tx*=rx;t.ty*=ry;
    Profile p=fullProfile;
    if(p.disk.valid){p.disk.x*=rx;p.disk.y*=ry;p.disk.r*=(rx+ry)/2;}
    Settings reduced=settings;
    reduced.stfExport=true; // Preview STF is independent of its explicit export opt-in.
    reduced.radius*=scale;reduced.hfSize*=scale;reduced.lfSize*=scale;
    reduced.psfSize*=scale;reduced.noisePrefilter*=scale;
    auto rgb=process(input,ref,p,reduced,t,gain);
    PreviewPixels result{rgb.w,rgb.h,bgra(rgb,std::max(rgb.w,rgb.h))};
    if(compare){
        Settings before;
        before.palette=Palette::Original;before.match=0;before.sharpen=0;
        before.sharpenMode=SharpenMode::Legacy;
        before.northCalibrated=settings.northCalibrated;before.northUp=settings.northUp;before.northAngle=settings.northAngle;before.solarMirror=settings.solarMirror;
        auto raw=process(input,ref,p,before,t,1);
        auto pixels=bgra(raw,std::max(raw.w,raw.h));
        for(int y=0;y<result.h;++y)for(int x=0;x<result.w/2;++x)
            result.pixels[size_t(y)*result.w+x]=pixels[size_t(y)*result.w+x];
    }
    return result;
}

struct PlaybackCache::Impl {
    HANDLE file=INVALID_HANDLE_VALUE;
    int width=0,height=0;
    size_t written=0;
    uint64_t bytesPerFrame=0;
    std::vector<size_t> indices;
    ~Impl(){if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}
};
PlaybackCache::PlaybackCache(int width,int height,std::vector<size_t> indices):impl(std::make_unique<Impl>()){
    if(width<1||height<1||indices.empty())throw std::runtime_error("Invalid playback cache dimensions");
    impl->width=width;impl->height=height;impl->indices=std::move(indices);
    impl->bytesPerFrame=uint64_t(width)*height*4;
    wchar_t folder[MAX_PATH+1],name[MAX_PATH+1];
    if(!GetTempPathW(MAX_PATH,folder)||!GetTempFileNameW(folder,L"SLP",0,name))
        throw std::runtime_error("Cannot create playback cache in TEMP");
    impl->file=CreateFileW(name,GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
                         FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE,nullptr);
    if(impl->file==INVALID_HANDLE_VALUE){DeleteFileW(name);throw std::runtime_error("Cannot open playback cache");}
    ULARGE_INTEGER freeSpace{};
    if(GetDiskFreeSpaceExW(folder,&freeSpace,nullptr,nullptr)&&
       freeSpace.QuadPart<impl->bytesPerFrame*impl->indices.size()+64*1024*1024)
        throw std::runtime_error("Not enough TEMP disk space for playback cache; select a lower preview resolution");
}
PlaybackCache::~PlaybackCache()=default;
void PlaybackCache::append(const PreviewPixels& frame){
    if(frame.w!=impl->width||frame.h!=impl->height||frame.pixels.size()*4!=impl->bytesPerFrame||impl->written>=impl->indices.size())
        throw std::runtime_error("Playback cache frame mismatch");
    LARGE_INTEGER offset;offset.QuadPart=LONGLONG(impl->written*impl->bytesPerFrame);
    if(!SetFilePointerEx(impl->file,offset,nullptr,FILE_BEGIN))throw std::runtime_error("Cannot seek playback cache");
    DWORD bytes=0;
    if(!WriteFile(impl->file,frame.pixels.data(),DWORD(impl->bytesPerFrame),&bytes,nullptr)||bytes!=impl->bytesPerFrame)
        throw std::runtime_error("Cannot write playback cache (disk space or I/O error)");
    ++impl->written;
}
PreviewPixels PlaybackCache::read(size_t slot)const{
    if(slot>=impl->written)throw std::runtime_error("Playback cache frame not prepared");
    PreviewPixels result{impl->width,impl->height,std::vector<uint32_t>(size_t(impl->width)*impl->height)};
    LARGE_INTEGER offset;offset.QuadPart=LONGLONG(slot*impl->bytesPerFrame);
    if(!SetFilePointerEx(impl->file,offset,nullptr,FILE_BEGIN))throw std::runtime_error("Cannot seek playback cache");
    DWORD bytes=0;
    if(!ReadFile(impl->file,result.pixels.data(),DWORD(impl->bytesPerFrame),&bytes,nullptr)||bytes!=impl->bytesPerFrame)
        throw std::runtime_error("Cannot read playback cache");
    return result;
}
size_t PlaybackCache::count()const{return impl->indices.size();}
size_t PlaybackCache::sourceIndex(size_t slot)const{return impl->indices.at(slot);}
int PlaybackCache::maximum()const{return std::max(impl->width,impl->height);}

std::shared_ptr<PlaybackCache> preparePlayback(const Sequence& sequence,const Settings& settings,
    int maximum,bool compare,Progress progress,const std::atomic_bool* cancel){
    if(sequence.frames.empty()||maximum<64||maximum>1600)throw std::runtime_error("Invalid playback configuration");
    std::vector<size_t> indices;
    for(size_t i=0;i<sequence.frames.size();++i)
        if(sequence.frames[i].enabled&&sequence.frames[i].readable)indices.push_back(i);
    if(indices.empty())throw std::runtime_error("No enabled frames to play");
    Image reference=readFrame(sequence,sequence.reference);
    Profile p=profile(reference,settings.black,settings.white);
    const bool analyzed=sequence.analyzed&&sequence.signature==analysisSignature(sequence,settings);
    // Bound temporary disk consumption to 2 GiB even for long recordings.
    double aspect=double(reference.w)*reference.h/std::pow(double(std::max(reference.w,reference.h)),2);
    int budgetMaximum=int(std::sqrt((2.*1024*1024*1024)/(indices.size()*4*aspect)));
    maximum=std::min(maximum,budgetMaximum);
    if(maximum<64)throw std::runtime_error("Too many frames for playback cache");
    double scale=std::min(1.,double(maximum)/std::max(reference.w,reference.h));
    int w=std::max(1,int(std::round(reference.w*scale))),h=std::max(1,int(std::round(reference.h*scale)));
    auto cache=std::make_shared<PlaybackCache>(w,h,indices);
    for(size_t slot=0;slot<indices.size();++slot){
        checkCancel(cancel);
        const auto& frame=sequence.frames[indices[slot]];
        Image source=readFrame(sequence,indices[slot]);
        Transform transform=frame.transform;double gain=frame.gain;
        if(!analyzed){
            Profile current=profile(source);
            bool disk=settings.mode==AlignMode::Disk||settings.mode==AlignMode::Hybrid;
            transform=diskTransform(source,reference,disk?current.disk:Disk{},disk?p.disk:Disk{});
            gain=std::clamp(p.mid/std::max(1e-8,current.mid),.35,2.85);
        }
        cache->append(renderPreview(source,reference,p,settings,transform,gain,maximum,compare));
        checkCancel(cancel);
        if(progress)progress(slot+1,indices.size(),L"准备播放缓存 "+std::to_wstring(slot+1)+L" / "+std::to_wstring(indices.size()));
    }
    checkCancel(cancel);
    return cache;
}
uint64_t playbackOrdinal(double seconds,double fps){
    if(!std::isfinite(seconds)||!std::isfinite(fps)||fps<=0)return 0;
    return uint64_t(std::floor(std::max(0.,seconds)*fps+1e-7));
}
}
