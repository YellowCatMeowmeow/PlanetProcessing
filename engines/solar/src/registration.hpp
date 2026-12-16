#pragma once
#include "solar.hpp"

namespace solar {
// Displacement of the source relative to the reference, in source pixels.
Shift textureShift(const Image& reference,const Image& source);

// Keep the last usable disk across a gap or a featureless exposure.
// The returned orientation is relative to the first disk, before re-anchoring.
class MeridianTracker {
public:
    struct Match {bool rotated,transition;double same,opposite;bool accepted;};
    Match observe(const Image& image,Disk disk);
private:
    Image previous_;
    bool rotated_=false;
};

// Clockwise correction in image coordinates, in addition to a half-turn.
// Zero supporting pairs means that only the half-turn was reliable.
struct MeridianRoll {double degrees=0;int pairs=0;};
MeridianRoll meridianRoll(const Image& before,Disk a,const Image& after,Disk b);

// Accumulate only relative motion left after limb alignment. Keep the
// previous nine patches and a small trajectory, never the whole movie.
class AdjacentDiskTracker {
public:
    explicit AdjacentDiskTracker(double radius):radius_(radius){}
    void observe(size_t index,const Image& source,Disk disk,bool breakBefore=false);
    std::vector<Shift> corrections(size_t count,size_t anchor,int window) const;
private:
    double radius_;
    std::vector<Image> previous_;
    struct Segment {size_t start;std::vector<double> x,y;};
    std::vector<Segment> segments_;
};
}
