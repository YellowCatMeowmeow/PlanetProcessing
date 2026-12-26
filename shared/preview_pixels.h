#pragma once
#include "core.h"
#include <QImage>

struct PreviewStf {
    double shadows=0,midtones=.5,highlights=1;

    bool valid() const {
        return shadows>=0&&shadows<highlights&&highlights<=1&&midtones>0&&midtones<1;
    }

    uchar byte(double value) const {
        if(std::isnan(value))return 0;
        value=std::clamp((value-shadows)/(highlights-shadows),0.,1.);
        if(midtones!=.5&&value>0&&value<1)
            value=(1-midtones)*value/(midtones+(1-2*midtones)*value);
        return uchar(std::lround(255*value));
    }
};

inline QSize previewDimensions(QSize input,bool native,int limit=0) {
    const auto size=sms::RasterSize{input.width(),input.height()}.fit(native?sms::RasterSize{}:limit>0?sms::RasterSize{limit,limit}:sms::RasterSize{1400,1000});
    return {size.w,size.h};
}

namespace preview_detail {
struct Span {
    int first,last;
    double firstWeight=1,lastWeight=1,fullWeight=1;
    double weight(int i) const {
        return i==first?firstWeight:i==last?lastWeight:fullWeight;
    }
};

inline std::vector<Span> spans(int input,int output) {
    std::vector<Span> result;
    result.reserve(output);
    for(int i=0;i<output;++i){
        const qint64 start=qint64(i)*input;
        const int first=int(start/output);
        if(input<=output){
            result.push_back({first,first});
            continue;
        }
        // Boundaries are in units of 1/output source pixels, so border
        // overlaps at noninteger scale ratios are exact.
        const qint64 end=start+input;
        const int last=int((end-1)/output);
        result.push_back({first,last,double(qint64(first+1)*output-start)/input,
            double(end-qint64(last)*output)/input,double(output)/input});
    }
    return result;
}
}

// The SER header and row pitch can both be unaligned. Copy into Qt-owned
// storage so the bitmap also survives closing the mapped video cache.
inline QImage packedRgbPreview(std::span<const uint8_t> packed,QSize size){
    if(size.isEmpty()||packed.empty()||packed.size()!=size_t(size.width())*size.height()*3)return {};
    QImage image(size,QImage::Format_RGB888);
    if(image.isNull())throw std::runtime_error("Cannot allocate preview");
    const auto bytes=size_t(size.width())*3;
    for(int y=0;y<size.height();++y)std::copy_n(packed.data()+bytes*y,bytes,image.scanLine(y));
    return image;
}

inline QImage previewPixels(const sms::Image& image,QSize size,PreviewStf stf={},
                            const std::atomic<bool>* cancelled=nullptr) {
    if(image.empty()||(image.c!=1&&image.c!=3)||!stf.valid())throw std::runtime_error("Invalid image or display STF");
    QImage bitmap(size,QImage::Format_RGB888);
    if(bitmap.isNull())throw std::runtime_error("Cannot allocate preview");
    if(size.width()==image.w&&size.height()==image.h&&stf.shadows==0&&stf.midtones==.5&&stf.highlights==1){
        // Movie and SER playback already supply the target raster. No
        // resampling, channel mixing or STF is needed for this common case.
        auto* data=bitmap.bits();
        const auto stride=bitmap.bytesPerLine();
        const auto asByte=[](float v){return v>0?uchar(v>=1?255:v*255.+.5):uchar(0);};
        #pragma omp parallel for if(image.w*image.h>200000)
        for(int y=0;y<image.h;++y){
            if(cancelled&&cancelled->load(std::memory_order_relaxed))continue;
            auto* out=data+y*stride;
            const auto* src=image.p.data()+size_t(y)*image.w*image.c;
            if(image.c==3){
                for(int x=0;x<image.w*3;++x)out[x]=asByte(src[x]);
            }else{
                for(int x=0;x<image.w;++x)out[x*3]=out[x*3+1]=out[x*3+2]=asByte(src[x]);
            }
        }
        if(cancelled&&cancelled->load(std::memory_order_relaxed))throw std::runtime_error("Preview cancelled");
        return bitmap;
    }
    const auto columns=preview_detail::spans(image.w,size.width());
    const auto rows=preview_detail::spans(image.h,size.height());
    const bool reduce=size.width()<image.w||size.height()<image.h;
    auto* pixels=bitmap.bits();
    const auto stride=bitmap.bytesPerLine();
    const int height=size.height(),width=size.width();
    const size_t work=reduce?std::max(image.w,width)*size_t(std::max(image.h,height)):size_t(width)*height;
    #pragma omp parallel for if(work>200000)
    for(int y=0;y<height;++y){
        if(cancelled&&cancelled->load(std::memory_order_relaxed))continue;
        auto* row=pixels+y*stride;
        const auto& vertical=rows[y];
        for(int x=0;x<width;++x){
            const auto& horizontal=columns[x];
            std::array<double,3> sample{};
            if(reduce){
                for(int sy=vertical.first;sy<=vertical.last;++sy){
                    const auto* pixel=image.p.data()+(size_t(sy)*image.w+horizontal.first)*image.c;
                    const double verticalWeight=vertical.weight(sy);
                    for(int sx=horizontal.first;sx<=horizontal.last;++sx,pixel+=image.c){
                        const double weight=verticalWeight*horizontal.weight(sx);
                        for(int ch=0;ch<image.c;++ch)sample[ch]+=weight*pixel[ch];
                    }
                }
            }else{
                for(int ch=0;ch<image.c;++ch)sample[ch]=image.at(horizontal.first,vertical.first,ch);
            }
            row[x*3]=stf.byte(sample[0]);
            row[x*3+1]=image.c==1?row[x*3]:stf.byte(sample[1]);
            row[x*3+2]=image.c==1?row[x*3]:stf.byte(sample[2]);
        }
    }
    if(cancelled&&cancelled->load(std::memory_order_relaxed))throw std::runtime_error("Preview cancelled");
    return bitmap;
}
