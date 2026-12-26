#pragma once
#include <QVariantMap>
#include <functional>
class QWidget;
using ReviewApply=std::function<void(const QBitArray&,const QVariantMap&)>;
void openSolarReview(QWidget* parent,QString source,QVariantMap settings,ReviewApply apply);
