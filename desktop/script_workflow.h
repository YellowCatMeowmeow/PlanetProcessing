#pragma once
#include "catalog.h"

struct WorkflowStage {
    ProcessStep process;
    // Forward a report as a parameter while retaining the source media.
    QString forwardReport;
};
QVector<WorkflowStage> workflowStages(const ProcessStep& step);
QVector<ProcessStep> solarPreviewStages(const ProcessStep& step);
inline constexpr int solarAnimationSampleFrames=24;
QVector<ProcessStep> solarAnimationStages(ProcessStep step,bool full);
QVariantMap solarScreenParameters(const QVariantMap& values);
bool isSolarDetailTool(const Tool& tool);
bool validSolarDetailRecipe(const QVariant& recipe);
bool hasScriptPostSteps(const Tool& tool);
QVariantList scriptPostEffects(const QVariant& recipe);
inline constexpr auto scriptPostFile="post-steps.json";
QVariantMap solarScriptParameters(QVariantMap values);
QVariantMap scriptAnalysisParameters(const QVariantMap& params);
