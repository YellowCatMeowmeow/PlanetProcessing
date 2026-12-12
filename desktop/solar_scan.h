#pragma once
#include "solar.hpp"
#include <QImage>
#include <QPromise>

namespace SolarScan {
struct Sample {
    QSize size;
    QImage thumbnail;
    qint64 clock=0;
    QString timeSource;
    double gap=0;
    solar::Disk disk;
    double brightness=0,sharpness=0;
    QStringList reasons;
    int original=0;
};
struct Scan {QList<Sample> frames;QString problem,stamp;};
void inspectFrames(QPromise<Scan>&,QString);
}
