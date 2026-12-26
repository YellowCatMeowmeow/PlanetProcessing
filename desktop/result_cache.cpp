#include "result_cache.h"
#include "solar_checkpoint.h"
#include "catalog.h"
#include "workspace.h"
#include <QTreeWidget>
#include <QMdiSubWindow>
#include "processing_queue.h"
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTabWidget>
#include <QTreeWidget>
#include <QMdiSubWindow>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace {
const QString markerName=".planetprocessing-discarded";
const QByteArray markerContent="planetprocessing-discarded-job/1\n";
constexpr qint64 day=24*60*60;

QString pathKey(const QFileInfo& file){
    return file.canonicalFilePath().toCaseFolded();
}

struct CacheJob {
    QString path,tool;
    QJsonObject record;
    qint64 bytes=0;
    QDateTime modified;
    bool hasOutput=false,discarded=false;
};

void measureDirectory(const QString& path,CacheJob& job){
    const auto files=QDir(path).entryInfoList(QDir::Files|QDir::Dirs|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System|QDir::NoSymLinks);
    for(const auto& file:files){
        if(file.isJunction()||file.isSymLink())continue;
        job.modified=qMax(job.modified,file.lastModified());
        if(file.isDir())measureDirectory(file.absoluteFilePath(),job);
        else if(file.isFile())job.bytes+=file.size();
    }
}

CacheJob readJob(const QString& root,const QFileInfo& folder){
    static const QRegularExpression generated(R"(^(?:\d{8}-\d{6}-\d{3}-[a-z0-9-]+-[a-f0-9]{8}|solar-work-[a-zA-Z0-9]{6})$)");
    if(!folder.isDir()||folder.isSymLink()||folder.isJunction()||!generated.match(folder.fileName()).hasMatch())return {};
    const auto canonical=folder.canonicalFilePath();
    if(canonical.isEmpty()||QFileInfo(canonical).absolutePath().compare(root,Qt::CaseInsensitive)!=0)return {};
    const QDir dir(canonical);
    const QFileInfo manifestPath(dir.filePath("process.json"));
    if(!manifestPath.isFile()||manifestPath.isSymLink())return {};
    QFile manifest(manifestPath.absoluteFilePath());
    if(!manifest.open(QIODevice::ReadOnly)||manifest.size()>1024*1024)return {};
    const auto record=QJsonDocument::fromJson(manifest.readAll()).object();
    const auto tool=record["tool"].toString();
    const QFileInfo output(record["output"].toString());
    if(tool.isEmpty()||output.filePath().isEmpty()||output.isSymLink()||output.isJunction()||
       output.dir().canonicalPath().compare(canonical,Qt::CaseInsensitive)!=0)return {};
    QFile marker(dir.filePath(markerName));
    const bool discarded=!QFileInfo(marker).isSymLink()&&marker.open(QIODevice::ReadOnly)&&
        marker.read(markerContent.size()+1)==markerContent;
    CacheJob job{canonical,tool,record,0,qMax(folder.lastModified(),manifestPath.lastModified()),output.exists(),discarded};
    measureDirectory(canonical,job);
    return job;
}

class ReferenceIndex {
public:
    explicit ReferenceIndex(const QString& root):rootKey(QDir::cleanPath(root).toCaseFolded()){}
    void addPath(const QFileInfo& file,const QString& ignoreJob={}){
        const auto canonical=file.canonicalFilePath();
        if(canonical.isEmpty())return;
        const auto key=canonical.toCaseFolded(),prefix=rootKey+"/";
        if(key==rootKey)protectAll=true;
        if(key.startsWith(prefix)){
            const auto slash=key.indexOf('/',prefix.size());
            const auto owner=slash<0?key:key.left(slash);
            if(owner!=ignoreJob)protectedJobs.insert(owner);
        }
        if(file.suffix().compare("smslist",Qt::CaseInsensitive)!=0||visitedLists.contains(key))return;
        visitedLists.insert(key);
        QFile list(canonical);
        if(!list.open(QIODevice::ReadOnly)){protectAll=true;return;}
        const auto base=file.absoluteDir();
        bool first=true;
        while(!list.atEnd()){
            auto line=list.readLine(32768);
            if(!line.endsWith('\n')&&!list.atEnd()){protectAll=true;break;}
            if(first&&line.startsWith("\xEF\xBB\xBF"))line.remove(0,3);
            first=false;
            if(line.endsWith('\n'))line.chop(1);
            if(line.endsWith('\r'))line.chop(1);
            if(!line.isEmpty()&&!line.startsWith('#'))addPath(QFileInfo(base,QString::fromUtf8(line)),ignoreJob);
        }
    }
    void addJson(const QJsonValue& value,const QDir& base,const QString& ignoreJob={}){
        if(value.isObject()){
            const auto object=value.toObject();
            for(const auto& member:object)addJson(member,base,ignoreJob);
        }else if(value.isArray()){
            for(const auto& member:value.toArray())addJson(member,base,ignoreJob);
        }else if(value.isString()&&!value.toString().isEmpty()){
            addPath(QFileInfo(base,value.toString()),ignoreJob);
        }
    }
    void addWorkspace(const QString& path){
        const QFileInfo file(path);
        if(!file.exists())return;
        QFile session(path);
        if(!session.open(QIODevice::ReadOnly)){protectAll=true;return;}
        QJsonParseError error;
        const auto data=QJsonDocument::fromJson(session.readAll(),&error).object();
        if(error.error!=QJsonParseError::NoError){protectAll=true;return;}
        if(data["format"]=="PlanetProcessing workspace")addJson(data,file.absoluteDir());
    }
    bool protects(const QString& path) const{return protectAll||protectedJobs.contains(path.toCaseFolded());}
private:
    QString rootKey;
    QSet<QString> protectedJobs,visitedLists;
    bool protectAll=false;
};

struct CacheEntry {QString path,tool; qint64 bytes=0; bool oldTrial=false;};
struct CacheScan {
    QString root;
    struct Resume {QString path,source,stage; qint64 bytes;};
    QList<CacheEntry> entries;
    QList<Resume> resume;
    qint64 totalBytes=0;
};

CacheScan scanCache(const QString& path,const ResultCacheReferences& references){
    CacheScan scan;
    scan.root=QDir(path).canonicalPath();
    if(scan.root.isEmpty())return scan;
    ReferenceIndex index(scan.root);
    for(const auto& asset:references.openAssets)index.addPath(QFileInfo(asset));
    for(const auto& workspace:references.recentWorkspaces)index.addWorkspace(workspace);
    QList<CacheJob> jobs;
    for(const auto& folder:QDir(scan.root).entryInfoList(QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks,QDir::Time)){
        QFile resume(QDir(folder.absoluteFilePath()).filePath("resume.json"));
        if(folder.isJunction())continue;
        if(resume.exists()){
            if(!QFileInfo(resume).isSymLink()&&resume.size()<16*1024*1024&&resume.open(QIODevice::ReadOnly)){
                auto data=QJsonDocument::fromJson(resume.readAll()).object();
                if(data["finished"].toBool()&&data["version"].toInt()==2){
                    // A successful job retained by a workspace or a locked file
                    // can be offered again once no references remain.
                    auto job=readJob(scan.root,folder);
                    if(job.tool=="script-solar-timelapse"&&!QFileInfo::exists(folder.filePath()+"/resume.lock")){
                        scan.totalBytes+=job.bytes;job.discarded=true;jobs<<job;
                    }
                }else if(!data["source"].toString().isEmpty()){
                    index.addJson(data,folder.absoluteFilePath(),{});
                    CacheJob measured;measureDirectory(folder.absoluteFilePath(),measured);scan.totalBytes+=measured.bytes;
                    auto plan=data["plan"].toArray();auto done=data["completed"].toArray().size();
                    QString stage=data["seed_label"].toString("保留参数");
                    if(done>0&&done<=plan.size()){
                        auto id=plan.at(done-1).toObject()["tool"].toString();auto* t=findTool(id);
                        stage=QString("已完成 %1 · %2").arg(done).arg(t?t->name:id);
                    }
                    scan.resume.append({folder.absoluteFilePath(),data["source"].toString(),stage,measured.bytes});
                }
            }
            continue;
        }
        auto job=readJob(scan.root,folder);
        if(job.path.isEmpty())continue;
        scan.totalBytes+=job.bytes;
        auto inputs=job.record;
        inputs.remove("output");
        index.addJson(inputs,QDir(job.path),job.path.toCaseFolded());
        jobs<<std::move(job);
    }
    const auto now=QDateTime::currentDateTime();
    for(const auto& job:jobs){
        if(index.protects(job.path))continue;
        const auto age=job.modified.secsTo(now);
        const bool failed=job.discarded||(!job.hasOutput&&age>=day);
        const bool oldTrial=job.hasOutput&&job.record["createCopy"].toBool()&&age>=7*day;
        if(failed||oldTrial)scan.entries.append({job.path,job.tool,job.bytes,!failed});
    }
    return scan;
}

QString sizeLabel(qint64 bytes){
    constexpr double mib=1024.0*1024;
    return bytes>=mib*1024?QString("%1 GB").arg(bytes/(mib*1024),0,'f',2):QString("%1 MB").arg(bytes/mib,0,'f',2);
}
}

bool protectedResultJob(const QString& path,const ResultCacheReferences& references){
    const auto canonical=QFileInfo(path).canonicalFilePath();
    if(canonical.isEmpty())return true;
    ReferenceIndex index(QFileInfo(canonical).absolutePath());
    for(const auto& asset:references.openAssets)index.addPath(QFileInfo(asset));
    for(const auto& workspace:references.recentWorkspaces)index.addWorkspace(workspace);
    return index.protects(canonical);
}

void markDiscardedResult(const QString& jobDirectory){
    if(jobDirectory.isEmpty()||!QFileInfo::exists(QDir(jobDirectory).filePath("process.json")))return;
    QSaveFile marker(QDir(jobDirectory).filePath(markerName));
    if(marker.open(QIODevice::WriteOnly)&&marker.write(markerContent)==markerContent.size())marker.commit();
}

void manageResultCache(QWidget* parent,const QString& path,std::function<ResultCacheReferences()> references){
    if(processingQueuedOrRunning()){
        QMessageBox::information(parent,"结果缓存管理","请等待队列中的处理任务结束后再清理。");
        return;
    }
    QDialog dialog(parent);
    dialog.setObjectName("resultCacheDialog");dialog.setWindowTitle("结果缓存管理");dialog.resize(760,460);
    auto* layout=new QVBoxLayout(&dialog);
    auto* tabs=new QTabWidget;tabs->setObjectName("resultCacheTabs");layout->addWidget(tabs,1);
    QTreeWidget* lists[2]{};
    for(int i=0;i<2;++i){
        auto* page=new QWidget;auto* column=new QVBoxLayout(page);
        auto* explanation=new QLabel(i==0?"勾选要移到回收站的失败或中断任务。":
            "列出至少 7 天未修改的处理副本。打开的素材、最近工作区和其他任务引用的结果会保留。");
        explanation->setWordWrap(true);column->addWidget(explanation);
        auto* list=lists[i]=new QTreeWidget;list->setRootIsDecorated(false);
        list->setHeaderLabels({"任务目录","处理工具","磁盘占用"});
        list->header()->setSectionResizeMode(0,QHeaderView::Stretch);
        list->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
        list->header()->setSectionResizeMode(2,QHeaderView::ResizeToContents);
        column->addWidget(list,1);
        auto* row=new QHBoxLayout;
        auto* all=new QPushButton("全选");auto* none=new QPushButton("取消全选");
        row->addWidget(all);row->addWidget(none);row->addStretch(1);column->addLayout(row);
        QObject::connect(all,&QPushButton::clicked,list,[list]{
            for(int j=0;j<list->topLevelItemCount();++j)list->topLevelItem(j)->setCheckState(0,Qt::Checked);
        });
        QObject::connect(none,&QPushButton::clicked,list,[list]{
            for(int j=0;j<list->topLevelItemCount();++j)list->topLevelItem(j)->setCheckState(0,Qt::Unchecked);
        });
        tabs->addTab(page,i==0?"失败与中断":"旧试算目录");
    }
    auto* resume=new QTreeWidget(&dialog);resume->hide();
    resume->setObjectName("resumableJobs");resume->setHeaderLabels({"来源","上次进度","磁盘占用","双击回到脚本"});
    resume->header()->setSectionResizeMode(0,QHeaderView::Stretch);
    QObject::connect(resume,&QTreeWidget::itemDoubleClicked,&dialog,[&](QTreeWidgetItem* item,int){
        if(auto* workspace=qobject_cast<Workspace*>(parent)){
            const auto source=item->text(0),folder=item->text(3);
            const auto record=latestSolarCheckpoint(path,source,folder);
            if(!record)return;
            dialog.reject();
            auto* tool=workspace->openTool(*findTool("script-solar-timelapse"),record->parameters,source);
            if(tool){
                tool->setProperty("resumeFolder",folder);
                tool->setProperty("resumeRoot",path);
                tool->setWindowTitle(tool->windowTitle()+" · "+folder);
            }
        }
    });
    auto* summary=new QLabel;summary->setObjectName("resultCacheSummary");layout->addWidget(summary);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close);layout->addWidget(buttons);
    auto* clean=buttons->addButton("移到回收站",QDialogButtonBox::ActionRole);
    auto* scan=new QFutureWatcher<CacheScan>(&dialog);
    QStringList requested;
    ResultCacheReferences scannedReferences;
    bool scanning=false;
    qint64 totalBytes=0;
    auto update=[&]{
        QStringList selected;
        qint64 listed=0,checked=0;
        for(auto* list:lists)for(int i=0;i<list->topLevelItemCount();++i){
            const auto* item=list->topLevelItem(i);
            const auto bytes=item->data(2,Qt::UserRole).toLongLong();
            listed+=bytes;
            if(item->checkState(0)==Qt::Checked){selected<<item->data(0,Qt::UserRole).toString();checked+=bytes;}
        }
        clean->setEnabled(!scanning&&!selected.isEmpty());
        summary->setText(scanning?"正在扫描结果目录…":
            QString("任务目录总占用 %1 · 可清理 %2 · 已选 %3 项（%4）")
                .arg(sizeLabel(totalBytes),sizeLabel(listed)).arg(selected.size()).arg(sizeLabel(checked)));
        return selected;
    };
    auto startScan=[&]{
        scanning=true;tabs->setEnabled(false);update();
        scannedReferences=references();
        scan->setFuture(QtConcurrent::run(scanCache,path,scannedReferences));
    };
    for(auto* list:lists)QObject::connect(list,&QTreeWidget::itemChanged,&dialog,[&]{update();});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(clean,&QPushButton::clicked,&dialog,[&]{
        const auto selected=update();
        if(selected.isEmpty()||processingQueuedOrRunning())return;
        if(QMessageBox::question(&dialog,"清理结果缓存",QString("将选中的 %1 个任务目录移到回收站？").arg(selected.size()))
           !=QMessageBox::Yes)return;
        requested=selected;
        startScan();
    });
    QObject::connect(scan,&QFutureWatcher<CacheScan>::finished,&dialog,[&]{
        const auto result=scan->result();
        const auto latest=references();
        QStringList failed;
        QSet<QString> removed;
        totalBytes=result.totalBytes;
        if(!requested.isEmpty()){
            QSet<QString> eligible;
            for(const auto& item:result.entries)eligible.insert(item.path);
            const bool safe=!processingQueuedOrRunning()&&result.root==QDir(path).canonicalPath()&&
                latest.openAssets==scannedReferences.openAssets&&latest.recentWorkspaces==scannedReferences.recentWorkspaces;
            for(const auto& item:requested){
                if(safe&&eligible.contains(item)&&pathKey(QFileInfo(item))==item.toCaseFolded()&&QFile::moveToTrash(item))
                    removed.insert(item);
                else failed<<QFileInfo(item).fileName();
            }
            requested.clear();
        }
        if(!result.resume.isEmpty()&&tabs->indexOf(resume)<0)tabs->addTab(resume,"可继续任务");
        resume->clear();
        for(auto& item:result.resume)new QTreeWidgetItem(resume,{item.source,item.stage,sizeLabel(item.bytes),QFileInfo(item.path).fileName()});
        for(auto* list:lists)list->clear();
        for(const auto& item:result.entries){
            if(removed.contains(item.path)){totalBytes-=item.bytes;continue;}
            auto* row=new QTreeWidgetItem(lists[item.oldTrial?1:0]);
            row->setText(0,QFileInfo(item.path).fileName());row->setToolTip(0,item.path);row->setData(0,Qt::UserRole,item.path);
            const auto* tool=findTool(item.tool);
            row->setText(1,tool?tool->name:item.tool);
            row->setText(2,sizeLabel(item.bytes));row->setData(2,Qt::UserRole,item.bytes);
            row->setCheckState(0,Qt::Unchecked);
        }
        scanning=false;tabs->setEnabled(true);update();
        if(!failed.isEmpty())QMessageBox::warning(&dialog,"部分缓存未移到回收站",failed.join('\n'));
    });
    startScan();
    dialog.exec();
}
