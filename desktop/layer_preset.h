#pragma once
#include "layer_stack.h"
namespace Presets {
QVariantMap create(QVariantList items,QSize size,QString name);
QString validate(QVariantMap preset);
QString save(QString file,QVariantMap preset);
QVariantMap load(QString file,QString& error);
QList<QVariantMap> examples();
}
