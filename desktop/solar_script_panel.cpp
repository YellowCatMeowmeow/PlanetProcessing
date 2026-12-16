#include "solar_script_panel.h"
#include <QGroupBox>
#include "solar_layer_plan.h"
#include "catalog_consolidation.h"
#include "container_drop_list.h"
#include "effect_controls.h"
#include "solar_programs.h"
#include "script_workflow.h"
#include "solar.hpp"
#include <QtWidgets>
#include <algorithm>

namespace {
const std::array<const char*,8> keys{"enable-screen","enable-align","enable-photometry","enable-curve","enable-detail",
    "enable-colorize","enable-geometry","enable-export"};
const std::array<const char*,8> names{"筛帧","几何稳像","去薄云与亮度匹配","统一亮度曲线","图像细节处理",
    "统一上色","裁切 / 北向 / 缩放","导出视频 / 动图 / 图像"};
constexpr int storedStep=Qt::UserRole, stepId=Qt::UserRole+1;
QString gradient(solar::Palette palette){return QString::fromStdString(solar::gradientJson(solar::paletteGradient(palette)));}
QString number(const QVariant& value){return QString::number(value.toDouble(),'g',5);}
void addDetailItem(QListWidget* list,const ProcessStep& step,bool enabled=true,QString label={}){
    auto* item=new QListWidgetItem(step.tool->name);
    item->setCheckState(enabled?Qt::Checked:Qt::Unchecked);
    if(!label.isEmpty())item->setData(effectLabelRole,label);
    item->setData(storedStep,storeSteps({step}).front());
    item->setData(stepId,QUuid::createUuid().toString());list->addItem(item);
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
    // Two-pixel row/column and checkerboard components measured on stacked ASI183MM frames.
    const QVariantMap grid{{"fx",.5},{"fy",.5},{"band",.006},{"strength",1.},
        {"notches",QStringLiteral(R"([{"fx":0.5,"fy":0,"band":0.006,"strength":1},{"fx":0,"fy":0.5,"band":0.006,"strength":1}])")}};
    const QVariantMap sharp{{"hfSize",1.},{"lfSize",1.5},{"hfGain",400},{"lfGain",400},{"noise",0}};
    auto detail=storeSteps({{findTool("panel-notch"),grid},{findTool("wavelet"),sharp}});
    auto first=detail[0].toMap();first["label"]="傅里叶去网格 · 2 px";detail[0]=first;
    auto second=detail[1].toMap();second["label"]="小波锐化 · 1 / 1.5 px · 双 400%";detail[1]=second;
    preset("Hα 四点橙金 · 傅里叶去网格 + 双频小波",{{"detail-steps",detail},{"curve-mode","levels"}});
    QVariantMap selected{{"enable-screen","1"},{"screen-mode","auto"},{"screen-require-disk","1"},
        {"screen-threshold",60},{"screen-brightness-jump",12},{"align-mode","hybrid"},{"meridian-flip","1"},{"jitter-radius",10},
        {"match",1.},{"curve-mode","levels"},{"detail-steps",detail},{"map-gamma",1.29}};
    preset("Hα 精选混合稳像 · 剔除亮度突变",selected);
    selected["screen-brightness-jump"]=0;
    selected["temporal-flat"]=1.;
    selected["flat-recover"]="1";
    selected["flat-radius"]=5;
    selected["flat-scale"]=.08;
    preset("Hα 精选混合稳像 · 邻帧平场修复",selected);
    selected["gradient-stops"]=QString::fromStdString(solar::gradientJson(solar::haCrimsonGradient()));
    selected["map-adapt"]="1";
    selected["enable-geometry"]="1";
    selected["north-mode"]="gong";
    selected["enable-colorize"]="1";
    selected["export-format"]="mp4,gif,png";
    selected["export-fps"]=60;
    selected["export-gif-width"]=640;
    selected["export-gif-mb"]=20;
    selected["export-gif-auto-fps"]="1";
    haDefaults=selected;
    preset("Hα 绛红橙金 · 日面自适应",selected);
    menu->actions().last()->setToolTip("Hα 默认预设 · GONG 北向 · MP4 + GIF + PNG 序列");
    menu->insertAction(menu->actions().first(),menu->actions().last());
    for(const auto& recipe:Presets::examples())if(recipe["name"]=="太阳 · 日面、盘缘、日珥分区")
        preset("日面、盘缘、日珥分区",{{"layer-recipe",recipe}});
    preset("Hα 完整日轮（无云标准）",{{"detail-steps",rl(12,1.2)}});
    preset("薄云与局部闪烁 · 邻帧平场",{{"enable-align","1"},{"enable-photometry","1"},{"temporal-flat",.8},{"flat-radius",3},{"flat-limit",1.35},{"cloud",0}});
    preset("Hα 完整日轮（薄云补偿）",{{"enable-screen","1"},{"screen-threshold",55},{"temporal-flat",0},{"cloud",.30},{"detail-steps",rl(10,1.2)}});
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
        if(i==1){
            auto* hint=new QLabel("整盘轮廓锁定圆心和尺度。邻帧互相关用盘内多处纹理修正快速抖动，保留自转造成的缓慢移动。局部特写用相位相关跟踪参考帧纹理。");
            hint->setWordWrap(true);pageLayout->addWidget(hint);
        }
        forms[i]=new QFormLayout;forms[i]->setRowWrapPolicy(QFormLayout::WrapLongRows);
        if(i>=3&&i<=5){
            auto* block=new QGroupBox("图层配方 · 取消勾选可隐藏单项效果");block->setObjectName("solarLayerBlock"+QString::number(i));
            auto* column=new QVBoxLayout(block);auto* layers=new QListWidget;
            layers->setObjectName("solarLayerSteps"+QString::number(i));layers->setAlternatingRowColors(true);
            column->addWidget(layers);auto* useOld=new QPushButton("切回传统参数，保留配方");column->addWidget(useOld);pageLayout->addWidget(block);block->hide();
            connect(useOld,&QPushButton::clicked,this,[this]{
                setProperty("previousRecipe",property("layerRecipe"));
                if(loadPreset)loadPreset({{"layer-recipe",QVariantMap{}}});
            });
            connect(layers,&QListWidget::itemChanged,this,[this](QListWidgetItem* item){
                auto p=property("layerRecipe").toMap();auto items=p["layers"].toList();
                int row=Layers::index(items,item->data(Qt::UserRole).toString());if(row<0)return;
                auto layer=items[row].toMap();layer["visible"]=item->checkState()==Qt::Checked;
                items[row]=layer;p["layers"]=items;
                if(loadPreset)loadPreset({{"layer-recipe",p}});
            });
        }
        auto* traditional=new QWidget;traditional->setObjectName("traditionalSolar"+QString::number(i));
        forms[i]->setContentsMargins(0,0,0,0);traditional->setLayout(forms[i]);pageLayout->addWidget(traditional);pageLayout->addStretch();
        scroll->setWidget(page);pages->addWidget(scroll);
    }
    connect(steps,&QListWidget::currentRowChanged,pages,&QStackedWidget::setCurrentIndex);
    connect(steps,&QListWidget::currentRowChanged,this,&SolarScriptPanel::pageChanged);
    connect(steps,&QListWidget::itemChanged,this,[this](QListWidgetItem* item){
        if(loadPreset)loadPreset({{keys[size_t(steps->row(item))],item->checkState()==Qt::Checked?"1":"0"}});
    });
    steps->setCurrentRow(0);
    auto* hint=new QLabel("在列表中按 X 排除、P 保留并前进，R 设为参考。画面上滚轮逐帧查看。");
    hint->setWordWrap(true);forms[0]->addRow(hint);
    auto* cloudHint=new QLabel("时序平场会替代单帧薄云补偿。全日面可启用整盘修复，按亮度匹配强度重新测光。想保留突暗帧，请将筛帧中的亮度突变阈值设为 0。可在时间轴「平场选区」框出安静区与保护区。请用动态预览查看效果。");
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

    auto* detailHint=new QLabel("拖入程序或程序容器。双击编辑参数，右键复制，按 S 独显或恢复。");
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
    actions->addWidget(attachEffectControls(details,stepId,up,down,remove));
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
    connect(model,&QAbstractItemModel::dataChanged,this,[updated](auto,auto,const QList<int>& roles){
        if(roles.contains(Qt::CheckStateRole)||roles.contains(effectLabelRole))updated();
    });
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
    auto* playHint=new QLabel("按当前帧率循环播放。附近 24 帧使用片段估算，完整序列按全量素材计算。");
    playHint->setWordWrap(true);
    forms[7]->addRow(animationActions);forms[7]->addRow(playHint);

    summary=new QLabel;summary->setObjectName("solarWorkflowSummary");summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);layout->addWidget(summary);
}

QFormLayout* SolarScriptPanel::section(const QString& key) const{return forms[size_t(solarScriptPage(key))];}
QVariantList SolarScriptPanel::detailSteps() const{
    QVariantList result;
    for(int i=0;i<details->count();++i){
        auto* row=details->item(i);auto data=row->data(storedStep).toMap();
        if(row->checkState()!=Qt::Checked)data["enabled"]=false;
        if(!row->data(effectLabelRole).toString().isEmpty())data["label"]=row->data(effectLabelRole);
        result<<data;
    }
    return result;
}
void SolarScriptPanel::setDetailSteps(const QVariantList& recipe){
    if(detailSteps()==recipe||!validSolarDetailRecipe(recipe))return;
    for(const auto& editor:detailEditors)if(editor)editor->close();
    detailEditors.clear();details->clear();
    int i=0;for(const auto& step:restoreSteps(recipe)){
        auto entry=recipe[i++].toMap();
        addDetailItem(details,step,entry.value("enabled",true).toBool(),entry["label"].toString());
    }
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
void SolarScriptPanel::reportProblem(const QString& why){summary->setText(why);}
void SolarScriptPanel::synchronize(const Tool& tool,const QVariantMap& p){
    const QSignalBlocker barrier(steps),lock(reference);
    for(size_t i=0;i<keys.size();++i)steps->item(int(i))->setCheckState(p.value(keys[i]).toString()=="1"?Qt::Checked:Qt::Unchecked);
    reference->setValue(p.value("reference",1).toInt());
    QStringList stages;auto plan=SolarLayerPlan::compile(p.value("layer-recipe").toMap());
    for(int i=3;i<=5;++i){
        const auto block=plan.blocks.value(i);
        auto* box=findChild<QGroupBox*>("solarLayerBlock"+QString::number(i));
        auto* list=box->findChild<QListWidget*>();
        box->setVisible(!block.isEmpty());findChild<QWidget*>("traditionalSolar"+QString::number(i))->setVisible(block.isEmpty());
        if(block.isEmpty()||list->property("steps")==block)continue;
        list->setProperty("steps",block);QSignalBlocker lock(list);list->clear();
        for(auto v:block){
            auto l=v.toMap();auto* row=new QListWidgetItem(l["name"].toString(),list);
            row->setData(Qt::UserRole,l["id"]);row->setCheckState(l.value("visible",true).toBool()?Qt::Checked:Qt::Unchecked);
        }
    }
    if(!plan.problem.isEmpty()){summary->setText(plan.problem);return;}
    for(const auto& stage:workflowStages({&tool,p})){
        const auto& process=stage.process;
        if(process.tool->id=="solar-screen"){
            const auto mode=process.values["screen-mode"];
            if(mode=="manual")stages<<"手动筛帧";
            else{
                auto label=mode=="both"?QString("自动 + 手动筛帧"):QString("自动筛帧");
                label+="（≥"+number(process.values["threshold"])+" 分";
                const auto jump=process.values["brightness-jump"];
                if(jump.toDouble()>0)label+="，剔除亮度突变 ≥"+number(jump)+"%";
                stages<<(label+"）");
            }
        }
        else if(process.tool->id=="solar-photometry"){
            const QMap<QString,QString> labels{{"disk","整盘轮廓"},{"hybrid","整盘 + 邻帧互相关"},{"texture","局部相位相关"}};
            QStringList parts;
            const auto mode=labels.value(process.values["mode"].toString());
            if(!mode.isEmpty())parts<<mode;
            if(process.values["meridian-flip"]=="1")parts<<"自动纠正翻中天";
            if(process.values["temporal-flat"].toDouble()>0)parts<<("时序局部平场 "+number(process.values["temporal-flat"]));
            if(process.values["flat-recover"]=="1")parts<<"整盘修复";
            if(process.values["cloud"].toDouble()>0)parts<<("去薄云 "+number(process.values["cloud"]));
            if(process.values["match"].toDouble()>0)parts<<("亮度匹配 "+number(process.values["match"]));
            stages<<(parts.isEmpty()?QString("线性整理"):parts.join(" + "));
        }else if(process.tool->id=="animate"){
            const auto formats=process.values["format"].toString().split(',',Qt::SkipEmptyParts);
            QString output="导出 "+formats.join(" + ").toUpper();
            if(formats.contains("mp4")||formats.contains("gif"))output+=" · "+number(process.values["fps"])+" fps";
            if(formats.contains("gif")){
                if(process.values["gif-width"].toInt())output+=" · GIF "+number(process.values["gif-width"])+" px";
                if(process.values["gif-mb"].toDouble())output+=" ≤ "+number(process.values["gif-mb"])+" MB";
            }
            stages<<output;
        }else if(process.tool->id=="solar-north"&&process.values["north-mode"]=="gong")stages<<"GONG 北向校正";
        else if(process.tool->id=="solar-north"&&process.values["north-mode"]=="none")stages<<"公共黑边裁切 / 镜像";
        else if(process.tool->id=="solar-colorize"&&process.values["map-adapt"]=="1")stages<<"日面自适应上色";
        else if(process.tool->id=="layer-recipe"){
            for(auto key:plan.blocks.keys())if(plan.process(key).values==process.values){
                for(auto label:plan.labels)if(label.startsWith(QString::number(key)))stages<<label;
                break;
            }
        }else stages<<process.tool->name;
    }
    summary->setText(stages.isEmpty()?"尚未启用处理步骤":"实际执行  "+stages.join(" → "));
}
