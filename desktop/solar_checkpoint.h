#pragma once
#include <QJsonArray>
#include <QString>
#include <QVariantMap>
#include <optional>

struct SolarCheckpoint {
    QString folder,source,sourceStamp,seed,seedLabel;
    QVariantMap parameters;
    bool createCopy=true,finished=false;
    QJsonArray plan,completed;

    bool save() const;
    int reusablePrefix(const QJsonArray& current,QString& input)const;
};

std::optional<SolarCheckpoint> latestSolarCheckpoint(const QString& root,const QString& source,const QString& requested={});
QString solarSequenceStamp(const QString& path);
bool solarCacheChild(const QString& parent,const QString& path);
