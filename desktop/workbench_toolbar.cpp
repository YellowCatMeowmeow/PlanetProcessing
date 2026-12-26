#include "workspace.h"
#include "appearance.h"
#include "workspace_layout.h"
#include <QtWidgets>

namespace {
// Original 24-unit line icons. Generate both normal and high-DPI pixmaps
// using the active palette, including the red observing theme.
QIcon symbol(const QString& path,const QColor& ink){
    QIcon icon;
    for(int size:{20,40,60}){
        auto svg=QString("<svg xmlns='http://www.w3.org/2000/svg' width='%1' height='%1' viewBox='0 0 24 24'>"
            "<path stroke='%2' stroke-width='1.8' stroke-linecap='round' stroke-linejoin='round' fill='none' d='%3'/></svg>")
            .arg(size).arg(ink.name(),path);
        auto pix=QPixmap::fromImage(QImage::fromData(svg.toUtf8(),"SVG"));
        if(!pix.isNull())icon.addPixmap(pix);
    }
    return icon;
}
struct Command {QString id,group,path;QAction* action;bool initial;};
class Strip final : public QObject {
public:
    QToolBar* bar;
    QSettings& settings;
    QList<Command> entries;
    QStringList order,hidden;
    bool labels=false;
    Strip(QToolBar* b,QSettings& s):QObject(b),bar(b),settings(s){}
    void add(QString id,QString group,QString path,QAction* action,bool initial=true){
        action->setProperty("commandId",id);
        QString shortcut=action->shortcut().toString(QKeySequence::NativeText);
        action->setToolTip(action->text().remove('&')+(shortcut.isEmpty()?QString():"  ("+shortcut+")"));
        entries.append({id,group,path,action,initial});
    }
    void defaults(){
        order.clear();hidden.clear();labels=false;
        for(const auto& e:entries){order<<e.id;if(!e.initial)hidden<<e.id;}
    }
    void load(){
        defaults();
        auto saved=settings.value("toolbar/order").toStringList();
        if(!saved.isEmpty()){
            QStringList next;
            for(auto id:saved)if(order.contains(id)&&!next.contains(id))next<<id;
            auto excluded=settings.value("toolbar/hidden").toStringList();
            for(auto id:order)if(!next.contains(id)){next<<id;if(hidden.contains(id))excluded<<id;}
            order=next;hidden=excluded;labels=settings.value("toolbar/labels",false).toBool();
        }
        draw();
    }
    const Command& command(QString id)const{
        return *std::find_if(entries.begin(),entries.end(),[&](const Command& e){return e.id==id;});
    }
    void recolor(){
        for(const auto& e:entries)e.action->setIcon(symbol(e.path,bar->palette().windowText().color()));
    }
    void draw(){
        bar->setUpdatesEnabled(false);
        for(auto* a:bar->actions()){
            if(auto* w=bar->widgetForAction(a);w&&w->objectName()=="toolbarGrip")continue;
            bar->removeAction(a);
            if(a->isSeparator())a->deleteLater();
        }
        bar->setToolButtonStyle(labels?Qt::ToolButtonTextBesideIcon:Qt::ToolButtonIconOnly);
        bar->setIconSize({20,20});recolor();
        QString group;
        for(const auto& id:order){
            if(hidden.contains(id))continue;
            const auto& e=command(id);
            if(!group.isEmpty()&&group!=e.group)bar->addSeparator();
            group=e.group;bar->addAction(e.action);
            if(auto* btn=bar->widgetForAction(e.action)){
                btn->setObjectName("toolbar-"+id);btn->setAccessibleName(e.action->text());
            }
        }
        bar->setUpdatesEnabled(true);
    }
    void edit(){
        QDialog dlg(bar);dlg.setObjectName("toolbarEditor");dlg.setWindowTitle("自定义工具栏");dlg.resize(450,580);
        auto* box=new QVBoxLayout(&dlg);
        box->addWidget(new QLabel("勾选常用按钮，拖动调整顺序。分隔线随工具类别自动排列。"));
        auto* list=new QListWidget;list->setObjectName("toolbarCommands");box->addWidget(list);
        list->setDragDropMode(QAbstractItemView::InternalMove);list->setDefaultDropAction(Qt::MoveAction);
        list->setAlternatingRowColors(true);list->setSpacing(1);
        auto* text=new QCheckBox("图标旁显示名称");text->setChecked(labels);box->addWidget(text);
        auto fill=[&](bool reset){
            list->clear();
            auto row=[&](const Command& e,bool visible){
                auto* item=new QListWidgetItem(e.action->icon(),e.group+"   /   "+e.action->text(),list);
                item->setData(Qt::UserRole,e.id);item->setCheckState(visible?Qt::Checked:Qt::Unchecked);
                item->setFlags(item->flags()&~Qt::ItemIsDropEnabled);
            };
            if(reset){for(const auto& e:entries)row(e,e.initial);text->setChecked(false);}
            else for(auto id:order)row(command(id),!hidden.contains(id));
            list->setCurrentRow(0);
        };
        fill(false);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");
        buttons->button(QDialogButtonBox::Ok)->setText("确定");box->addWidget(buttons);
        for(int delta:{-1,1}){
            auto* btn=buttons->addButton(delta<0?"上移":"下移",QDialogButtonBox::ActionRole);
            btn->setObjectName(delta<0?"toolbarUp":"toolbarDown");
            connect(btn,&QPushButton::clicked,&dlg,[list,delta]{
                int i=list->currentRow(),j=i+delta;if(i<0||j<0||j>=list->count())return;
                list->insertItem(j,list->takeItem(i));list->setCurrentRow(j);
            });
        }
        connect(buttons->addButton("恢复默认",QDialogButtonBox::ResetRole),&QPushButton::clicked,&dlg,[&]{fill(true);});
        connect(buttons,&QDialogButtonBox::accepted,&dlg,&QDialog::accept);
        connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
        if(!dlg.exec())return;
        order.clear();hidden.clear();labels=text->isChecked();
        for(int i=0;i<list->count();++i){
            auto* item=list->item(i);auto id=item->data(Qt::UserRole).toString();
            order<<id;if(item->checkState()!=Qt::Checked)hidden<<id;
        }
        settings.setValue("toolbar/order",order);settings.setValue("toolbar/hidden",hidden);
        settings.setValue("toolbar/labels",labels);draw();
    }
};
}

void Workspace::setupToolbar(QToolBar* bar,QMenu* menu,const QList<QAction*>& actions){
    auto* strip=new Strip(bar,settings);
    auto command=[this,bar](QString name,std::function<void()> run){
        auto* a=new QAction(name,bar);connect(a,&QAction::triggered,this,std::move(run));return a;
    };
    auto asset=[this,command](QString name,QString button){
        return command(name,[this,button]{
            if(lastAsset&&lastAsset->isVisible())
                if(auto* b=lastAsset->findChild<QAbstractButton*>(button)){b->click();return;}
            note("请先激活要查看的图像");
        });
    };
    auto panel=[this,command](QString name,QString id){
        return command(name,[this,id]{showPanel(id);});
    };
    strip->add("open","文件","M3 19V5h7l2 3h8v3M3 19l3-8h16l-3 8z",actions[0]);
    strip->add("sequence","文件","M3 4h14v12H3z M7 20h14V8 M6 8l6 2-6 3z",actions[1]);
    strip->add("workspace","文件","M3 5h18v14H3z M3 9h18 M9 9v10",actions[2],false);
    strip->add("save","文件","M4 3h13l4 4v14H4z M8 3v6h8V3 M8 21v-8h9v8",actions[3]);
    strip->add("undo","编辑","M4 10h10q7 0 6 6t-7 4 M9 5l-5 5 5 5",actions[4]);
    strip->add("redo","编辑","M20 10H10Q3 10 4 16t7 4 M15 5l5 5-5 5",actions[5]);
    strip->add("history","编辑","M3 10a9 9 0 1 1 2 8 M3 4v6h6 M12 7v6l4 2",panel("历史与快照","history-dock"));
    const QString lens="M18 10a8 8 0 1 1-16 0a8 8 0 1 1 16 0 M16 16l6 6 M6 10h8";
    strip->add("out","视图",lens,asset("缩小  −","zoomOut"));
    strip->add("in","视图",lens+" M10 6v8",asset("放大  +","zoomIn"));
    strip->add("actual","视图","M3 9l3-3v12 M18 9l3-3v12 M12 9v1 M12 15v1",asset("原始像素  1","zoomActual"));
    strip->add("fit","视图","M3 9V3h6 M15 3h6v6 M21 15v6h-6 M9 21H3v-6 M7 8h10v8H7z",asset("适应窗口  0","zoomFit"));
    strip->add("link","视图","M10 7l2-2a5 5 0 0 1 7 7l-3 3 M14 17l-2 2a5 5 0 0 1-7-7l3-3 M8 16l8-8",asset("同步缩放","linkView"));
    strip->add("stf","显示","M3 3v18h18 M5 18C14 17 8 6 21 5 M16 11h5 M18.5 8.5v5",asset("自动 STF / 切换显示拉伸  Ctrl+A","assetStf"));
    strip->add("histogram","显示","M3 4v16h18 M6 17v-4 M10 17V6 M14 17V9 M18 17v-6",panel("直方图与像素探针","histogram-dock"));
    strip->add("layers","显示","M2 8l10-5 10 5-10 5z M3 12l9 5 9-5 M3 16l9 5 9-5",panel("图层与蒙版","layers-dock"));
    strip->add("tray","显示","M3 13l3-9h12l3 9v7H3z M3 13h5l2 3h4l2-3h5",panel("图像收纳与对比","image-tray"));
    strip->add("images","流程","M3 4h14v13H3z M3 15l5-6 4 4 2-2 3 3 M7 21h14V8",actions[6]);
    strip->add("programs","流程","M3 6h6v5H3z M15 13h6v5h-6z M9 8h9v5 M6 11v5h9",actions[7]);
    strip->add("solar","流程","M17 12a5 5 0 1 1-10 0a5 5 0 1 1 10 0 M12 2v2 M12 20v2 M2 12h2 M20 12h2 M5 5l1 1 M18 18l1 1 M5 19l1-1 M18 6l1-1",command("太阳序列后期与延时",[this]{openTool(*findTool("script-solar-timelapse"));}));
    strip->add("queue","流程","M3 5h2 M9 5h12 M3 12h2 M9 12h12 M3 19h2 M9 19h12",panel("计算队列","processing-queue"));
    strip->add("tile","工作台","M3 4h18v16H3z M12 4v16 M3 12h18",actions[8]);
    strip->add("floating","工作台","M3 8h13v13H3z M8 5V3h13v13h-2 M10 14L21 3 M14 3h7v7",findChild<QAction*>("toggleFloatingDesk"));
    strip->add("theme","工作台","M21 12a9 9 0 1 1-18 0a9 9 0 1 1 18 0 M12 3q-8 9 0 18z",actions[9]);
    strip->add("stack","流程","M3 8l9-5 9 5-9 5z M3 12l9 5 9-5 M3 16l9 5 9-5",command("序列叠加",[this]{openStackingWorkspace();}));
    strip->add("finish","流程","M4 5h16 M4 12h16 M4 19h16 M8 2v6 M16 9v6 M10 16v6",findChild<QAction*>("openFinishing"));
    strip->add("logs","工作台","M3 20V5h6l3 3h9v12z M8 14h8",actions[11]);
    strip->add("results","工作台","M3 20V5h6l3 3h9v12z M8 14h8 M13 11l3 3-3 3",actions[10]);
    auto* edit=menu->addAction("自定义工具栏…",strip,[strip]{strip->edit();});
    edit->setObjectName("customizeToolbar");
    bar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(bar,&QToolBar::customContextMenuRequested,strip,[strip]{strip->edit();});
    connect(appearance,&AppearanceManager::changed,strip,[strip]{strip->recolor();});
    strip->load();
}
