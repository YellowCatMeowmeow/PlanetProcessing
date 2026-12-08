#pragma once
#include "catalog.h"
#include "appearance.h"
#include "result_cache.h"
#include <QMainWindow>
#include <QPointer>
#include <QSettings>
#include <QTemporaryDir>
#include <functional>
class QMdiArea;
class QMdiSubWindow;
class QTreeWidget;
class QPlainTextEdit;
class QProcess;
class QDockWidget;
class QCloseEvent;
class QScreen;
class QShowEvent;
class QTabBar;
class Shortcut;
class PreviewClient;
class PreviewWindow;
class QMimeData;
class QAction;
class QMenu;
class QLineEdit;
class QLabel;
class QPushButton;
class AssetInput;
class FileParameter;
class ParameterControl;

class Workspace final : public QMainWindow {
    Q_OBJECT
public:
    explicit Workspace(const QString& settingsPath);
    void openAsset(const QString& path,bool recordRecent=true);
    QMdiSubWindow* openTool(const Tool&,const QVariantMap& preset={},const QString& target={},
                            std::function<void(QVariantMap)> edited={});
    void smoke(const QString& directory);
    void pin(const Tool&,const QVariantMap&,const QString& label,QPoint position={});
    void savePins();
    bool saveWorkspace(const QString& path,QString& error);
    bool loadWorkspace(const QString& path,QString& message);
    QString selectedAsset() const;
    QStringList assets() const;
    QString assetName(const QString& path) const;
    QString resultsDir;
signals:
    void assetSelectionChanged(const QStringList& openPaths,const QString& current);
    void programHistoryChanged();
    void interfaceSizeChanged();
protected:
    void closeEvent(QCloseEvent*) override;
    void showEvent(QShowEvent*) override;
    bool eventFilter(QObject*,QEvent*) override;
private:
    QMdiArea* area=nullptr;
    QTabBar* windowTabs=nullptr;
    QList<QPointer<QMdiSubWindow>> openWindowTabs;
    bool windowRefreshPending=false;
    QMdiSubWindow* addWorkspaceWindow(QWidget*,Qt::WindowFlags extraFlags={});
    QMdiSubWindow* openSubWindow(QWidget*,const QString& title,QSize size);
    static void revealWindow(QMdiSubWindow*);
    void scheduleWindowRefresh();
    void refreshWindowTabs();
    QTreeWidget* library;
    QPlainTextEdit* log;
    QSettings settings;
    QString bundledExamplePath;
    QList<Shortcut*> shortcuts;
    QPointer<QMdiSubWindow> lastAsset;
    void syncAssets();
    QAction *undoImage,*redoImage,*renameImage;
    QMenu* historyMenu;
    void updateHistoryActions();
    void showRevision(QMdiSubWindow*,int index);
    void renameAsset(QMdiSubWindow*);
    QTemporaryDir previews;
    PreviewClient* previewClient=nullptr;
    QPointer<PreviewWindow> preview;
    bool syncingLinkedViews=false;
    void syncLinkedViews(QMdiSubWindow* source,const QVariantMap& state);
    void showFitsHeader(const QString& path,int frame=0);
    struct PreviewStep {
        QPointer<QPushButton> toggle;
        QPointer<AssetInput> input;
        const Tool* tool;
        QVariantMap params;
        QPointer<PreviewWindow> embedded;
    };
    QVector<PreviewStep> previewSteps;
    void refreshJointPreview(bool open=false,int row=-1);
    void leaveJointPreview();
    PreviewWindow* jointPreview() const;
    void bindPreviewButton(QPushButton*,const Tool&,AssetInput*,std::function<QVariantMap()>,PreviewWindow* embedded=nullptr);
    void updatePreviewStep(QPushButton*,const QVariantMap&);
    bool preparePreview(QWidget* source,bool debounce);
    void showPreview(const QString& path,const Tool* tool,const QVariantMap& params,QWidget* source,bool debounce=false,int sequenceFrame=-1,
                     const QVector<ProcessStep>& recipe={});
    QMdiSubWindow* openContainer(const Tool&,const QVariantMap&,const QString& target);
    QVector<ProcessStep> droppedSteps(const QMimeData*,bool& copy) const;
    QMdiSubWindow* assetWindow(const QString& path) const;
    int frameForPreview(const QString& path) const;
    static QString targetProblem(const Tool&,const QString& path,QMdiSubWindow*);
    QHash<QString,QString> recordSources;
    QString recordProblem(const ProcessStep&,const QString& path) const;
    void pickFiles();
    void pickFolder();
    QMdiSubWindow* openEphemeris(const QVariantMap&,bool timeline=false);
    QMdiSubWindow* openObserving(const Tool&,const QVariantMap&,const QString& target);
    void solarTransitReview(const QString&);
    void addResult(const Tool&,const QString& output,const QByteArray& data,
                   QMdiSubWindow* target,const QString& input,bool copy,bool openAnalysis=true);
    void analysisPlot(const QString& path);
    void showStackResults(const QStringList& paths);
    void compareStackResults(const QString& left,const QString& right);
    void segmentTable(const QString& path);
    void openSegmentContainer(const QStringList& files);
    void showMeasurementTable(const QString& path);
    void locateByUtc(QMdiSubWindow* document);
    void editSamplePoints(const QString& source,int size,FileParameter* destination,bool background,
                          ParameterControl* edgePoints=nullptr);
    QString storeAlignmentPoints(FileParameter* destination,const QVector<QRect>* boxes);
    void measureDisk(QWidget* pane,AssetInput* input,QLabel* state,const QString& prefix={});
    void note(const QString&);
    void addShortcut(const Tool&,const QVariantMap&,const QString& label,QPoint position);
    void loadPins();
    void applyShortcut(const QString& id,QMdiSubWindow* target,bool execute);
    void arrangeDesktopIcons();
    QStringList recentItems(const QString& key) const;
    void rememberRecent(const QString& key,const QString& value);
    void addRecentMenu(QMenu* parent,const QString& title,const QString& key);
    QDockWidget* setupProgramLibrary();
    QVariantList pinStates() const;
    void importPins(const QVariantList& pins);
    void exportImage();
    void saveWorkspaceDialog(bool saveAs);
    void rememberWorkspace(const QString& path);
    ResultCacheReferences resultCacheReferences() const;
    void setTheme(WorkspaceTheme theme);
    void watchScreen(QScreen*);
    void updateInterfaceFont(QScreen*);
    qreal interfaceScale() const;
    int preferredFontPixels=0;
    int interfaceFontPixels=0;
    QMetaObject::Connection screenGeometryConnection;
    QString currentWorkspacePath;
    QAction *darkThemeAction=nullptr,*lightThemeAction=nullptr,*toggleThemeAction=nullptr;
    friend class Shortcut;
    friend class ContainerPanel;
    friend class ImageContainer;
    friend class ProgramContainer;
};
