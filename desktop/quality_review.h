#pragma once
#include <QWidget>
#include <QSet>
class QTableView;
class QTabWidget;
class QualityFrameTable;
#include <QVariantMap>
#include <functional>
#include <memory>

struct QualityRanking;
class QualityPlot;
class QComboBox;
class QLabel;
class QSlider;
class QSpinBox;
class QPushButton;
class QTimer;
class ParameterControl;

class QualityReview final : public QWidget {
public:
    explicit QualityReview(const QVariantMap& preset,QWidget* parent=nullptr,bool embedded=false);
    void clear();
    void setExcludedFrames(const QVariantList&);
    QVariantList excludedFrames() const;
    std::function<void()> exclusionsChanged;
    void setSelection(double percent,int count,bool global);
    std::function<void(int)> chooseLimit;
    std::function<void(int)> choosePercent;
    std::function<void(int)> frameChanged;
    void load(const QString& path);
    QString source() const;
    bool matchesSource(const QString& path) const;
    QVariantMap exportParameters() const;
    void setExportParameters(const QVariantMap& params);
    std::function<void(const QualityRanking&,int)> preview;
    std::function<void(const QString&,const QualityRanking&)> ready;
private:
    QSet<int> excluded;
    QTableView* frames=nullptr;
    QualityFrameTable* frameTable=nullptr;
    QTabWidget* reviewTabs=nullptr;
    QLabel* stackCounts=nullptr;
    QPushButton *excludeFrame=nullptr,*restoreFrames=nullptr;
    int keptAtRank(int rank) const;
    bool embedded=false,global=true;
    double ratio=30;
    int fixed=0;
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
    QPushButton *jumpCut=nullptr,*useRank=nullptr;
    ParameterControl *percent,*count;
    QTimer* delay;
};
