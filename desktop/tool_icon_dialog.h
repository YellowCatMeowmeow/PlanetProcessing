#pragma once
#include <QVariantMap>
class QWidget;
class ToolIconRegistry;
struct Tool;

bool editToolIcon(QWidget* parent,ToolIconRegistry& registry,const Tool& tool,QVariantMap* instance=nullptr);
void manageToolIcons(QWidget* parent,ToolIconRegistry& registry);
