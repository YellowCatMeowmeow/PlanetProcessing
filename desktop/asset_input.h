#pragma once
#include "catalog.h"
#include <QComboBox>
#include <QLineEdit>
#include <functional>
#include <QPointer>

inline constexpr auto assetDragMime="application/x-planetprocessing-asset";

class AssetInput final : public QComboBox {
    Q_OBJECT
public:
    AssetInput(const Tool& tool,std::function<QString(const QString&)> displayName);
    QString path() const {return currentData().toString();}
    QPointer<QObject> document;
    std::function<QObject*(QString)> resolveDocument;
    bool hasHeldPath() const {return held;}
    QAction* bindingAction() const {return binding;}
    void setPath(const QString& path,bool hold=false);
    void updateAssets(const QStringList& paths,const QString& selected);
signals:
    void pathChanged(const QString& path);
protected:
    void paintEvent(QPaintEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void changeEvent(QEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dropEvent(QDropEvent*) override;
private:
    QString droppedPath(const QMimeData*) const;
    void populate(const QString& selected);
    void updateBinding();
    QAction* binding=nullptr;
    const Tool& tool;
    std::function<QString(const QString&)> displayName;
    QStringList paths;
    QString active;
    bool held=false;
};

class FileParameter final : public QLineEdit {
    Q_OBJECT
public:
    FileParameter(const Field& field,std::function<QString(const QString&)> displayName);
    QString path() const;
    void setPath(const QString& path);
    void refreshName();
signals:
    void pathChanged();
protected:
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dropEvent(QDropEvent*) override;
private:
    QString droppedPath(const QMimeData*) const;
    Field field;
    std::function<QString(const QString&)> displayName;
    QString boundPath,boundLabel;
};
