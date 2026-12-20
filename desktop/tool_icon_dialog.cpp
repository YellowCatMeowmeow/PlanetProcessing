#include "tool_icon_dialog.h"
#include "tool_icon_registry.h"
#include "catalog.h"
#include "catalog_consolidation.h"
#include <QtWidgets>

bool editToolIcon(QWidget* parent,ToolIconRegistry& registry,const Tool& tool,QVariantMap* instance){
    QDialog dialog(parent);dialog.setObjectName("toolIconDialog");dialog.setWindowTitle("自定义图标 · "+tool.name);
    auto* layout=new QVBoxLayout(&dialog);layout->setSpacing(12);
    auto* scope=new QComboBox;scope->setObjectName("iconScope");
    if(instance)scope->addItem("仅应用于此桌面快捷方式");
    scope->addItem("应用到此程序的全局图标");layout->addWidget(scope);scope->setVisible(instance!=nullptr);
    auto local=[&]{return instance&&scope->currentIndex()==0;};
    auto* row=new QHBoxLayout;layout->addLayout(row,1);
    auto* samples=new QVBoxLayout;row->addLayout(samples);samples->addStretch();
    auto sample=[&](QString title){
        auto* image=new QLabel;image->setAlignment(Qt::AlignCenter);samples->addWidget(image);
        auto* label=new QLabel(title);label->setAlignment(Qt::AlignCenter);samples->addWidget(label);
        samples->addSpacing(12);return image;
    };
    auto* large=sample("桌面");auto* small=sample("程序库");samples->addStretch();
    auto* right=new QVBoxLayout;row->addLayout(right,1);
    auto* tabs=new QTabWidget;tabs->setObjectName("iconTabs");right->addWidget(tabs);
    auto* chars=new QWidget;auto* letters=new QVBoxLayout(chars);
    tabs->addTab(chars,"字符 / Unicode");
    auto* text=new QLineEdit;text->setObjectName("iconText");text->setMaxLength(128);
    text->setPlaceholderText("1–4 个字符或表情");letters->addWidget(text);
    auto* symbols=new QGridLayout;letters->addLayout(symbols);
    int n=0;
    for(auto symbol:{"☀","☉","☽","☾","♃","♄","♂","★","☄","Σ","λ","∿","◎","⚙","🔭","🎬"}){
        auto* pick=new QToolButton;pick->setText(symbol);pick->setAutoRaise(true);
        pick->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
        symbols->addWidget(pick,n/8,n%8);++n;
        QObject::connect(pick,&QToolButton::clicked,&dialog,[=]{text->setText(symbol);});
    }
    auto* scale=new QDoubleSpinBox;scale->setRange(.6,1.6);scale->setSingleStep(.05);
    scale->setSuffix(" ×");scale->setObjectName("iconFontScale");
    auto* sizeRow=new QFormLayout;sizeRow->addRow("字号缩放",scale);letters->addLayout(sizeRow);
    letters->addStretch();
    auto* pictures=new QWidget;auto* images=new QVBoxLayout(pictures);tabs->addTab(pictures,"图片");
    auto* choose=new QPushButton("选择图片…");choose->setObjectName("iconImage");images->addWidget(choose);
    auto* fit=new QComboBox;fit->addItems({"填满并居中裁切","完整显示，保持比例"});images->addWidget(fit);
    auto* frame=new QCheckBox("显示圆角边框与背景");images->addWidget(frame);images->addStretch();
    auto* colors=new QHBoxLayout;right->addLayout(colors);
    auto* hint=new QLabel;hint->setWordWrap(true);hint->setTextFormat(Qt::PlainText);layout->addWidget(hint);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel|QDialogButtonBox::RestoreDefaults);
    auto* accept=buttons->button(QDialogButtonBox::Ok);accept->setObjectName("iconConfirm");accept->setText("确定");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    auto* reset=buttons->button(QDialogButtonBox::RestoreDefaults);reset->setText("恢复默认");reset->setObjectName("resetIcon");
    layout->addWidget(buttons);
    QVariantMap draft;
    QString imageFile;
    QImage pending;
    bool refreshing=false,resetting=false,updated=false;
    QMap<QString,QPushButton*> swatches;
    auto preview=[&]{
        if(refreshing)return;
        const bool image=tabs->currentIndex()==1;
        QVariantMap spec;
        if(!resetting){
            if(image){
                spec={{"mode","image"},{"fit",fit->currentIndex()==0?"cover":"contain"},{"frame",frame->isChecked()}};
                if(pending.isNull())spec["imageFile"]=imageFile;
            }else spec={{"mode","text"},{"text",text->text().trimmed()},{"fontScale",scale->value()}};
            for(auto key:swatches.keys())if(draft.contains(key))spec[key]=draft.value(key);
        }
        for(auto it=swatches.begin();it!=swatches.end();++it){
            auto* b=it.value();b->setVisible(!image||it.key()!="textColor");b->setEnabled(!image||frame->isChecked());
            const QColor color(draft.value(it.key()).toString());
            QPixmap px(16,16);px.fill(color.isValid()?color:Qt::transparent);b->setIcon(QIcon(px));
        }
        const auto icon=resetting&&local()?registry.render(tool):registry.preview(tool,spec,image?pending:QImage());
        large->setPixmap(icon.pixmap(QSize(52,52),dialog.devicePixelRatioF()));
        small->setPixmap(icon.pixmap(QSize(22,22),dialog.devicePixelRatioF()));
        const bool valid=resetting||(image?!icon.isNull():!text->text().trimmed().isEmpty()&&iconGraphemes(text->text().trimmed())<=4);
        accept->setEnabled(valid);
        hint->setText(resetting?(local()?"确定后使用本程序的全局图标。":"确定后恢复内置图标。"):
            !valid?(image?"请选择一张图片。":"请输入 1 到 4 个字符或表情。"):
            local()?"只修改此快捷方式，参数保持不变。":"已有独立图标的快捷方式保留自己的图标。");
        if(!resetting)draft=spec;
    };
    auto changed=[&]{if(!refreshing){resetting=false;preview();}};
    for(const auto& pair:QList<QPair<QString,QString>>{{"bgColor","背景"},{"borderColor","边框"},{"textColor","文字"}}){
        auto* button=new QPushButton(pair.second);button->setObjectName("icon_"+pair.first);
        colors->addWidget(button);swatches[pair.first]=button;
        QObject::connect(button,&QPushButton::clicked,&dialog,[&,key=pair.first]{
            const auto color=QColorDialog::getColor(QColor(draft.value(key,"#243043").toString()),&dialog,"选择颜色");
            if(color.isValid()){draft[key]=color.name();changed();}
        });
    }
    auto load=[&]{
        refreshing=true;pending={};
        draft=local()&&!instance->isEmpty()?*instance:registry.specFor(tool.id);
        if(resetting)draft=local()?registry.specFor(tool.id):QVariantMap{};
        if(draft.isEmpty())resetting=true;
        imageFile=draft.value("imageFile").toString();
        tabs->setCurrentIndex(draft.value("mode")=="image"?1:0);
        text->setText(draft.value("text",tool.mark).toString());scale->setValue(draft.value("fontScale",1.).toDouble());
        frame->setChecked(draft.value("frame",true).toBool());fit->setCurrentIndex(draft.value("fit")=="contain"?1:0);
        refreshing=false;preview();
    };
    QObject::connect(scope,&QComboBox::currentIndexChanged,&dialog,[&]{resetting=false;load();});
    QObject::connect(text,&QLineEdit::textChanged,&dialog,changed);
    QObject::connect(scale,&QDoubleSpinBox::valueChanged,&dialog,changed);
    QObject::connect(tabs,&QTabWidget::currentChanged,&dialog,changed);
    QObject::connect(fit,&QComboBox::currentIndexChanged,&dialog,changed);
    QObject::connect(frame,&QCheckBox::toggled,&dialog,changed);
    QObject::connect(choose,&QPushButton::clicked,&dialog,[&]{
        QStringList filters;
        for(auto format:QImageReader::supportedImageFormats())filters<<"*."+QString::fromLatin1(format);
        const auto path=QFileDialog::getOpenFileName(&dialog,"选择图标图片",{},"图片 ("+filters.join(' ')+")");
        if(path.isEmpty())return;
        QString error;const auto img=ToolIconRegistry::readImage(path,error);
        if(img.isNull()){hint->setText(error);return;}
        pending=img;changed();
    });
    QObject::connect(reset,&QPushButton::clicked,&dialog,[&]{resetting=true;load();});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
        QString error;
        auto result=resetting?QVariantMap{}:draft;
        if(!pending.isNull()&&result.value("mode")=="image"){
            const auto stored=registry.importImage(pending,error);
            if(stored.isEmpty()){hint->setText(error);return;}
            result["imageFile"]=stored["imageFile"];
        }
        if(local()){*instance=result;updated=true;}
        else if(!registry.setToolSpec(tool.id,result,error)){hint->setText(error);return;}
        dialog.accept();
    });
    load();dialog.resize(510,390);dialog.exec();return updated;
}

void manageToolIcons(QWidget* parent,ToolIconRegistry& registry){
    QDialog dialog(parent);dialog.setWindowTitle("管理全局图标");dialog.setObjectName("manageToolIcons");
    auto* layout=new QVBoxLayout(&dialog);
    auto* filters=new QHBoxLayout;layout->addLayout(filters);
    auto* query=new QLineEdit;query->setObjectName("iconSearch");query->setClearButtonEnabled(true);
    query->setPlaceholderText("搜索程序、脚本或模式");filters->addWidget(query,1);
    auto* category=new QComboBox;category->setObjectName("iconGroup");category->addItem("全部分类");filters->addWidget(category);
    auto* custom=new QCheckBox("仅已自定义");custom->setObjectName("customIconsOnly");filters->addWidget(custom);
    auto* list=new QListWidget;list->setObjectName("iconGallery");layout->addWidget(list,1);
    list->setViewMode(QListView::IconMode);list->setResizeMode(QListView::Adjust);list->setMovement(QListView::Static);
    list->setIconSize({44,44});list->setWordWrap(true);list->setUniformItemSizes(true);
    const auto metrics=list->fontMetrics();
    list->setGridSize({qMax(144,metrics.horizontalAdvance("提取颜色通道")+46),64+metrics.lineSpacing()*2});
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    auto* info=new QLabel;info->setWordWrap(true);info->setTextFormat(Qt::PlainText);layout->addWidget(info);
    auto* notes=new QLabel("双击图标进行编辑。单个快捷方式的图标可在桌面上右键修改。");
    notes->setWordWrap(true);layout->addWidget(notes);
    const auto tools=containerTools()+scriptTools()+catalog()+observingTools()+
        QVector<Tool>{ephemerisTool(),ephemerisTableTool(),*findTool("layer-recipe")};
    for(const auto& t:tools)if(category->findText(t.group)<0)category->addItem(t.group,t.group);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close);buttons->button(QDialogButtonBox::Close)->setText("关闭");
    auto* edit=buttons->addButton("编辑…",QDialogButtonBox::ActionRole);
    auto* reset=buttons->addButton("恢复选中",QDialogButtonBox::ActionRole);
    auto* all=buttons->addButton("全部恢复…",QDialogButtonBox::ActionRole);layout->addWidget(buttons);
    auto selected=[&]()->const Tool*{
        const auto* row=list->currentItem();
        return row?findTool(row->data(Qt::UserRole).toString()):nullptr;
    };
    auto describe=[&]{
        const auto* t=selected();
        const bool special=t&&!registry.specFor(t->id).isEmpty();
        edit->setEnabled(t!=nullptr);reset->setEnabled(special);all->setEnabled(!registry.ids().isEmpty());
        info->setText(t?QString("%1 项    ·    %2    /    %3    ·    %4").arg(list->count()).arg(t->group,t->name,
            special?"自定义图标":"内置图标"):QString("没有匹配的图标"));
    };
    auto refresh=[&]{
        const QSignalBlocker guard(list);
        const auto previous=selected();
        const QString filter=query->text().trimmed();
        list->clear();
        int take=0;
        for(const auto& t:tools){
            const bool special=!registry.specFor(t.id).isEmpty();
            if(!special&&(custom->isChecked()||isCompatibilityTool(t.id)))continue;
            if(category->currentIndex()>0&&category->currentData()!=t.group)continue;
            auto* family=modesFor(t.id);
            if(!(t.name+" "+t.id+" "+t.group+" "+(family?family->title:QString())).contains(filter,Qt::CaseInsensitive))continue;
            if(previous&&t.id==previous->id)take=list->count();
            auto* item=new QListWidgetItem(registry.render(t),t.name,list);item->setData(Qt::UserRole,t.id);
            // Uniform sizing otherwise uses the width of the first short label for the whole grid.
            item->setSizeHint(list->gridSize()-QSize(6,5));
            item->setToolTip(t.group+" · "+t.name+(special?"（已自定义）":""));
        }
        if(list->count())list->setCurrentRow(take);
        describe();
    };
    QObject::connect(query,&QLineEdit::textChanged,&dialog,refresh);
    QObject::connect(category,&QComboBox::currentIndexChanged,&dialog,refresh);
    QObject::connect(custom,&QCheckBox::toggled,&dialog,refresh);
    QObject::connect(list,&QListWidget::currentRowChanged,&dialog,describe);
    QObject::connect(list,&QListWidget::itemActivated,edit,&QPushButton::click);
    QObject::connect(edit,&QPushButton::clicked,&dialog,[&]{
        if(const auto* t=selected())editToolIcon(&dialog,registry,*t);
        refresh();
    });
    QObject::connect(reset,&QPushButton::clicked,&dialog,[&]{
        QString error;
        if(auto* item=list->currentItem())if(!registry.setToolSpec(item->data(Qt::UserRole).toString(),{},error))
            QMessageBox::warning(&dialog,"恢复图标",error);
        refresh();
    });
    QObject::connect(all,&QPushButton::clicked,&dialog,[&]{
        if(QMessageBox::question(&dialog,"全部恢复","恢复所有全局图标？独立的桌面图标将保留。",QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes)return;
        QString error;if(!registry.resetAll(error))QMessageBox::warning(&dialog,"恢复图标",error);
        refresh();
    });
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    refresh();dialog.resize(780,4*list->gridSize().height()+140);dialog.exec();
}
