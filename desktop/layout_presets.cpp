
#include "workspace_layout.h"
#include "workspace.h"
#include "workspace_paths.h"
#include <QtWidgets>
using namespace DockLayout;

namespace {
QString presetTitle(QString file){return QFileInfo(file).fileName().chopped(QString(".pplayout.json").size());}
QString askName(QWidget* owner,QString dir,QString initial){
    auto name=QInputDialog::getText(owner,"布局预设","预设名称",QLineEdit::Normal,initial).trimmed();
    if(name.isEmpty())return {};
    auto file=QDir(dir).filePath(name+".pplayout.json");
    if(name.contains(QRegularExpression(R"([\\/:*?"<>|])"))||QFileInfo::exists(file)){
        QMessageBox::information(owner,"布局预设","名称已存在或含有无效字符，请换一个名称。");return {};
    }
    return file;
}
QString describe(QJsonObject node){
    if(node["type"]=="tabs"){
        const QMap<QString,QString> names{{"program-library","程序库"},{"processing-queue","计算队列"},{"processing-log","处理记录"},{"workspace-toolbar","工具栏"}};
        QStringList items;
        for(auto key:panes(node))items<<names.value(key,key.startsWith("slot:image")?"素材":key.startsWith("slot:tool")?"参数":key.startsWith("slot:preview")?"预览":"自由桌面");
        return items.join(" / ");
    }
    QStringList children;for(auto v:node["children"].toArray())children<<describe(v.toObject());
    return "〔"+children.join(node["orientation"]=="horizontal"?" ｜ ":" ↕ ")+"〕";
}
}
bool LayoutController::save(const QString& file) const{
    QString error;
    if(writeWorkspaceFile(file,QJsonDocument(snapshot(true)).toJson(),error))return true;
    owner.note(error);return false;
}
void LayoutController::saveLast(){
    if(!project&&!leaving&&owner.property("protectLastLayout").toBool()==false)
        save(directory+"/last.json");
}
bool LayoutController::load(const QString& file,bool remember){
    QFile f(file);if(!f.open(QIODevice::ReadOnly))return false;
    if(f.size()<=4*1024*1024){
        auto data=QJsonDocument::fromJson(f.readAll()).object();
        if(restore(data,remember,true))return true;
    }
    if(file==directory+"/last.json")owner.setProperty("protectLastLayout",true);
    owner.note("无法恢复布局，已保留原文件  "+file);return false;
}
void LayoutController::savePreset(){
    auto file=askName(&owner,directory,"我的布局");if(!file.isEmpty())save(file);
}
void LayoutController::populatePresets(QMenu* menu){
    menu->clear();
    for(auto file:QDir(directory).entryList({"*.pplayout.json"},QDir::Files,QDir::Name)){
        auto path=QDir(directory).filePath(file);
        auto* entry=menu->addMenu(presetTitle(path));
        QFile f(path);if(f.open(QIODevice::ReadOnly)&&f.size()<4*1024*1024){
            auto root=QJsonDocument::fromJson(f.readAll()).object()["root"].toObject();
            if(!root.isEmpty()){
                auto* preview=entry->addAction(describe(root));preview->setEnabled(false);entry->addSeparator();
            }
        }
        entry->addAction("使用此布局",this,[this,path]{load(path,true);})->setEnabled(!locked());
        entry->addAction("重命名…",this,[this,path]{
            auto dest=askName(&owner,directory,presetTitle(path));
            if(!dest.isEmpty()&&!QFile::rename(path,dest))owner.note("未能重命名布局预设");
        });
        entry->addAction("删除…",this,[this,path]{
            if(QMessageBox::question(&owner,"删除布局","删除「"+presetTitle(path)+"」？",QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)==QMessageBox::Yes)
                if(!QFile::remove(path))owner.note("未能删除布局预设");
        });
    }
    if(menu->isEmpty())menu->addAction("尚未保存布局预设")->setEnabled(false);
}
void LayoutController::setupMenus(QMenu* windows){
    auto* layout=windows->addMenu("工作台布局");layout->setObjectName("layoutMenu");
    auto* panels=windows->addMenu("窗格");panels->setObjectName("paneListMenu");
    connect(panels,&QMenu::aboutToShow,this,[this,panels]{
        panels->clear();
        for(auto id:registry.ids()){
            auto* item=registry.find(id);if(item->kind=="slot")continue;
            auto* action=panels->addAction(item->title(),this,[this,id]{activate(id);});
            action->setCheckable(true);action->setChecked(item->content->isVisible());
            action->setObjectName("activatePane_"+id);
        }
    });
    auto* create=windows->addAction("新建自由桌面",this,[this]{newDesk();});create->setObjectName("newDesk");
    auto* pop=windows->addAction("悬浮 / 停靠当前自由桌面",this,[this]{floatOrReturn(PaneRegistry::id(currentDesk()));});
    pop->setObjectName("toggleFloatingDesk");
    connect(this,&LayoutController::layoutChanged,pop,[this,pop]{pop->setEnabled(!locked());});
    windows->addAction("找回所有窗口",this,&LayoutController::recover)->setObjectName("recoverWindows");
    windows->addAction("当前窗格操作…",this,[this]{
        if(auto* p=registry.find(active))showMenu(active,p->content->mapToGlobal(QPoint{14,14}));
    },QKeySequence("Ctrl+Shift+M"));
    auto* builtins=layout->addMenu("内置布局");
    int n=1;
    for(auto name:{"自由桌面（PI 风格）","吸附工作台（NINA / PS 风格）","混合精修","双桌面对比","专注画布"}){
        auto* action=builtins->addAction(name,this,[this,n]{restore(factory(n),true,false);});
        action->setObjectName("layoutBuiltin"+QString::number(n++));
    }
    auto* presets=layout->addMenu("我的布局");connect(presets,&QMenu::aboutToShow,this,[this,presets]{populatePresets(presets);});
    layout->addAction("保存当前布局为默认界面",this,[this]{
        if(save(directory+"/default.json")){
            owner.settings.setValue("layoutStartup","default");owner.note("已保存默认布局，下次启动使用");
        }
    })->setObjectName("layoutSaveDefault");
    layout->addAction("布局另存为预设…",this,&LayoutController::savePreset)->setObjectName("layoutSavePreset");
    auto* import=layout->addAction("导入布局…",this,[this]{
        auto file=QFileDialog::getOpenFileName(&owner,"导入布局",{},"工作台布局 (*.pplayout.json *.json)");
        if(!file.isEmpty()&&load(file,true))savePreset();
    });
    layout->addAction("导出当前布局…",this,[this]{
        auto file=QFileDialog::getSaveFileName(&owner,"导出当前布局","工作台.pplayout.json","工作台布局 (*.pplayout.json)");
        if(!file.isEmpty())save(file);
    });
    auto* startup=layout->addMenu("启动时使用");auto* group=new QActionGroup(startup);
    for(const auto& entry:QList<QPair<QString,QString>>{{"last","上次布局"},{"default","指定默认"},{"factory","出厂布局"}}){
        auto* a=startup->addAction(entry.second,this,[this,key=entry.first]{owner.settings.setValue("layoutStartup",key);});
        a->setCheckable(true);a->setData(entry.first);group->addAction(a);
    }
    connect(startup,&QMenu::aboutToShow,this,[this,group]{
        for(auto* a:group->actions())a->setChecked(owner.settings.value("layoutStartup","last")==a->data());
    });
    layout->addSeparator();
    lockAction=layout->addAction("锁定布局",this,&LayoutController::setLocked);
    lockAction->setCheckable(true);lockAction->setObjectName("layoutLock");
    undoAction=layout->addAction("回到上一个布局",this,&LayoutController::undo);
    undoAction->setObjectName("layoutUndo");undoAction->setEnabled(false);
    auto* reset=layout->addAction("恢复出厂布局",this,[this]{setLocked(false);restore(factory(),true,false);});
    reset->setObjectName("layoutResetDefault");
    connect(lockAction,&QAction::toggled,this,[this,builtins,create,import](bool on){
        builtins->setEnabled(!on);import->setEnabled(!on);create->setEnabled(!on);undoAction->setEnabled(!on&&!previous.isEmpty());
    });
}