#pragma once
#include "core.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>

struct PreviewStep {
    QString id,name;
    QMap<QString,QString> values;
};

struct PreviewState {
    sms::Image image;
    sms::Observation observation;
    QJsonObject drift;
};

using PreviewStepRunner=PreviewState(*)(PreviewState,const PreviewStep&,qsizetype,const QString&);
struct PreviewStf;
PreviewStf automaticPreviewStf(const sms::Image&);
void putPreviewStf(QJsonObject&,const PreviewStf&);

std::vector<PreviewStep> parsePreviewSteps(const QJsonArray&);
void servePreviews(PreviewStepRunner);
QJsonObject inspectImage(const QStringList& arguments);

// The worker runs image operations on one thread. Only its pipe reader sets
// the request's flag, so nested operations can share the same checkpoint.
inline thread_local std::atomic<bool>* previewCancelFlag=nullptr;

inline bool previewCancelled() {
    return previewCancelFlag&&previewCancelFlag->load(std::memory_order_relaxed);
}

inline void checkPreviewCancellation() {
    if(previewCancelled())throw std::runtime_error("Preview cancelled");
}
