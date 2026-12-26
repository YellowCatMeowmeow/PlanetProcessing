#pragma once
#include "solar.hpp"
#include <QImage>
#include <QBitArray>
#include <QJsonObject>
#include <QMap>
#include <QPromise>
#include <QFutureWatcher>

class QProgressBar;
namespace SolarScan {
struct Sample {
    QSize size;
    QImage thumbnail;
    qint64 clock=0;
    QString timeSource;
    double gap=0;
    solar::Disk disk;
    double brightness=0,sharpness=0;
    solar::DiskTiles tiles{};
    solar::ShadowCells shadow;
    QStringList reasons;
    int original=0;
    bool meridianTransition=false;
};
struct Scan {
    enum Part { Index, Batch, Complete } part=Complete;
    QList<Sample> frames;
    QMap<int,QJsonObject> measures;
    QString problem,stamp;
    int offset=0,readers=1;
    bool cached=false,reportMatched=false;
};
using Priority=std::shared_ptr<std::atomic_int>;
QString flatReason(const QJsonObject&);
QString meridianNote(const QJsonObject&);
int suggestedReference(const Scan&,const QBitArray& excluded,int first,int last,bool requireDisk);
QProgressBar* scanProgress(QFutureWatcher<Scan>&,QWidget*);
void inspectFrames(QPromise<Scan>&,QString,Priority,QString report);
}
