#include "solar_time.h"
#include "solar.hpp"
#include <QRegularExpression>
#include <QTimeZone>

SolarCaptureTime solarReferenceTime(const QString& source,int reference,bool filenameIsUtc){
    if(source.isEmpty()||reference<1)return {};
    try{
        const auto files=solar::sequenceImagePaths(source.toStdWString());
        if(size_t(reference)>files.size())return {};
        const auto& path=files[size_t(reference-1)];
        const auto filename=QString::fromStdWString(path.filename().wstring());
        const auto stamp=solar::captureTime(path,0);
        if(!stamp)return {{},filename};
        const auto clock=QDateTime::fromString(QString::fromStdString(*stamp),Qt::ISODate);
        static const QRegularExpression utcMarker(
            R"((?:\d{2}-\d{2}-\d{2}|\d{4}_\d)(?:[ _-]?UTC|Z)(?=[ _.-]|$))",QRegularExpression::CaseInsensitiveOption);
        if(filenameIsUtc||utcMarker.match(filename).hasMatch())return {clock,filename};
        return {QDateTime(clock.date(),clock.time(),QTimeZone::systemTimeZone()).toUTC(),filename};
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
