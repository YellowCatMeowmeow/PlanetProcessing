#pragma once
#include "catalog.h"
#include "script_workflow.h"
#include "job_progress.h"
#include <QProcess>
#include <QPointer>
#include <QMdiSubWindow>
#include <functional>

QString parameterProblem(const Tool& tool,const QVariantMap& params);
QString prepareJob(const Tool& tool,const QString& input,const QVariantMap& params,bool copy,
                   const QString& root,QString& job,QString& output);
QStringList productPaths(const Tool& tool,const QString& output,const QByteArray& reply);
QStringList exportedSegments(const QString& output,const QByteArray& reply);

// The group identifies the capture, and the version the settings used on it.
struct ChannelIdentity {
    QString group, version, letter, label;
};
ChannelIdentity channelIdentity(const QString& path);

struct ImageExportSource {
    QString originalPath, baseName;
};
ImageExportSource imageExportSource(const QString& path);

struct JobTarget {
    QString path;
    QPointer<QMdiSubWindow> window;
};

// A container publishes each target only after its last step succeeds.
class ContainerRun final : public QObject {
public:
    explicit ContainerRun(QWidget* parent);
    ~ContainerRun() override;
    bool busy() const {return !targets.isEmpty();}
    void start(QVector<JobTarget> inputs,QVector<ProcessStep> recipe,bool makeCopy,const QString& root,
               int referenceSampleLimit=-1);
    void cancel();
    void setProgressPanel(ProgressPanel* panel){display=panel;}
    std::function<void(const QString&)> progress;
    std::function<void(const JobTarget&,const Tool&,const QString&,const QByteArray&,bool)> publish;
    std::function<void(int,int,bool)> finished;
private:
    void nextStep(const QVariantMap& forwarded={});
    void continueBranches();
    void nextTarget(const QString& failure);
    void finish(bool stopped);
    QVector<JobTarget> targets;
    QVector<WorkflowStage> steps;
    struct Branch {QString path;int step;QVariantMap forwarded;QString channelSource;};
    struct Product {QString output;QByteArray reply;};
    QList<Branch> pending;
    QVector<Product> products;
    QString directory,input,output,jobDirectory,channelSource,analysisKey;
    int targetIndex=0,stepIndex=0,errors=0;
    int referenceSamples=-1;
    bool copy=true,cancelled=false;
    ProgressStream progressStream;
    QPointer<ProgressPanel> display;
    void readProgress(bool end=false);
    QProcess process;
};
