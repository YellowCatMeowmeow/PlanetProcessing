#pragma once
#include "catalog.h"
#include <functional>
class QWidget;
class Workspace;

QWidget* parameterCompare(QWidget* parent,Workspace& host,const Tool& tool,
                          std::function<QString()> source,std::function<QVariantMap()> read,
                          std::function<void(QVariantMap)> write);
