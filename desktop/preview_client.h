#pragma once
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <functional>

class PreviewClient final : public QObject {
    Q_OBJECT
public:
    explicit PreviewClient(QObject* parent = nullptr);
    ~PreviewClient() override;

    QString send(QJsonObject request, std::function<void(const QJsonObject&)> callback);
    void cancel(const QString& id);
    static QImage decodeImage(const QJsonObject& response);

private:
    bool ensureStarted(QString& error);
    void readResponses();
    void failAll(const QString& reason);

    QProcess process;
    QByteArray stdoutBuffer;
    QHash<QString, std::function<void(const QJsonObject&)>> callbacks;
    quint64 nextId = 0;
};
