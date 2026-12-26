#pragma once
#include <QtWidgets>
#include <functional>
class ToolIconRegistry;
class QualityReview;
class PreviewClient;
class ScriptPicture;
struct ProcessStep;

class StackScriptPanel final : public QWidget {
    Q_OBJECT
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
    void describeStack(const QString& path,const ProcessStep& step);
    bool isBayerDrizzle() const{return bayerDrizzle;}
    QVBoxLayout* sourcePreview=nullptr;
signals:
    void alignmentActivated();
    void bayerDrizzleChanged();
private:
    void startStackDescription();
    void setBayerDrizzle(bool active);
    QTabWidget* tabs;
    QLabel* stackMethod;
    QProcess* describeProcess;
    QTimer describeDelay;
    QStringList requestedDescription,runningDescription;
    bool bayerDrizzle=false;

    QString currentSource;
    QListWidget* stages;
    QFormLayout *source,*quality,*stack,*corrections;
};
