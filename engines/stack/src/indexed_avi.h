#pragma once
#include "core.h"
#include <fstream>

namespace sms {
// OpenDML raw video can address frames beyond the 32-bit offsets supported
// by the Windows AVIFile implementation. Compressed streams stay with VFW.
class IndexedAvi {
public:
    static std::unique_ptr<IndexedAvi> open(const fs::path&,std::vector<uint8_t>* fallbackBitmap=nullptr);
    void readFrame(uint32_t index,std::vector<uint8_t>& pixels);
    std::vector<uint8_t> format;
    uint32_t frames=0;
    double fps=0;
private:
    struct Segment {uint32_t first,count;uint64_t entries,base;};
    explicit IndexedAvi(const fs::path&);
    void read(uint64_t at,void* dst,size_t bytes);
    bool load();
    bool loadStream(const uint8_t* data,size_t size);
    bool loadIndex(const uint8_t* data,size_t size);
    std::ifstream file;
    uint64_t fileSize=0;
    uint32_t chunkId=0;
    size_t frameSize=0;
    std::vector<Segment> segments;
};
}
