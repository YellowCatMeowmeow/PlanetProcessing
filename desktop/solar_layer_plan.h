#pragma once
#include "layer_preset.h"
struct SolarLayerPlan {
    QMap<int,QVariantList> blocks;
    QStringList labels;
    QString problem;
    static SolarLayerPlan compile(const QVariantMap&);
    ProcessStep process(int stage)const;
};
const Tool& recipeTool();
