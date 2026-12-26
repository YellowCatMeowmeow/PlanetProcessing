#pragma once
#include <QStringList>
class Workspace;
class QWidget;
QWidget* makeRoiMatrix(Workspace& host,const QStringList& paths,const QStringList& names);
