#pragma once
#include <QDateTime>

struct SolarCaptureTime {
    QDateTime utc;
    QString filename;
};

SolarCaptureTime solarReferenceTime(const QString& source,int reference,bool filenameIsUtc);
QString solarManualOverride(const QString& value);
QDateTime solarManualTime(const QString& value);
QString solarUtcString(const QDateTime& time);
