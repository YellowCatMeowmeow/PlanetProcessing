#pragma once
#include <QStringList>
#include <QStringView>
#include <QVector>
#include <QVariantMap>

inline constexpr QStringView experimentalProgramSuffix = u"（实验）";

enum class Input { Image, Sequence, Folder };
enum class Engine { Image, Stack, Solar, Script };
struct Field {
    QString key, label;
    QVariant initial;
    double minimum = 0, maximum = 0;
    int decimals = 0;
    QStringList choices;
    bool file = false;
    QString fileFilter;
    bool required=false;
    bool switchFlag=false;
    QStringList choiceLabels;
    bool multiple=false;
    QString selectionSeparator=",";
    bool sequenceFile=false;
    bool advanced=false;
};
struct Tool {
    QString id, name, group, mark;
    Input input;
    Engine engine;
    QString command;
    QVector<Field> fields;
    QString originalModule;
    bool experimental=false;
};
struct ProcessStep {
    const Tool* tool;
    QVariantMap values;
    bool copy=true;
};
QVariantList storeSteps(const QVector<ProcessStep>&);
QVector<ProcessStep> restoreSteps(const QVariantList&);
QVector<ProcessStep> activeSteps(const QVariantList&);
const QVector<Tool>& catalog();
const QVector<Tool>& containerTools();
const QVector<Tool>& scriptTools();
const Tool& ephemerisTool();
const Tool& ephemerisTableTool();
const QVector<Tool>& observingTools();
QString observationBody(const QString& text);
const Tool* findTool(const QString&);
const Tool* restoreTool(const QString& id,QVariantMap& params,const QString& input={});
bool hasImageCanvas(const Tool&);
bool isImageEditorTool(const Tool&);
QVariant fieldValue(const Field&,const QVariantMap&);
bool hasMultipleChannelOutputs(const Tool&,const QVariantMap&);
struct ToolModes {QString title, group;QStringList ids;};
const ToolModes* modesFor(const QString& id);
QStringList stackModeArguments(const Tool&,const QString&,const QString&,QVariantMap);
QStringList argumentsFor(const Tool&,const QString& input,const QString& output,const QVariantMap&);
inline constexpr auto solarFrameExclusionFile="excluded-frames.txt";
QByteArray solarFrameExclusionRecord(const QVariantMap& params,const QString& input);
QString outputPath(const Tool&,const QString& dir,const QString& input={},const QVariantMap& params={},bool copy=true);
bool acceptsStillAndSequence(const Tool&);
QString engineName(Engine);
bool accepts(const Tool&,const QString& path);
bool isImage(const QString& path);
bool isSequence(const QString& path);
bool acceptsFile(const Field&,const QString& path);
QString mediaFileFilter();
