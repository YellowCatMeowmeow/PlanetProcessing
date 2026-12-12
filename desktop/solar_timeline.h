#pragma once
#include <QVariantMap>
#include <functional>
class SolarFrameList;
class QWidget;
void openSolarTimeline(QWidget* host,SolarFrameList* list,QString source,
                       std::function<QVariantMap()> values,std::function<void(QVariantMap)> change,
                       std::function<void(QVariantMap)> preview);
