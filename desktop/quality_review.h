#pragma once
#include <QSet>
#include <QWidget>
#include <QVariantMap>
#include <functional>
#include <memory>

struct QualityRanking;
class QualityPlot;
class QualityFrameTable;
class QComboBox;
class QLabel;
class QSlider;
class QSpinBox;
class QTimer;
class QPushButton;
class QTableView;
class QTabWidget;
class ParameterControl;

class QualityReview final : public QWidget {
public:
    explicit QualityReview(const QVariantMap& preset,QWidget* parent=nullptr,bool inStackWorkspace=false);
    void load(const QString& path);
    void clear();
    QString source() const;
    bool matchesSource(const QString& path) const;
    QVariantMap exportParameters() const;
    void setExportParameters(const QVariantMap& params);
    void setStackRetention(double percent,int count,bool local);
    void showQualityCurve();
    void setAnalysisStatus(const QString& message);
    void selectSourceFrame(int frame);
    void setExcludedFrames(const QVariantList& frames);
    QVariantList excludedFrames() const;
    std::function<void(const QualityRanking&,int)> preview;
    std::function<void(const QString&,const QualityRanking&)> ready;
    std::function<void()> exclusionsChanged;
private:
    int chronologicalPosition(int frame) const;
    void reviewPosition(int position);
    void syncPosition(int position);
    void updateStackCounts();
    void redraw();
    void previewFrame();
    std::shared_ptr<const QualityRanking> ranking;
    QString requestedPath;
    int loadVersion=0;
    QLabel* state;
    QualityPlot* plot;
    QWidget* controls;
    QComboBox* order;
    QSlider* slider;
    QSpinBox* number;
    ParameterControl *percent=nullptr,*count=nullptr;
    QTimer* delay;
    const bool stackWorkspace;
    QTableView* frames=nullptr;
    QualityFrameTable* frameTable=nullptr;
    QTabWidget* reviewTabs=nullptr;
    QPushButton *excludeFrame=nullptr,*restoreFrames=nullptr;
    QLabel* stackCounts=nullptr;
    QSet<int> excluded;
    int sourceFrame=-1,stackFixedCount=0;
    double stackPercent=30;
    bool localRetention=false;
};
