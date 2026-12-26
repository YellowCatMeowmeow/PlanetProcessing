#pragma once
#include "solar_checkpoint.h"
#include <utility>

// Returns the verified new folder and an empty diagnostic, or vice versa.
// The source checkpoint is never removed by this operation.
std::pair<QString,QString> copySolarCheckpoint(const SolarCheckpoint& checkpoint,const QString& root);
