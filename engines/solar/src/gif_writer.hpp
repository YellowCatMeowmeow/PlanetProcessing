#pragma once
#include "solar.hpp"
#include <QString>

namespace solar {
void verifyMovie(const QString& encoder,const QString& file,int w,int h,size_t frames,const std::atomic_bool* cancel);
class GifWriter {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    GifWriter(const fs::path& run,const ExportOptions&,int maximumWidth,double fps,const std::atomic_bool*);
    ~GifWriter();
    void write(const RGB&);
    void finish(Progress);
};
}
