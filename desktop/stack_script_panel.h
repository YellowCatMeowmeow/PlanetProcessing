#pragma once
#include <QtWidgets>
#include <functional>
class ToolIconRegistry;
class QualityReview;
class PreviewClient;
class ScriptPicture;

class StackScriptPanel final : public QWidget {
public:
    explicit StackScriptPanel(QWidget* parent,ToolIconRegistry* icons,PreviewClient* client);
    QFormLayout* section(const QString& key) const;
    std::function<void(const QVariantMap&)> loadPreset;
    QPushButton* analyze;
    QualityReview* review;
    ScriptPicture* picture;
    QVBoxLayout *alignmentLayout,*effectsLayout;
    void showQuality();
    void setQualitySource(const QString& path);
    void setReport(const QString& path);
    void clearReport();
    void selectFrame(int index);
    QString report;
private:
    QString currentSource;
    QListWidget* stages;
    QFormLayout *source,*quality,*stack,*corrections;
};
