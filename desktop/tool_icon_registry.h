#pragma once
#include <QIcon>
#include <QImage>
#include <QObject>
#include <QVariantMap>
struct Tool;
int iconGraphemes(const QString&);
class ToolIconRegistry final : public QObject {
    Q_OBJECT
public:
    ToolIconRegistry(const QString& directory,QObject* parent);
    QVariantMap specFor(const QString& id) const {return tools.value(id).toMap();}
    QStringList ids() const {return tools.keys();}
    bool setToolSpec(const QString& id,const QVariantMap& spec,QString& error);
    bool resetAll(QString& error);
    QIcon render(const Tool&,const QVariantMap& instance={}) const;
    QIcon preview(const Tool&,const QVariantMap&,const QImage& image={}) const;
    static QImage readImage(const QString& path,QString& error);
    QVariantMap importImage(const QImage&,QString& error) const;
    QVariantMap portable(const QVariantMap&) const;
    QVariantMap restore(QVariantMap) const;
    void refreshTheme();
signals:
    void iconsChanged(const QString& id);
private:
    QString directory,path;
    QVariantMap tools;
    mutable QHash<QString,QIcon> cache;
    QByteArray imageBytes(const QString& name) const;
    bool commit(const QVariantMap&,const QString& id,QString& error);
};
