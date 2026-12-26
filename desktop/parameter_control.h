#pragma once
#include "catalog.h"
#include <QDateTime>
#include <QWidget>
#include <functional>

class ParameterControl final : public QWidget {
    Q_OBJECT
public:
    ParameterControl(const Field& field,const QVariant& initial,QWidget* parent,bool inlineCurve=false);
    QVariant value() const {return read();}
    void setValue(const QVariant& value) {write(value);}
    void setCurveSmooth(bool smooth) {if(curveSmooth)curveSmooth(smooth);}
    void setAutomaticUtc(const QDateTime& value,const QString& message,const QString& source={});
signals:
    void valueChanged();
private:
    std::function<QVariant()> read;
    std::function<void(const QVariant&)> write;
    std::function<void(bool)> curveSmooth;
    std::function<void(const QDateTime&,const QString&,const QString&)> automaticUtc;
};
