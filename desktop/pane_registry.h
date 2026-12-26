#pragma once
#include <QPointer>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QJsonObject>

struct Pane {
    QString id,kind;
    QPointer<QWidget> content;
    QPointer<QMdiSubWindow> frame;
    QPointer<QWidget> page;
    Qt::WindowFlags flags;
    QRect freeRect;
    QJsonObject anchor;
    bool document() const{return kind=="image"||kind=="tool"||kind=="preview";}
    QString title() const;
};

class PaneRegistry {
public:
    Pane& add(QString id,QString kind,QWidget* content);
    Pane* find(const QString&);
    QStringList ids() const;
    void remove(const QString& id){items.remove(id);order.removeAll(id);}
    static QString id(const QWidget* w){return w?w->property("paneId").toString():QString();}
private:
    QMap<QString,Pane> items;
    QStringList order;
};
