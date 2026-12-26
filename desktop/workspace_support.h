#pragma once
#include <QCoreApplication>
#include <QDir>
#include <QIcon>
#include <QProcess>
#include <QWidget>
#include "catalog.h"

struct Tool;
QString drizzleSummary(const QString& result);
QString stackFramesSummary(const QString& result,bool globallyRanked=false);
inline const QString mimePin="application/x-planetprocessing-shortcut";
inline QStringView programBaseName(QStringView name){
    return name.endsWith(experimentalProgramSuffix)?name.chopped(experimentalProgramSuffix.size()):name;
}
inline QString executable(const QString& name){return QDir(QCoreApplication::applicationDirPath()).filePath(name+".exe");}

inline QProcess* worker(QWidget* owner) {
    auto* p=new QProcess(owner);
    QObject::connect(owner,&QObject::destroyed,p,[p]{
        if(p->state()!=QProcess::NotRunning){p->blockSignals(true);p->kill();p->waitForFinished(3000);}
    });
    return p;
}
