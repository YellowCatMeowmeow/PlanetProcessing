#pragma once
#include "sequence.h"

namespace sms {
struct FrameTimeMatch {
    uint32_t frame=0,frames=0,valid=0,ties=0;
    uint64_t ticks=0;
    int64_t delta=0;
    bool outside=false;
};

// Keep only the UTC values for the lifetime of a lookup dialog. The sequence
// order must match the image viewer, including missing and untimed entries.
class FrameTimeLookup {
    fs::path path;
    fs::file_time_type version{};
    std::vector<uint64_t> ticks;
public:
    explicit FrameTimeLookup(const fs::path& source):path(source){}
    FrameTimeMatch find(const std::string& utc,const std::string& mode,bool refresh=false,
                        const std::atomic_bool* cancelled=nullptr);
};
}
