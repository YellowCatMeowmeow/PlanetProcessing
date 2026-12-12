#pragma once
#include "solar.hpp"
#include <QWidget>

class QComboBox;
class QDoubleSpinBox;
class QPushButton;

class GradientMapControl final : public QWidget {
    Q_OBJECT
public:
    explicit GradientMapControl(QWidget* parent=nullptr);
    QString value() const;
    void setValue(const QString&);
signals:
    void valueChanged();
private:
    class Ramp;
    QString libraryPath;
    Ramp* ramp;
    QComboBox* presets;
    QDoubleSpinBox *position,*midpoint;
    QPushButton *color,*remove,*deletePreset;
    std::vector<solar::GradientStop> stops;
    int selected=0;
    void sync();
    void edited();
    void pickColor();
    void eraseStop();
    void moveStop(double);
    void moveMidpoint(int segment,double value);
    void loadLibrary(const QString& selectedName={});
};
