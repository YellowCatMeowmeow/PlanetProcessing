#pragma once
#include "catalog.h"
#include <QHash>
#include <QPointer>
#include <QWidget>
#include <functional>

class DropList;
class QListWidgetItem;
class QMimeData;
class QMdiSubWindow;
class ToolIconRegistry;

class ScriptEffectList final : public QWidget {
    Q_OBJECT
public:
    explicit ScriptEffectList(QWidget* parent,ToolIconRegistry* icons,bool solarDetail=false);
    QVariantList steps() const;
    void setSteps(const QVariantList& recipe);
    std::function<QVector<ProcessStep>(const QMimeData*)> droppedSteps;
    std::function<QMdiSubWindow*(const ProcessStep&,std::function<void(QVariantMap)>)> editStep;
signals:
    void changed();
    void stepsAdded();
protected:
    bool eventFilter(QObject*,QEvent*) override;
private:
    void append(const QVector<ProcessStep>& steps);
    void addRow(const ProcessStep& step,const QVariantMap& entry={});
    void openEditor(QListWidgetItem* item);
    ToolIconRegistry* registry;
    DropList* rows;
    QString title;
    QHash<QString,QPointer<QMdiSubWindow>> editors;
};
