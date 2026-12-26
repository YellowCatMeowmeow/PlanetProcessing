#pragma once
#include "planet_disk.h"
#include <QJsonArray>

void beginSharpenTimings();
QJsonArray takeSharpenTimings();
bool usesRustSharpening(const QString& operation);
sms::Image rustSharpen(sms::Image, const QString& operation, const Params&, const sms::Observation&);
