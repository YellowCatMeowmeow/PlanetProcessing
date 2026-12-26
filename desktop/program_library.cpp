#include "workspace.h"
#include "tool_icon_registry.h"
#include "tool_icon_dialog.h"
#include "workspace_support.h"
#include "catalog_consolidation.h"
#include <QtWidgets>

namespace {
class LibrarySearch final : public QLineEdit {
    QList<bool> expanded;
    QTreeWidgetItem* previous=nullptr;
    int scroll=0;
public:
    QList<QTreeWidgetItem*> hits;
    std::function<void(int)> navigate;

    void rememberTree(QTreeWidget* tree){
        if(!expanded.isEmpty())return;
        previous=tree->currentItem();
        scroll=tree->verticalScrollBar()->value();
        for(int i=0;i<tree->topLevelItemCount();++i)expanded<<tree->topLevelItem(i)->isExpanded();
    }
    void restoreTree(QTreeWidget* tree){
        if(expanded.isEmpty())return;
        tree->setCurrentItem(previous);
        for(int i=0;i<expanded.size();++i)tree->topLevelItem(i)->setExpanded(expanded[i]);
        tree->verticalScrollBar()->setValue(scroll);
        expanded.clear();
    }
protected:
    void keyPressEvent(QKeyEvent* event) override{
        if(event->modifiers()==Qt::NoModifier&&!text().isEmpty()){
            switch(event->key()){
            case Qt::Key_Escape: clear();return;
            case Qt::Key_Down: navigate(1);return;
            case Qt::Key_Up: navigate(-1);return;
            }
        }
        QLineEdit::keyPressEvent(event);
    }
};

QString searchAliases(const QString& id){
    static const QHash<QString,QString> aliases{
        {"analyze","帧质量分析 按已有质量排名导出 导出优质帧"},
        {"disk-calibration","盘面自动测量 自动定标 轮廓拟合 盘面定标与特征叠印 盘面轮廓与经纬网测量 盘面经纬度 diskgrid"},
        {"derotate","修自转 去自转"},
        {"derotate-rgb","修自转 去自转"},
        {"derotate-stack","修自转 去自转"},
        {"derotate-windows","木星滑窗自转叠加 赤道仪 滑窗修自转 滑窗去自转"},
        {"derotate-combine","多图修自转"},
        {"script-derotation","多图修自转"},
        {"panel-notch","傅里叶去网格 去栅格 FFT 陷波"},
        {"solar-photometry","去薄云 薄云补偿 云影修正 亮度归一化 邻帧平场"},
        {"script-solar-timelapse","太阳后期 太阳延时 太阳延时摄影"},
        {"animate","延时摄影 延时导出 导出动图 GIF MP4"}
    };
    return aliases.value(id);
}
}

void Workspace::setupProgramLibrary(){
    auto* dock=new QDockWidget("处理程序库",this);dock->setObjectName("programLibraryDock");dock->setMinimumWidth(226);dock->setFeatures(QDockWidget::DockWidgetMovable|QDockWidget::DockWidgetFloatable);
    library=new QTreeWidget;library->setObjectName("processLibrary");library->setHeaderHidden(true);library->setIndentation(14);library->setIconSize({22,22});
    QMap<QString,QTreeWidgetItem*> groups;
    for(const auto& tool:containerTools()+scriptTools()+catalog()+observingTools()+QVector<Tool>{ephemerisTool(),ephemerisTableTool()}){
        if(isCompatibilityTool(tool.id))continue;
        const auto* family=modesFor(tool.id);
        if(family&&family->ids.first()!=tool.id)continue;
        if(!groups.contains(tool.group))groups[tool.group]=new QTreeWidgetItem(QStringList{tool.group});
        const auto name=family?family->title:tool.name;
        auto* item=new QTreeWidgetItem(groups[tool.group],{name});item->setData(0,Qt::UserRole,tool.id);item->setData(0,Qt::UserRole+1,tool.id);item->setIcon(0,icons->render(tool));item->setToolTip(0,name);
    }
    const QStringList order{"素材与标定","图像几何","分析与叠加","锐化与降噪","亮度与背景","颜色与通道",
                            "图像分析与测量","行星测量与自转","时间序列","观测与天体图鉴","脚本","容器"};
    for(const auto& name:order)if(auto* group=groups.take(name))library->addTopLevelItem(group);
    library->addTopLevelItems(groups.values());
    auto* palette=new QWidget;auto* column=new QVBoxLayout(palette);column->setContentsMargins(4,4,4,4);column->setSpacing(4);
    auto* search=new LibrarySearch;search->setObjectName("processSearch");search->setClearButtonEnabled(true);
    search->setPlaceholderText("搜索程序 · > 命令 · @ 素材");search->setToolTip("Ctrl+K 搜索处理程序，> 搜索菜单命令与布局，@ 搜索打开的素材\n↑↓ 选择，回车打开，Esc 清空并恢复程序库");search->setAccessibleName("搜索处理程序");
    auto* searchHint=new QLabel;searchHint->setObjectName("processSearchHint");searchHint->setTextFormat(Qt::PlainText);searchHint->hide();
    searchHint->setWordWrap(true);searchHint->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    auto* quick=new QToolButton;quick->setObjectName("quickPrograms");quick->setText("常用与最近");
    quick->setCheckable(true);quick->setArrowType(Qt::RightArrow);quick->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    auto* quickTabs=new QTabWidget;quickTabs->setMaximumHeight(160);quickTabs->hide();
    auto* favorites=new QListWidget;favorites->setObjectName("favoritePrograms");
    auto* recent=new QListWidget;recent->setObjectName("recentPrograms");
    quickTabs->addTab(favorites,"收藏");quickTabs->addTab(recent,"最近使用");
    column->addWidget(quick);column->addWidget(quickTabs);
    column->addWidget(search);column->addWidget(searchHint);column->addWidget(library,1);
    auto populate=[this](QListWidget* list,const QStringList& ids){
        list->clear();
        for(const auto& id:ids){
            const auto* tool=findTool(id);
            if(!tool)continue;
            auto* row=new QListWidgetItem(icons->render(*tool),tool->name,list);
            row->setData(Qt::UserRole,id);row->setToolTip(tool->name);
        }
    };
    auto refreshQuick=[=,this]{
        populate(favorites,settings.value("favoriteTools").toStringList());
        populate(recent,recentItems("recentTools"));
    };
    connect(this,&Workspace::programHistoryChanged,palette,refreshQuick);
    connect(quick,&QToolButton::toggled,quickTabs,[=](bool open){
        quick->setArrowType(open?Qt::DownArrow:Qt::RightArrow);quickTabs->setVisible(open);
    });
    connect(icons,&ToolIconRegistry::iconsChanged,palette,[=,this](const QString& id){
        const int size=appearance->current().treeSize();
        for(QAbstractItemView* view:QList<QAbstractItemView*>{library,recent,favorites})view->setIconSize({size,size});
        for(QTreeWidgetItemIterator it(library);*it;++it){
            const auto key=(*it)->data(0,Qt::UserRole).toString();
            if(id.isEmpty()||key==id)if(const auto* tool=findTool(key))(*it)->setIcon(0,icons->render(*tool));
        }
        refreshQuick();
    });
    refreshQuick();
    library->expandAll();dock->setWidget(palette);addDockWidget(Qt::LeftDockWidgetArea,dock);
    auto* focusSearch=new QShortcut(QKeySequence("Ctrl+K"),this);
    connect(focusSearch,&QShortcut::activated,this,[this,search]{showPanel("program-library");search->setFocus();search->selectAll();});
    auto* matches=new QListWidget;matches->setObjectName("workspaceSearchMatches");matches->hide();column->addWidget(matches,1);
    auto invoke=[this,search](QListWidgetItem* item){
        if(!item)return;
        auto path=item->data(Qt::UserRole).toString();
        QPointer<QAction> command=item->data(Qt::UserRole+1).value<QPointer<QAction>>();
        search->clear();
        if(!path.isEmpty())openAsset(path);
        else if(command&&command->isEnabled())command->trigger();
    };
    connect(matches,&QListWidget::itemActivated,this,invoke);
    search->navigate=[this,search,matches](int step){
        const bool flat=!matches->isHidden();
        const int count=flat?matches->count():int(search->hits.size());
        if(!count)return;
        const int index=flat?matches->currentRow():int(search->hits.indexOf(library->currentItem()));
        const int next=index<0?(step>0?0:count-1):(index+step+count)%count;
        if(flat)matches->setCurrentRow(next);
        else{
            auto* item=search->hits[next];item->parent()->setExpanded(true);
            library->setCurrentItem(item);library->scrollToItem(item);
        }
    };
    auto updateHint=[this,search,searchHint,matches]{
        const auto query=search->text().trimmed();
        if(query.isEmpty()){searchHint->hide();return;}
        const bool flat=!matches->isHidden();
        const int count=flat?matches->count():int(search->hits.size());
        const int index=flat?matches->currentRow():int(search->hits.indexOf(library->currentItem()));
        const QString kind=flat?(query.startsWith('>')?"命令":"素材"):"程序";
        QString hint;
        if(!count)hint="没有匹配的"+kind;
        else if(index<0)hint=QString("%1 共 %2 项 · ↑↓ 选择").arg(kind).arg(count);
        else{
            hint=QString("%1 %2/%3 · ↑↓ 选择，回车打开").arg(kind).arg(index+1).arg(count);
            if(!flat){
                const auto* row=search->hits[index];
                const auto* tool=findTool(row->data(0,Qt::UserRole).toString());
                if(tool&&modesFor(tool->id))hint+="\n当前模式 · "+programBaseName(tool->name).toString();
            }
        }
        searchHint->setText(hint);searchHint->show();
    };
    connect(library,&QTreeWidget::currentItemChanged,search,updateHint);
    connect(matches,&QListWidget::currentRowChanged,search,updateHint);
    connect(search,&QLineEdit::textChanged,this,[this,search,matches,updateHint](const QString& value){
        const auto query=value.simplified();
        const bool commands=query.startsWith('>'),media=query.startsWith('@');
        if(!query.isEmpty())search->rememberTree(library);
        search->hits.clear();
        library->setVisible(!commands&&!media);matches->setVisible(commands||media);matches->clear();
        if(commands||media){
            auto filter=query.mid(1).trimmed();
            if(commands){
                for(auto* menuAction:menuBar()->actions()){
                    auto* top=menuAction->menu();if(!top)continue;
                    std::function<void(QMenu*,QString)> add=[&](QMenu* m,QString caption){
                        for(auto* action:m->actions()){
                            if(action->isSeparator()||!action->isVisible()||action->text().isEmpty())continue;
                            auto text=caption+"  ›  "+action->text().remove('&');
                            if(action->menu()){add(action->menu(),text);continue;}
                            if(!action->isEnabled()||!text.contains(filter,Qt::CaseInsensitive))continue;
                            auto* row=new QListWidgetItem(text,matches);
                            row->setData(Qt::UserRole+1,QVariant::fromValue(QPointer<QAction>(action)));
                        }
                    };
                    add(top,menuAction->text());
                }
            }else for(auto path:assets())if(path.contains(filter,Qt::CaseInsensitive)||assetName(path).contains(filter,Qt::CaseInsensitive)){
                auto* row=new QListWidgetItem(assetName(path),matches);
                row->setToolTip(path);row->setData(Qt::UserRole,path);
            }
            if(matches->count())matches->setCurrentRow(0);
            updateHint();
            return;
        }
        const auto words=query.split(' ',Qt::SkipEmptyParts);QTreeWidgetItem* first=nullptr;
        int bestOverall=0;
        for(int i=0;i<library->topLevelItemCount();++i){
            auto* group=library->topLevelItem(i);bool any=false;
            for(int j=0;j<group->childCount();++j){
                auto* item=group->child(j);const auto id=item->data(0,Qt::UserRole+1).toString();
                const auto* family=modesFor(id);int bestMode=0;
                const auto entryName=item->text(0);
                const bool entryMatch=query==entryName||query==programBaseName(entryName);
                for(const auto& mode:family?family->ids:QStringList{id}){
                    const auto* t=findTool(mode);if(!t)continue;
                    const auto names=entryName+" "+t->name+" "+t->id+" "+t->command+" "+t->group+" "+searchAliases(t->id);
                    if(std::all_of(words.begin(),words.end(),[&](const auto& word){return names.contains(word,Qt::CaseInsensitive);})){
                        const bool exact=query.compare(programBaseName(t->name),Qt::CaseInsensitive)==0||
                            query.compare(t->name,Qt::CaseInsensitive)==0||query.compare(t->id,Qt::CaseInsensitive)==0;
                        const int score=exact?3:(entryMatch?2:1);
                        if(score>bestMode){item->setData(0,Qt::UserRole,mode);item->setIcon(0,icons->render(*t));bestMode=score;}
                    }
                }
                item->setHidden(!bestMode);
                if(bestMode>bestOverall){first=item;bestOverall=bestMode;}
                if(bestMode){any=true;if(!words.isEmpty())search->hits<<item;}
            }
            group->setHidden(!any);if(any&&!words.isEmpty())group->setExpanded(true);
        }
        if(!words.isEmpty()){
            library->setCurrentItem(first);
            if(first)library->scrollToItem(first);
        }else{
            search->restoreTree(library);
        }
        updateHint();
    });
    connect(search,&QLineEdit::returnPressed,this,[this,matches,invoke]{
        if(!matches->isHidden()){invoke(matches->currentItem());return;}
        auto* item=library->currentItem();if(item&&!item->isHidden())if(auto* t=findTool(item->data(0,Qt::UserRole).toString()))openLibraryTool(*t);
    });
    connect(library,&QTreeWidget::itemDoubleClicked,this,[this](QTreeWidgetItem* i,int){if(auto* t=findTool(i->data(0,Qt::UserRole).toString())) openLibraryTool(*t);});
    auto toolMenu=[this](const Tool* tool,QPoint position){
        if(!tool)return;
        const bool hasFavorite=settings.value("favoriteTools").toStringList().contains(tool->id);
        QMenu menu;menu.setObjectName("programLibraryMenu");
        auto* favorite=menu.addAction(hasFavorite?"取消收藏":"加入收藏",this,[this,id=tool->id,hasFavorite]{
            auto ids=settings.value("favoriteTools").toStringList();
            if(hasFavorite)ids.removeAll(id);else if(!ids.contains(id))ids.prepend(id);
            settings.setValue("favoriteTools",ids);
            emit programHistoryChanged();
        });
        favorite->setObjectName("toggleProgramFavorite");
        menu.addAction("固定到桌面",this,[this,tool]{pin(*tool,{},tool->name);});
        menu.addAction("自定义图标…",this,[this,tool]{editToolIcon(this,*icons,*tool);})->setObjectName("customizeProgramIcon");
        menu.exec(position);
    };
    library->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(library,&QTreeWidget::customContextMenuRequested,this,[this,toolMenu](QPoint p){
        if(auto* row=library->itemAt(p))
            toolMenu(findTool(row->data(0,Qt::UserRole).toString()),library->viewport()->mapToGlobal(p));
    });
    for(auto* list:{favorites,recent}){
        connect(list,&QListWidget::itemActivated,this,[this](QListWidgetItem* row){
            if(const auto* tool=findTool(row->data(Qt::UserRole).toString()))openLibraryTool(*tool);
        });
        list->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(list,&QListWidget::customContextMenuRequested,this,[list,toolMenu](QPoint p){
            if(auto* row=list->itemAt(p))
                toolMenu(findTool(row->data(Qt::UserRole).toString()),list->viewport()->mapToGlobal(p));
        });
    }
}
