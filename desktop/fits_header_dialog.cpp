#include "workspace.h"
#include "preview_client.h"
#include "processing_queue.h"
#include <QtWidgets>
#include <QJsonArray>
#include <QJsonObject>

void Workspace::showFitsHeader(const QString& path,int frame){
    auto* pane=new QWidget;pane->setObjectName("fitsHeaderViewer");
    auto* layout=new QVBoxLayout(pane);
    auto* top=new QHBoxLayout;layout->addLayout(top);
    auto* filter=new QLineEdit;filter->setPlaceholderText("筛选关键字、值或注释…");filter->setClearButtonEnabled(true);
    filter->setObjectName("fitsHeaderFilter");
    auto* rawToggle=new QCheckBox("原始 80 字符卡片");rawToggle->setObjectName("fitsHeaderRaw");
    auto* copyAll=new QPushButton("复制全部");
    top->addWidget(filter,1);top->addWidget(rawToggle);top->addWidget(copyAll);
    auto* stack=new QStackedWidget;layout->addWidget(stack,1);
    auto* table=new QTableWidget(0,3);table->setObjectName("fitsHeaderTable");
    table->setHorizontalHeaderLabels({"关键字","值","注释"});
    table->setAlternatingRowColors(true);table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    auto* rawView=new QPlainTextEdit;rawView->setReadOnly(true);rawView->setObjectName("fitsHeaderRawText");
    QFont monospace;
    monospace.setFamilies(QFontDatabase::systemFont(QFontDatabase::FixedFont).families());
    rawView->setFont(monospace);
    stack->addWidget(table);stack->addWidget(rawView);
    auto* status=new QLabel("正在读取 FITS 头…");status->setTextFormat(Qt::PlainText);status->setWordWrap(true);
    layout->addWidget(status);
    auto* win=openSubWindow(pane,"FITS 头 · "+assetName(path),{680,440});
    auto cards=std::make_shared<QStringList>();
    auto applyFilter=[=]{
        const auto q=filter->text().trimmed();
        for(int r=0;r<table->rowCount();++r){
            bool match=q.isEmpty();
            for(int c=0;!match&&c<3;++c)if(auto* it=table->item(r,c))match=it->text().contains(q,Qt::CaseInsensitive);
            table->setRowHidden(r,!match);
        }
    };
    connect(filter,&QLineEdit::textChanged,pane,applyFilter);
    connect(rawToggle,&QCheckBox::toggled,pane,[stack](bool raw){stack->setCurrentIndex(raw?1:0);});
    connect(copyAll,&QPushButton::clicked,pane,[this,cards]{
        if(!cards->isEmpty()){QApplication::clipboard()->setText(cards->join('\n'));note("已复制 FITS 头卡片");}
    });
    const auto reqId=previewClient->send({{"op","inspect"},{"path",path},{"kind","fits-header"},{"frame",frame}},
        [pane=QPointer<QWidget>(pane),win=QPointer<QMdiSubWindow>(win),table,rawView,status,cards,applyFilter](const QJsonObject& reply){
            if(!pane||!win)return;
            if(!reply.value("ok").toBool()){
                status->setText("无法读取 FITS 头："+reply.value("error").toString("此素材不是 FITS 格式"));
                win->setProperty("loaded",false);return;
            }
            const auto arr=reply["cards"].toArray();
            cards->clear();
            table->setRowCount(int(arr.size()));
            for(int i=0;i<arr.size();++i){
                const auto card=arr[i].toString();
                cards->append(card);
                const auto key=card.left(8).trimmed();
                QString val,comment;
                if(card.size()>=10&&card.mid(8,2)=="= "){
                    const auto rest=card.mid(10);
                    int slash=-1;bool inQuote=false;
                    for(int k=0;k<rest.size();++k){
                        if(rest[k]=='\'')inQuote=!inQuote;
                        else if(rest[k]=='/'&&!inQuote){slash=k;break;}
                    }
                    val=(slash>=0?rest.left(slash):rest).trimmed();
                    if(slash>=0)comment=rest.mid(slash+1).trimmed();
                }else{
                    val=card.mid(8).trimmed();
                }
                table->setItem(i,0,new QTableWidgetItem(key));
                table->setItem(i,1,new QTableWidgetItem(val));
                table->setItem(i,2,new QTableWidgetItem(comment));
            }
            rawView->setPlainText(cards->join('\n'));
            status->setText(QString("共 %1 张主头卡片 · %2").arg(arr.size()).arg(reply["path"].toString()));
            applyFilter();
            win->setProperty("loaded",true);
        });
    connect(pane,&QObject::destroyed,previewClient,[client=previewClient,reqId]{client->cancel(reqId);});
}
QDockWidget* createProcessingQueueDock(QMainWindow* parent){
    auto* dock=new QDockWidget("计算队列",parent);dock->setObjectName("processingQueueDock");
    dock->setAllowedAreas(Qt::LeftDockWidgetArea|Qt::RightDockWidgetArea|Qt::BottomDockWidgetArea);
    auto* pane=new QWidget;auto* layout=new QVBoxLayout(pane);
    auto* table=new QTableWidget(0,3);table->setObjectName("processingQueueTable");
    table->setHorizontalHeaderLabels({"任务","目标文件","状态"});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(2,QHeaderView::ResizeToContents);
    auto* summary=new QLabel;auto* stop=new QPushButton("取消所选排队项");stop->setObjectName("cancelQueuedTask");
    auto* footer=new QHBoxLayout;footer->addWidget(summary,1);footer->addWidget(stop);
    layout->addWidget(table);layout->addLayout(footer);dock->setWidget(pane);
    auto& queue=ProcessingQueue::instance();
    auto selection=[=]{return table->item(table->currentRow(),0);};
    auto checkSelection=[=]{
        const auto* row=selection();
        stop->setEnabled(row&&row->data(Qt::UserRole+1).toBool());
        stop->setText(row&&row->data(Qt::UserRole+2).toBool()?"停止所选运行任务":"取消所选排队项");
    };
    const auto refresh=[=,&queue]{
        const auto* previous=selection();
        const auto selected=previous?previous->data(Qt::UserRole).toULongLong():0;
        const auto tasks=queue.tasks();
        table->setRowCount(tasks.size());
        int running=0,selectedRow=-1;
        for(int i=0;i<tasks.size();++i){
            const auto& task=tasks[i];
            auto* name=new QTableWidgetItem(task.name);
            name->setData(Qt::UserRole,QVariant::fromValue(task.id));name->setData(Qt::UserRole+1,task.canCancel);
            name->setData(Qt::UserRole+2,task.running);
            auto* file=new QTableWidgetItem(QFileInfo(task.target).fileName());file->setToolTip(task.target);
            table->setItem(i,0,name);table->setItem(i,1,file);
            table->setItem(i,2,new QTableWidgetItem(task.running?"运行中":"等待中"));
            if(task.running)++running;
            if(task.id==selected)selectedRow=i;
        }
        table->setCurrentCell(selectedRow,selectedRow<0?-1:0);
        summary->setText(tasks.isEmpty()?QString("没有计算任务"):QString("运行 %1 · 等待 %2").arg(running).arg(tasks.size()-running));
        checkSelection();
    };
    QObject::connect(&queue,&ProcessingQueue::tasksChanged,dock,refresh);
    QObject::connect(table,&QTableWidget::itemSelectionChanged,dock,checkSelection);
    QObject::connect(stop,&QPushButton::clicked,dock,[selection,&queue]{
        if(const auto* row=selection())queue.requestCancellation(row->data(Qt::UserRole).toULongLong());
    });
    refresh();
    return dock;
}
