#include "personal_profile.h"
#include "workspace.h"
#include "workspace_paths.h"
#include "workspace_layout.h"
#include <QtWidgets>

namespace {
bool allowed(QString key){
    return key=="favoriteTools"||key=="toolbar/order"||key=="toolbar/hidden"||key=="toolbar/labels"||
        key.startsWith("toolPresets/")||key.startsWith("customKeys/");
}
QJsonObject read(QString path){
    QFile f(path);if(!f.open(QIODevice::ReadOnly)||f.size()>16*1024*1024)return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}
bool localReference(QJsonValue v){
    if(v.isArray())for(auto item:v.toArray())if(localReference(item))return true;
    if(v.isObject()){
        auto obj=v.toObject();
        for(auto i=obj.begin();i!=obj.end();++i)if(localReference(i.key())||localReference(i.value()))return true;
    }
    static const QRegularExpression paths(R"(([a-zA-Z]:[/\\]|[/\\]{2}|^/|file:|^\.\.[/\\]))");
    return v.isString()&&paths.match(v.toString()).hasMatch();
}
QJsonObject profile(Workspace& host,QSettings& settings){
    QJsonObject data;
    for(auto key:settings.allKeys())if(allowed(key)){
        auto value=QJsonValue::fromVariant(settings.value(key));
        if(key.startsWith("toolPresets/")){
            auto group=value.toObject();
            for(auto name:group.keys())if(localReference(group[name])||localReference(name))group.remove(name);
            value=group;
        }
        if(!localReference(value)&&!localReference(key))data[key]=value;
    }
    const auto layout=host.workbench()->snapshot(true);
    if(!localReference(layout))data["layout"]=layout;
    auto gradients=read(workspaceResource(&host,"solar_gradients.json"));
    if(!gradients.isEmpty()&&!localReference(gradients))data["gradients"]=gradients;
    return {{"format","PlanetProcessing preferences"},{"version",1},{"values",data}};
}
void transfer(Workspace& host,QSettings& settings,bool save){
    auto path=save?QFileDialog::getSaveFileName(&host,"导出个人配置","PlanetProcessing-profile.json","JSON (*.json)"):
                   QFileDialog::getOpenFileName(&host,"导入个人配置",{},"JSON (*.json)");
    if(path.isEmpty())return;
    QString error;
    if(save){
        if(!writeWorkspaceFile(path,QJsonDocument(profile(host,settings)).toJson(),error))QMessageBox::warning(&host,"导出配置",error);
        return;
    }
    auto doc=read(path);
    if(doc["format"]!="PlanetProcessing preferences"||doc["version"].toInt()!=1){QMessageBox::information(&host,"个人配置","请选择由工作台导出的个人配置文件。");return;}
    auto data=doc["values"].toObject();
    QDialog dialog(&host);dialog.resize(520,440);dialog.setWindowTitle("选择导入项目");
    auto* box=new QVBoxLayout(&dialog);
    box->addWidget(new QLabel("程序预设按名称合并。同名项会更新，布局立即生效，其余项目重启后生效。"));
    auto* items=new QListWidget;box->addWidget(items);
    for(auto key:data.keys())if((allowed(key)||key=="layout"||key=="gradients")&&!localReference(data[key])){
        auto* row=new QListWidgetItem(key,items);
        row->setCheckState(key=="layout"?Qt::Unchecked:Qt::Checked);
        row->setToolTip(QString::fromUtf8(QJsonDocument(QJsonArray{data[key]}).toJson()).left(1600));
    }
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);box->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    if(dialog.exec()!=QDialog::Accepted)return;
    const auto backup=workspaceResource(&host,"profile-before-import.json");
    if(!writeWorkspaceFile(backup,QJsonDocument(profile(host,settings)).toJson(),error)){QMessageBox::warning(&host,"个人配置",error);return;}
    for(int i=0;i<items->count();++i){
        auto* item=items->item(i);if(item->checkState()!=Qt::Checked)continue;
        auto key=item->text();auto v=data[key].toVariant();
        if(key=="layout"){
            if(!host.workbench()->restore(data[key].toObject()))error="布局不兼容，保留当前布局。";
        }else if(key=="gradients"){
            auto file=workspaceResource(&host,"solar_gradients.json");auto obj=read(file);
            for(auto name:v.toMap().keys())obj[name]=data[key].toObject()[name];
            if(!writeWorkspaceFile(file,QJsonDocument(obj).toJson(),error))break;
        }else if(key.startsWith("toolPresets/")){
            auto group=settings.value(key).toMap();group.insert(v.toMap());settings.setValue(key,group);
        }else if(key.startsWith("customKeys/"))settings.setValue(key,v.toString());
        else if(key=="toolbar/labels")settings.setValue(key,v.toBool());
        else settings.setValue(key,v.toStringList());
    }
    settings.sync();
    QMessageBox::information(&host,"个人配置",error+"\n导入前的可迁移项目已备份到 "+QDir::toNativeSeparators(backup));
}
}

void installProfileMenu(Workspace& host,QMenu* menu,QSettings& settings){
    auto* prefs=menu->addMenu("个人配置");
    prefs->addAction("导出配置…",&host,[&]{transfer(host,settings,true);});
    prefs->addAction("选择导入配置…",&host,[&]{transfer(host,settings,false);});
    QList<QPointer<QAction>> commands;
    for(auto* action:host.findChildren<QAction*>()){
        if(action->shortcut().isEmpty()||action->text().isEmpty())continue;
        const auto id="customKeys/"+QString::fromLatin1(QCryptographicHash::hash((action->objectName()+action->text()).toUtf8(),QCryptographicHash::Sha256).toHex());
        action->setProperty("profileKey",id);action->setProperty("defaultKey",action->shortcut());
        commands<<action;
        if(settings.contains(id))action->setShortcut(QKeySequence::fromString(settings.value(id).toString(),QKeySequence::PortableText));
    }
    prefs->addAction("编辑菜单快捷键…",&host,[&,commands]{
        QDialog dialog(&host);dialog.resize(500,420);dialog.setWindowTitle("菜单快捷键");
        auto* box=new QVBoxLayout(&dialog);auto* form=new QFormLayout;
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);auto* body=new QWidget;body->setLayout(form);scroll->setWidget(body);box->addWidget(scroll);
        QList<QPair<QPointer<QAction>,QKeySequenceEdit*>> entries;
        for(auto cmd:commands)if(cmd){
            auto* seq=new QKeySequenceEdit(cmd->shortcut());seq->setMaximumSequenceLength(1);
            form->addRow(cmd->text(),seq);entries.append(qMakePair(cmd,seq));
        }
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel|QDialogButtonBox::RestoreDefaults);box->addWidget(buttons);
        QObject::connect(buttons->button(QDialogButtonBox::RestoreDefaults),&QPushButton::clicked,&dialog,[=]{
            for(auto [cmd,seq]:entries)if(cmd)seq->setKeySequence(cmd->property("defaultKey").value<QKeySequence>());
        });
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
            QSet<QString> taken;
            for(auto [cmd,seq]:entries)if(cmd&&!seq->keySequence().isEmpty()){
                auto key=seq->keySequence().toString();
                if(taken.contains(key)){QMessageBox::information(&dialog,"快捷键冲突",key+" 已被另一条菜单命令使用。");return;}
                taken.insert(key);
            }
            dialog.accept();
        });
        if(dialog.exec()==QDialog::Accepted)for(auto [cmd,seq]:entries)if(cmd){
            cmd->setShortcut(seq->keySequence());
            settings.setValue(cmd->property("profileKey").toString(),cmd->shortcut().toString(QKeySequence::PortableText));
        }
    });
}
