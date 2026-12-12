#pragma once
#include <QObject>
#include <QMdiSubWindow>
#include <QTimer>
#include <QVariantMap>
#include <functional>

class AssetWindow final : public QMdiSubWindow {
public:
    AssetWindow();
    struct Revision {QString path,title;int frame=1;QVariantList layers;QString layerId;};
    std::function<void()> refreshPixels,hibernate;
    QVector<Revision> history;
    int revision=0;
    std::function<void(const QString&,int)> display;
    std::function<void()> renameRequested;
protected:
    void contextMenuEvent(QContextMenuEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
private:
    bool onTitle(QPoint position) const;
    QTimer renameDelay;
    QPoint titlePress;
    bool titlePressed=false;
};

// Capture the controls when the workspace is saved, including a pending edit.
class FormState final : public QObject {
public:
    FormState(QObject* window,QString id,std::function<QVariantMap()> capture)
        :QObject(window),id(std::move(id)),capture(std::move(capture)){}
    const QString id;
    const std::function<QVariantMap()> capture;
};
