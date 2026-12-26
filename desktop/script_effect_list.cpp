#include "script_effect_list.h"
#include "catalog_consolidation.h"
#include "container_drop_list.h"
#include "effect_controls.h"
#include "script_workflow.h"
#include "tool_icon_registry.h"
#include <QtWidgets>
#include <algorithm>

namespace {
constexpr int storedStep=Qt::UserRole,stepId=Qt::UserRole+1;

void describeStep(QListWidgetItem* item,const Tool& tool,const QVariantMap& values){
    QStringList edits;
    for(const auto& field:tool.fields){
        if(field.key=="sequence-output"||field.label.isEmpty()||!values.contains(field.key))continue;
        auto value=values.value(field.key).toString();
        if(value==field.initial.toString())continue;
        const auto choice=field.choices.indexOf(value);
        if(choice>=0&&!field.choiceLabels.value(choice).isEmpty())value=field.choiceLabels[choice];
        if(field.file)value=QFileInfo(value).fileName();
        if(value.size()>60)value=value.left(58)+"…";
        edits<<field.label+"  "+(value.isEmpty()?"（空）":value);
    }
    QString name=tool.name;
    if(!edits.isEmpty())name+="    "+edits.first();
    if(edits.size()>1)name+=QString("  (+%1)").arg(edits.size()-1);
    item->setText(name);
    item->setToolTip(tool.name+"\n"+(edits.isEmpty()?QString("默认参数"):edits.join('\n')));
}
}

ScriptEffectList::ScriptEffectList(QWidget* parent,ToolIconRegistry* icons,bool solarDetail)
    :QWidget(parent),registry(icons),rows(new DropList),title(solarDetail?"图像细节处理":"后处理"){
    const QString prefix=solarDetail?"solarDetail":"scriptPost";
    setObjectName(prefix+"Effects");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* hint=new QLabel;hint->setObjectName(prefix+"Summary");
    hint->setWordWrap(true);hint->setTextFormat(Qt::PlainText);layout->addWidget(hint);
    rows->setObjectName(prefix+"Steps");rows->setAccessibleName(title+"步骤");
    rows->setMinimumHeight(solarDetail?145:110);rows->setDragDropMode(QAbstractItemView::InternalMove);
    rows->setDefaultDropAction(Qt::MoveAction);layout->addWidget(rows);
    rows->installEventFilter(this);
    QString help="回车或双击编辑，空格切换启用，S 独显或恢复。\nAlt+↑↓ 排序，Ctrl+D 复制，F2 命名，Delete 移除。";
    if(!solarDetail)help+="\nCtrl+回车预览到选中项，未勾选的步骤会跳过。";
    rows->setToolTip(help);hint->setToolTip(help);
    auto* actions=new QHBoxLayout;layout->addLayout(actions);
    auto* add=new QToolButton;add->setObjectName(prefix+"Add");add->setText("添加程序");
    add->setPopupMode(QToolButton::InstantPopup);actions->addWidget(add);
    auto* programs=new QMenu(add);add->setMenu(programs);
    QMap<QString,QMenu*> groups;
    for(const auto& tool:catalog()){
        if(!isSolarDetailTool(tool)||isCompatibilityTool(tool.id))continue;
        if(!groups.contains(tool.group))groups[tool.group]=programs->addMenu(tool.group);
        auto* action=groups[tool.group]->addAction(registry->render(tool),tool.name);
        action->setData(tool.id);
        connect(action,&QAction::triggered,this,[this,program=&tool]{
            QVariantMap values;
            for(const auto& f:program->fields)values[f.key]=f.initial;
            append({{program,values}});
        });
    }
    connect(registry,&ToolIconRegistry::iconsChanged,this,[this,programs](const QString& changedId){
        auto update=[&](const QString& id,auto* target){
            if(id.isEmpty()||(!changedId.isEmpty()&&changedId!=id))return;
            if(auto* tool=findTool(id))target->setIcon(registry->render(*tool));
        };
        for(auto* action:programs->findChildren<QAction*>())update(action->data().toString(),action);
        for(int i=0;i<rows->count();++i){
            auto* row=rows->item(i);
            update(row->data(storedStep).toMap().value("id").toString(),row);
        }
    });
    auto button=[actions,prefix](const QString& label,const QString& name){
        auto* b=new QPushButton(label);b->setObjectName(prefix+name);actions->addWidget(b);return b;
    };
    auto* edit=button("编辑参数","Edit");
    auto* up=button("上移","Up");
    auto* down=button("下移","Down");
    auto* remove=button("移除","Remove");
    actions->addWidget(attachEffectControls(rows,stepId,up,down,remove));actions->addStretch();
    auto updateButtons=[=,this]{
        const int row=rows->currentRow();
        edit->setEnabled(row>=0);remove->setEnabled(row>=0);
        up->setEnabled(row>0);down->setEnabled(row>=0&&row+1<rows->count());
        if(!rows->count()){
            hint->setText("拖入锐化、降噪等程序或程序容器。按顺序执行勾选项，双击编辑参数，右键复制或命名。");
            return;
        }
        int active=0;
        for(int i=0;i<rows->count();++i)if(rows->item(i)->checkState()==Qt::Checked)++active;
        auto info=QString("已启用 %1/%2").arg(active).arg(rows->count());
        if(row>=0){
            info+=QString("  ·  当前第 %1 步").arg(row+1);
            if(rows->item(row)->checkState()!=Qt::Checked)info+="（跳过）";
        }
        info+="  ·  回车编辑";
        if(!solarDetail)info+="，Ctrl+回车预览至此";
        hint->setText(info);
    };
    connect(rows,&QListWidget::currentRowChanged,this,updateButtons);
    connect(this,&ScriptEffectList::changed,this,updateButtons);
    connect(rows->model(),&QAbstractItemModel::rowsMoved,this,&ScriptEffectList::changed);
    connect(rows->model(),&QAbstractItemModel::dataChanged,this,[this](auto,auto,const QList<int>& roles){
        if(roles.contains(Qt::CheckStateRole)||roles.contains(effectLabelRole)||roles.contains(storedStep))emit changed();
    });
    auto move=[this](int offset){
        const int row=rows->currentRow(),to=row+offset;
        if(row<0||to<0||to>=rows->count())return;
        auto* item=rows->takeItem(row);rows->insertItem(to,item);rows->setCurrentItem(item);emit changed();
    };
    connect(up,&QPushButton::clicked,this,[move]{move(-1);});
    connect(down,&QPushButton::clicked,this,[move]{move(1);});
    connect(remove,&QPushButton::clicked,this,[this]{
        if(auto* item=rows->currentItem()){
            const auto editor=editors.take(item->data(stepId).toString());
            delete item;
            if(editor)editor->close();
            emit changed();
        }
    });
    connect(edit,&QPushButton::clicked,this,[this]{openEditor(rows->currentItem());});
    connect(rows,&QListWidget::itemDoubleClicked,this,&ScriptEffectList::openEditor);
    rows->externalDrop=[this](const QMimeData* mime,bool submit){
        if(!droppedSteps)return false;
        const auto incoming=droppedSteps(mime);
        if(incoming.isEmpty()||!std::all_of(incoming.cbegin(),incoming.cend(),[](const auto& step){
            return step.tool&&isSolarDetailTool(*step.tool);
        }))return false;
        if(submit)append(incoming);
        return true;
    };
    updateButtons();
}

bool ScriptEffectList::eventFilter(QObject* watched,QEvent* event){
    if(watched==rows&&(event->type()==QEvent::KeyPress||event->type()==QEvent::ShortcutOverride)){
        auto* key=static_cast<QKeyEvent*>(event);
        const auto mods=key->modifiers()&~Qt::KeypadModifier;
        if((key->key()==Qt::Key_Return||key->key()==Qt::Key_Enter)&&rows->currentItem()){
            auto* preview=mods==Qt::ControlModifier?findChild<QPushButton*>("previewPostPrefix"):nullptr;
            if(mods==Qt::NoModifier||preview){
                key->accept();
                if(event->type()==QEvent::KeyPress&&!key->isAutoRepeat()){
                    if(preview)preview->click();else openEditor(rows->currentItem());
                }
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched,event);
}

QVariantList ScriptEffectList::steps() const{
    QVariantList result;
    for(int i=0;i<rows->count();++i){
        auto* row=rows->item(i);auto data=row->data(storedStep).toMap();
        if(row->checkState()!=Qt::Checked)data["enabled"]=false;
        if(!row->data(effectLabelRole).toString().isEmpty())data["label"]=row->data(effectLabelRole);
        result<<data;
    }
    return result;
}

void ScriptEffectList::addRow(const ProcessStep& step,const QVariantMap& entry){
    auto* item=new QListWidgetItem(registry->render(*step.tool),step.tool->name);
    describeStep(item,*step.tool,step.values);
    item->setCheckState(entry.value("enabled",true).toBool()?Qt::Checked:Qt::Unchecked);
    if(entry.contains("label"))item->setData(effectLabelRole,entry["label"]);
    item->setData(storedStep,storeSteps({step}).front());
    item->setData(stepId,QUuid::createUuid().toString());rows->addItem(item);
}
void ScriptEffectList::setSteps(const QVariantList& recipe){
    if(steps()==recipe||!validSolarDetailRecipe(recipe))return;
    {
        const QSignalBlocker guard(this);
        for(const auto& editor:std::as_const(editors))if(editor)editor->close();
        editors.clear();rows->clear();
        int i=0;
        for(const auto& step:restoreSteps(recipe))addRow(step,recipe[i++].toMap());
        rows->setCurrentRow(rows->count()-1);
    }
    emit changed();
}
void ScriptEffectList::append(const QVector<ProcessStep>& incoming){
    for(const auto& step:incoming)addRow(step);
    rows->setCurrentRow(rows->count()-1);
    emit stepsAdded();
    emit changed();
}
void ScriptEffectList::openEditor(QListWidgetItem* item){
    if(!item||!editStep)return;
    const auto id=item->data(stepId).toString();
    if(auto editor=editors.value(id)){editor->showNormal();editor->raise();editor->setFocus();return;}
    const auto step=restoreSteps({item->data(storedStep)}).front();
    // A row may be moved, removed or replaced while its editor is open.
    auto* editor=editStep(step,[panel=QPointer<ScriptEffectList>(this),id,tool=step.tool,copy=step.copy](QVariantMap values){
        if(!panel)return;
        values.remove("createCopy");
        for(int i=0;i<panel->rows->count();++i){
            auto* row=panel->rows->item(i);
            if(row->data(stepId)!=id)continue;
            describeStep(row,*tool,values);
            row->setData(storedStep,storeSteps({{tool,values,copy}}).front());
            return;
        }
    });
    if(!editor)return;
    connect(this,&QObject::destroyed,editor,[guard=QPointer<QMdiSubWindow>(editor)]{if(guard)guard->close();});
    editor->setWindowTitle(title+" · "+step.tool->name);
    editors[id]=editor;
}
