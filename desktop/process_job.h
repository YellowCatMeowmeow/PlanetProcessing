#pragma once
#include "catalog.h"
#include "script_workflow.h"
#include "job_progress.h"
#include "solar_checkpoint.h"
#include <QProcess>
#include <QElapsedTimer>
#include <QPointer>
#include <QMdiSubWindow>
#include <QHash>
#include <memory>
#include <functional>

QVector<ProcessStep> recipeForImage(QVector<ProcessStep> steps,const QString& path);
QJsonObject imageProducingJob(const QString& path);
QString prepareSolarStages(QVector<WorkflowStage>& steps,const QString& input,bool stream,bool seeded);
QJsonArray solarPlanSignature(const QVector<WorkflowStage>& steps);
QString parameterProblem(const Tool& tool,const QVariantMap& params);
QString resolveSolarNorthTime(const Tool& tool,const QString& source,QVariantMap& params);
QString processingResultRoot(const Tool& tool,const QString& source,const QString& fallback);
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
    QString documentId=window?window->property("documentId").toString():QString();
    quint64 revision=window?window->property("revisionId").toULongLong():0;
    QString targetLayerId=window?window->property("targetLayerId").toString():QString();
    QMdiSubWindow* destination() const{
        return window&&!window->property("closingDocument").toBool()&&window->property("documentId")==documentId&&window->property("revisionId").toULongLong()==revision&&
               window->property("targetLayerId").toString()==targetLayerId?window.data():nullptr;
    }
};
class QLockFile;

// A container publishes each target only after its last step succeeds.
class ContainerRun final : public QObject {
public:
    explicit ContainerRun(QWidget* parent);
    ~ContainerRun() override;
    bool busy() const {return !targets.isEmpty();}
    void start(QVector<JobTarget> inputs,QVector<ProcessStep> recipe,bool makeCopy,const QString& root,
               int referenceSampleLimit=-1,bool preview=false,std::optional<SolarCheckpoint> resume={});
    void cancel();
    void setProgressPanel(ProgressPanel* panel){display=panel;}
    std::function<void(const QString&)> progress;
    std::function<bool(const QString&)> retainCache;
    std::function<void(const QString& source,const QString& report)> rankingReady;
    std::function<void(const QString& source,const QString& report,int pending)> solarReportSaved;
    QString cleanupNotice;
    std::function<void(const JobTarget&,const Tool&,const QString&,const QByteArray&,bool)> publish;
    std::function<void(int,int,bool)> finished;
private:
    void startTarget();
    QString startSolarCheckpoint();
    void closeSolarCheckpoint(bool success);
    void nextStep(const QVariantMap& forwarded={});
    void continueBranches();
    void nextTarget(const QString& failure);
    void finish(bool stopped);
    QVector<JobTarget> targets;
    QVector<ProcessStep> sourceRecipe;
    QVector<WorkflowStage> steps;
    std::optional<SolarCheckpoint> solarCheckpoint;
    std::unique_ptr<QLockFile> solarLock;
    QVariantMap solarParameters;
    struct Branch {QString path;int step;QVariantMap forwarded;QString channelSource;};
    struct Product {QString output;QByteArray reply;};
    QList<Branch> pending;
    QVector<Product> products;
    QString directory,input,output,jobDirectory,channelSource,analysisKey;
    int targetIndex=0,stepIndex=0,errors=0;
    int referenceSamples=-1;
    bool copy=true,cancelled=false,solarResults=false,solarScript=false;
    ProgressStream progressStream;
    QElapsedTimer stageTimer;
    QJsonArray stageTimings;
    QPointer<ProgressPanel> display;
    void readProgress(bool end=false);
    QProcess process;
};
