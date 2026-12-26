#pragma once
#include <QDateTime>

struct SolarCaptureTime {
    QDateTime utc;
    QString filename;
    QString basis;
    QString tooltip() const {return basis.isEmpty()?filename:filename+"\n"+basis;}
};

SolarCaptureTime solarReferenceTime(const QString& source,int reference,bool filenameIsUtc);
QString solarManualOverride(const QString& value);
QDateTime solarManualTime(const QString& value);
QString solarUtcString(const QDateTime& time);
