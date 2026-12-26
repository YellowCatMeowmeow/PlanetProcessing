#pragma once
#include "core.h"

namespace sms {
struct CaptureMetadata {
    fs::path sidecar;
    std::wstring target,camera,filter,start,end;
    std::optional<double> fps,exposureMs,gain,scale;
    int width=0,height=0;
    uint32_t frames=0;
    std::wstring application,captureFile;
};
CaptureMetadata readCaptureMetadata(const fs::path&);
std::string captureMetadataJson(const CaptureMetadata&);
}
