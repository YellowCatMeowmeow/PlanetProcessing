#pragma once
#include "observation.h"
#include "capture_metadata.h"
#include "core.h"
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <cmath>
#include <span>

inline sms::Observation derotationObservation(const QString& path,sms::Observation observation){
    if(observation.ticks)return observation;
    const QFileInfo image(path);
    static const QRegularExpression stackSuffix(R"(_lapl\d+_ap\d+(?:_.*)?$)",QRegularExpression::CaseInsensitiveOption);
    auto stem=image.completeBaseName();
    stem.remove(stackSuffix);
    auto dir=image.dir();
    for(int depth=0;depth<2;++depth,dir.cdUp()){
        const auto metadata=sms::readCaptureMetadata(dir.filePath(stem+".ser").toStdWString());
        if(metadata.sidecar.empty())continue;
        const auto first=sms::parseUtc(sms::utf8(metadata.start)),last=sms::parseUtc(sms::utf8(metadata.end));
        if(sms::validUtcTicks(first)&&sms::validUtcTicks(last)&&last>=first){
            if(observation.object.empty())observation.object=sms::utf8(metadata.target);
            return sms::spanObservation(observation,first,last,first+(last-first)/2,"capture midpoint");
        }
    }
    return observation;
}

inline uint64_t derotationReference(std::span<const uint64_t> ticks,std::span<const double> weights,const QString& explicitUtc){
    if(!explicitUtc.trimmed().isEmpty())return sms::parseUtc(explicitUtc.trimmed().toStdString());
    uint64_t origin=!ticks.empty()&&sms::validUtcTicks(ticks.front())?ticks.front():0;
    double offset=0,total=0;
    for(size_t i=0;i<ticks.size();++i){
        if(weights[i]<=0)continue;
        if(!sms::validUtcTicks(ticks[i]))return 0;
        if(!origin)origin=ticks[i];
        offset+=weights[i]*double(qint64(ticks[i])-qint64(origin));
        total+=weights[i];
    }
    return total>0?uint64_t(qint64(origin)+std::llround(offset/total)):0;
}
