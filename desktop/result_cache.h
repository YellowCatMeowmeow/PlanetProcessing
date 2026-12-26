#pragma once
#include <QStringList>
#include <functional>
#include <QString>

class QWidget;
void markDiscardedResult(const QString& jobDirectory);
struct ResultCacheReferences {
    QStringList openAssets,recentWorkspaces;
};
bool protectedResultJob(const QString& path,const ResultCacheReferences& references);
void manageResultCache(QWidget* parent,const QString& root,std::function<ResultCacheReferences()> references);
