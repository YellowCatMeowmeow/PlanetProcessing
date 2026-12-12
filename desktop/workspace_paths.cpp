#include "workspace_paths.h"
#include <QDir>
#include <QSaveFile>
#include <QStandardPaths>
#include <QWidget>

QString workspaceUserDataDir(const QString& settingsPath){
    const auto parent=QFileInfo(settingsPath).absoluteDir();
    if(parent==QDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)))
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return parent.absolutePath();
}

QString workspaceResource(const QWidget* owner,const QString& fileName){
    for(auto* widget=owner;widget;widget=widget->parentWidget()){
        const auto root=widget->property("workspaceDataDir").toString();
        if(!root.isEmpty())return QDir(root).filePath(fileName);
    }
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(fileName);
}

bool writeWorkspaceFile(const QString& path,const QByteArray& bytes,QString& error){
    if(!QDir().mkpath(QFileInfo(path).absolutePath())){
        error="无法创建配置目录  "+QFileInfo(path).absolutePath();return false;
    }
    QSaveFile file(path);
    if(file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size()&&file.commit())return true;
    error="无法保存 "+QDir::toNativeSeparators(path)+"  "+file.errorString();
    return false;
}
