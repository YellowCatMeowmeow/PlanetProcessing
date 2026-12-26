#pragma once
#include <QWidget>
#include <QVariantMap>
#include <array>
#include <functional>

class QFormLayout;
class QLabel;
class QListWidget;
class QPushButton;
class SequenceGeometry;
class ToolIconRegistry;
struct Tool;

class SequenceScriptPanel final : public QWidget {
public:
    SequenceScriptPanel(QWidget* parent,ToolIconRegistry* icons,const Tool& tool);
    QFormLayout* section(const QString& key) const;
    QFormLayout* effectsSection() const {return forms.back();}
    void synchronize(const QString& source,const QVariantMap& parameters);
    std::function<void(QVariantMap)> previewStage;
    std::function<void(const QVariantMap&)> setParameters;
private:
    int pageFor(const QString& key) const;
    void updatePage();
    QVariantMap previewParameters() const;
    const bool preprocess;
    std::array<QFormLayout*,5> forms{};
    std::array<QStringList,5> keys;
    QListWidget* steps;
    QPushButton* preview;
    QLabel* summary;
    SequenceGeometry* geometry=nullptr;
    QVariantMap settings;
};
