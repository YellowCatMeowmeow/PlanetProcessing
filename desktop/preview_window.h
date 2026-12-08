#pragma once
#include "catalog.h"
#include <QMdiSubWindow>
#include <QFutureWatcher>
#include <QImage>
#include <QJsonArray>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>
class ImageView;
class ContainerRun;
class PreviewClient;
class PreviewPlayback;
class QLabel;
class QStackedWidget;
class QCheckBox;
class QSlider;
class QPushButton;
class StatisticsPanel;
class QComboBox;
class ProgressPanel;
namespace sms { struct Image; }

class PreviewWindow final : public QMdiSubWindow {
public:
    explicit PreviewWindow(PreviewClient* service=nullptr);
    ~PreviewWindow() override;
    void request(const QString& path,const Tool* tool,const QVariantMap& params,QWidget* source,bool debounce,int sequenceFrame=-1);
    void requestSequenceFrame(const QString& path,int colorOverride,QWidget* source,int initialFrame=-1);
    void requestJob(const QString& path,const QVector<ProcessStep>& steps,QWidget* source,bool debounce,bool alignment=false);
    void requestAlignmentPoints(const QString& path,const ProcessStep& step,QWidget* source,
                                std::function<QString(const QVector<QRect>*)> save);
    bool followsAlignment(QWidget* source) const {return alignmentPreview&&follows(source);}
    bool follows(QWidget* source) const {return isVisible() && owner==source;}
    bool followsDocument() const {return isVisible() && documentPreview;}
    bool standaloneView() const {return isVisible() && ((rawStatic&&!containerPreview)||documentPreview||pointOwner);}
    void showStatistics();
    void setJointSteps(const QStringList& names,int selected);
    std::function<void(int,int)> moveStep;
    std::function<void(int)> removeStep;
    std::function<void()> dismissed;
    std::function<void(int)> sequenceFrameShown;
    std::function<QString(const QString&)> assetName;
    std::function<void(const QString&,QRect,QWidget*)> cropRequested;
    void editPoints(QWidget* source,const QVector<QRect>& boxes,std::function<void(QPoint,Qt::MouseButton)> picked);
    QSize imageSize() const;
    void setPointMarkers(QWidget* source,const QVector<QRect>& boxes);
protected:
    void closeEvent(QCloseEvent* event) override;
private:
    void requestPreview(const QString& path,const Tool* tool,const QVariantMap& params,QWidget* source,bool debounce,
                        int sequenceFrame,std::optional<int> sequenceColor);
    void startPending();
    void startJob();
    void clearJob();
    void presentJob(const Tool&,const QString& output,const QByteArray& reply);
    void selectJobOutput(int row);
    void presentText(const QString& text);
    void presentMedia(const QString& path,int frame,std::shared_ptr<QTemporaryDir> lease={},std::optional<int> sequenceColor={});
    void updateComparison();
    void rerender();
    void resetAlignment();
    void queueAlignmentScan();
    void scanAlignmentPoints();
    void showAlignmentMarkers();
    void bindAlignmentEditing();
    int alignmentPointAt(QPoint position) const;
    void saveAlignmentEdit(const QVector<QRect>& before);
    void presentAlignmentReference(const QString& path,const QJsonObject& metadata);
    QTemporaryDir directory;
    PreviewClient* service=nullptr;
    QString serviceRequestId,serviceBeforeId;
    QString servicePath;
    int serviceFrame=0;
    quint64 serviceStamp=0;
    QJsonArray serviceSteps;
    QString originalRenderKey;
    QCheckBox* roiOnly=nullptr;
    QCheckBox* stfToggle=nullptr;
    QWidget* stfBar=nullptr;
    QSlider *stfShadows=nullptr,*stfMidtones=nullptr,*stfHighlights=nullptr;
    QLabel* stfReadout=nullptr;
    bool stfAutomatic=false;
    void cancelService();
    QString currentRenderKey() const;
    void applyStfToRequest(QJsonObject& req) const;
    void acceptAutoStf(const QJsonObject&);
    void updateRoiControls();
    std::shared_ptr<QTemporaryDir> jobDirectory;
    std::unique_ptr<ContainerRun> jobRunner;
    ProgressPanel* jobProgress;
    std::unique_ptr<PreviewPlayback> playback;
    QVector<ProcessStep> jobSteps;
    QString jobCaption,jobSampling;
    bool jobPublished=false;
    QProcess process;
    QTimer delay;
    QPointer<QWidget> owner;
    QStringList arguments;
    QByteArray pipeline;
    quint64 requested=0,running=0;
    bool pending=false;
    ImageView* view;
    QLabel* message;
    QLabel* caption;
    QStackedWidget* pages;
    QWidget* jointControls;
    QComboBox* jointSteps;
    QWidget* outputControls;
    QComboBox* previewOutputs;
    QString jobResultName;
    QCheckBox* compare;
    QSlider* divider;
    QImage original;
    QString originalKey;
    bool comparable=false;
    bool rawStatic=false;
    bool documentPreview=false;
    bool containerPreview=false;
    QPushButton* cropSelection;
    QCheckBox* stats;
    StatisticsPanel* statistics;
    QRect statsRegion;
    QString regionContext;
    QMetaObject::Connection pointOwner;
    void clearPoints();

    struct AlignmentScan {
        QString path,pointsFile,error;
        std::shared_ptr<const sms::Image> reference;
        QImage raster;
        QVector<QRect> boxes;
    };
    bool alignmentPreview=false,alignmentPending=false,alignmentBusy=false;
    QString alignmentPath;
    QVariantMap alignmentSettings,alignmentParameters;
    std::shared_ptr<const sms::Image> alignmentReference;
    QVector<QRect> alignmentBoxes;
    QVector<QRect> alignmentBeforeDrag;
    QVector<int> alignmentDragged;
    QPoint alignmentDragStart;
    std::function<QString(const QVector<QRect>*)> saveAlignment;
    QTimer alignmentRefresh;
    QFutureWatcher<AlignmentScan> alignmentScan;
    QMetaObject::Connection alignmentOwner;
    QWidget* alignmentControls;
    QLabel* alignmentCount;
    QLabel* alignmentHint;
    QCheckBox* alignmentOutlines;
    QPushButton* alignmentReset;
};
