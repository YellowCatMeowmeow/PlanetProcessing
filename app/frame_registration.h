#pragma once
#include "planet_disk.h"
struct ChannelFrame {sms::Image image;sms::Observation observation;};
using ChannelFrames=QMap<QString,ChannelFrame>;
ChannelFrame readChannelFrame(const Params&,const QString& key,const ChannelFrames* frames=nullptr);
sms::Image registerImage(sms::Image moving,const sms::Image& reference,const Params&,QJsonObject* record,
                         bool correctScale=false,const QString& channel={});
sms::Image combineRgb(sms::Image red,const Params&,sms::Observation&,QJsonObject* record,const ChannelFrames* frames=nullptr);
