#pragma once
#include <QJsonObject>
#include <QJsonArray>
#include <QRect>
#include <QSet>
#include <functional>

// Positions refer to stable IDs, never to a splitter index that can disappear.
namespace DockLayout {
enum Side {Invalid,Left,Right,Top,Bottom,Tab,Free,Float,Hide};
struct Drop {
    Side side=Invalid;
    QString target,host;
    int index=-1;
    QRect rect;
    double ratio=.5;
};
QJsonArray rect(QRect);
QRect rect(QJsonValue);
QRect migrate(QRect normal,QRect saved,QRect available);
QJsonObject tabs(QStringList ids);
QJsonObject split(QJsonObject a,QJsonObject b,bool horizontal,double ratio);
QJsonObject desktop(QString id,QString name);
QStringList panes(QJsonObject tree);
QJsonObject factory(int preset=0);
bool validate(QJsonObject& layout,const QSet<QString>& known,QString& error);
void remap(QJsonObject& layout,const QHash<QString,QString>& mapping);
bool move(QJsonObject& layout,QString pane,const Drop& destination);
Drop location(const QJsonObject&,const QString& pane);
}
