#pragma once
#include "planet_disk.h"

bool usesRustSharpening(const QString& operation);
sms::Image rustSharpen(sms::Image, const QString& operation, const Params&, const sms::Observation&);
