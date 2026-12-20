#include "solar_time.h"
#include "solar.hpp"
#include "core.h"
#include "observation.h"
#include <QFileInfo>
#include <QRegularExpression>
#include <QTimeZone>

namespace {
QDateTime recordedUtc(uint64_t ticks){
    if(!sms::validUtcTicks(ticks))return {};
    return QDateTime(QDate(1,1,1),QTime(0,0),QTimeZone::UTC).addMSecs(qint64(ticks/10000));
}
}

SolarCaptureTime solarReferenceTime(const QString& source,int reference,bool filenameIsUtc){
    if(source.isEmpty()||reference<1)return {};
    try{
        const QFileInfo info(source);
        if(info.suffix().compare("ser",Qt::CaseInsensitive)==0&&info.isFile()){
            // Read one timestamp directly, without decoding images or allocating
            // a sequence entry for every frame of a large recording.
            const sms::SerReader reader(source.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
            if(uint32_t(reference)>reader.info.frames)return {};
            const auto utc=recordedUtc(reader.timestamp(uint32_t(reference-1)));
            if(utc.isValid())return {utc,info.fileName(),QString("SER 第 %1 帧时间戳 · UTC").arg(reference)};
            if(reference==1&&sms::validUtcTicks(reader.info.utcTicks))
                return {recordedUtc(reader.info.utcTicks),info.fileName(),"SER 文件头 · 开始时间 UTC"};
            return {{},info.fileName()};
        }
        const auto files=solar::sequenceImagePaths(source.toStdWString());
        if(size_t(reference)>files.size())return {};
        const auto& path=files[size_t(reference-1)];
        const auto filename=QString::fromStdWString(path.filename().wstring());
        // Keep filename precedence for existing projects that deliberately
        // rename their stacks. Generated FITS often lack a time in the name.
        const auto stamp=solar::captureTime(path,0);
        if(!stamp){
            const auto observation=sms::readObservation(path);
            const auto utc=recordedUtc(observation.ticks);
            if(utc.isValid())return {utc,filename,"FITS 文件头 · "+QString::fromStdString(observation.basis)+" · UTC"};
            return {{},filename};
        }
        const auto clock=QDateTime::fromString(QString::fromStdString(*stamp),Qt::ISODate);
        // FireCapture uses YYYY-MM-DD-HHMM_t-U-… where t is tenths of a
        // minute. Restrict the single-letter marker to that timestamp format
        // so a U filter on a local-time image cannot change its timezone.
        static const QRegularExpression utcMarker(
            R"((?:(?:\d{2}-\d{2}-\d{2}|\d{4}_\d)(?:[ _-]?UTC|Z)|\d{4}-\d{2}-\d{2}-\d{4}_\d-U)(?=[ _.-]|$))",
            QRegularExpression::CaseInsensitiveOption);
        if(utcMarker.match(filename).hasMatch())return {clock,filename,"文件名已标注 UTC"};
        if(filenameIsUtc)return {clock,filename,"文件名 · 按 UTC 读取"};
        const auto zone=QTimeZone::systemTimeZone();
        return {QDateTime(clock.date(),clock.time(),zone).toUTC(),filename,"文件名 · 本机时区 "+QString::fromUtf8(zone.id())};
    }catch(const std::exception&){return {};}
}

QString solarManualOverride(const QString& value){
    const auto text=value.trimmed();
    return text.size()==10&&QDate::fromString(text,Qt::ISODate).isValid()?QString():text;
}

QDateTime solarManualTime(const QString& value){
    auto text=value.trimmed();
    if(text.size()<16)return {};
    if(text.endsWith(" UTC",Qt::CaseInsensitive))text.replace(text.size()-4,4,"Z");
    const auto time=QDateTime::fromString(text,Qt::ISODate);
    if(!time.isValid())return {};
    if(time.timeSpec()==Qt::LocalTime)return QDateTime(time.date(),time.time(),QTimeZone::UTC);
    return time.toUTC();
}

QString solarUtcString(const QDateTime& time){return time.toUTC().toString(Qt::ISODate);}
