#pragma once
#include "solar_checkpoint.h"
#include <functional>

class QWidget;
void chooseSolarCache(QWidget* parent,QString source,QVariantMap params,QString current,QString defaults,
                      std::function<void(QString)> save);
void showSolarEstimate(QWidget* parent,QString source,QVariantMap params,QString cache,
                       std::optional<SolarCheckpoint> checkpoint,std::function<void()> manage,
                       std::function<void()> transfer,std::function<void(bool)> start);
