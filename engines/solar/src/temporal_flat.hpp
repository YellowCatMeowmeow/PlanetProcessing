#pragma once
#include "solar.hpp"
#include <map>

namespace solar {
// Build the same grayscale sample as readImageSampled while the source is in
// memory. Color and raw recordings keep their own decoder's sampling rules.
inline constexpr int flatSampleSize=192;
std::shared_ptr<const Image> sampleFlatSource(const Image&);
struct FlatResult {
    Image gain;
    int neighbors=0,meterSamples=0;
    double rms=0,peak=1,coverage=0;
    int limited=0;
    const char* issue="no_signal";
    bool review=true;
};
// Inputs share the reference frame's coordinate system, including the disk.
FlatResult estimateFlat(const Image&,const std::vector<const Image*>&,const Image* anchor,
                        Disk,const FlatSettings&);
class TemporalFlat {
    const Sequence& sequence;
    const Settings& settings;
    const std::vector<size_t>& enabled;
    std::vector<size_t> segments;
    std::map<size_t,Image> cache;
    Image anchor;
    size_t anchorSegment=0;
    Image proxy(size_t index) const;
public:
    TemporalFlat(const Sequence&,const Settings&,const std::vector<size_t>&);
    FlatResult estimate(size_t position);
};
}
