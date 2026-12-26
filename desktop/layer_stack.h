#pragma once
#include "catalog.h"
#include <QSize>
class AssetWindow;

namespace Layers {
QString unique();
bool compatible(const Tool&);
QVariantMap adjustment(const Tool&,const QVariantMap&);
QVariantList stack(AssetWindow*);
QVariantList executableList(QVariantList);
QVariantMap manifest(AssetWindow*,QVariantList);
void install(AssetWindow*,QVariantList,QString active);
void change(AssetWindow*,QVariantList,QString active,QString title,bool continuous=false);
QString materialize(AssetWindow*,QString folder,QString& error,QVariantList layers={});
void addPixels(AssetWindow*,QStringList files,QString replace={});
int index(const QVariantList&,QString id);
}
