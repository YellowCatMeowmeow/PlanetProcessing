#pragma once
#include <QString>
class QWidget;
QString workspaceUserDataDir(const QString& settingsPath);
QString workspaceResource(const QWidget* owner,const QString& fileName);
bool writeWorkspaceFile(const QString& path,const QByteArray& bytes,QString& error);
