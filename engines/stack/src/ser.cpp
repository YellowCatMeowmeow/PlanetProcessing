#include "core.h"
#include "sequence.h"
#include "media.h"
#include "capture_metadata.h"
#include <bitset>
#include <windows.h>
#include <cstring>
#include <chrono>
#include <fstream>
namespace sms {
struct SerReader::Mapping {
    HANDLE file=INVALID_HANDLE_VALUE,map=nullptr;const uint8_t* data=nullptr;
    ~Mapping(){if(data)UnmapViewOfFile(data);if(map)CloseHandle(map);if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}
};
static uint32_t u32(const uint8_t* p){return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);}
static uint64_t u64(const uint8_t* p){return u32(p)|(uint64_t(u32(p+4))<<32);}
namespace {
// Some PlanetCapture recordings stored left-aligned 12-bit Bayer data in
// little-endian words but set the big-endian flag. Never infer byte order
// from a bright background alone, or alter an unrelated SER producer.
bool mislabeledCapture(const SerInfo& info,const uint8_t* pixels){
    if(info.endian!=1||info.bits!=16||info.color<8||info.color>11||
       info.w<64||info.h<64||info.frames<3)return false;
    const auto meta=readCaptureMetadata(info.source);
    if(meta.application!=L"PlanetCapture"||meta.captureFile!=info.source.filename().wstring()||
       meta.width!=info.w||meta.height!=info.h||meta.frames!=info.frames)return false;
    for(uint32_t index:{0u,info.frames/2,info.frames-1}){
        const auto* frame=pixels+uint64_t(index)*info.frameBytes;
        int valid=0,leAligned=0,beAligned=0;
        std::bitset<4096> levels;
        uint64_t leX=0,leY=0,beX=0,beY=0;
        const auto le=[](const uint8_t* p){return p[0]+256*p[1];};
        const auto be=[](const uint8_t* p){return p[1]+256*p[0];};
        for(int tile=0;tile<5;++tile){
            const int cx=tile==4?info.w/2:(tile&1?3:1)*info.w/4;
            const int cy=tile==4?info.h/2:(tile&2?3:1)*info.h/4;
            for(int y=0;y<32;++y)for(int x=0;x<32;++x){
                const auto* p=frame+2*(size_t(cy+y-16)*info.w+cx+x-16);
                const int l=le(p),b=be(p);
                if(l&&l!=65535&&l!=65520&&b!=65520){
                    ++valid;leAligned+=(l%16==0);beAligned+=(b%16==0);levels.set(l>>4);
                }
                // Two pixels apart gives the same colour on the Bayer grid.
                if(x>=2){leX+=std::abs(l-le(p-4));beX+=std::abs(b-be(p-4));}
                if(y>=2){leY+=std::abs(l-le(p-4*info.w));beY+=std::abs(b-be(p-4*info.w));}
            }
        }
        if(valid<1024||levels.count()<64||100*leAligned<99*valid||2*beAligned>=valid||
           beX<=6*leX||beY<=6*leY)return false;
    }
    return true;
}
}
static std::string field(const uint8_t* p,int n){std::string s(reinterpret_cast<const char*>(p),n);auto k=s.find('\0');if(k!=s.npos)s.resize(k);return s;}
SerReader::SerReader(const fs::path& path,std::atomic<bool>* cancel,SequenceMetadata metadata):mapping(std::make_unique<Mapping>()) {
    info.source=fs::absolute(path);
    auto suffix=path.extension().wstring();std::transform(suffix.begin(),suffix.end(),suffix.begin(),[](wchar_t c){return wchar_t(towlower(c));});
    if(fs::is_directory(path)||suffix!=L".ser"){
        sequence=std::make_unique<SequenceSource>(path,cancel,metadata);info=sequence->info;
        if(metadata==SequenceMetadata::Full&&!info.sourceStamp)info.sourceStamp=sourceFileStamp(path,info.fileBytes);
        return;
    }
    auto& m=*mapping;m.file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_RANDOM_ACCESS,nullptr);
    if(m.file==INVALID_HANDLE_VALUE)throw std::runtime_error("Cannot open SER: "+utf8(path.wstring()));
    LARGE_INTEGER sz{};if(!GetFileSizeEx(m.file,&sz)||sz.QuadPart<178)throw std::runtime_error("Truncated SER header");
    info.fileBytes=uint64_t(sz.QuadPart);m.map=CreateFileMappingW(m.file,nullptr,PAGE_READONLY,0,0,nullptr);
    info.sourceStamp=sourceFileStamp(path,info.fileBytes);
    if(!m.map)throw std::runtime_error("SER mapping failed");m.data=static_cast<const uint8_t*>(MapViewOfFile(m.map,FILE_MAP_READ,0,0,0));
    if(!m.data)throw std::runtime_error("SER address mapping failed");const auto* p=m.data;
    if(std::memcmp(p,"LUCAM-RECORDER",14)!=0)throw std::runtime_error("Invalid SER signature");
    info.color=int(u32(p+18));info.endian=u32(p+22);info.w=int(u32(p+26));info.h=int(u32(p+30));info.bits=int(u32(p+34));info.frames=u32(p+38);
    if(info.w<=0||info.h<=0||info.w>65536||info.h>65536||info.bits<1||info.bits>16||!info.frames||info.endian>1)throw std::runtime_error("Invalid SER dimensions, bit depth, endian flag or frame count");
    if(info.color!=0&&!isMosaicColor(info.color)&&info.color!=100&&info.color!=101)throw std::runtime_error("Unsupported SER ColorID");
    info.frameBytes=uint64_t(info.w)*info.h*info.channels()*(info.bits<=8?1:2);
    uint64_t remaining=info.fileBytes-178;
    if(info.frameBytes>remaining/info.frames)throw std::runtime_error("SER frame data is truncated");
    info.endianCorrected=mislabeledCapture(info,p+178);
    // Rankings from a different decoding of the same bytes are incompatible.
    if(info.endianCorrected)info.sourceStamp^=0x5345524c45ull;
    info.hasTimestamps=remaining-info.frameBytes*info.frames>=uint64_t(info.frames)*8;
    info.observer=field(p+42,40);info.instrument=field(p+82,40);info.telescope=field(p+122,40);info.utcTicks=u64(p+170);
}
SerReader::~SerReader()=default;
std::span<const uint8_t> SerReader::rgb8Frame(uint32_t index) const {
    if(index>=info.frames)throw std::runtime_error("SER frame index out of range");
    if(info.bits!=8||info.color!=100)return {};
    if(sequence)return sequence->rgb8Frame(index);
    return {mapping->data+178+uint64_t(index)*info.frameBytes,size_t(info.frameBytes)};
}
Image SerReader::frame(uint32_t index,int overrideColor,bool raw,bool invertEndian,Rect region) const {
    if(index>=info.frames)throw std::runtime_error("SER frame index out of range");
    int color=overrideColor<0?info.color:overrideColor;
    if(region.w||region.h){
        if(region.x<0||region.y<0||region.w<=0||region.h<=0||int64_t(region.x)+region.w>info.w||int64_t(region.y)+region.h>info.h)throw std::runtime_error("ROI outside image");
        // Preserve original CFA parity and neighbours at the ROI boundary.
        if(sequence)return crop(frame(index,overrideColor,raw,invertEndian),region);
        if(isMosaicColor(color)&&!raw&&info.channels()==1){
            const int left=std::max(0,region.x-1)&~1,top=std::max(0,region.y-1)&~1;
            const int right=std::min(info.w,region.x+region.w+1),bottom=std::min(info.h,region.y+region.h+1);
            auto plane=frame(index,0,true,invertEndian,{left,top,right-left,bottom-top});
            return crop(demosaic(plane,color),{region.x-left,region.y-top,region.w,region.h});
        }
    }else region={0,0,info.w,info.h};
    if(sequence){
        Image im=sequence->frame(index);
        if(color==0)return gray(std::move(im));
        if(isMosaicColor(color)){
            if(im.c!=1)throw std::runtime_error("Mosaic override requires a single-plane image");
            return raw?std::move(im):demosaic(im,color);
        }
        if(color==101&&im.c==3)for(size_t i=0;i<im.p.size();i+=3)std::swap(im.p[i],im.p[i+2]);
        return im;
    }
    if(info.channels()==3&&color==0)return gray(frame(index,-1,raw,invertEndian,region));
    if(info.channels()==3&&color!=100&&color!=101)throw std::runtime_error("Cannot reinterpret RGB data as Bayer");
    if(info.channels()==1&&(color==100||color==101))throw std::runtime_error("Cannot reinterpret single plane as RGB");
    Image a(region.w,region.h,info.channels());const uint8_t* src=mapping->data+178+uint64_t(index)*info.frameBytes;
    // SER ecosystem convention: 0 = little endian, 1 = big endian (Siril/SER Player).
    bool big=info.readBigEndian(invertEndian);float scale=info.bits<=8?1.f/255:1.f/float((1u<<info.bits)-1);
    const size_t count=size_t(region.w)*a.c;
    for(int y=0;y<region.h;++y){
        const size_t first=(size_t(y+region.y)*info.w+region.x)*a.c;
        float* dest=a.p.data()+size_t(y)*count;
        if(info.bits<=8){
            const auto* row=src+first;
            for(size_t x=0;x<count;++x)dest[x]=row[x]*scale;
        }else{
            const auto* row=src+first*2;
            if(big)for(size_t x=0;x<count;++x)dest[x]=(uint32_t(row[x*2])*256+row[x*2+1])*scale;
            else for(size_t x=0;x<count;++x)dest[x]=(uint32_t(row[x*2+1])*256+row[x*2])*scale;
        }
    }
    if(color==100||color==101){if(color==101)for(size_t i=0;i<a.p.size();i+=3)std::swap(a.p[i],a.p[i+2]);return a;}
    if(color==0||raw)return a;
    return demosaic(a,color);
}
int bayerChannel(int color,int x,int y){
    static constexpr int table[4][4]={{0,1,1,2},{1,0,2,1},{1,2,0,1},{2,1,1,0}};
    return table[color-(color>=16?16:8)][((y&1)<<1)|(x&1)];
}
struct Neighbor {int x,y;};
template<class Pixel>
static void interpolateMosaic(Pixel&& read,int x,int y,int w,int h,int present,int horizontalColor,float* rgb){
    rgb[present]=read(x,y);
    if(x>0&&x+1<w&&y>0&&y+1<h){
        if(present==1){
            rgb[horizontalColor]=(read(x-1,y)+read(x+1,y))*.5f;
            rgb[2-horizontalColor]=(read(x,y-1)+read(x,y+1))*.5f;
        }else{
            constexpr float d=.70710678f,total=((d+d)+d)+d;
            rgb[1]=((read(x,y-1)+read(x-1,y))+read(x+1,y)+read(x,y+1))*.25f;
            rgb[2-present]=((d*read(x-1,y-1)+d*read(x+1,y-1))+d*read(x-1,y+1)+d*read(x+1,y+1))/total;
        }
        return;
    }
    static constexpr Neighbor cross[]={{0,-1},{-1,0},{1,0},{0,1}},diagonal[]={{-1,-1},{1,-1},{-1,1},{1,1}};
    static constexpr Neighbor horizontal[]={{-1,0},{1,0}},vertical[]={{0,-1},{0,1}};
    auto average=[&](const auto& offsets,float weight){
        float sum=0,weights=0;
        for(auto offset:offsets){
            const int xx=x+offset.x,yy=y+offset.y;
            if(xx>=0&&xx<w&&yy>=0&&yy<h){sum+=weight*read(xx,yy);weights+=weight;}
        }
        return weights>0?sum/weights:rgb[present];
    };
    if(present==1){
        rgb[horizontalColor]=average(horizontal,1);rgb[2-horizontalColor]=average(vertical,1);
    }else{
        rgb[1]=average(cross,1);rgb[2-present]=average(diagonal,.70710678f);
    }
}
static void complementaryToRgb(Image& image){
    for(size_t i=0;i<image.p.size();i+=3){
        const float cyan=image.p[i],yellow=image.p[i+1],magenta=image.p[i+2];
        image.p[i]=std::max(0.f,yellow+magenta-cyan);
        image.p[i+1]=std::max(0.f,cyan+yellow-magenta);
        image.p[i+2]=std::max(0.f,cyan+magenta-yellow);
    }
}
Image demosaic(const Image& a,int color){
    if(a.c!=1||!isMosaicColor(color))throw std::runtime_error("Demosaic requires a supported mosaic and a single-plane image");
    Image result(a.w,a.h,3);
    auto read=[&](int x,int y){return a.p[size_t(y)*a.w+x];};
    #pragma omp parallel for schedule(static) if(a.w*a.h>200000)
    for(int y=0;y<a.h;++y){
        const int pattern[]={bayerChannel(color,0,y),bayerChannel(color,1,y)};
        for(int x=0;x<a.w;++x)
            interpolateMosaic(read,x,y,a.w,a.h,pattern[x&1],pattern[1-(x&1)],&result.at(x,y));
    }
    if(color>=16)complementaryToRgb(result);
    return result;
}

Image SerReader::sampledFrame(uint32_t index,int width,int height) const {
    if(index>=info.frames||width<1||height<1||width>info.w||height>info.h)
        throw std::runtime_error("Invalid frame or preview dimensions");
    if(width==info.w&&height==info.h)return frame(index);
    std::vector<int> columns(width);
    for(int x=0;x<width;++x)columns[x]=int(int64_t(x)*info.w/width);
    if(sequence){
        const auto full=frame(index);Image result(width,height,full.c);
        for(int y=0;y<height;++y){
            const int sy=int(int64_t(y)*info.h/height);
            for(int x=0;x<width;++x)std::copy_n(&full.p[(size_t(sy)*info.w+columns[x])*full.c],full.c,&result.at(x,y));
        }
        return result;
    }
    const int color=info.color,channels=info.channels();const bool mosaic=isMosaicColor(color);
    Image result(width,height,color==0?1:3);
    const uint64_t offset=178+uint64_t(index)*info.frameBytes;
    const auto* data=mapping->data+offset;
    // Sparse faults on a cold, disk-backed mapping initiate many small reads.
    // Read typical full-sensor frames consecutively before sampling their CFA.
    std::vector<uint8_t> contiguous;
    if(info.frameBytes>=4*1024*1024&&info.frameBytes<=64*1024*1024){
        std::ifstream file(info.source,std::ios::binary);
        contiguous.resize(size_t(info.frameBytes));
        if(!file.seekg(std::streamoff(offset))||!file.read(reinterpret_cast<char*>(contiguous.data()),std::streamsize(contiguous.size())))
            throw std::runtime_error("Cannot read full sensor frame for preview");
        data=contiguous.data();
    }
    const float scale=info.bits<=8?1.f/255:1.f/float((1u<<info.bits)-1);
    auto sample=[&](auto read){
        auto raw=[&](int x,int y){return read(size_t(y)*info.w+x)*scale;};
        for(int y=0;y<height;++y){
            const int sy=int(int64_t(y)*info.h/height);
            float* out=&result.at(0,y);
            if(mosaic){
                const int pattern[]={bayerChannel(color,0,sy),bayerChannel(color,1,sy)};
                for(const int sx:columns){
                    interpolateMosaic(raw,sx,sy,info.w,info.h,pattern[sx&1],pattern[1-(sx&1)],out);out+=3;
                }
            }else if(channels==1){
                for(const int sx:columns)*out++=raw(sx,sy);
            }else{
                const int r=color==101?2:0,b=2-r;
                for(const int sx:columns){
                    const size_t i=(size_t(sy)*info.w+sx)*3;
                    *out++=read(i+r)*scale;*out++=read(i+1)*scale;*out++=read(i+b)*scale;
                }
            }
        }
    };
    if(info.bits<=8)sample([&](size_t i){return uint32_t(data[i]);});
    else if(info.readBigEndian())sample([&](size_t i){return uint32_t(data[2*i])*256+data[2*i+1];});
    else sample([&](size_t i){return uint32_t(data[2*i+1])*256+data[2*i];});
    if(mosaic&&color>=16)complementaryToRgb(result);
    return result;
}
fs::path SerReader::imagePath(uint32_t index) const {
    return sequence?sequence->imagePath(index):fs::path{};
}
uint64_t SerReader::timestamp(uint32_t index) const {
    if(index>=info.frames)throw std::runtime_error("Timestamp index out of range");
    return !sequence&&info.hasTimestamps?u64(mapping->data+178+info.frameBytes*info.frames+uint64_t(index)*8):0;
}
void SerReader::exportSer(const fs::path& destination,const std::vector<uint32_t>& indices,
                          std::atomic<bool>* cancel,bool updateStartTime,
                          const std::function<void(size_t,size_t)>& progress) const{
    if(indices.empty()||indices.size()>size_t(INT_MAX))throw std::runtime_error("Invalid number of exported frames");
    for(auto index:indices)if(index>=info.frames)throw std::runtime_error("Export frame index out of range");
    if(destination.empty()||fs::exists(destination))throw std::runtime_error("SER output already exists or is empty");
    if(!destination.parent_path().empty())fs::create_directories(destination.parent_path());
    static std::atomic<uint64_t> serial=0;
    auto staged=destination;
    staged+=L".partial-"+std::to_wstring(GetCurrentProcessId())+L"-"+
        std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count())+L"-"+std::to_wstring(++serial);
    struct ExportFile {
        fs::path path;
        HANDLE handle=INVALID_HANDLE_VALUE;
        ~ExportFile(){
            if(handle!=INVALID_HANDLE_VALUE)CloseHandle(handle);
            if(!path.empty())DeleteFileW(path.c_str());
        }
    } output;
    output.handle=CreateFileW(staged.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(output.handle==INVALID_HANDLE_VALUE)throw std::runtime_error("Cannot create SER output");
    output.path=staged;
    auto write=[&](const void* pointer,uint64_t size){
        auto bytes=static_cast<const uint8_t*>(pointer);
        while(size){
            if(cancel&&cancel->load())throw std::runtime_error("Cancelled");
            DWORD block=DWORD(std::min<uint64_t>(size,16*1024*1024));
            DWORD count=0;
            if(!WriteFile(output.handle,bytes,block,&count,nullptr)||count!=block)
                throw std::runtime_error("Cannot write SER output");
            bytes+=count;
            size-=count;
        }
    };
    auto exported=info;
    exported.frames=uint32_t(indices.size());
    if(sequence){exported.bits=16;exported.endian=0;}
    auto header=serHeader(exported);
    if(!sequence){
        std::copy_n(mapping->data,header.size(),header.data());
        if(info.endianCorrected)header[22]=0; // Only the new file. Source samples remain byte-identical.
        for(int i=0;i<4;++i)header[38+i]=uint8_t(exported.frames>>(8*i));
        if(updateStartTime&&info.hasTimestamps){
            const auto start=timestamp(indices.front()),originalUtc=u64(header.data()+170),originalLocal=u64(header.data()+162);
            if(start){
                auto put=[&](int offset,uint64_t ticks){for(int b=0;b<8;++b)header[offset+b]=uint8_t(ticks>>(8*b));};
                const bool east=originalLocal>=originalUtc;
                const uint64_t delta=east?originalLocal-originalUtc:originalUtc-originalLocal;
                const bool localKnown=originalLocal&&originalUtc&&delta<=864000000000ULL&&(east?UINT64_MAX-start>=delta:start>=delta);
                put(162,localKnown?(east?start+delta:start-delta):0);put(170,start);
            }
        }
    }
    write(header.data(),header.size());
    std::vector<uint16_t> converted;
    if(progress)progress(0,indices.size());
    auto lastUpdate=std::chrono::steady_clock::now();
    // Report completed frames even for a single contiguous SER range.
    const size_t blockFrames=size_t(std::max<uint64_t>(1,(16ull*1024*1024)/std::max<uint64_t>(1,info.frameBytes)));
    for(size_t begin=0;begin<indices.size();){
        const auto index=indices[begin];
        if(cancel&&cancel->load())throw std::runtime_error("Cancelled");
        if(!sequence){
            size_t end=begin+1;
            while(end<indices.size()&&(!progress||end-begin<blockFrames)&&uint64_t(indices[end-1])+1==indices[end])++end;
            write(mapping->data+178+uint64_t(index)*info.frameBytes,uint64_t(end-begin)*info.frameBytes);
            begin=end;
        }else{
            auto image=frame(index,-1,isMosaicColor(exported.color));
            converted.resize(image.p.size());
            for(size_t i=0;i<image.p.size();++i)
                converted[i]=uint16_t(std::round(std::clamp(image.p[i],0.f,1.f)*65535));
            write(converted.data(),converted.size()*sizeof(uint16_t));
            ++begin;
        }
        const auto now=std::chrono::steady_clock::now();
        if(progress&&begin<indices.size()&&now-lastUpdate>=std::chrono::milliseconds(120)){
            progress(begin,indices.size());
            lastUpdate=now;
        }
    }
    if(!sequence&&info.hasTimestamps){
        std::vector<uint64_t> stamps;
        stamps.reserve(indices.size());
        for(auto index:indices)stamps.push_back(timestamp(index));
        write(stamps.data(),stamps.size()*sizeof(uint64_t));
    }else if(sequence){
        std::vector<uint64_t> stamps;
        stamps.reserve(indices.size());
        for(auto index:indices){
            const auto stamp=readObservation(imagePath(index)).ticks;
            if(!validUtcTicks(stamp))break;
            stamps.push_back(stamp);
        }
        if(stamps.size()==indices.size())write(stamps.data(),stamps.size()*sizeof(uint64_t));
    }
    CloseHandle(output.handle);
    output.handle=INVALID_HANDLE_VALUE;
    if(!MoveFileExW(staged.c_str(),destination.c_str(),0))throw std::runtime_error("Cannot commit SER output; destination may already exist");
    output.path.clear();
    if(progress)progress(indices.size(),indices.size());
}
}
