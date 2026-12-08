#pragma once
#include <QtWidgets>
#include <functional>

class QualityReview;
struct ProcessStep;

class StackScriptPanel final : public QWidget {
    Q_OBJECT
public:
    explicit StackScriptPanel(QWidget* parent);
    QFormLayout* section(const QString& key) const;
    void showFrameSelection();
    void showAlignmentSettings();
    bool isSelectingFrames() const;
    void describeStack(const QString& path,const ProcessStep& step);
    bool isBayerDrizzle() const{return bayerDrizzle;}
    std::function<void(const QVariantMap&)> loadPreset;
    QPushButton *analyze,*reviewAlignment,*tryStack;
    QualityReview* review;
signals:
    void frameSelectionChanged(bool active);
    void alignmentActivated();
    void bayerDrizzleChanged();
private:
    void startStackDescription();
    void setBayerDrizzle(bool active);
    QTabWidget* tabs;
    QFormLayout *source,*sourceDetails,*quality,*analysisDetails,*stack,*alignmentDetails,*corrections;
    QLabel* stackMethod;
    QProcess* describeProcess;
    QTimer describeDelay;
    QStringList requestedDescription,runningDescription;
    bool bayerDrizzle=false;
};
