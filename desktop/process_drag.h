#pragma once
#include "catalog.h"
#include <QMimeData>
#include <QToolButton>
#include <QPointer>
#include <functional>
class QMdiSubWindow;
QVector<ProcessStep> resolveRecipeKernels(QVector<ProcessStep>);
// Resolve a native MIME wrapper only while its originating drag is active.
class ApplyDrop : public QMimeData {
public:
    explicit ApplyDrop(QWidget* handle);
    static const ApplyDrop* from(const QMimeData* mime);
    bool availableIn(const QWidget* workspace) const;
    QPointer<QWidget> handle;
};

class ParameterDrop final : public ApplyDrop {
public:
    ParameterDrop(QWidget* handle,QStringList tools,QVariantMap values,QString input={});
    QStringList tools;
    QVariantMap values;
    QString input;
    QVector<ProcessStep> steps;
    std::function<void(QMdiSubWindow*)> runOnAsset;
};

class ProcessDrop final : public ApplyDrop {
public:
    ProcessDrop(const Tool& tool,QWidget* handle,const QVariantMap& values,bool copy);
    ProcessDrop(QVector<ProcessStep> steps,QWidget* handle,bool copy);
    static const ProcessDrop* from(const QMimeData* mime);
    const Tool& tool;
    QVariantMap values;
    bool copy;
    QVector<ProcessStep> steps;
    std::function<void(QMdiSubWindow*,const QVariantMap&,bool)> run;
};

class ImageBatchDrop final : public ApplyDrop {
public:
    using ApplyDrop::ApplyDrop;
    std::function<bool(const QVector<ProcessStep>&,bool copy,bool submit)> apply;
};

class ProcessHandle final : public QToolButton {
public:
    explicit ProcessHandle(QWidget* parent);
    std::function<ApplyDrop*()> snapshot;
protected:
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
private:
    QPoint press;
};
