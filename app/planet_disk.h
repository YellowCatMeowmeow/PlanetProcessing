#pragma once
#include "core.h"
#include <QJsonObject>
#include <QMap>
#include <optional>
#include <span>

using Params=QMap<QString,QString>;
struct LimbProtection {
    double cx,cy,rx,ry,angle,inset,feather;
};
LimbProtection resolvePlanetLimb(const sms::Image&,const Params&,const sms::Observation&);
std::optional<LimbProtection> resolveDerotatedLimb(const QString&,int width,int height,double feather);
double number(const Params&,const QString& name,double initial,double low,double high);
sms::Image planetImage(sms::Image image,const QString& op,const Params&,sms::Observation&,QJsonObject* measurement);
sms::Image derotateStack(const QString& source,const Params&,QJsonObject& measurement,sms::Observation& outputTime);
QJsonObject derotateWindows(const QString& source,const QString& output,const Params&);
QJsonObject calibrateDerotation(const QString& source,const QString& output,const Params&);
QJsonObject derotateCombine(const QString& source,const QString& output,const Params&);
void protectPlanetLimb(const sms::Image& input,sms::Image& result,const Params&,const sms::Observation&);
void protectDerotatedLimb(const QString& source,int width,int height,double feather,
                         std::span<const float> original,std::span<float> sharpened);
QJsonObject planetAtlas(const QString& source,const QString& directory,const Params&);
