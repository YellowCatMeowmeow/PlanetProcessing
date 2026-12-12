#pragma once
#include "solar_scan.h"
#include <QVariantMap>
class QWidget;
QVariantMap solarRegions(QWidget* owner,const SolarScan::Sample& reference,const QVariantMap& p);
QList<QPointF> trackRegion(const QList<SolarScan::Sample>& frames,int ref,QString area);
