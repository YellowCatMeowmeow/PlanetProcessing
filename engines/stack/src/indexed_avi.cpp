#include "indexed_avi.h"
#include <cstring>
#include <span>

namespace sms {
namespace {
uint32_t word(const uint8_t* p){return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);}
uint64_t longWord(const uint8_t* p){return word(p)|(uint64_t(word(p+4))<<32);}
bool tag(const uint8_t* p,const char* name){return std::memcmp(p,name,4)==0;}

struct Chunk {
    const uint8_t* id{};
    std::span<const uint8_t> data;
};
bool next(std::span<const uint8_t>& bytes,Chunk& chunk){
    if(bytes.empty())return false;
    if(bytes.size()<8)throw std::runtime_error("Truncated AVI header chunk");
    const size_t n=word(bytes.data()+4),occupied=n+(n%2);
    if(occupied>bytes.size()-8)throw std::runtime_error("Invalid AVI header chunk length");
    chunk={bytes.data(),bytes.subspan(8,n)};
    bytes=bytes.subspan(8+occupied);
    return true;
}
}
IndexedAvi::IndexedAvi(const fs::path& p):file(p,std::ios::binary),fileSize(fs::file_size(p)){}
void IndexedAvi::read(uint64_t at,void* dst,size_t bytes){
    if(at>fileSize||bytes>fileSize-at)throw std::runtime_error("AVI index points outside the file");
    file.seekg(std::streamoff(at));
    if(!file.read(static_cast<char*>(dst),std::streamsize(bytes)))throw std::runtime_error("Cannot read indexed AVI");
}
std::unique_ptr<IndexedAvi> IndexedAvi::open(const fs::path& p,std::vector<uint8_t>* fallbackBitmap){
    auto index=std::unique_ptr<IndexedAvi>(new IndexedAvi(p));
    if(index->fileSize<12||!index->load()){
        if(fallbackBitmap)*fallbackBitmap=std::move(index->format);
        return {};
    }
    return index;
}
bool IndexedAvi::load(){
    uint8_t header[12];read(0,header,12);
    if(!tag(header,"RIFF")||!tag(header+8,"AVI "))return false;
    const auto end=std::min<uint64_t>(fileSize,uint64_t(word(header+4))+8);
    for(uint64_t off=12;off+12<=end;){
        read(off,header,12);const uint32_t size=word(header+4);
        if(uint64_t(size)>end-off-8)return false;
        if(tag(header,"LIST")&&size>=4&&tag(header+8,"hdrl")){
            if(size>16*1024*1024)return false;
            std::vector<uint8_t> data(size-4);read(off+12,data.data(),data.size());
            std::span<const uint8_t> children(data);Chunk child;
            while(next(children,child)){
                if(!tag(child.id,"LIST")||child.data.size()<4||!tag(child.data.data(),"strl"))continue;
                const auto stream=child.data.subspan(4);auto chunks=stream;Chunk field;
                while(next(chunks,field))if(tag(field.id,"strh")&&field.data.size()>=4){
                    if(tag(field.data.data(),"vids"))return loadStream(stream.data(),stream.size());
                    break;
                }
            }
            return false;
        }
        off+=8+uint64_t(size)+(size%2);
    }
    return false;
}
bool IndexedAvi::loadStream(const uint8_t* data,size_t size){
    std::span<const uint8_t> chunks(data,size),index,formatChunk;
    bool paletteChanges=false;
    Chunk part;
    while(next(chunks,part)){
        const auto* p=part.data.data();
        if(tag(part.id,"strh")&&part.data.size()>=36){
            if(word(p+20))fps=double(word(p+24))/word(p+20);
            constexpr uint32_t videoPaletteChanges=0x00010000;
            paletteChanges=(word(p+8)&videoPaletteChanges)!=0;
        }else if(tag(part.id,"strf"))formatChunk=part.data;
        else if(tag(part.id,"indx"))index=part.data;
    }
    if(formatChunk.size()<40)return false;
    const auto* p=formatChunk.data();
    const int32_t w=int32_t(word(p+4)),h=int32_t(word(p+8));
    const unsigned bits=p[14]+256u*p[15];
    if(word(p+16)!=0 || (bits!=8&&bits!=24&&bits!=32))return false;
    if(bits==8&&paletteChanges)return false;
    const bool validDimensions=w>0&&h!=0&&h!=INT32_MIN&&uint64_t(w)*std::abs(h)*3<=2000000000ULL;
    const uint64_t palette=bits==8&&!word(p+32)?256:word(p+32);
    const uint64_t formatSize=uint64_t(word(p))+palette*4;
    const bool validFormat=word(p)>=40&&formatSize<=formatChunk.size();
    if(index.empty()&&(!validDimensions||!validFormat))return false;
    if(!validDimensions)throw std::runtime_error("Invalid OpenDML dimensions");
    if(!validFormat)throw std::runtime_error("Invalid OpenDML DIB format");
    frameSize=((uint64_t(w)*bits+31)/32)*4*std::abs(h);
    format.assign(formatChunk.begin(),formatChunk.end());
    return !index.empty()&&loadIndex(index.data(),index.size());
}
bool IndexedAvi::loadIndex(const uint8_t* data,size_t size){
    if(size<24||data[0]!=4||data[1]||data[2]||data[3])return false;
    const uint32_t count=word(data+4);chunkId=word(data+8);
    if(!count||count>(size-24)/16)return false;
    for(uint32_t i=0;i<count;++i){
        const auto* entry=data+24+size_t(i)*16;
        const uint64_t off=longWord(entry);
        uint8_t h[32];read(off,h,sizeof h);
        if(h[0]!='i'||h[1]!='x'||h[8]!=2||h[9]||h[10]||h[11]!=1||word(h+16)!=chunkId)return false;
        const uint32_t length=word(h+4),n=word(h+12);
        if(length<24||n>(length-24)/8||off+8+length>fileSize||n>uint32_t(INT32_MAX)-frames)
            throw std::runtime_error("Invalid OpenDML standard index");
        if(n)segments.push_back({frames,n,off+32,longWord(h+20)});
        frames+=n;
    }
    return frames!=0;
}
void IndexedAvi::readFrame(uint32_t index,std::vector<uint8_t>& pixels){
    if(index>=frames)throw std::runtime_error("OpenDML frame outside stream");
    const auto it=std::upper_bound(segments.begin(),segments.end(),index,[](uint32_t i,const Segment& seg){return i<seg.first;});
    const auto& seg=*std::prev(it);
    uint8_t entry[8];read(seg.entries+uint64_t(index-seg.first)*8,entry,8);
    const auto relative=word(entry),size=word(entry+4)&0x7fffffffu;
    if(seg.base>fileSize||relative>fileSize-seg.base||size<frameSize)throw std::runtime_error("Invalid OpenDML frame entry");
    const auto offset=seg.base+relative;
    if(offset<8||size>fileSize-offset)throw std::runtime_error("Truncated OpenDML frame");
    uint8_t header[8];read(offset-8,header,8);
    if(word(header)!=chunkId||word(header+4)<size)throw std::runtime_error("OpenDML frame header disagrees with index");
    pixels.resize(frameSize);read(offset,pixels.data(),frameSize);
}
}
