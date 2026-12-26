#pragma once
#include "catalog.h"

void installConsolidatedTools(QVector<Tool>&);
QVector<Field> planetaryPreprocessFields();
bool isCompatibilityTool(const QString& id);
QString variantControl(const QString& id);
bool variantFieldVisible(const QString& id,const QString& key,const QString& mode);
bool saveRwvSettings(const QString& path,const QVariantMap& settings);
