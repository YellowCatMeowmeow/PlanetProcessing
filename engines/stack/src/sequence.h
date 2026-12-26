#pragma once
#include "core.h"
namespace sms {
bool isImagePath(const fs::path&);
bool isVideoPath(const fs::path&);
std::vector<fs::path> imageSequencePaths(const fs::path&);
class SequenceSource {
    struct Impl;
    std::unique_ptr<Impl> data;
public:
    SerInfo info;
    explicit SequenceSource(const fs::path&,std::atomic<bool>* cancel=nullptr,SequenceMetadata metadata=SequenceMetadata::Full);
    ~SequenceSource();
    Image frame(uint32_t) const;
    std::span<const uint8_t> rgb8Frame(uint32_t) const;
    fs::path imagePath(uint32_t) const;
};
}
