#pragma once
#include <QMdiSubWindow>
#include <QPointer>

// The MDI host is a location. It need not be the active desk, or even visible.
class DocumentManager final : public QObject {
public:
    using QObject::QObject;
    void registerDocument(QMdiSubWindow*,QString documentId={});
    void activate(QMdiSubWindow*);
    QMdiSubWindow* byId(const QString&) const;
    QMdiSubWindow* currentAsset() const;
    QList<QMdiSubWindow*> allDocuments() const;
    bool requestClose(const QString&);
    QStringList references() const;
private:
    QList<QPointer<QMdiSubWindow>> order;
};
