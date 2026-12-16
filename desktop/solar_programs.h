#pragma once
#include "catalog.h"

QVector<Tool> solarPrograms();
QVector<Field> solarScriptFields();
QVector<Field> animationOutputFields(QString prefix={});
int solarScriptPage(QStringView key);
