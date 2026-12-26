#include "effect_controls.h"
#include "catalog.h"
#include "container_drop_list.h"
#include <QtWidgets>

void describeEffectStep(QListWidgetItem* item,const Tool& tool,const QVariantMap& values,bool includeOutput){
    QStringList edits;
    for(const auto& field:tool.fields){
        if((!includeOutput&&field.key=="sequence-output")||field.label.isEmpty()||!values.contains(field.key))continue;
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

namespace {
class EffectDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void initStyleOption(QStyleOptionViewItem* option,const QModelIndex& index)const override{
        QStyledItemDelegate::initStyleOption(option,index);
        const auto label=index.data(effectLabelRole).toString();
        if(!label.isEmpty())option->text=label+"  ·  "+option->text;
        option->text=QString::number(index.row()+1)+". "+option->text;
        if(option->checkState==Qt::Unchecked){
            auto color=option->palette.color(QPalette::Text);
            color.setAlpha(165);option->palette.setColor(QPalette::Text,color);
        }
    }
};

class EffectControls final : public QObject {
    DropList* rows;
    int idRole;
    QPushButton *up,*down,*remove;
    QCheckBox* bypass;
    QHash<QString,Qt::CheckState> saved;
    QString single;
    bool changing=false;
    QString id(QListWidgetItem* item)const{return item?item->data(idRole).toString():QString();}

    void update(){
        button->setEnabled((rows->currentItem()||!saved.isEmpty())&&(!bypass||!bypass->isChecked()));
        button->setText(saved.isEmpty()?"独显":"恢复组合");
    }
    void setSingle(QString selected,QListWidgetItem* edited=nullptr){
        if(changing)return;
        QScopedValueRollback<bool> guard(changing,true);
        const auto original=edited?edited->checkState():Qt::Unchecked;
        auto* model=rows->model();
        {
            QSignalBlocker lock(model);
            for(int i=0;i<rows->count();++i){
                auto* item=rows->item(i);auto key=id(item);
                if(!selected.isEmpty()&&!saved.contains(key))saved[key]=item->checkState();
                auto previous=saved.value(key,item->checkState());
                item->setCheckState(item==edited?original:selected.isEmpty()?previous:key==selected?Qt::Checked:Qt::Unchecked);
            }
        }
        single=selected;
        if(single.isEmpty())saved.clear();
        update();
        if(rows->count())emit model->dataChanged(model->index(0,0),model->index(rows->count()-1,0),{Qt::CheckStateRole});
    }
    void toggle(){
        const auto selected=id(rows->currentItem());
        if((!bypass||!bypass->isChecked())&&!selected.isEmpty())
            setSingle(single==selected?QString():selected);
    }
    void restore(){
        if(!saved.isEmpty())setSingle({});
    }
    void rename(){
        auto* item=rows->currentItem();
        if(!item)return;
        const auto rowId=id(item);
        bool ok=false;
        auto name=QInputDialog::getText(rows,"命名效果","显示名称（留空恢复程序名）",QLineEdit::Normal,
                                        item->data(effectLabelRole).toString(),&ok).trimmed();
        if(!ok)return;
        for(int i=0;i<rows->count();++i){
            if(id(rows->item(i))!=rowId)continue;
            rows->item(i)->setData(effectLabelRole,name);
            break;
        }
    }
    void duplicate(){
        if(!rows->currentItem()||!remove->isEnabled())return;
        restore();
        auto* copy=rows->currentItem()->clone();
        copy->setData(idRole,QUuid::createUuid().toString());
        auto label=copy->data(effectLabelRole).toString();
        if(!label.isEmpty())copy->setData(effectLabelRole,label+" 副本");
        rows->insertItem(rows->currentRow()+1,copy);
        rows->setCurrentItem(copy);
        const auto idx=rows->currentIndex();
        emit rows->model()->dataChanged(idx,idx,{Qt::CheckStateRole});
    }
    bool eventFilter(QObject* object,QEvent* event)override{
        if(object!=rows||(event->type()!=QEvent::KeyPress&&event->type()!=QEvent::ShortcutOverride))return false;
        auto* key=static_cast<QKeyEvent*>(event);
        const auto code=key->key();const auto mods=key->modifiers()&~Qt::KeypadModifier;
        if(event->type()==QEvent::ShortcutOverride){
            const bool plain=mods==Qt::NoModifier&&(code==Qt::Key_F2||code==Qt::Key_S||code==Qt::Key_Delete||
                                                   (code==Qt::Key_Escape&&!saved.isEmpty()));
            const bool reorder=mods==Qt::AltModifier&&(code==Qt::Key_Up||code==Qt::Key_Down);
            if(!plain&&!reorder&&!(mods==Qt::ControlModifier&&code==Qt::Key_D))return false;
            key->accept();return true;
        }
        if(mods==Qt::NoModifier&&code==Qt::Key_F2){if(!key->isAutoRepeat())rename();}
        else if(mods==Qt::NoModifier&&code==Qt::Key_S){if(!key->isAutoRepeat())toggle();}
        else if(mods==Qt::ControlModifier&&code==Qt::Key_D){if(!key->isAutoRepeat())duplicate();}
        else if(mods==Qt::AltModifier&&(code==Qt::Key_Up||code==Qt::Key_Down))(code==Qt::Key_Up?up:down)->click();
        else if(mods==Qt::NoModifier&&code==Qt::Key_Delete){if(!key->isAutoRepeat())remove->click();}
        else if(mods==Qt::NoModifier&&code==Qt::Key_Escape&&!saved.isEmpty())restore();
        else return false;
        return true;
    }
public:
    QPushButton* button;
    EffectControls(DropList* list,int role,QPushButton* previous,QPushButton* next,QPushButton* erase,QCheckBox* skip)
        : QObject(list),rows(list),idRole(role),up(previous),down(next),remove(erase),bypass(skip),button(new QPushButton(list->parentWidget())){
        button->setObjectName("soloEffect");
        button->setToolTip("只启用选中的效果 (S)，再按恢复。独显时预览和执行均只使用此项。");
        rows->setItemDelegate(new EffectDelegate(rows));
        rows->installEventFilter(this);rows->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(button,&QPushButton::clicked,this,[this]{
            if(single.isEmpty())toggle();else restore();
            rows->setFocus();
        });
        connect(rows,&QListWidget::currentRowChanged,this,[this]{update();});
        connect(rows->model(),&QAbstractItemModel::dataChanged,this,[this](auto index,auto,const QList<int>& roles){
            if(!changing&&!saved.isEmpty()&&roles.contains(Qt::CheckStateRole))
                setSingle({},rows->item(index.row()));
        });
        connect(rows->model(),&QAbstractItemModel::modelReset,this,[this]{saved.clear();single.clear();update();});
        connect(rows->model(),&QAbstractItemModel::rowsAboutToBeInserted,this,[this]{restore();});
        connect(rows->model(),&QAbstractItemModel::rowsAboutToBeRemoved,this,[this]{restore();});
        if(skip)connect(skip,&QCheckBox::toggled,this,[this]{restore();update();});
        connect(rows,&QListWidget::customContextMenuRequested,this,[this](QPoint pos){
            auto* item=rows->itemAt(pos);if(!item)return;
            rows->setCurrentItem(item);
            QMenu menu;
            menu.addAction(item->checkState()==Qt::Checked?"隐藏效果    Space":"启用效果    Space",this,[this]{
                if(auto* item=rows->currentItem())item->setCheckState(item->checkState()==Qt::Checked?Qt::Unchecked:Qt::Checked);
            });
            menu.addAction(single==id(item)?"恢复组合    S":"只启用这一项    S",this,[this]{toggle();})->setEnabled(button->isEnabled());
            menu.addSeparator();
            menu.addAction("命名效果…    F2",this,[this]{rename();});
            menu.addAction("复制到下方    Ctrl+D",this,[this]{duplicate();})->setEnabled(remove->isEnabled());
            for(auto pair:{std::pair{"上移    Alt+↑",up},std::pair{"下移    Alt+↓",down},std::pair{"移除    Delete",remove}})
                menu.addAction(pair.first,pair.second,&QPushButton::click)->setEnabled(pair.second->isEnabled());
            menu.exec(rows->viewport()->mapToGlobal(pos));
        });
        update();
    }
};
}

QPushButton* attachEffectControls(DropList* list,int role,QPushButton* up,QPushButton* down,QPushButton* remove,QCheckBox* bypass){
    return (new EffectControls(list,role,up,down,remove,bypass))->button;
}
