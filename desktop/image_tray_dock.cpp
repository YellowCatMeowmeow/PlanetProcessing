
#include "image_tray_dock.h"
#include "thumbnail_scheduler.h"
#include "workspace.h"
#include "workspace_layout.h"
#include "document_manager.h"
#include "workspace_state.h"
#include "asset_input.h"
#include "compare_view.h"
#include "processing_queue.h"
#include "solar.hpp"
#include "core.h"
#include <QtConcurrent>
namespace {
QString uuid(){return QUuid::createUuid().toString(QUuid::WithoutBraces);}
QString pathOf(QMdiSubWindow* w){return w->property("animationPath").isValid()?w->property("animationPath").toString():w->property("asset").toString();}
class Card final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& opt,const QModelIndex&) const override{
        const auto* view=static_cast<const QListView*>(parent());
        if(view->viewMode()==QListView::ListMode)return {qMax(160,view->viewport()->width()),qMax(68,2*opt.fontMetrics.height()+20)};
        return view->gridSize();
    }
    void paint(QPainter* p,const QStyleOptionViewItem& opt,const QModelIndex& index) const override{
        auto data=index.data(Qt::UserRole).toMap();
        bool grid=static_cast<const QListView*>(parent())->viewMode()==QListView::IconMode;
        p->save();p->setClipRect(opt.rect);
        auto r=opt.rect.adjusted(3,3,-3,-3);auto pal=opt.palette;
        bool selected=opt.state&QStyle::State_Selected;
        p->setPen(selected?pal.highlight().color():pal.mid().color());
        p->setBrush(selected?pal.highlight():pal.base());p->drawRoundedRect(r,5,5);
        int footer=qMax(47,2*p->fontMetrics().height()+8);
        auto pic=grid?r.adjusted(5,4,-5,-footer):QRect(r.topLeft()+QPoint(4,4),QSize(64,r.height()-8));
        p->fillRect(pic,QColor("#121820"));
        auto image=index.data(Qt::DecorationRole).value<QPixmap>();
        if(!image.isNull()){
            auto size=image.size().scaled(pic.size(),Qt::KeepAspectRatio);
            p->drawPixmap(QRect(pic.center()-QPoint(size.width()/2,size.height()/2),size),image);
        }
        auto label=grid?r.adjusted(7,r.height()-footer+2,-6,-3):r.adjusted(76,5,-6,-4);
        p->setPen(selected?pal.highlightedText().color():pal.text().color());
        auto title=(data["starred"].toBool()?QString("★ "):QString())+data["alias"].toString();
        p->drawText(label,Qt::AlignTop|Qt::AlignLeft,p->fontMetrics().elidedText(title,Qt::ElideMiddle,label.width()));
        auto state=data["failed"].toBool()?"需重新定位":data["sleeping"].toBool()?"休眠":data["hidden"].toBool()?"已收纳":data["documentId"].toString().isEmpty()?"索引":"打开";
        auto meta=QString("%1 · %2 / %3").arg(state).arg(data.value("representativeFrame",1).toInt()).arg(data.value("frames",1).toInt());
        p->drawText(label,Qt::AlignBottom|Qt::AlignLeft,meta);
        auto tag=QColor(data["colorTag"].toString());if(tag.isValid())p->fillRect(QRect(r.topLeft(),QSize(4,r.height())),tag);
        p->restore();
    }
};
}
class ImageTrayDock::Model final : public QAbstractListModel {
public:
    QVector<QVariantMap> rows;
    ImageTrayDock& dock;
    mutable ThumbnailScheduler scheduler;
    Model(ImageTrayDock& d):QAbstractListModel(&d),dock(d),scheduler(nullptr){
        scheduler.visible=[this](QString k){
            if(!dock.view->isVisible())return false;
            for(int i=0;i<rows.size();++i)if(key(i)==k){
                auto idx=dock.proxy->mapFromSource(index(i));
                if(idx.isValid()&&dock.view->visualRect(idx).intersects(dock.view->viewport()->rect()))return true;
            }
            return false;
        };
        scheduler.ready=[this](QString k,QJsonObject reply){
            for(int i=0;i<rows.size();++i)if(key(i)==k){
                rows[i]["failed"]=!reply["ok"].toBool();
                rows[i]["frames"]=reply["frames"].toInt(1);emit dataChanged(index(i),index(i),{Qt::DecorationRole});
            }
        };
    }
    QString key(int row) const{
        auto& r=rows[row];
        return r["path"].toString()+"|"+r["representativeFrame"].toString()+"|"+r["revision"].toString()+"|"+r["stamp"].toString()+"|"+QString::number(dock.devicePixelRatioF());
    }
    int rowCount(const QModelIndex& parent={}) const override{return parent.isValid()?0:int(rows.size());}
    QVariant data(const QModelIndex& idx,int role) const override{
        if(!idx.isValid()||idx.row()>=rows.size())return {};
        const auto& row=rows[idx.row()];
        if(role==Qt::UserRole)return row;
        if(role==Qt::DisplayRole)return row["alias"];
        if(role==Qt::ToolTipRole)return row["path"];
        if(role==Qt::DecorationRole){
            QJsonObject job{{"op","preview"},{"path",row["path"].toString()},{"frame",row.value("representativeFrame",1).toInt()-1},
                {"max_size",qRound(dock.devicePixelRatioF()*160)},{"stf_auto",true}};
            if(auto* doc=dock.host.documents->byId(row["documentId"].toString());doc&&doc->property("manifest").isValid()){
                job["op"]="compose_layers";job["manifest"]=QJsonObject::fromVariantMap(doc->property("manifest").toMap());
            }
            return scheduler.request(key(idx.row()),job);
        }
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex& idx) const override{return QAbstractListModel::flags(idx)|Qt::ItemIsDragEnabled;}
    QStringList mimeTypes() const override{return {trayMime,assetDragMime,"text/uri-list"};}
    QMimeData* mimeData(const QModelIndexList& selected) const override{
        auto* mime=new QMimeData;QList<QUrl> urls;QJsonArray a;
        auto indices=selected;std::sort(indices.begin(),indices.end());
        for(auto idx:indices){
            auto r=rows[idx.row()];auto path=r["path"].toString();
            if(auto* doc=dock.host.documents->byId(r["documentId"].toString());doc&&dock.host.visibleSource&&doc->property("manifest").isValid())
                path=dock.host.visibleSource(doc);
            if(path.isEmpty())continue;
            urls<<QUrl::fromLocalFile(path);
            a<<QJsonObject{{"id",r["id"].toString()},{"documentId",r["documentId"].toString()},{"path",path},{"alias",r["alias"].toString()}};
        }
        mime->setData(trayMime,QJsonDocument(a).toJson(QJsonDocument::Compact));mime->setData(assetDragMime,"1");mime->setUrls(urls);
        return mime;
    }
    void add(QVariantMap row){
        beginInsertRows({},rows.size(),rows.size());rows<<row;endInsertRows();
    }
    void update(int i){emit dataChanged(index(i),index(i));}
    void erase(int i){beginRemoveRows({},i,i);rows.removeAt(i);endRemoveRows();}
    void shift(int i,int to){
        if(to<0||to>=rows.size()||to==i)return;
        beginMoveRows({},i,i,{},to>i?to+1:to);rows.move(i,to);endMoveRows();
    }
};
ImageTrayDock::ImageTrayDock(Workspace& owner):host(owner){
    auto* box=new QVBoxLayout(this);box->setContentsMargins(5,5,5,5);
    auto* bar=new QHBoxLayout;box->addLayout(bar);
    search=new QLineEdit;search->setObjectName("traySearch");search->setPlaceholderText("搜索名称、路径");bar->addWidget(search,1);
    group=new QComboBox;group->addItem("全部分组");bar->addWidget(group);
    auto* plus=new QPushButton("＋分组");bar->addWidget(plus);
    stars=new QCheckBox("★");bar->addWidget(stars);
    grid=new QToolButton;grid->setText("列表");grid->setCheckable(true);bar->addWidget(grid);
    hide=new QCheckBox("收纳时隐藏窗口");hide->setChecked(true);hide->setObjectName("hideOnStash");bar->addWidget(hide);
    auto* all=new QPushButton("收纳全部打开图");bar->addWidget(all);
    view=new QListView;view->setObjectName("imageTrayView");view->setUniformItemSizes(true);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);view->setResizeMode(QListView::Adjust);
    view->setContextMenuPolicy(Qt::CustomContextMenu);view->setItemDelegate(new Card(view));
    model=new Model(*this);
    class Filter final : public QSortFilterProxyModel {
    public:
        ImageTrayDock& dock;
        Filter(ImageTrayDock& d):QSortFilterProxyModel(&d),dock(d){}
        bool filterAcceptsRow(int row,const QModelIndex&) const override{
            const auto& r=dock.model->rows[row];auto text=dock.search->text();
            return (!dock.stars->isChecked()||r["starred"].toBool())&&
                (!dock.group->currentIndex()||dock.group->currentText()==r["groupId"])&&
                (text.isEmpty()||r["alias"].toString().contains(text,Qt::CaseInsensitive)||r["path"].toString().contains(text,Qt::CaseInsensitive));
        }
    };
    proxy=new Filter(*this);proxy->setSourceModel(model);view->setModel(proxy);box->addWidget(view,1);
    auto changeMode=[this](bool list){
        grid->setText(list?"网格":"列表");view->setViewMode(list?QListView::ListMode:QListView::IconMode);
        view->setGridSize(list?QSize(-1,-1):QSize(178,154));view->setMovement(QListView::Static);
        view->setDragDropMode(QAbstractItemView::DragDrop);view->setDefaultDropAction(Qt::CopyAction);
        view->setAcceptDrops(true);view->setDragEnabled(true);
    };
    connect(grid,&QToolButton::toggled,this,changeMode);changeMode(false);
    auto* footer=new QHBoxLayout;box->addLayout(footer);status=new QLabel;footer->addWidget(status,1);
    auto button=[&](QString title,QString name,auto fn){
        auto* b=new QPushButton(title);b->setObjectName(name);footer->addWidget(b);connect(b,&QPushButton::clicked,this,fn);
    };
    button("唤回","trayWake",[this]{for(auto i:selection())wake(i.data(Qt::UserRole).toMap()["id"].toString());});
    button("对比","trayCompare",[this]{showCompare();});
    button("添加到图层","trayLayers",[this]{
        std::unique_ptr<QMimeData> data(model->mimeData(selection()));QStringList paths;
        for(auto u:data->urls())paths<<u.toLocalFile();
        if(host.importLayers)host.importLayers(paths);
    });
    button("发往容器","trayContainer",[this]{
        std::unique_ptr<QMimeData> data(model->mimeData(selection()));QStringList paths;
        for(auto u:data->urls())paths<<u.toLocalFile();
        host.openSegmentContainer(paths);
    });
    auto* observe=new QToolButton;observe->setText("观测");observe->setPopupMode(QToolButton::InstantPopup);
    observe->setObjectName("trayObserve");auto* watchMenu=new QMenu(observe);observe->setMenu(watchMenu);bar->addWidget(observe);
    auto* timer=new QTimer(this);timer->setInterval(3500);
    struct Watch {QString dir;QHash<QString,QPair<qint64,qint64>> stamps;QSet<QString> ready;};
    auto watch=std::make_shared<Watch>();
    auto* pause=watchMenu->addAction("暂停监看");pause->setCheckable(true);pause->setEnabled(false);
    auto* end=watchMenu->addAction("结束监看");end->setEnabled(false);
    auto* start=watchMenu->addAction("选择监看目录…");
    auto* stable=new QFutureWatcher<Watch>(this);
    auto tick=[this,stable,watch]{
        if(stable->isRunning()||watch->dir.isEmpty())return;
        stable->setFuture(QtConcurrent::run([state=*watch]()mutable{
            QDir dir(state.dir);
            auto seen=state.stamps;auto prior=state.ready;state.stamps.clear();state.ready.clear();
            for(const auto& entry:dir.entryInfoList(QDir::Files|QDir::NoSymLinks|QDir::Readable)){
                auto path=entry.absoluteFilePath();
                if(!isImage(path)&&entry.suffix().toLower()!="ser")continue;
                if(entry.size()<=0||entry.fileName().contains(".partial.",Qt::CaseInsensitive))continue;
                auto key=qMakePair(entry.size(),entry.lastModified().toMSecsSinceEpoch());
                state.stamps[path]=key;
                if(seen.value(path)!=key||entry.lastModified().secsTo(QDateTime::currentDateTime())<7)continue;
                if(prior.contains(path)){state.ready.insert(path);continue;}
                try{
                    if(entry.suffix().toLower()=="ser"){
                        sms::SerReader reader(path.toStdWString());
                        if(!reader.info.frames)continue;
                    }else{
                        sms::RasterSize full;
                        if(sms::readImageSampled(path.toStdWString(),nullptr,{16,16},full).empty())continue;
                    }
                    state.ready.insert(path);
                }catch(const std::exception&){}
            }
            return state;
        }));
    };
    connect(timer,&QTimer::timeout,this,tick);
    connect(stable,&QFutureWatcherBase::finished,this,[=,this]{
        auto next=stable->result();if(next.dir!=watch->dir||!timer->isActive())return;
        QStringList paths(next.ready.cbegin(),next.ready.cend());paths.sort();
        for(auto path:paths)if(!watch->ready.contains(path))index(path);
        *watch=std::move(next);updateFilter();
    });
    connect(pause,&QAction::toggled,this,[=](bool paused){
        if(paused)timer->stop();else if(!watch->dir.isEmpty())timer->start();
        observe->setText(paused?"已暂停":"监看中");
    });
    connect(end,&QAction::triggered,this,[=]{
        *watch={};timer->stop();pause->setChecked(false);pause->setEnabled(false);end->setEnabled(false);
        observe->setText("观测");observe->setToolTip({});
    });
    connect(start,&QAction::triggered,this,[=,this]{
        auto path=QFileDialog::getExistingDirectory(this,"监看采集目录 · 只收纳本层稳定的图像和 SER，不自动执行");
        if(path.isEmpty())return;
        path=QFileInfo(path).canonicalFilePath();
        auto root=QFileInfo(host.resultsDir).canonicalFilePath();
        if(path.split('/').contains("PlanetProcessing",Qt::CaseInsensitive)||
            (!root.isEmpty()&&(path==root||path.startsWith(root+"/",Qt::CaseInsensitive)))){
            status->setText("请改选原始采集目录，避免重复收纳输出。");return;
        }
        *watch={};watch->dir=path;pause->setChecked(false);pause->setEnabled(true);end->setEnabled(true);
        observe->setText("监看中");observe->setToolTip(path);timer->start();tick();
    });
    watchMenu->addAction("所选按拍摄日与目标分组",this,[this]{
        const auto rows=selection();
        if(rows.isEmpty()){status->setText("请先选中要整理的素材");return;}
        for(auto index:rows){
            auto& row=model->rows[index.row()];auto path=row["path"].toString();
            QString date,object;
            try{
                auto obs=sms::readObservation(path.toStdWString());
                object=QString::fromStdString(obs.object);
                if(obs.ticks)date=QString::fromStdString(sms::utcString(obs.ticks)).left(10)+" UTC";
                else if(auto stamp=solar::captureTime(path.toStdWString(),0))date=QString::fromStdString(*stamp).left(10)+" 文件名";
            }catch(const std::exception&){}
            if(object.isEmpty())for(auto target:{"太阳","月球","月面","木星","土星","火星","金星","Sun","Moon","Jupiter","Saturn","Mars","Venus"})
                if(QFileInfo(path).fileName().contains(target,Qt::CaseInsensitive)){object=target;break;}
            auto name=(date.isEmpty()?QString("日期待确认"):date)+" · "+(object.isEmpty()?QString("目标待确认"):object);
            addGroup(name);row["groupId"]=name;model->update(index.row());
        }
        updateFilter();
    });
    connect(plus,&QPushButton::clicked,this,[this]{
        auto name=QInputDialog::getText(this,"分组","新分组名称").trimmed();if(name.isEmpty())return;
        addGroup(name);for(auto idx:selection()){model->rows[idx.row()]["groupId"]=name;model->update(idx.row());}
        group->setCurrentText(name);
    });
    connect(all,&QPushButton::clicked,this,[this]{for(auto* w:host.workspaceWindows())if(!pathOf(w).isEmpty())stash(w,false);});
    connect(search,&QLineEdit::textChanged,this,&ImageTrayDock::updateFilter);
    connect(stars,&QCheckBox::toggled,this,&ImageTrayDock::updateFilter);
    connect(group,&QComboBox::currentIndexChanged,this,&ImageTrayDock::updateFilter);
    connect(view,&QListView::doubleClicked,this,[this](QModelIndex i){wake(i.data(Qt::UserRole).toMap()["id"].toString());});
    connect(view,&QListView::customContextMenuRequested,this,&ImageTrayDock::openMenu);
    connect(view->selectionModel(),&QItemSelectionModel::selectionChanged,this,[this]{status->setText(QString("%1 项 · 选中 %2").arg(proxy->rowCount()).arg(selection().size()));});
    connect(&host,&Workspace::assetSelectionChanged,this,[this]{if(host.workbench())refresh();});
    connect(&host,&Workspace::documentPixelsChanged,this,&ImageTrayDock::refresh);
    auto* idle=new QTimer(this);idle->setInterval(60000);
    connect(idle,&QTimer::timeout,this,[this]{
        for(const auto& r:model->rows)if(r["hidden"].toBool()&&!r["sleeping"].toBool()&&QDateTime::currentSecsSinceEpoch()-r["lastAccess"].toLongLong()>300){sleep(r["id"].toString());break;}
    });idle->start();
    auto* poll=new QTimer(this);poll->setInterval(3000);
    auto* watcher=new QFutureWatcher<QMap<QString,QString>>(this);
    connect(poll,&QTimer::timeout,this,[this,watcher]{
        if(!view->isVisible()||watcher->isRunning())return;
        QStringList paths;
        for(int i=0;i<proxy->rowCount();++i){
            auto idx=proxy->index(i,0);if(!view->visualRect(idx).intersects(view->viewport()->rect()))continue;
            paths<<idx.data(Qt::UserRole).toMap()["path"].toString();
        }
        watcher->setFuture(QtConcurrent::run([paths]{
            QMap<QString,QString> result;
            for(auto path:paths){
                QFileInfo file(path);
                result[path]=QString::number(file.size())+"|"+QString::number(file.lastModified().toMSecsSinceEpoch());
            }
            return result;
        }));
    });
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher]{
        const auto stamps=watcher->result();
        for(int i=0;i<model->rows.size();++i){
            auto& r=model->rows[i];auto stamp=stamps.value(r["path"].toString());
            if(!stamp.isEmpty()&&stamp!=r["stamp"]){r["stamp"]=stamp;model->update(i);}
        }
    });poll->start();
    qApp->installEventFilter(this);updateFilter();
}
void ImageTrayDock::releaseResources(){qApp->removeEventFilter(this);}
QModelIndexList ImageTrayDock::selection() const{
    auto rows=view->selectionModel()->selectedRows();std::sort(rows.begin(),rows.end());
    for(auto& i:rows)i=proxy->mapToSource(i);return rows;
}
void ImageTrayDock::addGroup(QString name){if(!name.isEmpty()&&group->findText(name)<0)group->addItem(name);}
void ImageTrayDock::updateFilter(){
    proxy->invalidate();status->setText(QString("%1 项 · 选中 %2").arg(proxy->rowCount()).arg(selection().size()));
}
void ImageTrayDock::index(QString path,QString name,int frame){
    path=QFileInfo(path).absoluteFilePath();
    for(auto& r:model->rows)if(r["path"]==path&&r.value("representativeFrame",1).toInt()==frame)return;
    model->add({{"id",uuid()},{"path",path},{"alias",name.isEmpty()?QFileInfo(path).fileName():name},{"representativeFrame",frame},
        {"groupId",group->currentIndex()?group->currentText():QString()}});
}
void ImageTrayDock::refresh(){
    for(int i=0;i<model->rows.size();++i){
        auto& r=model->rows[i];auto* w=host.documents->byId(r["documentId"].toString());if(!w)continue;
        auto old=r;
        if(!pathOf(w).isEmpty())r["path"]=pathOf(w);
        r["alias"]=w->windowTitle();r["revision"]=w->property("revisionId");
        r["sleeping"]=w->property("sleeping");r["paneId"]=PaneRegistry::id(w);
        r["hidden"]=!w->isVisible()&&w->property("stashed").toBool();
        if(r!=old)model->update(i);
    }
    status->setText(QString("%1 项 · 选中 %2").arg(proxy->rowCount()).arg(selection().size()));
}
void ImageTrayDock::hideDocument(QMdiSubWindow* w){
    if(w->property("animationPath").isValid()){
        if(auto* play=w->findChild<QPushButton*>("previewPlay");play&&play->text().contains("暂停"))play->click();
    }
    if(host.panes->commitMove(PaneRegistry::id(w),{DockLayout::Hide}))w->setProperty("stashed",true);
    if(host.lastAsset==w&&!w->isVisible()){
        host.lastAsset=nullptr;
        const auto windows=host.workspaceWindows();
        for(auto i=windows.crbegin();i!=windows.crend();++i)if(dynamic_cast<AssetWindow*>(*i)&&(*i)->isVisible()){host.lastAsset=*i;break;}
        host.syncAssets();
    }
}
void ImageTrayDock::stash(QMdiSubWindow* w,bool reveal){
    if(!w||pathOf(w).isEmpty())return;
    auto id=w->property("documentId").toString();int row=-1;
    for(int i=0;i<model->rows.size();++i)if(model->rows[i]["documentId"]==id){row=i;break;}
    if(row<0){
        row=model->rows.size();
        model->add({{"id",uuid()},{"documentId",id},{"paneId",PaneRegistry::id(w)},{"path",pathOf(w)},{"alias",w->windowTitle()},
            {"groupId",group->currentIndex()?group->currentText():QString()},{"representativeFrame",qMax(1,w->property("displayedFrame").toInt())}});
    }
    model->rows[row]["lastAccess"]=QDateTime::currentSecsSinceEpoch();
    if(hide->isChecked()&&w->isVisible())hideDocument(w);
    if(reveal)host.showPanel("image-tray");
    refresh();view->setCurrentIndex(proxy->mapFromSource(model->index(row)));
}
void ImageTrayDock::wake(QString id){
    for(auto& r:model->rows)if(r["id"]==id){
        auto* w=host.documents->byId(r["documentId"].toString());
        if(!w){
            auto path=r["path"].toString();if(!QFileInfo::exists(path)){status->setText("素材已移动，请右键重新链接");return;}
            if(QStringList{"gif","mp4"}.contains(QFileInfo(path).suffix().toLower()))w=host.openAnimation(path);
            else{host.openAsset(path);w=host.assetWindow(path);}
            if(!w)return;r["documentId"]=w->property("documentId");
            if(auto* number=w->findChild<QSpinBox*>("frameNumber");number&&r["representativeFrame"].toInt()>1)
                if(auto* asset=dynamic_cast<AssetWindow*>(w))asset->display(pathOf(w),r["representativeFrame"].toInt());
        }
        r["lastAccess"]=QDateTime::currentSecsSinceEpoch();host.activateDocument(w);refresh();return;
    }
}
void ImageTrayDock::sleep(QString id){
    if(processingQueuedOrRunning()){status->setText("计算完成后可休眠");return;}
    for(auto& r:model->rows)if(r["id"]==id){
        auto* w=dynamic_cast<AssetWindow*>(host.documents->byId(r["documentId"].toString()));
        if(!w||!w->hibernate||w->property("sleeping").toBool()||w->property("editingLayer").toBool())return;
        if(w->isVisible())hideDocument(w);
        if(!w->isVisible())w->hibernate();refresh();return;
    }
}
void ImageTrayDock::showCompare(){
    QVariantList rows;
    for(auto idx:selection()){
        auto row=idx.data(Qt::UserRole).toMap();
        if(auto* w=host.documents->byId(row["documentId"].toString()))row["manifest"]=w->property("manifest");
        rows<<row;
    }
    if(rows.size()<2||rows.size()>4){status->setText("请选择 2 至 4 项");return;}
    host.openSubWindow(new CompareView(rows),"版本比较",{880,570})->setObjectName("compareWindow");
}
void ImageTrayDock::removeSelected(){
    auto indices=selection();
    for(auto i=indices.crbegin();i!=indices.crend();++i){
        auto r=model->rows[i->row()];if(r["hidden"].toBool())wake(r["id"].toString());
        model->erase(i->row());
    }
    refresh();
}
void ImageTrayDock::openMenu(QPoint point){
    auto selected=selection();if(selected.isEmpty())return;
    int i=selected.first().row();auto r=model->rows[i];auto path=r["path"].toString();auto id=r["id"].toString();
    QMenu menu;
    auto change=[=,this](QString key,QVariant value){for(auto idx:selected){model->rows[idx.row()][key]=value;model->update(idx.row());}};
    menu.addAction("唤回",this,[=,this]{wake(id);});
    menu.addAction("加入对比",this,[this]{showCompare();});
    menu.addAction("月面分块拼接…",this,[=,this]{
        QStringList paths;for(auto index:selected)paths<<model->rows[index.row()]["path"].toString();
        host.openLunarMosaic(paths);
    });
    menu.addAction("切换星标",this,[=]{change("starred",!r["starred"].toBool());});
    menu.addAction("颜色标签…",this,[=,this]{auto color=QColorDialog::getColor(Qt::yellow,this);if(color.isValid())change("colorTag",color.name());});
    auto* groups=menu.addMenu("移至分组");
    for(int j=0;j<group->count();++j)groups->addAction(j?group->itemText(j):"未分组",this,[=,this]{change("groupId",j?group->itemText(j):QString());});
    menu.addAction("上移",this,[=,this]{model->shift(i,i-1);});
    menu.addAction("下移",this,[=,this]{model->shift(i,i+1);});
    menu.addAction("更换代表帧…",this,[=,this]{
        bool ok;int f=QInputDialog::getInt(this,"代表帧","仅更换卡片预览",r["representativeFrame"].toInt(),1,r.value("frames",1).toInt(),1,&ok);
        if(ok){model->rows[i]["representativeFrame"]=f;model->update(i);}
    });
    menu.addAction("展开为单帧列表",this,[this,path]{
        auto* watcher=new QFutureWatcher<QStringList>(this);
        connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher]{
            auto paths=watcher->result();watcher->deleteLater();for(auto& p:paths)index(p);refresh();
        });
        watcher->setFuture(QtConcurrent::run([path]{
            QStringList result;try{for(auto& file:solar::sequenceImagePaths(path.toStdWString()))result<<QString::fromStdWString(file.wstring());}catch(...){}
            return result;
        }));
    });
    menu.addAction("定位原文件",this,[path]{QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));});
    menu.addAction("重新加载",this,[this]{model->scheduler.reset();view->viewport()->update();});
    menu.addAction("重新链接…",this,[=,this]{
        auto file=QFileDialog::getOpenFileName(this,"定位已移动的素材");if(file.isEmpty())return;
        auto& row=model->rows[i];row.remove("documentId");row["path"]=file;row["alias"]=QFileInfo(file).fileName();model->update(i);
    });
    menu.addAction("立即休眠",this,[=,this]{sleep(id);});
    menu.addAction("移出收纳",this,&ImageTrayDock::removeSelected);
    menu.exec(view->viewport()->mapToGlobal(point));
}
bool ImageTrayDock::eventFilter(QObject* object,QEvent* event){
    auto type=event->type();
    if(object==view&&type==QEvent::KeyPress){
        auto key=static_cast<QKeyEvent*>(event)->key();
        if(key==Qt::Key_Return||key==Qt::Key_Enter){wake(view->currentIndex().data(Qt::UserRole).toMap()["id"].toString());return true;}
        if(key==Qt::Key_Delete){removeSelected();return true;}
    }
    if(type!=QEvent::DragEnter&&type!=QEvent::DragMove&&type!=QEvent::Drop)return false;
    auto* e=static_cast<QDropEvent*>(event);
    if(object==view->viewport()||object==view){
        if(!e->mimeData()->hasUrls())return false;
        if(type==QEvent::Drop){
            for(auto url:e->mimeData()->urls())if(url.isLocalFile()){
                auto path=url.toLocalFile();
                if(auto* w=host.assetWindow(path);w&&e->mimeData()->hasFormat(assetDragMime))stash(w,false);
                else if(isImage(path)||isSequence(path)||QStringList{"gif","mp4"}.contains(QFileInfo(path).suffix().toLower()))index(path);
            }
            refresh();
        }
        e->setDropAction(Qt::CopyAction);e->accept();return true;
    }
    if(e->source()!=view||!e->mimeData()->hasFormat(trayMime))return false;
    auto* widget=qobject_cast<QWidget*>(object);if(!widget)return false;
    auto* d=qobject_cast<QMdiArea*>(widget->parentWidget());
    auto* bar=qobject_cast<QTabBar*>(widget);
    if((!d||!host.panes->desk(PaneRegistry::id(d)))&&(!bar||bar->objectName()!="dockTabs"))return false;
    if(type==QEvent::Drop){
        auto key=bar?bar->tabData(bar->currentIndex()).toString():PaneRegistry::id(d);
        for(auto idx:selection()){
            auto id=idx.data(Qt::UserRole).toMap()["id"].toString();wake(id);
            auto* w=host.documents->byId(idx.data(Qt::UserRole).toMap()["documentId"].toString());if(!w)continue;
            if(bar)host.panes->commitMove(PaneRegistry::id(w),{DockLayout::Tab,key,DockLayout::location(host.panes->snapshot(),key).host});
            else host.panes->commitMove(PaneRegistry::id(w),{DockLayout::Free,key,{},-1,QRect(e->position().toPoint(),w->size())});
        }
    }
    e->setDropAction(Qt::CopyAction);e->accept();return true;
}
QVariantMap ImageTrayDock::save(QDir base) const{
    QVariantList items,groups;
    for(int i=1;i<group->count();++i)groups<<QVariantMap{{"id",group->itemText(i)},{"name",group->itemText(i)}};
    for(auto r:model->rows){
        auto path=r["path"].toString();auto rel=base.relativeFilePath(path);
        if(!rel.startsWith("../"))r["path"]=rel;
        for(auto key:{"revision","failed","stamp","sleeping","lastAccess"})r.remove(key);
        items<<r;
    }
    return {{"version",1},{"groups",groups},{"items",items},{"hideOnStash",hide->isChecked()},{"viewMode",grid->isChecked()?"list":"grid"}};
}
void ImageTrayDock::load(QVariantMap data,QDir base,const QHash<QString,QString>& map){
    if(data["version"]!=1)return;
    hide->setChecked(data.value("hideOnStash",true).toBool());grid->setChecked(data["viewMode"]=="list");
    for(auto item:data["groups"].toList())addGroup(item.toMap()["name"].toString());
    for(auto item:data["items"].toList()){
        auto r=item.toMap();auto path=r["path"].toString();if(path.isEmpty())continue;
        r["path"]=QDir::cleanPath(base.absoluteFilePath(path));r["documentId"]=map.value(r["documentId"].toString());
        if(auto* w=host.documents->byId(r["documentId"].toString());w&&r["hidden"].toBool())w->setProperty("stashed",true);
        if(std::any_of(model->rows.cbegin(),model->rows.cend(),[&](auto& row){return row["id"]==r["id"];}))r["id"]=uuid();
        model->add(r);
    }
    refresh();
}