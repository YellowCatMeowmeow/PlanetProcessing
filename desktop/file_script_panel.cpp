#include "file_script_panel.h"
#include "script_picture.h"
#include "catalog.h"
#include "tool_icon_registry.h"
#include <QtWidgets>

FileScriptPanel::FileScriptPanel(QWidget* parent,ToolIconRegistry* icons,PreviewClient* client,bool isJson)
    :QWidget(parent),json(isJson),registry(icons){
    auto* layout=new QHBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* nav=new QListWidget;nav->setObjectName("fileScriptSteps");nav->setFixedWidth(150);nav->setSpacing(2);
    auto* pages=new QStackedWidget;layout->addWidget(nav);layout->addWidget(pages,1);
    auto stage=[=](const QString& name,const QString& id){
        auto* row=new QListWidgetItem(name,nav);row->setSizeHint(QSize(132,33));row->setToolTip(name);
        auto refresh=[=]{if(auto* t=findTool(id))row->setIcon(icons->render(*t));};
        connect(icons,&ToolIconRegistry::iconsChanged,nav,refresh);refresh();
        auto* page=new QWidget;pages->addWidget(page);
        auto* col=new QVBoxLayout(page);col->setContentsMargins(4,0,4,0);return col;
    };
    auto* first=stage("1. 输入与文件","image-container");
    files=new QFormLayout;files->setRowWrapPolicy(QFormLayout::WrapLongRows);first->addLayout(files);
    status=new QLabel;status->setObjectName("fileScriptState");status->setWordWrap(true);status->setTextFormat(Qt::PlainText);first->addWidget(status);
    picture=new ScriptPicture(client,true);picture->setObjectName("fileScriptInput");first->addWidget(picture,1);
    auto* inspect=stage(json?"2. 流程与参数":"2. 脚本内容",json?"wj-macro":"imppg-original");
    auto* title=new QLabel(json?"选中步骤查看参数，双击或按回车预览至该步。左右按钮可逐步预览。":"只读查看所选脚本或设置。浏览文件时不会执行其内容。");
    title->setWordWrap(true);inspect->addWidget(title);
    auto* split=new QSplitter;split->setChildrenCollapsible(false);inspect->addWidget(split,1);
    steps=new QListWidget;steps->setObjectName("fileRecipeSteps");split->addWidget(steps);steps->setVisible(json);
    steps->setMinimumWidth(88);steps->setAlternatingRowColors(true);steps->setAccessibleName("文件中的处理步骤");
    connect(icons,&ToolIconRegistry::iconsChanged,steps,[this](const QString& changed){
        for(int i=0;i<steps->count();++i){
            auto* item=steps->item(i);const auto id=item->data(Qt::UserRole).toString();
            if(!changed.isEmpty()&&changed!=id)continue;
            if(const auto* tool=findTool(id))item->setIcon(registry->render(*tool));
        }
    });
    text=new QPlainTextEdit;text->setObjectName("fileScriptText");text->setReadOnly(true);
    text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));text->setLineWrapMode(QPlainTextEdit::NoWrap);
    split->addWidget(text);split->setSizes({210,390});
    auto* navigation=new QWidget;inspect->addWidget(navigation);navigation->setVisible(json);
    auto* controls=new QHBoxLayout(navigation);controls->setContentsMargins(0,0,0,0);
    auto adjacent=[this](int offset,const QString& name,const QString& help){
        auto* button=new QToolButton;button->setObjectName(name);
        button->setArrowType(offset<0?Qt::LeftArrow:Qt::RightArrow);
        button->setAccessibleName(help);button->setToolTip(help);button->setEnabled(false);
        connect(button,&QToolButton::clicked,this,[this,offset]{
            const int row=steps->currentRow()+offset;
            if(row<0||row>=steps->count())return;
            steps->setCurrentRow(row);prefix->click();
        });
        return button;
    };
    auto* previous=adjacent(-1,"previewFilePrevious","预览至上一步");
    auto* next=adjacent(1,"previewFileNext","预览至下一步");
    prefix=new QPushButton("预览到选中步骤");prefix->setObjectName("previewFilePrefix");
    prefix->setToolTip("从第一步执行到选中步骤，不含第三页的追加处理。");
    controls->addWidget(previous);controls->addWidget(prefix,1);controls->addWidget(next);
    connect(prefix,&QPushButton::clicked,this,[this]{
        const auto n=steps->currentRow()+1;
        if(previewPrefix&&n>0&&n<=entries.size())previewPrefix(entries.mid(0,n));
    });
    connect(steps,&QListWidget::itemActivated,prefix,[this](QListWidgetItem* item){
        if(item==steps->currentItem())prefix->click();
    });
    connect(steps,&QListWidget::currentRowChanged,this,[this,previous,next](int n){
        const bool valid=n>=0&&n<entries.size();
        prefix->setEnabled(valid);previous->setEnabled(valid&&n>0);next->setEnabled(valid&&n+1<entries.size());
        prefix->setText(valid?QString("预览至第 %1 / %2 步").arg(n+1).arg(entries.size()):QString("预览到选中步骤"));
        if(!valid){text->clear();return;}
        const auto data=entries.value(n).toMap();
        const auto p=data.value("kind")=="layers"?data.value("manifest"):data.value("values");
        text->setPlainText(QString::fromUtf8(QJsonDocument::fromVariant(p.toMap()).toJson()));
    });
    effects=stage("3. 追加处理","process-container");
    connect(nav,&QListWidget::currentRowChanged,pages,&QStackedWidget::setCurrentIndex);
    nav->setCurrentRow(0);read({});
}
void FileScriptPanel::read(const QString& path){
    steps->clear();entries.clear();prefix->setEnabled(false);text->clear();
    auto note=[this](const QString& message){status->setText(message);text->setPlaceholderText(message);};
    if(path.isEmpty()){note(json?"选择程序容器导出的 JSON 流程。":"选择 Lua 脚本或 XML 预设。");return;}
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)){note("无法读取文件，请检查路径。");return;}
    if(!json){
        const auto content=file.read(256*1024);
        text->setPlainText(QString::fromUtf8(content));
        note(QFileInfo(path).fileName()+QString("   ·   %1 字节   ·   ").arg(file.size())+
             (file.atEnd()?"在第二步查看文件内容":"第二步仅显示前 256 KiB"));
        return;
    }
    if(file.size()>16*1024*1024){note("流程文件超过 16 MiB，请检查所选文件。");return;}
    const auto bytes=file.readAll();QJsonParseError error;
    const auto doc=QJsonDocument::fromJson(bytes,&error);
    if(error.error!=QJsonParseError::NoError){
        const auto line=bytes.left(error.offset).count('\n')+1;
        note(QString("流程文件第 %1 行附近有格式错误。%2").arg(line).arg(error.errorString()));return;
    }
    if(!doc.isArray()||doc.array().isEmpty()){note("请选择程序容器导出的非空 JSON 流程。");return;}
    entries=doc.array().toVariantList();
    for(const auto& e:entries){
        const auto node=e.toMap();
        if(node.value("kind")!="layers"&&node.value("id").toString().isEmpty()){
            note("流程中缺少程序标识，请检查第 "+QString::number(steps->count()+1)+" 步。");
            steps->clear();entries.clear();return;
        }
        const auto id=node.value("kind")=="layers"?QString("layer-recipe"):node.value("id").toString();
        const auto* tool=findTool(id);
        const auto name=node.value("name",tool?tool->name:id).toString();
        auto* item=new QListWidgetItem(QString::number(steps->count()+1)+".  "+name,steps);
        item->setData(Qt::UserRole,id);item->setToolTip(name+"  ·  "+id);
        if(tool)item->setIcon(registry->render(*tool));
    }
    note(QString("流程包含 %1 个步骤。第二步可逐项查看参数与中间结果，追加处理在原流程之后执行。").arg(entries.size()));
    steps->setCurrentRow(0);
}
