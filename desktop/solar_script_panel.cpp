#include "solar_script_panel.h"
#include "catalog_consolidation.h"
#include "container_drop_list.h"
#include "solar_programs.h"
#include "script_workflow.h"
#include "solar.hpp"
#include <QtWidgets>
#include <algorithm>

namespace {
const std::array<const char*,8> keys{"enable-screen","enable-align","enable-photometry","enable-curve","enable-detail",
    "enable-colorize","enable-geometry","enable-export"};
const std::array<const char*,8> names{"筛帧","几何稳像","去薄云与亮度匹配","统一亮度曲线","图像细节处理",
    "统一上色","裁切 / 北向 / 缩放","导出 MP4 / GIF"};
constexpr int storedStep=Qt::UserRole, stepId=Qt::UserRole+1;
QString gradient(solar::Palette palette){return QString::fromStdString(solar::gradientJson(solar::paletteGradient(palette)));}
QString number(const QVariant& value){return QString::number(value.toDouble(),'g',5);}
void addDetailItem(QListWidget* list,const ProcessStep& step){
    auto* item=new QListWidgetItem(step.tool->name,list);
    item->setData(storedStep,storeSteps({step}).front());
    item->setData(stepId,QUuid::createUuid().toString());
}
}

SolarScriptPanel::SolarScriptPanel(QWidget* parent):QWidget(parent){
    setObjectName("solarScriptPanel");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(6);
    auto* shortcuts=new QHBoxLayout;layout->addLayout(shortcuts);
    auto* presets=new QToolButton;presets->setText("载入太阳预设");presets->setObjectName("solarWorkflowPresets");
    presets->setPopupMode(QToolButton::InstantPopup);auto* menu=new QMenu(presets);presets->setMenu(menu);
    auto preset=[=](const QString& name,const QVariantMap& settings){
        connect(menu->addAction(name),&QAction::triggered,this,[this,settings]{
            if(!loadPreset)return;
            QVariantMap values;
            for(const auto& field:findTool("script-solar-timelapse")->fields)values[field.key]=field.initial;
            values["enable-colorize"]="1";
            for(auto it=settings.begin();it!=settings.end();++it)values[it.key()]=it.value();
            loadPreset(values);
        });
    };
    const auto rl=[](int iterations,double psf){
        return storeSteps({{findTool("rl"),{{"psf",psf},{"iterations",iterations},{"deringing","启用"},{"dark-mask","启用"}}}});
    };
    preset("Hα 完整日轮（无云标准）",{{"detail-steps",rl(12,1.2)}});
    preset("Hα 完整日轮（薄云补偿）",{{"enable-screen","1"},{"screen-threshold",55},{"cloud",.30},{"detail-steps",rl(10,1.2)}});
    preset("白光太阳 / 黑子延时",{{"enable-screen","1"},
        {"detail-steps",storeSteps({{findTool("wavelet-layers"),{{"layer-1",24},{"layer-2",12}}}})},
        {"curve-points","[[0,0],[0.3,0.27],[0.7,0.74],[1,1]]"},{"gradient-stops",gradient(solar::Palette::Gold)}});
    preset("日珥 / 耀斑局部特写",{{"enable-screen","1"},{"screen-threshold",55},{"align-mode","texture"},
        {"detail-steps",rl(10,1.3)},{"curve-points","[[0,0],[0.18,0.32],[0.65,0.62],[1,1]]"}});
    preset("仅快速稳像并导出 MP4",{{"enable-curve","0"},{"enable-detail","0"},{"enable-colorize","0"}});
    shortcuts->addWidget(presets);shortcuts->addStretch(1);
    shortcuts->addWidget(new QLabel("参考 / 预览帧"));
    reference=new QSpinBox;reference->setRange(1,999999);reference->setKeyboardTracking(false);reference->setObjectName("solarReference");
    shortcuts->addWidget(reference);
    previewFrame=new QPushButton("预览代表帧");previewFrame->setObjectName("solarPreviewFrame");
    screenOnly=new QPushButton("仅运行筛帧");screenOnly->setObjectName("solarScreenOnly");
    shortcuts->addWidget(previewFrame);shortcuts->addWidget(screenOnly);

    auto* body=new QHBoxLayout;layout->addLayout(body,1);
    steps=new QListWidget;steps->setObjectName("solarWorkflowSteps");steps->setMinimumWidth(162);steps->setMaximumWidth(212);
    auto* pages=new QStackedWidget;pages->setObjectName("solarWorkflowPages");
    body->addWidget(steps);body->addWidget(pages,1);
    for(int i=0;i<8;++i){
        auto* item=new QListWidgetItem(QString::number(i)+". "+QString::fromUtf8(names[i]),steps);
        item->setFlags(item->flags()|Qt::ItemIsUserCheckable);item->setCheckState(Qt::Unchecked);
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);
        auto* page=new QWidget;auto* pageLayout=new QVBoxLayout(page);pageLayout->setContentsMargins(8,4,8,4);
        auto* heading=new QLabel(QString::fromUtf8(names[i]));auto font=heading->font();font.setBold(true);heading->setFont(font);
        pageLayout->addWidget(heading);
        forms[i]=new QFormLayout;forms[i]->setRowWrapPolicy(QFormLayout::WrapLongRows);
        pageLayout->addLayout(forms[i]);pageLayout->addStretch();
        scroll->setWidget(page);pages->addWidget(scroll);
    }
    connect(steps,&QListWidget::currentRowChanged,pages,&QStackedWidget::setCurrentIndex);
    connect(steps,&QListWidget::currentRowChanged,this,&SolarScriptPanel::pageChanged);
    connect(steps,&QListWidget::itemChanged,this,[this](QListWidgetItem* item){
        if(loadPreset)loadPreset({{keys[size_t(steps->row(item))],item->checkState()==Qt::Checked?"1":"0"}});
    });
    steps->setCurrentRow(0);
    auto* hint=new QLabel("滚动清单浏览，选中即可预览。也可在右侧画面上滚轮逐帧查看。");
    hint->setWordWrap(true);forms[0]->addRow(hint);
    auto* cloudHint=new QLabel("薄云补偿需要完整日轮。局部纹理稳像时仅执行帧间亮度匹配。");
    cloudHint->setWordWrap(true);forms[2]->addRow(cloudHint);
    advancedCloud=new QToolButton;advancedCloud->setText("高级参数");advancedCloud->setCheckable(true);
    forms[2]->addRow(advancedCloud);
    auto* curveButtons=new QWidget;auto* curves=new QHBoxLayout(curveButtons);curves->setContentsMargins(0,0,0,0);
    auto curve=[=](const QString& title,const QString& points){
        auto* button=new QPushButton(title);curves->addWidget(button);
        connect(button,&QPushButton::clicked,this,[this,points]{if(loadPreset)loadPreset({{"curve-mode","points"},{"curve-points",points}});});
    };
    curve("线性","[[0,0],[1,1]]");
    curve("白光轻 S","[[0,0],[0.3,0.27],[0.7,0.74],[1,1]]");
    curve("Hα 提暗压亮","[[0,0],[0.18,0.32],[0.65,0.62],[1,1]]");
    curve("Hα 反色","[[0,1],[0.25,0.74],[0.7,0.2],[1,0]]");
    forms[3]->addRow(curveButtons);

    auto* detailHint=new QLabel("把处理窗口的「拖拽应用」按钮或程序容器拖到下方。列表从上到下执行。");
    detailHint->setWordWrap(true);forms[4]->addRow(detailHint);
    details=new DropList;details->setObjectName("solarDetailSteps");
    details->setMinimumHeight(145);details->setDragDropMode(QAbstractItemView::InternalMove);
    details->setDefaultDropAction(Qt::MoveAction);
    forms[4]->addRow(details);
    auto* detailActions=new QWidget;auto* actions=new QHBoxLayout(detailActions);actions->setContentsMargins(0,0,0,0);
    auto* add=new QToolButton;add->setText("添加程序");add->setPopupMode(QToolButton::InstantPopup);
    auto* programs=new QMenu(add);add->setMenu(programs);actions->addWidget(add);
    QMap<QString,QMenu*> groups;
    for(const auto& tool:catalog()){
        if(!isSolarDetailTool(tool)||isCompatibilityTool(tool.id))continue;
        if(!groups.contains(tool.group))groups[tool.group]=programs->addMenu(tool.group);
        connect(groups[tool.group]->addAction(tool.name),&QAction::triggered,this,[this,program=&tool]{
            appendDetails({{program,{}}});
        });
    }
    auto button=[actions](const QString& label,const QString& name){
        auto* b=new QPushButton(label);b->setObjectName(name);actions->addWidget(b);return b;
    };
    auto* edit=button("编辑参数","solarDetailEdit");
    auto* up=button("上移","solarDetailUp");
    auto* down=button("下移","solarDetailDown");
    auto* remove=button("移除","solarDetailRemove");
    actions->addStretch();forms[4]->addRow(detailActions);
    auto updateButtons=[=,this]{
        const int row=details->currentRow();
        edit->setEnabled(row>=0);remove->setEnabled(row>=0);
        up->setEnabled(row>0);down->setEnabled(row>=0&&row+1<details->count());
    };
    auto* model=details->model();
    connect(details,&QListWidget::currentRowChanged,this,updateButtons);
    auto updated=[this,updateButtons]{updateButtons();emit detailsChanged();};
    connect(model,&QAbstractItemModel::rowsMoved,this,updated);
    auto move=[this,updated](int offset){
        const int row=details->currentRow(),to=row+offset;
        if(row<0||to<0||to>=details->count())return;
        auto* item=details->takeItem(row);details->insertItem(to,item);details->setCurrentItem(item);updated();
    };
    connect(up,&QPushButton::clicked,this,[move]{move(-1);});
    connect(down,&QPushButton::clicked,this,[move]{move(1);});
    connect(remove,&QPushButton::clicked,this,[this,updated]{
        if(const auto* item=details->currentItem()){
            const auto editor=detailEditors.take(item->data(stepId).toString());
            delete item;
            if(editor)editor->close();
            updated();
        }
    });
    connect(edit,&QPushButton::clicked,this,[this]{if(auto* item=details->currentItem())openDetail(*item);});
    connect(details,&QListWidget::itemDoubleClicked,this,[this](auto* item){openDetail(*item);});
    details->externalDrop=[this](const QMimeData* mime,bool submit){
        if(!droppedSteps)return false;
        const auto steps=droppedSteps(mime);
        if(steps.isEmpty()||!std::all_of(steps.begin(),steps.end(),[](const auto& step){return isSolarDetailTool(*step.tool);}))return false;
        if(submit)appendDetails(steps);
        return true;
    };
    updateButtons();

    auto* animationActions=new QWidget;auto* animationRow=new QHBoxLayout(animationActions);
    animationRow->setContentsMargins(0,0,0,0);
    animationRange=new QComboBox;animationRange->setObjectName("solarAnimationRange");
    animationRange->setAccessibleName("动态预览范围");
    animationRange->addItem(QString("参考帧附近 %1 帧").arg(solarAnimationSampleFrames),false);
    animationRange->addItem("完整序列",true);
    animationRow->addWidget(animationRange);
    previewAnimation=new QPushButton("预览动态效果");previewAnimation->setObjectName("solarPreviewAnimation");
    animationRow->addWidget(previewAnimation);animationRow->addStretch();
    auto* playHint=new QLabel("按当前帧率循环播放处理后的序列。完整序列的预览耗时视素材和启用的步骤而定。");
    playHint->setWordWrap(true);
    forms[7]->addRow(animationActions);forms[7]->addRow(playHint);

    summary=new QLabel;summary->setObjectName("solarWorkflowSummary");summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);layout->addWidget(summary);
}

QFormLayout* SolarScriptPanel::section(const QString& key) const{return forms[size_t(solarScriptPage(key))];}
QVariantList SolarScriptPanel::detailSteps() const{
    QVariantList result;
    for(int i=0;i<details->count();++i)result<<details->item(i)->data(storedStep);
    return result;
}
void SolarScriptPanel::setDetailSteps(const QVariantList& recipe){
    if(detailSteps()==recipe||!validSolarDetailRecipe(recipe))return;
    for(const auto& editor:detailEditors)if(editor)editor->close();
    detailEditors.clear();details->clear();
    for(const auto& step:restoreSteps(recipe))addDetailItem(details,step);
    details->setCurrentRow(details->count()-1);
    emit detailsChanged();
}
void SolarScriptPanel::appendDetails(const QVector<ProcessStep>& steps){
    for(const auto& step:steps)addDetailItem(details,step);
    details->setCurrentRow(details->count()-1);
    if(loadPreset)loadPreset({{"enable-detail","1"}});
    emit detailsChanged();
}
void SolarScriptPanel::openDetail(QListWidgetItem& item){
    if(!editStep)return;
    const auto id=item.data(stepId).toString();
    if(auto editor=detailEditors.value(id)){editor->showNormal();editor->raise();editor->setFocus();return;}
    const auto step=restoreSteps({item.data(storedStep)}).front();
    auto* editor=editStep(step,[panel=QPointer<SolarScriptPanel>(this),id,tool=step.tool](QVariantMap values){
        if(!panel)return;
        values.remove("createCopy");
        for(int i=0;i<panel->details->count();++i){
            auto* row=panel->details->item(i);
            if(row->data(stepId)!=id)continue;
            row->setData(storedStep,storeSteps({{tool,values}}).front());
            emit panel->detailsChanged();
            break;
        }
    });
    if(!editor)return;
    const auto guard=QPointer<QMdiSubWindow>(editor);
    connect(this,&QObject::destroyed,editor,[guard]{if(guard)guard->close();});
    editor->setWindowTitle("图像细节处理 · "+step.tool->name);
    detailEditors[id]=editor;
}
void SolarScriptPanel::synchronize(const Tool& tool,const QVariantMap& p){
    const QSignalBlocker barrier(steps),lock(reference);
    for(size_t i=0;i<keys.size();++i)steps->item(int(i))->setCheckState(p.value(keys[i]).toString()=="1"?Qt::Checked:Qt::Unchecked);
    reference->setValue(p.value("reference",1).toInt());
    QStringList stages;
    for(const auto& stage:workflowStages({&tool,p})){
        const auto& process=stage.process;
        if(process.tool->id=="solar-screen"){
            const auto mode=process.values["screen-mode"];
            if(mode=="manual")stages<<"手动筛帧";
            else stages<<((mode=="both"?QString("自动 + 手动筛帧"):QString("自动筛帧"))+"（≥"+number(process.values["threshold"])+"）");
        }
        else if(process.tool->id=="solar-photometry"){
            const QMap<QString,QString> labels{{"disk","日轮稳像"},{"hybrid","混合稳像"},{"texture","局部纹理稳像"}};
            QStringList parts;
            const auto mode=labels.value(process.values["mode"].toString());
            if(!mode.isEmpty())parts<<mode;
            if(process.values["cloud"].toDouble()>0)parts<<("去薄云 "+number(process.values["cloud"]));
            if(process.values["match"].toDouble()>0)parts<<("亮度匹配 "+number(process.values["match"]));
            stages<<(parts.isEmpty()?QString("线性整理"):parts.join(" + "));
        }else if(process.tool->id=="animate")stages<<("导出 "+process.values["format"].toString().toUpper()+" · "+number(process.values["fps"])+" fps");
        else if(process.tool->id=="solar-north"&&process.values["north-mode"]=="none")stages<<"公共黑边裁切 / 镜像";
        else stages<<process.tool->name;
    }
    summary->setText(stages.isEmpty()?"尚未启用处理步骤":"实际执行  "+stages.join(" → "));
}
