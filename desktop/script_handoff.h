#pragma once
#include "catalog.h"

struct StageSettings {
    int index=-1;
    QVariantMap changes;
};

// Accept only standalone processes with a corresponding fixed script stage.
// Steps with arbitrary image effects are handled by ScriptEffectList instead.
StageSettings stageSettings(const Tool& script,const ProcessStep& source);
