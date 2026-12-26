#include "preview_client.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>

PreviewClient::PreviewClient(QObject* parent) : QObject(parent) {
    connect(&process, &QProcess::readyReadStandardOutput, this, &PreviewClient::readResponses);
    connect(&process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) failAll("无法启动预览服务：" + process.errorString());
    });
    connect(&process, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        readResponses();
        stdoutBuffer.clear();
        if (!callbacks.isEmpty()) failAll("预览服务已意外退出，将在下次请求时自动重启");
    });
}

PreviewClient::~PreviewClient() {
    callbacks.clear();
    process.blockSignals(true);
    if (process.state() != QProcess::NotRunning) {
        process.closeWriteChannel();
        if (!process.waitForFinished(400)) {
            process.kill();
            process.waitForFinished(1000);
        }
    }
}

bool PreviewClient::ensureStarted(QString& error) {
    if (process.state() == QProcess::Running || process.state() == QProcess::Starting) return true;
    stdoutBuffer.clear();
    const auto program = QDir(QCoreApplication::applicationDirPath()).filePath("pp_image.exe");
    process.start(program, {"--serve"});
    if (!process.waitForStarted(3000)) {
        error = "无法启动预览服务：" + process.errorString();
        return false;
    }
    return true;
}

QString PreviewClient::send(QJsonObject request, std::function<void(const QJsonObject&)> callback) {
    QString error;
    if (!ensureStarted(error)) {
        if (callback) callback({{"ok", false}, {"error", error}});
        return {};
    }
    const QString id = QStringLiteral("p%1").arg(++nextId);
    request.insert("id", id);
    if (callback) callbacks.insert(id, std::move(callback));
    QByteArray line = QJsonDocument(request).toJson(QJsonDocument::Compact);
    line.append('\n');
    if (process.write(line) != line.size()) {
        failAll("无法向预览服务发送请求");
        return {};
    }
    return id;
}

void PreviewClient::cancel(const QString& id) {
    if (id.isEmpty()) return;
    callbacks.remove(id);
    if (process.state() != QProcess::Running) return;
    const QString cancelId = QStringLiteral("c%1").arg(++nextId);
    QJsonObject request{{"id", cancelId}, {"op", "cancel"}, {"target", id}};
    QByteArray line = QJsonDocument(request).toJson(QJsonDocument::Compact);
    line.append('\n');
    process.write(line);
}

void PreviewClient::readResponses() {
    stdoutBuffer.append(process.readAllStandardOutput());
    qsizetype start = 0;
    for (qsizetype stop; (stop = stdoutBuffer.indexOf('\n', start)) >= 0; start = stop + 1) {
        const auto line = stdoutBuffer.sliced(start, stop - start).trimmed();
        if (line.isEmpty()) continue;
        const auto object = QJsonDocument::fromJson(line).object();
        const auto id = object.value("id").toString();
        if (id.isEmpty()) continue;
        const auto it = callbacks.find(id);
        if (it == callbacks.end()) continue;
        auto cb = std::move(it.value());
        callbacks.erase(it);
        if (cb) cb(object);
    }
    if (start > 0) stdoutBuffer.remove(0, start);
}

void PreviewClient::failAll(const QString& reason) {
    auto pending = std::move(callbacks);
    callbacks.clear();
    for (auto& cb : pending) {
        if (cb) cb({{"ok", false}, {"error", reason}});
    }
}

QImage PreviewClient::decodeImage(const QJsonObject& response) {
    const auto encoded = response.value("image_base64").toString().toLatin1();
    if (encoded.isEmpty()) return {};
    const auto bytes = QByteArray::fromBase64(encoded);
    QImage image;
    image.loadFromData(bytes, "BMP");
    return image;
}
