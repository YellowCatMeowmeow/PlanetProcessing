#pragma once
#include <QVariantMap>
#include <functional>
class QWidget;
void reviewPlanetFits(QWidget*,QString path,int index,std::function<void(QString)> apply);
