#pragma once
#include "planet_disk.h"
#include "solar.hpp"
#include <functional>

solar::Image presetWavelets(const solar::Image&, const Params&);
struct WaveletPreset {
    struct Layer { double sigma, gain, denoise; };
    std::array<Layer,6> layers{};
    bool linked=false;
};
WaveletPreset readWaveletPreset(const Params&);
QVector<Params> registaxSettings(const QString& path);
sms::Image localMask(const sms::Image&,const Params&);
sms::Image localEnhancement(sms::Image, const Params&);
QJsonObject screenPlanetFrames(const QString& input,const QString& output,const Params&);
QJsonObject stabilizeLimb(const QString& input,const QString& output,const Params&);
QJsonObject alignImages(const QString& input,const QString& output,const Params&,bool limb);
QJsonObject processSequence(const QString& input,const QString& output,const Params&,const QString& operation);
QJsonObject writeProcessedSer(const sms::SerReader&,const QString& output,
                              const std::function<sms::Image(uint32_t)>& frameAt,const std::string& phase="逐帧处理与写入");

sms::Image transformSequenceFrame(sms::Image,const QString&,const Params&);
