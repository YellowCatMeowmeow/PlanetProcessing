#pragma once
#include "catalog.h"
#include "appearance.h"
#include "result_cache.h"
#include <QMainWindow>
#include <QPointer>
#include <QSettings>
#include "processing_session.h"
#include <memory>
struct ImageStepForm;
#include <functional>
class QMdiArea;
class QMdiSubWindow;
class QTreeWidget;
class QPlainTextEdit;
class QProcess;
class QCloseEvent;
class Shortcut;
class DocumentManager;
class LayoutController;
class ToolIconRegistry;
class PreviewClient;
class PreviewWindow;
class ImageTrayDock;
class LayersDock;
class HistoryDock;
class HistogramInspectorDock;
class QMimeData;
class QAction;
class QToolBar;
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
    explicit Workspace(const QString& settingsPath,ProcessingSession* external=nullptr);
    explicit Workspace(ProcessingSession& storage):Workspace(storage.settingsPath,&storage){}
    QJsonObject calibrationFor(const QString&) const;
    void useCalibrationProduct(const QString&);
    QMdiSubWindow* openFinishing(const QString& target={},const QVariantMap& preset={},const Tool* select=nullptr);
    QMdiSubWindow* openLibraryTool(const Tool&,const QString& target={});
    ~Workspace() override;
    void openLunarMosaic(QStringList paths);
    void openAsset(const QString& path,bool recordRecent=true,bool asCopy=false);
    QMdiSubWindow* openAnimation(const QString& path);
    LayoutController* workbench() const{return panes;}
    QList<QMdiSubWindow*> workspaceWindows() const;
    QMdiSubWindow* openTool(const Tool&,const QVariantMap& preset={},const QString& target={},
                            std::function<void(QVariantMap)> edited={},ImageStepForm* stepForm=nullptr);
    void smoke(const QString& directory);
    void pin(const Tool&,const QVariantMap&,const QString& label,QPoint position={});
    void savePins();
    bool saveWorkspace(const QString& path,QString& error,int* temporaryCount=nullptr);
    bool loadWorkspace(const QString& path,QString& message,bool withLayout=true);
    QString selectedAsset() const;
    QStringList assets() const;
    QString assetName(const QString& path) const;
    QString resultsDir;
    QMdiSubWindow* currentDocument() const;
    void stashDocument(QMdiSubWindow*);
    void activatePane(QString id){showPanel(id);}
    std::function<void(QStringList)> importLayers;
    std::function<QString(QMdiSubWindow*)> visibleSource;
    std::function<void(QMdiSubWindow*,QVariantMap)> applyRecipe;
    friend class ImageTrayDock;
    friend class HistoryDock;
    friend class HistogramInspectorDock;
    friend class LayersDock;
signals:
    void assetSelectionChanged(const QStringList& openPaths,const QString& current);
    void programHistoryChanged();
    void documentPixelsChanged();
    void probeChanged(QMdiSubWindow*,QPoint);
protected:
    void closeEvent(QCloseEvent*) override;
private:
    ImageTrayDock* tray=nullptr;
    LayersDock* layersPanel=nullptr;
    QMdiArea* area;
    QMdiArea* createDesk();
    QMdiArea* currentDesk() const;
    DocumentManager* documents;
    LayoutController* panes=nullptr;
    QString pendingPane,pendingDocument;
    bool restoringProject=false;
    void activateDocument(QMdiSubWindow*);
    void documentSelected(QMdiSubWindow*);
    void showPanel(QString);
    friend class LayoutController;
    QMdiSubWindow* addWorkspaceWindow(QWidget*,Qt::WindowFlags extraFlags={});
    QMdiSubWindow* openSubWindow(QWidget*,const QString& title,QSize size);
    static void revealWindow(QMdiSubWindow*);
    QTreeWidget* library;
    QPlainTextEdit* log;
    QSettings settings;
    QList<Shortcut*> shortcuts;
    QPointer<QMdiSubWindow> lastAsset;
    void syncAssets();
    QAction *undoImage,*redoImage,*renameImage;
    QMenu* historyMenu;
    void setupToolbar(QToolBar*,QMenu*,const QList<QAction*>&);
    void updateHistoryActions();
    void showRevision(QMdiSubWindow*,int index);
    void renameAsset(QMdiSubWindow*);
    std::unique_ptr<ProcessingSession> ownedSession;
    ProcessingSession& session;
    QString defaultSolarCacheRoot() const;
    QHash<QString,QString> exportedCopies;
    void exportImagePath(const QString& source);
    void openStackingWorkspace(const QString& target={});
    PreviewClient* previewClient=nullptr;
    QPointer<PreviewWindow> preview;
    bool syncingLinkedViews=false;
    void syncLinkedViews(QMdiSubWindow* source,const QVariantMap& state);
    void showFitsHeader(const QString& path,int frame=0);
    struct PreviewStep {QPointer<QPushButton> toggle;QPointer<AssetInput> input;const Tool* tool;QVariantMap params;};
    QVector<PreviewStep> previewSteps;
    void refreshJointPreview(bool open=false,int row=-1);
    void leaveJointPreview();
    void bindPreviewButton(QPushButton*,const Tool&,AssetInput*,std::function<QVariantMap()>);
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
    void compareStackResults(const QString& left,const QString& right,const QVariantMap& recipe={});
    void segmentTable(const QString& path);
    void openSegmentContainer(const QStringList& files);
    void showMeasurementTable(const QString& path);
    void locateByUtc(QMdiSubWindow* document);
    void editSamplePoints(const QString& source,int size,FileParameter* destination,bool background,
                          ParameterControl* edgePoints=nullptr);
    QString storeAlignmentPoints(FileParameter* destination,const QVector<QRect>* boxes);
    void measureDisk(QWidget* pane,AssetInput* input,QLabel* state,const QString& prefix={});
    void note(const QString&);
    void loadPins();
    void applyShortcut(const QString& id,QMdiSubWindow* target,bool execute);
    void arrangeDesktopIcons();
    QStringList recentItems(const QString& key) const;
    void rememberRecent(const QString& key,const QString& value);
    void addRecentMenu(QMenu* parent,const QString& title,const QString& key);
    void setupProgramLibrary();
    QVariantList pinStates(bool portable=false) const;
    ToolIconRegistry* icons=nullptr;
    AppearanceManager* appearance=nullptr;
    void updateAppearance();
    QSize shortcutSize() const;
    QPoint limitShortcut(QPoint,QMdiArea* desk=nullptr) const;
    Shortcut* addShortcut(const Tool&,const QVariantMap&,const QString&,QPoint,QString id={},const QVariantMap& icon={});
    void bindToolIcon(QMdiSubWindow*,const Tool&);
    QAction* nightThemeAction=nullptr;
    QAction* customThemeAction=nullptr;
    void importPins(const QVariantList& pins);
    void exportImage();
    void saveWorkspaceDialog(bool saveAs);
    void rememberWorkspace(const QString& path);
    ResultCacheReferences resultCacheReferences() const;
    void setTheme(WorkspaceTheme theme);
    QString currentWorkspacePath;
    QAction *darkThemeAction=nullptr,*lightThemeAction=nullptr;
    friend class Shortcut;
    friend class ContainerPanel;
    friend class ImageContainer;
    friend class ProgramContainer;
};
