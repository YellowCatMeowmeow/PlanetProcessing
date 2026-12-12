
#include "history_dock.h"
#include "workspace.h"
#include "workspace_state.h"
#include <QtWidgets>
HistoryDock::HistoryDock(Workspace& host){
    auto* box=new QVBoxLayout(this);auto* name=new QLabel;box->addWidget(name);
    auto* list=new QListWidget;list->setObjectName("revisionList");box->addWidget(list,1);
    auto* actions=new QHBoxLayout;box->addLayout(actions);
    auto* add=new QPushButton("新建快照");add->setObjectName("newSnapshot");actions->addWidget(add);
    auto* rename=new QPushButton("重命名");actions->addWidget(rename);auto* del=new QPushButton("移除快照");actions->addWidget(del);
    auto current=[&host]{return dynamic_cast<AssetWindow*>(host.currentDocument());};
    auto refresh=[=]{
        list->clear();auto* w=current();name->setText(w?w->windowTitle():"无活动图像");add->setEnabled(w);if(!w)return;
        for(auto r:w->history)list->addItem(r.title);
        for(auto snap:w->property("snapshots").toList())list->addItem("★ "+snap.toMap()["title"].toString());
        list->setCurrentRow(w->revision);
    };
    connect(&host,&Workspace::assetSelectionChanged,this,refresh);
    connect(&host,&Workspace::documentPixelsChanged,this,refresh);
    auto edit=[=,this](int action){
        QPointer<AssetWindow> doc=current();if(!doc)return;auto snaps=doc->property("snapshots").toList();
        int i=list->currentRow()-int(doc->history.size());if(action!=0&&(i<0||i>=snaps.size()))return;
        if(action==2)snaps.removeAt(i);else{
            auto entry=action?snaps[i].toMap():QVariantMap{{"path",doc->property("asset")},{"frame",doc->property("displayedFrame")},
                {"layers",doc->property("layers")},{"active",doc->property("targetLayerId")},{"title",doc->windowTitle()}};
            auto title=QInputDialog::getText(this,"命名快照","名称",QLineEdit::Normal,entry["title"].toString()).trimmed();
            if(!doc||title.isEmpty())return;entry["title"]=title;if(action)snaps[i]=entry;else snaps<<entry;
        }
        doc->setProperty("snapshots",snaps);refresh();
    };
    connect(add,&QPushButton::clicked,this,[edit]{edit(0);});connect(rename,&QPushButton::clicked,this,[edit]{edit(1);});
    connect(del,&QPushButton::clicked,this,[edit]{edit(2);});
    connect(list,&QListWidget::itemDoubleClicked,this,[=,&host](QListWidgetItem* item){
        auto* doc=current();if(!doc)return;int i=list->row(item);
        if(i>=doc->history.size()){
            auto snap=doc->property("snapshots").toList().value(i-doc->history.size()).toMap();if(!QFileInfo::exists(snap["path"].toString()))return;
            i=doc->history.size();doc->history.push_back({snap["path"].toString(),snap["title"].toString(),snap["frame"].toInt(),snap["layers"].toList(),snap["active"].toString()});
        }
        host.showRevision(doc,i);
    });refresh();
}