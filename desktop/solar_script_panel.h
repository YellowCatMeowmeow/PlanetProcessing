#pragma once
#include "catalog.h"
#include <QWidget>
#include <array>
#include <functional>

class QFormLayout;
class QComboBox;
class ScriptEffectList;
class QLabel;
class QListWidget;
class QMimeData;
class QMdiSubWindow;
class QPushButton;
class QSpinBox;
class QToolButton;
class ToolIconRegistry;

class SolarScriptPanel final : public QWidget {
    Q_OBJECT
public:
    explicit SolarScriptPanel(QWidget* parent,ToolIconRegistry* icons);
    QVariantMap haDefaults;
    void reportProblem(const QString&);
    QFormLayout* section(const QString& key) const;
    void synchronize(const Tool&,const QVariantMap& settings);
    QVariantList detailSteps() const;
    void setDetailSteps(const QVariantList&);
    std::function<void(const QVariantMap&)> loadPreset;
    std::function<QVector<ProcessStep>(const QMimeData*)> droppedSteps;
    std::function<QMdiSubWindow*(const ProcessStep&,std::function<void(QVariantMap)>)> editStep;
    QPushButton *previewFrame,*previewAnimation,*screenOnly;
    QComboBox* animationRange;
    QSpinBox* reference;
    QToolButton* advancedCloud;
signals:
    void detailsChanged();
    void pageChanged(int page);
private:
    ToolIconRegistry* icons;
    QListWidget* steps;
    ScriptEffectList* details;
    QLabel* summary;
    std::array<QFormLayout*,8> forms{};
};
