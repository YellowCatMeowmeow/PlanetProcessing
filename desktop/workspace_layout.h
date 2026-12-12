#pragma once
#include "dock_layout.h"
#include "pane_registry.h"
#include <QWidget>
#include <QPointer>
class Workspace;
class QMenu;
class QTabWidget;
class QSplitter;
class QAction;
class DockCompassOverlay;
class SplitDockWorkspace;
class FloatingDockFrame;

class LayoutController final : public QObject {
    Q_OBJECT
public:
    explicit LayoutController(Workspace&,QMenu*);
    ~LayoutController() override;
    void attach(QMdiSubWindow*,QString id={});
    void activate(QString id);
    void selected(QMdiSubWindow*);
    QString current() const{return active;}
    QMdiArea* currentDesk() const;
    QMdiArea* desk(QString id) const;
    QString newDesk();
    bool commitMove(QString id,DockLayout::Drop drop);
    void cancelMove();
    QJsonObject snapshot(bool asTemplate=false) const;
    bool restore(QJsonObject layout,bool remember=true,bool geometry=true);
    bool save(const QString& name) const;
    void saveLast();
    void undo();
    void recover();
    bool locked() const{return state["locked"].toBool();}
    void setLocked(bool);
    void closePane(QString id);
    void showMenu(QString id,QPoint global);
    bool moving() const{return rendering;}
    void refreshDesks();
    void rememberFocus(QString id);
    void shutdown();
signals:
    void layoutChanged();
protected:
    bool eventFilter(QObject*,QEvent*) override;
private:
    Workspace& owner;
    mutable PaneRegistry registry;
    QJsonObject state,previous;
    QString active,activeDesk="workspace-desk",directory;
    bool rendering=false,leaving=false,project=false;
    QWidget* parking;
    QMap<QString,SplitDockWorkspace*> roots;
    QHash<QString,FloatingDockFrame*> frames;
    QList<QTabWidget*> groups;
    QAction *lockAction,*undoAction;
    struct Gesture {
        QString id;
        QPointer<QWidget> source,focus;
        QPoint start,offset,last;
        bool dragging=false;
        DockLayout::Drop drop;
        QPointer<DockCompassOverlay> overlay;
    } gesture;
    void setupMenus(QMenu*);
    void installDesk(QString id,QString name);
    void render(QJsonObject next,bool geometry);
    void place(Pane&,QMdiArea*,QJsonObject);
    QWidget* page(Pane&);
    QWidget* makeTree(QJsonObject,QString host);
    void hidePane(QString id);
    void restorePane(QString id);
    void floatOrReturn(QString id);
    void removePane(QString id);
    void returnHost(QString host);
    void repairScreens();
    void previewDrop(QPoint global,bool ctrl);
    void beginMove(QWidget*,QString,QPoint);
    void routeNew(QString id);
    void resizeFreeWindows(QMdiArea*);
    void setPrevious(QJsonObject);
    void installSlot(QString id);
    bool load(const QString& file,bool remember);
    void savePreset();
    void populatePresets(QMenu*);
    friend class Workspace;
};
