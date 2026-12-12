#pragma once
#include "preview_client.h"
#include <QCache>
#include <QTimer>
#include <QPixmap>
class ThumbnailScheduler final : public QObject {
public:
    explicit ThumbnailScheduler(QObject*);
    QPixmap request(QString key,QJsonObject job);
    std::function<void(QString,QJsonObject)> ready;
    std::function<bool(QString)> visible;
    void reset();
    void dispatch();
private:
    PreviewClient client;
    QCache<QString,QPixmap> cache{64*1024};
    QMap<QString,QJsonObject> pending;
    QTimer timer;
    QString active;
    QSet<QString> failed;
};
