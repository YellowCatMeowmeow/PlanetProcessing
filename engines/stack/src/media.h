#pragma once
#include "core.h"
#include <array>

namespace sms {
std::array<uint8_t,178> serHeader(const SerInfo&);

struct DecodedVideo {
    fs::path directory;
    std::unique_ptr<SerReader> reader;
    double fps=0;
    ~DecodedVideo();
};
SerInfo inspectVideoFormat(const fs::path&,std::atomic<bool>* cancel,bool grayAviPalette);
std::unique_ptr<DecodedVideo> decodeVideo(const fs::path&,std::atomic<bool>* cancel,bool grayAviPalette,bool displayOnly);
void openWithApplication(const fs::path& executable,const fs::path& image);
uint32_t launchDeTeCt(const fs::path& executable,const fs::path& recording);
}
