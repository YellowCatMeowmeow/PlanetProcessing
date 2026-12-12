#pragma once
#include <QtWidgets>
class Workspace;
class ThumbnailScheduler;
inline constexpr auto trayMime="application/x-planetprocessing-tray-item";
class ImageTrayDock final : public QWidget {
public:
    explicit ImageTrayDock(Workspace&);
    void stash(QMdiSubWindow*,bool reveal=true);
    void index(QString path,QString name={},int frame=1);
    void refresh();
    void wake(QString id);
    void sleep(QString id);
    QVariantMap save(QDir base) const;
    void load(QVariantMap,QDir,const QHash<QString,QString>&);
    bool eventFilter(QObject*,QEvent*) override;
    void releaseResources();
private:
    class Model;
    Workspace& host;
    Model* model;
    QListView* view;
    QSortFilterProxyModel* proxy;
    QComboBox* group;
    QLineEdit* search;
    QCheckBox *hide,*stars;
    QToolButton* grid;
    QLabel* status;
    QModelIndexList selection() const;
    void openMenu(QPoint);
    void updateFilter();
    void addGroup(QString);
    void showCompare();
    void removeSelected();
    void hideDocument(QMdiSubWindow*);
};
