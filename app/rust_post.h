#pragma once

#ifdef PP_RUST_SHARPEN
#include "core.h"
#include "pp_ffi.h"
#include "preview_service.h"
#include <iostream>

namespace pp::rust {
inline PpImageBuffers pixels(sms::Image& image){
    return {image.p.data(),image.p.data(),image.p.size(),
        uint32_t(image.w),uint32_t(image.h),uint32_t(image.c)};
}

inline void checked(PpStatus status,const char* message){
    if(status!=PP_OK)throw std::runtime_error(message);
    checkPreviewCancellation();
}

inline sms::Image spatial(sms::Image image,const PpSpatial& filter){
    checkPreviewCancellation();
    const auto io=pixels(image);
    PpComputeResult backend{};
    checked(pp_spatial_filter(&io,&filter,&backend),"空间滤波参数或图像无效");
    if(qEnvironmentVariable("PP_COMPUTE_LOG")=="1"){
        std::clog<<"pp_image spatial backend=";
        if(backend.backend==PP_COMPUTE_GPU)std::clog<<"GPU adapter "<<backend.adapter_index;
        else std::clog<<"CPU";
        std::clog<<'\n';
    }
    return image;
}

inline sms::Image stretch(sms::Image image,const PpStretch& parameters){
    const auto io=pixels(image);
    checked(pp_stretch(&io,&parameters),"亮度拉伸参数无效");
    return image;
}
}
#endif
