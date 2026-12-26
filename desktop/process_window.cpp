#include "workspace.h"
#include "native_paths.h"
#include "layers_dock.h"
#include "solar_layer_plan.h"
#include "solar_cache_copy.h"
#include <QStorageInfo>
#include "solar.hpp"
#include "tool_icon_registry.h"
#include "workspace_state.h"
#include "workspace_support.h"
#include "catalog_consolidation.h"
#include "asset_input.h"
#include "channel_names.h"
#include "process_drag.h"
#include "preview_window.h"
#include "image_editor.h"
#include "process_job.h"
#include "derotation_frames.h"
#include "planet_fit.h"
#include "processing_queue.h"
#include "stack_script_panel.h"
#include "stack_alignment_view.h"
#include "sequence_script_panel.h"
#include "file_script_panel.h"
#include "script_picture.h"
#include "script_effect_list.h"
#include "script_handoff.h"
#include "solar_script_panel.h"
#include "solar_frame_list.h"
#include "solar_review.h"
#include "solar_timeline.h"
#include "solar_estimate.h"
#include "parameter_compare.h"
#include "solar_programs.h"
#include "solar_error.h"
#include "solar_time.h"
#include "script_workflow.h"
#include "quality_review.h"
#include "quality_ranking.h"
#include "parameter_control.h"
#include "tone_curve.h"
#include "levels_editor.h"
#include "preview_client.h"
#include "core.h"
#include "observation.h"
#include <QtWidgets>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSaveFile>
#include <QFutureWatcher>
#include <QtConcurrentRun>

static const QString imageFilter="图像 (*.tif *.tiff *.fit *.fits *.fts *.png *.bmp *.jpg *.jpeg)";
static const QString sequenceFilter="录像与序列 (*.ser *.avi *.smslist *.mp4 *.mov *.mkv *.m4v *.mpg *.mpeg *.wmv *.webm)";

static QToolButton* presetButton(QWidget* parent,QSettings& settings,const QString& id,const QString& name,
                                std::function<QVariantMap()> capture,std::function<void(const QVariantMap&)> load,
                                std::function<bool(const QVariantMap&)> validate={},const QString& importedList={}){
    auto* button=new QToolButton(parent);button->setObjectName("toolPresets");
    button->setText("预设");button->setPopupMode(QToolButton::InstantPopup);
    auto* menu=new QMenu(button);button->setMenu(menu);
    const auto key="toolPresets/"+id;
    const auto lastKey="lastLoadedPreset/"+id;
    const auto toolName=name;
    auto* save=menu->addAction("保存当前参数…",button,[=,&settings]{
        auto updated=settings.value(key).toMap();
        const auto last=settings.value(lastKey).toString();
        const auto suggested=updated.contains(last)?last:toolName;
        bool accepted=false;
        const auto name=QInputDialog::getText(button,"保存处理预设","预设名称",QLineEdit::Normal,suggested,&accepted).trimmed();
        if(!accepted||name.isEmpty())return;
        updated=settings.value(key).toMap();
        if(updated.contains(name)&&QMessageBox::question(button,"覆盖处理预设","覆盖「"+name+"」？")!=QMessageBox::Yes)return;
        updated[name]=capture();settings.setValue(key,updated);
    });
    save->setObjectName("saveToolPreset");
    auto* recall=menu->addMenu("载入预设");recall->setObjectName("loadToolPreset");
    auto* erase=menu->addMenu("删除预设");erase->setObjectName("deleteToolPreset");
    menu->addSeparator();
    auto* import=menu->addAction("导入参数…",button,[=]{
        const auto path=QFileDialog::getOpenFileName(button,"导入处理参数",{},"处理参数 (*.json)");
        if(path.isEmpty())return;
        QFile file(path);
        if(!file.open(QIODevice::ReadOnly)||file.size()>16*1024*1024){
            QMessageBox::warning(button,"导入参数","无法读取参数文件或文件过大。");return;
        }
        const auto document=QJsonDocument::fromJson(file.readAll());
        const auto object=document.object();
        QVariantMap data;
        if(object["format"]=="planetprocessing-parameters"&&object["version"].toInt()==1&&
           object["tool"]==id&&object["values"].isObject())data=object["values"].toObject().toVariantMap();
        else if(!importedList.isEmpty()&&document.isArray())data[importedList]=document.array().toVariantList();
        if(data.isEmpty()||(validate&&!validate(data))){
            QMessageBox::warning(button,"导入参数","文件格式无效，或与当前程序、步骤不匹配。");return;
        }
        load(data);
    });
    import->setObjectName("importToolParameters");
    auto* exportAction=menu->addAction("导出当前参数…",button,[=]{
        auto path=QFileDialog::getSaveFileName(button,"导出处理参数",id.section('/',-1)+".json","处理参数 (*.json)");
        if(path.isEmpty())return;
        if(!path.endsWith(".json",Qt::CaseInsensitive))path+=".json";
        const auto bytes=QJsonDocument(QJsonObject{{"format","planetprocessing-parameters"},{"version",1},
            {"tool",id},{"values",QJsonObject::fromVariantMap(capture())}}).toJson();
        QSaveFile file(path);
        if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())
            QMessageBox::warning(button,"导出参数",file.errorString());
    });
    exportAction->setObjectName("exportToolParameters");
    QObject::connect(menu,&QMenu::aboutToShow,button,[=,&settings]{
        recall->clear();erase->clear();
        const auto presets=settings.value(key).toMap();
        recall->setEnabled(!presets.isEmpty());erase->setEnabled(!presets.isEmpty());
        for(auto it=presets.cbegin();it!=presets.cend();++it){
            const QString name=it.key();
            const auto label=QString(name).replace("&","&&");
            recall->addAction(label,button,[=,&settings,values=it.value().toMap()]{
                settings.setValue(lastKey,name);load(values);
            });
            erase->addAction(label,button,[=,&settings]{
                if(QMessageBox::question(button,"删除处理预设","删除「"+name+"」？",
                    QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes)return;
                auto updated=settings.value(key).toMap();
                updated.remove(name);settings.setValue(key,updated);
                if(settings.value(lastKey).toString()==name)settings.remove(lastKey);
            });
        }
    });
    return button;
}

QString Workspace::targetProblem(const Tool& tool,const QString& path,QMdiSubWindow* window) {
    if(path.isEmpty() || !accepts(tool,path)) {
        if(acceptsStillAndSequence(tool))return "请选择图像、录像或图像序列";
        if(tool.input==Input::Image)return "此处理需要一幅静态图像";
        if(tool.input==Input::Folder)return "此处理需要图像序列目录";
        return "此处理需要录像或图像序列";
    }
    const int channels=window?window->property("channels").toInt():0;
    if(channels==1&&(tool.id=="rgbalign"||tool.id=="chroma"||tool.id=="rgb-shift"||tool.id=="lrgb"||
                     tool.id=="color-calibrate"))return tool.name+"需要 RGB 彩色图像";
    const int sourceChannels=window?window->property("sourceChannels").toInt():0;
    if((tool.id=="debayer"?sourceChannels:channels)==3&&
       (tool.id=="hotpixels"||tool.id=="debayer"||tool.id=="rgb-combine"))return tool.name+"需要单通道素材";
    return {};
}
QString Workspace::recordProblem(const ProcessStep& step,const QString& path) const{
    const auto exclusionSource=step.values.value("excluded-source").toString();
    if(!exclusionSource.isEmpty()&&QFileInfo(exclusionSource)!=QFileInfo(path))return "剔除帧属于另一份素材";
    if(step.tool->engine==Engine::Script&&step.values.value("selection")=="对齐点局部择优")return {};
    if(step.tool->id=="extract-channel"){
        const auto selected=step.values.value("channel","亮度").toString();
        if(!selected.isEmpty()&&selected!="亮度")if(auto* target=assetWindow(path);target&&target->property("channels").toInt()==1)
            return "单色素材只能提取亮度。红、绿、蓝通道需要 RGB 素材";
    }
    const auto file=step.values.value("ranking",step.values.value("plan")).toString();
    if(file.isEmpty())return {};
    const auto source=recordSources.value(QFileInfo(file).absoluteFilePath());
    if(!source.isEmpty()&&QFileInfo(source)!=QFileInfo(path))return "此记录属于另一份录像或序列";
    return {};
}
static QWidget* fileField(FileParameter*& edit,const Field& field,Workspace* host){
    auto* row=new QWidget;auto* box=new QHBoxLayout(row);box->setContentsMargins(0,0,0,0);
    edit=new FileParameter(field,[host](const QString& path){return host->assetName(path);});
    QObject::connect(host,&Workspace::assetSelectionChanged,edit,&FileParameter::refreshName);
    box->addWidget(edit);auto* browse=new QPushButton("…");browse->setMinimumWidth(32);box->addWidget(browse);
    browse->setToolTip("浏览文件");browse->setAccessibleName(field.label+" · 浏览文件");
    QObject::connect(browse,&QPushButton::clicked,row,[edit,row,field]{auto p=QFileDialog::getOpenFileName(row,field.label,edit->path(),field.fileFilter.isEmpty()?(field.sequenceFile?mediaFileFilter():imageFilter):field.fileFilter);if(!p.isEmpty())edit->setPath(p);});
    if(field.fileFilter.isEmpty()){
        auto* opened=new QToolButton;opened->setText("已打开");opened->setObjectName("open_"+field.key);
        opened->setAccessibleName(field.label+" · 从已打开的图像中选择");opened->setPopupMode(QToolButton::InstantPopup);
        auto* menu=new QMenu(opened);menu->setToolTipsVisible(true);opened->setMenu(menu);box->addWidget(opened);
        QObject::connect(menu,&QMenu::aboutToShow,row,[host,edit,menu,field]{
            menu->clear();
            for(const auto& path:host->assets())if(acceptsFile(field,path)){
                auto* action=menu->addAction(host->assetName(path));action->setToolTip(path);
                action->setCheckable(true);action->setChecked(edit->path()==path);
                QObject::connect(action,&QAction::triggered,edit,[edit,path]{edit->setPath(path);});
            }
            if(menu->isEmpty())menu->addAction("没有兼容的已打开素材")->setEnabled(false);
        });
    }
    return row;
}
class ProcessPane final : public QWidget {
public:
    std::function<bool(const ApplyDrop&,bool)> receive;
    ProcessPane(){setAcceptDrops(true);}
protected:
    void handleDrop(QDropEvent* event,bool submit){
        const auto* drop=ApplyDrop::from(event->mimeData());
        // An ignored drag over the effect editor can bubble up to this pane.
        // Keep the editor's rejection instead of applying it to a different stage.
        if(dynamic_cast<const ProcessDrop*>(drop)){
            for(auto* target=childAt(event->position().toPoint());target&&target!=this;target=target->parentWidget()){
                if(dynamic_cast<ScriptEffectList*>(target)){event->ignore();return;}
            }
        }
        if(drop&&receive&&receive(*drop,submit))event->acceptProposedAction();
        else event->ignore();
    }
    void dragEnterEvent(QDragEnterEvent* e) override {handleDrop(e,false);}
    void dragMoveEvent(QDragMoveEvent* e) override {handleDrop(e,false);}
    void dropEvent(QDropEvent* e) override {handleDrop(e,true);}
    void closeEvent(QCloseEvent* e) override{
        QWidget::closeEvent(e);
        if(e->isAccepted())if(auto* toggle=findChild<QPushButton*>("previewButton"))toggle->setChecked(false);
    }
};
void Workspace::bindToolIcon(QMdiSubWindow* window,const Tool& tool){
    if(!window)return;
    auto* modes=window->findChild<QComboBox*>("processMode");
    auto update=[this,window,modes,id=tool.id](const QString& changed){
        if(modes)for(int i=0;i<modes->count();++i){
            const auto key=modes->itemData(i).toString();
            if(!changed.isEmpty()&&key!=changed)continue;
            if(const auto* t=findTool(key))modes->setItemIcon(i,icons->render(*t));
        }
        const auto active=modes?modes->currentData().toString():id;
        if(!changed.isEmpty()&&changed!=active)return;
        if(const auto* t=findTool(active)){
            const auto icon=icons->render(*t);window->setWindowIcon(icon);
            if(auto* handle=window->findChild<QToolButton*>("processDrag"))handle->setIcon(icon);
        }
    };
    connect(icons,&ToolIconRegistry::iconsChanged,window,update);update({});
    if(modes)connect(modes,&QComboBox::currentIndexChanged,window,[update]{update({});});
}
QMdiSubWindow* Workspace::openTool(const Tool& tool,const QVariantMap& preset,const QString& target,
                                   std::function<void(QVariantMap)> edited,ImageStepForm* stepForm){
    if(tool.id=="wj-original"||tool.id=="diskgrid"||tool.id=="wj-measure"){
        auto params=preset;return openTool(*restoreTool(tool.id,params,target),params,target,std::move(edited),stepForm);
    }
    if(!stepForm)rememberRecent("recentTools",tool.id);
    auto withIcon=[&](QMdiSubWindow* window){bindToolIcon(window,tool);return window;};
    if(tool.id==ephemerisTool().id||tool.id==ephemerisTableTool().id){
        auto p=preset;const auto src=target.isEmpty()?selectedAsset():target;
        if(auto* doc=assetWindow(src)){
            if(!p.contains("utc"))p["utc"]=doc->property("frameUtc");
            const auto body=observationBody(doc->property("observedObject").toString()+" "+src);
            if(!p.contains("body")&&!body.isEmpty())p["body"]=body;
        }
        return withIcon(openEphemeris(p,tool.id==ephemerisTableTool().id));
    }
    if(tool.id=="observation-planner"||tool.id=="surface-atlas"||tool.id=="satellite-view")return withIcon(openObserving(tool,preset,target));
    if(tool.command.isEmpty())return withIcon(openContainer(tool,preset,target));
    auto* pane=new ProcessPane;pane->setProperty("workspaceDataDir",property("workspaceDataDir"));auto* layout=new QVBoxLayout(pane);layout->setContentsMargins(15,12,15,12);
    auto* form=new QFormLayout;
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    QFormLayout* analysisForm=nullptr;
    QFormLayout* advancedForm=nullptr;
    QWidget* advancedBox=nullptr;
    QToolButton* advancedToggle=nullptr;
    StackScriptPanel* scriptPanel=nullptr;
    SequenceScriptPanel* sequencePanel=nullptr;
    FileScriptPanel* filePanel=nullptr;
    ScriptEffectList* post=nullptr;
    SolarScriptPanel* solarPanel=nullptr;
    QualityReview* qualityReview=nullptr;
    QPushButton* openRanking=nullptr;
    QToolButton* analysisParameters=nullptr;
    const int advancedCount=int(std::count_if(tool.fields.cbegin(),tool.fields.cend(),[](const Field& f){return f.advanced;}));
    const int basicCount=int(tool.fields.size())-advancedCount;
    const bool useAdvancedGroup=tool.id!="analyze"&&tool.group!="脚本"&&advancedCount>0;
    if(tool.id=="analyze"){
        layout->addLayout(form);
        auto* options=new QHBoxLayout;layout->addLayout(options);
        analysisParameters=new QToolButton;analysisParameters->setObjectName("qualityAnalysisParameters");
        analysisParameters->setText("分析参数");
        analysisParameters->setCheckable(true);analysisParameters->setChecked(true);
        analysisParameters->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);analysisParameters->setArrowType(Qt::DownArrow);
        options->addWidget(analysisParameters);options->addStretch();
        openRanking=new QPushButton("打开已有质量记录…");options->addWidget(openRanking);

        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);
        auto* content=new QWidget;auto* sections=new QVBoxLayout(content);sections->setContentsMargins(0,0,0,0);
        auto* parameters=new QWidget;analysisForm=new QFormLayout(parameters);sections->addWidget(parameters);
        qualityReview=new QualityReview(preset,content);sections->addWidget(qualityReview,1);qualityReview->hide();
        scroll->setWidget(content);layout->addWidget(scroll,1);
        connect(analysisParameters,&QToolButton::toggled,parameters,[=](bool expanded){
            parameters->setVisible(expanded);analysisParameters->setArrowType(expanded?Qt::DownArrow:Qt::RightArrow);
        });
    }else if(tool.id=="script-as4"){
        layout->addLayout(form);scriptPanel=new StackScriptPanel(pane,icons,previewClient);layout->addWidget(scriptPanel,1);
    }else if(tool.id=="script-derotation"||tool.id=="script-preprocess"){
        layout->addLayout(form);sequencePanel=new SequenceScriptPanel(pane,icons,tool);layout->addWidget(sequencePanel,1);
    }else if(tool.id=="imppg-original"||tool.id=="wj-macro"){
        layout->addLayout(form);filePanel=new FileScriptPanel(pane,icons,previewClient,tool.id=="wj-macro");layout->addWidget(filePanel,1);
    }else if(tool.id=="script-solar-timelapse"){
        layout->addLayout(form);solarPanel=new SolarScriptPanel(pane,icons);layout->addWidget(solarPanel,1);
    }else{
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);
        auto* fields=new QWidget;auto* container=new QVBoxLayout(fields);container->setContentsMargins(0,0,0,0);
        container->addLayout(form);
        if(useAdvancedGroup){
            advancedToggle=new QToolButton;advancedToggle->setObjectName("advancedToggle");
            advancedToggle->setText(QString("高级参数（%1 项）").arg(advancedCount));
            advancedToggle->setCheckable(true);advancedToggle->setChecked(false);
            advancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            advancedToggle->setArrowType(Qt::RightArrow);
            container->addWidget(advancedToggle);
            advancedBox=new QWidget;advancedForm=new QFormLayout(advancedBox);
            advancedForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
            advancedForm->setContentsMargins(8,2,0,2);advancedBox->hide();
            container->addWidget(advancedBox);
            connect(advancedToggle,&QToolButton::toggled,advancedBox,[=](bool expanded){
                advancedBox->setVisible(expanded);
                advancedToggle->setArrowType(expanded?Qt::DownArrow:Qt::RightArrow);
            });
        }
        container->addStretch();
        scroll->setWidget(fields);layout->addWidget(scroll,1);
    }
    auto* input=stepForm?stepForm->input:new AssetInput(tool,[this](const QString& path){return assetName(path);});
    if(hasScriptPostSteps(tool)){
        post=new ScriptEffectList(pane,icons);
        if(scriptPanel)scriptPanel->effectsLayout->addWidget(post,1);
        else if(sequencePanel)sequencePanel->effectsSection()->addRow(post);
        else if(filePanel)filePanel->effects->addWidget(post,1);
        post->droppedSteps=[this](const QMimeData* mime){bool copy=true;return droppedSteps(mime,copy);};
        post->editStep=[this,input](const ProcessStep& step,std::function<void(QVariantMap)> update){
            return openTool(*step.tool,step.values,input->path(),std::move(update));
        };
    }
    const auto current=target.isEmpty()?selectedAsset():target;
    if(!stepForm){
    input->resolveDocument=[this](QString path){return assetWindow(path);};
    input->updateAssets(assets(),selectedAsset());
    if(accepts(tool,current))input->setPath(current);
    connect(this,&Workspace::assetSelectionChanged,input,&AssetInput::updateAssets);
    }
    auto* inputRowWidget=new QWidget;auto* inputRow=new QHBoxLayout(inputRowWidget);inputRow->setContentsMargins(0,0,0,0);inputRow->setSpacing(6);
    if(!stepForm)inputRow->addWidget(input,1);
    if(tool.input!=Input::Folder){
        auto* browse=new QPushButton("文件…");browse->setToolTip("选择输入文件");inputRow->addWidget(browse);
        connect(browse,&QPushButton::clicked,pane,[=]{const auto filter=acceptsStillAndSequence(tool)?mediaFileFilter():tool.input==Input::Image?imageFilter:sequenceFilter;
            const auto compatible=solarPanel||QStringList{"solar-screen","solar-photometry","solar-north","animate"}.contains(tool.id)?
                QString("太阳序列 (*.smslist *.ser)"):filter;
            auto p=QFileDialog::getOpenFileName(pane,"选择输入",{},compatible);if(!p.isEmpty())input->setPath(p,true);});
    }
    if(tool.input!=Input::Image||acceptsStillAndSequence(tool)){
        auto* folder=new QPushButton("目录…");folder->setToolTip("选择图像序列目录");inputRow->addWidget(folder);
        connect(folder,&QPushButton::clicked,pane,[=]{auto p=QFileDialog::getExistingDirectory(pane,"选择图像序列");if(!p.isEmpty())input->setPath(p,true);});
    }
    form->addRow(tool.id=="rgb-combine"?"R · 红色":tool.id=="lrgb"?"RGB · 彩色底图":"输入素材",inputRowWidget);
    if(stepForm)form->setRowVisible(inputRowWidget,false);
    auto* chooseRow=new QWidget;auto* choose=new QHBoxLayout(chooseRow);choose->setContentsMargins(0,0,0,0);
    form->addRow("",chooseRow);
    QVariantMap seededPreset=solarPanel?solarScriptParameters(preset):preset;
    if(solarPanel&&preset.isEmpty())seededPreset=solarPanel->haDefaults;
    if(tool.id=="disk-calibration"){
        if(!seededPreset.contains("longitude")&&settings.contains("observing/longitude"))seededPreset["longitude"]=settings.value("observing/longitude");
        if(!seededPreset.contains("latitude-site")&&settings.contains("observing/latitude"))seededPreset["latitude-site"]=settings.value("observing/latitude");
    }
    QVector<std::function<QVariant()>> getters;
    QMap<QString,std::function<void(const QVariant&)>> setters;
    QMap<QString,ParameterControl*> fieldControls;
    QMap<QString,QFormLayout*> fieldForms;
    QMap<QString,QWidget*> fieldRows;
    QList<FileParameter*> fileControls;
    SolarFrameList* screenFrames=nullptr;
    const bool kernelGrid=tool.id=="panel-kernel"||tool.id=="registax-filter";
    QWidget* kernelBox=nullptr;
    QGridLayout* kernelMatrix=nullptr;
    if(kernelGrid){
        kernelBox=new QWidget;kernelBox->setObjectName("kernelMatrix");
        auto* kLayout=new QVBoxLayout(kernelBox);kLayout->setContentsMargins(0,2,0,2);kLayout->setSpacing(4);
        kernelMatrix=new QGridLayout;kernelMatrix->setContentsMargins(0,0,0,0);kernelMatrix->setSpacing(4);
        kLayout->addLayout(kernelMatrix);
        form->addRow("5×5 滤波核",kernelBox);
    }
    for(const auto& f:tool.fields){
        QVariant val=fieldValue(f,seededPreset);
        if(post&&f.key=="post-steps"){
            post->setSteps(val.toList());
            getters<<[post]{return QVariant(post->steps());};
            setters.insert(f.key,[post](QVariant v){if(validSolarDetailRecipe(v))post->setSteps(v.toList());});
            continue;
        }
        if(solarPanel&&f.key=="layer-recipe"){
            solarPanel->setProperty("layerRecipe",val);
            getters<<[solarPanel]{return solarPanel->property("layerRecipe");};
            setters.insert(f.key,[solarPanel](QVariant v){solarPanel->setProperty("layerRecipe",v);emit solarPanel->detailsChanged();});
            continue;
        }
        if(solarPanel&&f.key=="detail-steps"){
            solarPanel->setDetailSteps(val.toList());
            getters<<[solarPanel]{return QVariant(solarPanel->detailSteps());};
            setters.insert(f.key,[solarPanel](const QVariant& recipe){if(validSolarDetailRecipe(recipe))solarPanel->setDetailSteps(recipe.toList());});
            continue;
        }
        if(f.key=="drizzle-kernel"&&seededPreset.contains("pixfrac")&&!seededPreset.contains(f.key))val=QString("square");
        auto* section=solarPanel?solarPanel->section(f.key):scriptPanel?scriptPanel->section(f.key):
            sequencePanel?sequencePanel->section(f.key):filePanel?filePanel->files:
            (analysisForm?analysisForm:(f.advanced&&advancedForm?advancedForm:form));
        fieldForms.insert(f.key,section);
        if(f.key=="screen-selection"){
            screenFrames=new SolarFrameList(pane);
            screenFrames->setProperty("timelineState",seededPreset.value("timeline-state"));
            screenFrames->setProperty("solarReport",seededPreset.value("solar-report"));
            screenFrames->setSelection(val.toMap());
            section->addRow(screenFrames);
            getters<<[frames=screenFrames]{return QVariant(frames->selection());};
            setters.insert(f.key,[frames=screenFrames](const QVariant& selection){frames->setSelection(selection.toMap());});
            continue;
        }
        if(f.file){FileParameter* edit=nullptr;auto* row=fileField(edit,f,this);edit->setPath(val.toString());section->addRow(f.label,row);getters<<[edit]{return edit->path();};
            fieldRows.insert(f.key,row);
            fileControls.append(edit);
            setters.insert(f.key,[edit](const QVariant& v){edit->setPath(v.toString());});}
        else{
            if(stepForm&&f.key=="curve-points"){
                auto* curve=new ToneCurve(pane);
                curve->setPoints(val.toString());
                section->addRow(curve);
                getters<<[curve]{return curve->points();};
                setters.insert(f.key,[curve](const QVariant& v){curve->setPoints(v.toString());});
                continue;
            }
            auto* control=new ParameterControl(f,val,pane,solarPanel&&f.key=="curve-points");
            fieldRows.insert(f.key,control);
            if(kernelMatrix&&f.key.size()==3&&f.key.startsWith('k')&&f.key[1]>='0'&&f.key[1]<='4'&&f.key[2]>='0'&&f.key[2]<='4'){
                if(auto* s=control->findChild<QSlider*>("slider_"+f.key))s->hide();
                if(auto* b=control->findChild<QDoubleSpinBox*>("value_"+f.key)){b->setMinimumWidth(62);b->setButtonSymbols(QAbstractSpinBox::NoButtons);}
                kernelMatrix->addWidget(control,f.key[1].digitValue(),f.key[2].digitValue());
            }else if((solarPanel||tool.id=="solar-colorize")&&f.key.startsWith("map-")){
                // LevelsEditor owns the level controls and the disk color reference.
            }else if((solarPanel&&f.key=="curve-points")||f.key=="gradient-stops")section->addRow(control);
            else section->addRow(f.label,control);
            fieldControls.insert(f.key,control);
            getters<<[control]{return control->value();};
            setters.insert(f.key,[control](const QVariant& v){control->setValue(v);});
        }
    }
    if(kernelBox){
        auto* presetRow=new QHBoxLayout;
        static_cast<QVBoxLayout*>(kernelBox->layout())->addLayout(presetRow);
        auto applyKernel=[=](const std::array<double,25>& m,double div){
            for(int y=0;y<5;++y)for(int x=0;x<5;++x)
                if(auto it=setters.constFind(QString("k%1%2").arg(y).arg(x));it!=setters.cend())it.value()(m[size_t(y*5+x)]);
            if(auto it=setters.constFind("divisor");it!=setters.cend())it.value()(div);
        };
        auto addKernelPreset=[&](const QString& label,const std::array<double,25>& m,double div){
            auto* b=new QPushButton(label);presetRow->addWidget(b);
            connect(b,&QPushButton::clicked,pane,[applyKernel,m,div]{applyKernel(m,div);});
        };
        addKernelPreset("恒等",{0,0,0,0,0, 0,0,0,0,0, 0,0,1,0,0, 0,0,0,0,0, 0,0,0,0,0},1);
        addKernelPreset("锐化",{0,0,0,0,0, 0,0,-1,0,0, 0,-1,5,-1,0, 0,0,-1,0,0, 0,0,0,0,0},1);
        addKernelPreset("高斯",{1,4,6,4,1, 4,16,24,16,4, 6,24,36,24,6, 4,16,24,16,4, 1,4,6,4,1},256);
        addKernelPreset("拉普拉斯",{0,0,-1,0,0, 0,-1,-2,-1,0, -1,-2,16,-2,-1, 0,-1,-2,-1,0, 0,0,-1,0,0},1);
        if(setters.contains("divisor")){
            auto* norm=new QPushButton("归一化除数");presetRow->addWidget(norm);
            connect(norm,&QPushButton::clicked,pane,[fieldControls,setters]{
                double sum=0;
                for(int y=0;y<5;++y)for(int x=0;x<5;++x)
                    if(auto* c=fieldControls.value(QString("k%1%2").arg(y).arg(x)))sum+=c->value().toDouble();
                setters.value("divisor")(std::abs(sum)>1e-3?sum:1.);
            });
        }
        presetRow->addStretch();
    }
    auto setFieldVisible=[fieldForms,fieldControls](const QString& key,bool visible){
        if(auto* section=fieldForms.value(key))if(auto* control=fieldControls.value(key))section->setRowVisible(control,visible);
    };
    if(tool.id=="local-enhance"){
        auto refreshShape=[=]{
            const bool point=fieldControls.value("shape")->value()=="控制点";
            for(const QString key:{"point-x","point-y","point-radius","luma-tolerance","color-tolerance"})setFieldVisible(key,point);
            for(const QString key:{"crop-x","crop-y","crop-width","crop-height"})setFieldVisible(key,!point);
        };
        connect(fieldControls["shape"],&ParameterControl::valueChanged,pane,refreshShape);refreshShape();
    }
    if(auto* format=fieldControls.value("sequence-output")){
        auto updateFormat=[=](const QString& path){setFieldVisible("sequence-output",isSequence(path.trimmed()));};
        updateFormat(input->path());connect(input,&AssetInput::pathChanged,pane,updateFormat);
    }
    if(tool.id=="limb-stabilize"||tool.id=="solar-photometry"){
        auto* mode=fieldControls.value(tool.id=="limb-stabilize"?"align-mode":"mode");
        auto refreshRadius=[=]{
            setFieldVisible("jitter-radius",mode->value()=="hybrid");
            if(tool.id=="solar-photometry")setFieldVisible("meridian-flip",mode->value()=="disk"||mode->value()=="hybrid");
        };
        connect(mode,&ParameterControl::valueChanged,pane,refreshRadius);
        refreshRadius();
    }
    if(auto* mode=fieldControls.value("geometry-mode")){
        auto* view=fieldControls.value("view");
        auto* targetControl=fieldControls.value("target");
        auto update=[=]{
            const bool manual=mode->value()=="manual",features=view->value()=="叠印表面特征";
            auto body=targetControl->value().toString();
            if(body=="auto")body=observationBody(input->path());
            for(const auto* key:{"ratio","pa","latitude"})setFieldVisible(key,manual);
            setFieldVisible("celestial-north",!manual);
            setFieldVisible("fit-ring-axis",!manual&&(body.isEmpty()||body=="Saturn"));
            setFieldVisible("fit-jupiter-axis",!manual&&(body.isEmpty()||body=="Jupiter"));
            for(const auto* key:{"labels","feature"})setFieldVisible(key,features);
            for(auto* field:fileControls)if(field->objectName()=="file_solar-regions")
                if(auto* section=fieldForms.value("solar-regions"))section->setRowVisible(field->parentWidget(),features);
        };
        connect(mode,&ParameterControl::valueChanged,pane,update);
        connect(targetControl,&ParameterControl::valueChanged,pane,update);
        connect(input,&AssetInput::pathChanged,pane,update);
        connect(view,&ParameterControl::valueChanged,pane,update);update();
    }
    if(auto* automatic=fieldControls.value("reference-auto")){
        auto updateReference=[=]{setFieldVisible("reference",automatic->value()!="启用");};
        connect(automatic,&ParameterControl::valueChanged,pane,updateReference);
        updateReference();
    }
    if(auto* kernel=fieldControls.value("drizzle-kernel")){
        auto* scale=fieldControls.value("scale",fieldControls.value("drizzle"));
        kernel->setToolTip("根据入选帧的亚像素位移自动估计核宽，或手动设定。原始 Bayer 优先按感光像素分别投影 R、G、B。");
        auto* recenter=fieldControls.value("drizzle-recenter");
        if(recenter)recenter->setToolTip("只用于原始 Bayer 高斯投影。按实际采样位置校正红蓝通道，减轻边缘的周期性色纹。");
        auto updateKernel=[=]{
            const bool drizzle=!scale||scale->value()!="1";
            for(const auto* key:{"drizzle-kernel","drizzle-quality-weights","drizzle-flux-normalize"})
                setFieldVisible(key,drizzle);
            if(recenter){
                const bool supported=drizzle&&kernel->value().toString().endsWith("gaussian")&&
                                     (!scriptPanel||scriptPanel->isBayerDrizzle());
                setFieldVisible("drizzle-recenter",drizzle&&(supported||recenter->value()=="启用"));
                auto* choices=recenter->findChild<QButtonGroup*>("value_drizzle-recenter");
                choices->button(1)->setEnabled(supported);
            }
            setFieldVisible("pixfrac",drizzle&&kernel->value()=="square");
            setFieldVisible("drizzle-sigma",drizzle&&kernel->value()=="gaussian");
        };
        connect(kernel,&ParameterControl::valueChanged,pane,updateKernel);
        if(recenter)connect(recenter,&ParameterControl::valueChanged,pane,updateKernel);
        if(scriptPanel)connect(scriptPanel,&StackScriptPanel::bayerDrizzleChanged,pane,updateKernel);
        if(scale)connect(scale,&ParameterControl::valueChanged,pane,updateKernel);
        updateKernel();
    }
    auto values=[&tool,getters,scriptPanel,input]{
        QVariantMap data;for(int i=0;i<getters.size();++i)data[tool.fields[i].key]=getters[i]();
        if(scriptPanel){
            const auto excluded=scriptPanel->review->excludedFrames();
            if(!excluded.isEmpty()){data["excluded"]=excluded;data["excluded-source"]=input->path();}
        }
        return data;
    };
    if(solarPanel||tool.id=="solar-colorize"||tool.id=="stretch"){
        auto* statistics=new PreviewClient(pane);
        auto addLevels=[&,this](bool mapping){
            auto* graph=new LevelsEditor(fieldControls,mapping,statistics,pane);
            const QString position=mapping?"gradient-stops":"black";
            auto* layout=fieldForms[position];
            int row=-1;QFormLayout::ItemRole role;
            layout->getWidgetPosition(fieldControls[position],&row,&role);
            layout->insertRow(row+(mapping?1:0),graph);
            graph->source=[=,this,&tool]{
                auto path=input->path();
                const auto p=values();
                const int frame=solarPanel?p["reference"].toInt()-1:frameForPreview(path);
                QString channel=tool.id=="stretch"?p["channel"].toString():QString();
                if(!QStringList{"R","G","B"}.contains(channel))channel="L";
                QJsonObject q{{"path",path},{"frame",qMax(0,frame)},{"histChannel",channel},
                              {"solar_sequence",solarPanel!=nullptr},{"raw_sequence",solarPanel!=nullptr}};
                if(solarPanel&&mapping){
                    // Match the representative preview immediately before the gradient,
                    // even when the user is setting levels before enabling colorization.
                    auto params=p;params["enable-colorize"]="0";params["enable-geometry"]="0";
                    QJsonArray steps;
                    for(const auto& step:solarPreviewStages({&tool,params}))
                        steps.append(QJsonObject{{"id",step.tool->command},{"values",QJsonObject::fromVariantMap(step.values)}});
                    q["steps"]=steps;
                }
                return q;
            };
            if(!mapping){
                auto* mode=fieldControls.value(solarPanel?"curve-mode":"stretch-mode");
                auto update=[=]{layout->setRowVisible(graph,mode->value()=="levels");};
                connect(mode,&ParameterControl::valueChanged,graph,update);update();
            }
            connect(input,&AssetInput::pathChanged,graph,&LevelsEditor::refresh);
            if(!solarPanel)connect(this,&Workspace::documentPixelsChanged,graph,&LevelsEditor::refresh);
            if(solarPanel&&mapping)connect(solarPanel,&SolarScriptPanel::detailsChanged,graph,&LevelsEditor::refresh);
            for(auto it=fieldControls.cbegin();it!=fieldControls.cend();++it){
                const auto& key=it.key();
                if(key=="channel"||key=="reference"||(solarPanel&&mapping&&solarScriptPage(key)==3))
                    connect(it.value(),&ParameterControl::valueChanged,graph,&LevelsEditor::refresh);
            }
        };
        if(fieldControls.contains("map-black"))addLevels(true);
        if(fieldControls.contains("out-black"))addLevels(false);
    }
    if(auto* variant=fieldControls.value(variantControl(tool.id))){
        auto update=[id=tool.id,variant,fieldRows,fieldForms,input]{
            const auto mode=variant->value().toString();
            for(auto it=fieldRows.begin();it!=fieldRows.end();++it){
                const auto& key=it.key();
                if(key=="sequence-output"){fieldForms.value(key)->setRowVisible(it.value(),isSequence(input->path()));continue;}
                if(id=="local-enhance"&&(key.startsWith("point-")||key.endsWith("-tolerance")||key.startsWith("crop-")))continue;
                fieldForms.value(key)->setRowVisible(it.value(),variantFieldVisible(id,key,mode));
            }
        };
        connect(variant,&ParameterControl::valueChanged,pane,update);update();
        if(tool.id=="wavelet-layers"){
            auto* exportRwv=new QPushButton("导出 RWV 预设…");exportRwv->setObjectName("exportRwv");choose->addWidget(exportRwv);
            auto* preset=pane->findChild<FileParameter*>("file_rwv");
            auto available=[variant,preset,exportRwv]{exportRwv->setEnabled(variant->value()=="rwv"&&preset->path().isEmpty());};
            connect(variant,&ParameterControl::valueChanged,pane,available);
            connect(preset,&FileParameter::pathChanged,pane,available);available();
            connect(exportRwv,&QPushButton::clicked,pane,[=,this]{
                auto path=QFileDialog::getSaveFileName(this,"导出 RWV 预设","wavelets.rwv","RWV 小波预设 (*.rwv)");
                if(path.isEmpty())return;
                if(!path.endsWith(".rwv",Qt::CaseInsensitive))path+=".rwv";
                note(saveRwvSettings(path,values())?"已保存 RWV 预设":"无法保存 RWV 预设");
            });
        }
    }
    if (auto* control = fieldControls.value("edge-aps")) {
        control->setToolTip("为靠近画面边缘且有足够纹理的区域补点。也可手工放置跨边方框。");
    }
    if (auto* control = fieldControls.value("ap-brightness"))
        control->setToolTip("参考图中 AP 方框的平均线性亮度下限。0–1 对应从黑到满刻度。");
    if (auto* control = fieldControls.value("ap-contrast"))
        control->setToolTip("参考图中 AP 方框内亮度的标准差下限。调高可减少缺少纹理的对齐点。");
    if (auto* control = fieldControls.value("ap-center-brightness"))
        control->setToolTip("参考图中 AP 中心 3×3 邻域的平均线性亮度下限。调低可保留暗环或卫星，设为 0 可关闭。手工对齐点始终按列表使用。");
    if (auto* control = fieldControls.value("expand")) {
        control->setToolTip("保留稳像后各帧在原画幅外的有效像素。多通道分开叠加再合成时，使用原尺寸可统一画幅。");
    }
    auto setParameters=[setters,solarPanel,scriptPanel,input](const QVariantMap& inputParams){
        const auto params=solarPanel?solarScriptParameters(inputParams):inputParams;
        for(auto it=params.cbegin();it!=params.cend();++it){
            if(scriptPanel&&it.key()=="ranking")continue;
            const auto setter=setters.constFind(it.key());if(setter!=setters.cend())setter.value()(it.value());
        }
        if(scriptPanel&&params.contains("excluded")){
            const auto origin=params.value("excluded-source").toString();
            scriptPanel->review->setExcludedFrames(origin.isEmpty()||QFileInfo(origin)==QFileInfo(input->path())?
                params.value("excluded").toList():QVariantList{});
        }
        // Changes to range/estimator invalidate the previous ranking. Load the new one last.
        if(scriptPanel&&params.contains("ranking"))setters.value("ranking")(params.value("ranking"));
    };
    if(filePanel){
        auto* recipe=pane->findChild<FileParameter*>("file_preset");
        auto refresh=[=]{filePanel->read(recipe->path());};
        connect(recipe,&FileParameter::pathChanged,filePanel,refresh);refresh();
        auto updateImage=[=,this]{filePanel->picture->setFrame(input->path(),frameForPreview(input->path()));};
        connect(input,&AssetInput::pathChanged,filePanel,updateImage);updateImage();
        filePanel->previewPrefix=[=,this](QVariantList steps){
            if(input->path().isEmpty()){note("请先选择输入图像");return;}
            showPreview(input->path(),findTool("process-container"),{{"steps",steps}},pane,false,frameForPreview(input->path()));
        };
    }
    if(sequencePanel){
        sequencePanel->setParameters=setParameters;
        auto sync=[=]{sequencePanel->synchronize(input->path(),values());};
        connect(input,&AssetInput::pathChanged,sequencePanel,sync);
        for(auto* c:fieldControls)connect(c,&ParameterControl::valueChanged,sequencePanel,sync);
        for(auto* c:fileControls)connect(c,&FileParameter::pathChanged,sequencePanel,sync);
        connect(post,&ScriptEffectList::changed,sequencePanel,sync);sync();
    }
    if(auto* curve=fieldControls.value("curve-points"))if(auto* smooth=fieldControls.value("smooth")){
        auto updateCurve=[=]{curve->setCurveSmooth(smooth->value()=="1");};
        connect(smooth,&ParameterControl::valueChanged,pane,updateCurve);updateCurve();
    }
    auto* lastSolarReview=solarPanel&&screenFrames?new QPushButton("复核上次成片…",pane):nullptr;
    if(screenFrames){
        auto* mode=fieldControls.value("screen-mode");
        const auto jumpKey=solarPanel?"screen-brightness-jump":"brightness-jump";
        fieldControls.value(jumpKey)->setToolTip("前后各取最多 5 帧。亮度同时低于或高于两侧中位数达到阈值时剔除。每侧至少需 2 帧。设为 0 可保留突变帧交给平场修复。");
        auto* review=new QPushButton("异常帧复核…");
        review->setObjectName("reviewSolarFrames");
        auto* openTimeline=new QPushButton("打开时间轴");openTimeline->setObjectName("openSolarTimeline");
        auto* reviews=new QHBoxLayout;reviews->addWidget(review);reviews->addWidget(openTimeline);
        fieldForms.value("screen-selection")->addRow(reviews);
        connect(openTimeline,&QPushButton::clicked,pane,[=,this]{
            if(input->path().isEmpty()){QMessageBox::information(pane,"序列时间轴","请先选择太阳序列。");return;}
            std::function<void(QVariantMap)> render;
            if(solarPanel)render=[=](QVariantMap params){
                pane->setProperty("timelinePreview",params);
                solarPanel->previewAnimation->click();
                pane->setProperty("timelinePreview",QVariant());
            };
            openSolarTimeline(findChild<QWidget*>("solarTimelineHost"),screenFrames,input->path(),values,setParameters,render);
            activatePane("timeline-dock");
        });
        screenFrames->setProperty("timelineSource",input->path());
        connect(input,&AssetInput::pathChanged,screenFrames,[=]{
            if(screenFrames->property("timelineSource")!=input->path()){
                screenFrames->setProperty("solarReport",{});
                if(lastSolarReview)lastSolarReview->hide();
            }
            screenFrames->setProperty("timelineSource",input->path());
        });
        const auto reviewCurrent=[=](bool preferFlat){
            const auto path=input->path();
            if(path.isEmpty()){QMessageBox::information(pane,"异常帧复核","请先选择太阳序列。");return;}
            auto reviewParams=values();
            reviewParams["solar-report"]=screenFrames->property("solarReport");
            reviewParams["prefer-flat-review"]=preferFlat;
            openSolarReview(pane,path,reviewParams,[=](const QBitArray& drop,const QVariantMap& recipe){
                if(input->path()!=path)return;
                QVariantMap changes;
                if(drop.count(true)||!screenFrames->selection().isEmpty()){
                    if(mode->value()=="auto")changes["screen-mode"]="both";
                    if(solarPanel)changes["enable-screen"]="1";
                }
                if(!recipe.isEmpty())changes["layer-recipe"]=recipe;
                setParameters(changes);screenFrames->applyReview(drop);
            });
        };
        connect(review,&QPushButton::clicked,pane,[=]{reviewCurrent(false);});
        if(lastSolarReview){
            lastSolarReview->setObjectName("reviewLastSolarResult");
            lastSolarReview->setToolTip("对照原片查看本次导出的平场限幅和跳过记录。仅在应用复核结果后修改手选清单。");
            connect(lastSolarReview,&QPushButton::clicked,pane,[=]{reviewCurrent(true);});
        }
        connect(screenFrames,&SolarFrameList::referenceRequested,pane,[setParameters](int frame){
            setParameters({{"reference",frame}});
        });
        screenFrames->setSource(input->path());
        connect(input,&AssetInput::pathChanged,screenFrames,&SolarFrameList::setSource);
        auto refreshScreen=[=]{
            const auto choice=mode->value();
            const bool manual=choice!="auto";
            fieldForms.value("screen-selection")->setRowVisible(screenFrames,manual);
            screenFrames->setManual(manual);
            setFieldVisible(solarPanel?"screen-threshold":"threshold",choice!="manual");
            setFieldVisible(jumpKey,choice!="manual");
            setFieldVisible(solarPanel?"screen-require-disk":"require-disk",choice!="manual");
        };
        connect(mode,&ParameterControl::valueChanged,pane,refreshScreen);refreshScreen();
        if(solarPanel)
            connect(mode->findChild<QButtonGroup*>("value_screen-mode"),&QButtonGroup::idClicked,pane,[=](int id){
                if(id!=0)setParameters({{"enable-screen","1"}});
            });
        connect(screenFrames,&SolarFrameList::selectionChanged,input,[=]{
            const auto selected=screenFrames->selection();
            if(!solarFrameExclusionRecord({{"screen-mode","manual"},{"screen-selection",selected}},input->path()).isEmpty())
                input->setPath(input->path(),true);
        });
    }
    if(solarPanel){
        solarPanel->loadPreset=setParameters;
        auto* editLayers=new QPushButton("编辑代表帧图层");editLayers->setObjectName("editSolarLayers");
        inputRow->addWidget(editLayers);
        auto* layerMenu=new QMenu(editLayers);editLayers->setMenu(layerMenu);
        auto useRecipe=[panel=QPointer<SolarScriptPanel>(solarPanel),setParameters](QVariantMap p){
            if(!panel||!panel->isEnabled())return;
            auto plan=SolarLayerPlan::compile(p);if(!plan.problem.isEmpty()){panel->reportProblem(plan.problem);return;}
            panel->setProperty("previousRecipe",panel->property("layerRecipe"));
            QVariantMap params{{"layer-recipe",p}};
            for(int stage:plan.blocks.keys())params[QStringList{"enable-curve","enable-detail","enable-colorize"}[stage-3]]="1";
            setParameters(params);emit panel->detailsChanged();
        };
        auto* exact=layerMenu->addAction("按当前筛帧、稳像和亮度匹配准备代表帧");
        exact->setObjectName("prepareSolarRepresentative");
        auto* prepare=new ContainerRun(pane);
        auto* cancelPrep=layerMenu->addAction("停止准备代表帧",pane,[prepare]{prepare->cancel();});cancelPrep->setEnabled(false);
        connect(exact,&QAction::triggered,pane,[=,this,&tool]{
            if(prepare->busy())return;
            const auto source=input->path();
            if(!accepts(tool,source)){solarPanel->reportProblem("请先选择太阳序列");return;}
            auto data=values();auto recipe=data.value("layer-recipe").toMap();
            auto origin=data.value("reference",1).toInt();
            data.remove("layer-recipe");
            for(auto k:{"enable-curve","enable-detail","enable-colorize","enable-geometry","enable-export"})data[k]="0";
            auto stages=solarAnimationStages({&tool,data},true);
            auto open=[=,this](QString path,int index){
                try{
                    auto sequence=solar::loadSequence(path.toStdWString(),false);
                    int n=index>0?index-1:int(sequence.reference);
                    if(n<0||n>=sequence.frames.size()){solarPanel->reportProblem("请重新选择参考帧");return;}
                    auto frame=solar::readFrame(sequence,n);
                    sms::Image raw;raw.w=frame.w;raw.h=frame.h;raw.c=frame.color()?3:1;
                    raw.p=frame.color()?std::move(frame.rgb):std::move(frame.p);
                    QDir cache(QDir(resultsDir).filePath("layer-snapshots"));cache.mkpath(".");
                    auto target=cache.filePath("representative-"+Layers::unique()+".fits");
                    sms::writeFits(target.toStdWString(),raw);
                    layersPanel->loadRepresentative(target,recipe,useRecipe,true);
                }catch(const std::exception&){solarPanel->reportProblem("无法读取准备好的代表帧，请检查参考帧和磁盘空间");}
            };
            if(stages.isEmpty()){open(source,origin);return;}
            auto temp=std::make_shared<QTemporaryDir>(QDir::tempPath()+"/pp-representative-XXXXXX");
            if(!temp->isValid()){solarPanel->reportProblem("无法建立临时目录");return;}
            exact->setEnabled(false);cancelPrep->setEnabled(true);input->setEnabled(false);
            prepare->progress=[solarPanel](const QString& info){solarPanel->reportProblem(info);};
            prepare->publish=[open](const JobTarget&,const Tool& t,const QString& output,const QByteArray& bytes,bool){
                open(productPaths(t,output,bytes).value(0),0);
            };
            prepare->finished=[=](int,int,bool){
                exact->setEnabled(true);cancelPrep->setEnabled(false);input->setEnabled(true);
                QTimer::singleShot(0,pane,[temp]{temp->remove();});
            };
            prepare->start({{source,{}}},stages,true,temp->path(),-1,true);
        });
        layerMenu->addAction("在图层面板编辑原片（跳过稳像与亮度匹配）",pane,[=,this]{
            try{
                const auto files=solar::sequenceImagePaths(input->path().toStdWString());
                int frame=solarPanel->reference->value()-1;
                if(frame<0||size_t(frame)>=files.size()){solarPanel->reportProblem("请重新选择参考帧");return;}
                layersPanel->loadRepresentative(QString::fromStdWString(files[frame].wstring()),solarPanel->property("layerRecipe").toMap(),useRecipe);
            }catch(const std::exception&){solarPanel->reportProblem("请选择图片目录或清单，SER 请先提取代表帧。");}
        });
        layerMenu->addAction("导入图层配方…",pane,[=]{
            auto path=QFileDialog::getOpenFileName(pane,"导入图层配方",{},"图层配方 (*.pplayer.json)");if(path.isEmpty())return;
            QString why;auto recipe=Presets::load(path,why);
            if(!why.isEmpty())solarPanel->reportProblem(why);else useRecipe(recipe);
        });
        layerMenu->addAction("切回传统参数，保留配方草稿",pane,[=]{useRecipe({});});
        layerMenu->addAction("恢复上次配方 / 撤销切换",pane,[=]{useRecipe(solarPanel->property("previousRecipe").toMap());});
        solarPanel->droppedSteps=[this](const QMimeData* mime){bool copy=true;return droppedSteps(mime,copy);};
        solarPanel->editStep=[this,input](const ProcessStep& step,std::function<void(QVariantMap)> update){
            return openTool(*step.tool,step.values,input->path(),std::move(update));
        };
        const QStringList sections{"screen","align","photometry","curve","detail","colorize","geometry","export"};
        for(const auto& section:sections){
            const auto key="enable-"+section;
            const int page=solarScriptPage(key);
            const auto phase=std::find_if(tool.fields.begin(),tool.fields.end(),[&](const auto& field){return field.key==key;});
            auto* button=presetButton(pane,settings,tool.id+'/'+section,phase->label.mid(2),[=,&tool]{
                QVariantMap selected;
                const auto data=values();
                for(const auto& field:tool.fields)if(solarScriptPage(field.key)==page)selected[field.key]=data.value(field.key);
                return selected;
            },[=,&tool](const QVariantMap& data){
                QVariantMap selected;
                for(const auto& field:tool.fields)if(solarScriptPage(field.key)==page&&data.contains(field.key))selected[field.key]=data.value(field.key);
                setParameters(selected);
            },[=](const QVariantMap& data){return section!="detail"||validSolarDetailRecipe(data.value("detail-steps"));},
                section=="detail"?QString("detail-steps"):QString());
            button->setText("步骤预设");button->setObjectName("solarStagePresets_"+section);
            solarPanel->section(key)->addRow(button);
        }
        connect(solarPanel->reference,&QSpinBox::valueChanged,pane,[=](int frame){setParameters({{"reference",frame}});});
        auto* update=new QTimer(pane);update->setSingleShot(true);
        auto refresh=[=,&tool]{
            const auto p=values();
            solarPanel->synchronize(tool,p);
            const bool texture=p["enable-align"]=="1"&&p["align-mode"]=="texture";
            setFieldVisible("jitter-radius",p["enable-align"]=="1"&&p["align-mode"]=="hybrid");
            setFieldVisible("meridian-flip",p["enable-align"]=="1"&&(p["align-mode"]=="disk"||p["align-mode"]=="hybrid"));
            const bool flat=p["temporal-flat"].toDouble()>0;
            fieldControls.value("cloud")->setEnabled(!texture&&!flat);
            fieldControls.value("cloud-scale")->setEnabled(!texture&&!flat);
            setFieldVisible("cloud-scale",!flat&&solarPanel->advancedCloud->isChecked());
            for(const auto* key:{"flat-recover","flat-radius","flat-scale","flat-limit","flat-anchor","flat-gap","flat-meter","flat-protect"})setFieldVisible(key,flat);
            for(const auto* key:{"curve-points","smooth"})setFieldVisible(key,p["curve-mode"]=="points");
            for(const auto* key:{"black","white","gamma","out-black","out-white"})setFieldVisible(key,p["curve-mode"]=="levels");
            setFieldVisible("north-angle",p["north-mode"]=="manual");
            setFieldVisible("gong-utc",p["north-mode"]=="gong");
            for(const auto* key:{"crop-x","crop-y","crop-width","crop-height"})setFieldVisible(key,p["enable-crop"]=="1");
            const bool resize=p["enable-resize"]=="1",dimensions=p["resize-mode"]=="dimensions";
            for(const auto* key:{"resize-mode","resize-kernel"})setFieldVisible(key,resize);
            setFieldVisible("resize-scale",resize&&!dimensions);
            setFieldVisible("resize-width",resize&&dimensions);setFieldVisible("resize-height",resize&&dimensions);
        };
        connect(update,&QTimer::timeout,pane,refresh);
        auto defer=[update]{update->start(0);};
        for(auto* control:fieldControls)connect(control,&ParameterControl::valueChanged,pane,defer);
        connect(solarPanel,&SolarScriptPanel::detailsChanged,pane,defer);
        if(screenFrames)connect(screenFrames,&SolarFrameList::selectionChanged,pane,defer);
        connect(solarPanel->advancedCloud,&QToolButton::toggled,pane,defer);
        refresh();
    }else if(tool.id=="solar-north"){
        auto* mode=fieldControls.value("north-mode");
        auto update=[=]{setFieldVisible("north-angle",mode->value()=="manual");setFieldVisible("gong-utc",mode->value()=="gong");};
        connect(mode,&ParameterControl::valueChanged,pane,update);update();
    }
    if(auto* utc=fieldControls.value("gong-utc")){
        auto* reference=fieldControls.value("reference");
        auto* zone=fieldControls.value("north-timezone");
        auto* mode=fieldControls.value("north-mode");
        auto* timer=new QTimer(utc);timer->setSingleShot(true);timer->setInterval(120);
        auto refresh=[=]{
            const bool active=mode->value()=="gong";
            setFieldVisible("north-timezone",active&&utc->value().toString().isEmpty());
            timer->stop();
            if(active){
                const bool hasSource=!input->path().isEmpty();
                utc->setAutomaticUtc({},hasSource?"正在读取参考帧时间…":"选择素材后自动读取参考帧时间");
                if(hasSource)timer->start();
            }
        };
        connect(timer,&QTimer::timeout,utc,[=]{
            const auto source=input->path();
            const auto frame=reference->value().toInt();
            const bool filenameIsUtc=zone->value()=="utc";
            auto* watcher=new QFutureWatcher<SolarCaptureTime>(utc);
            connect(watcher,&QFutureWatcher<SolarCaptureTime>::finished,utc,[=]{
                const auto result=watcher->result();watcher->deleteLater();
                if(source!=input->path()||frame!=reference->value().toInt()||filenameIsUtc!=(zone->value()=="utc"))return;
                utc->setAutomaticUtc(result.utc,"参考帧无可识别时间，可手动选择",result.tooltip());
            });
            watcher->setFuture(QtConcurrent::run(solarReferenceTime,source,frame,filenameIsUtc));
        });
        for(auto* control:{reference,zone,mode,utc})connect(control,&ParameterControl::valueChanged,utc,refresh);
        connect(input,&AssetInput::pathChanged,utc,refresh);refresh();
    }
    if(solarPanel||tool.id=="animate"){
        const QString prefix=solarPanel?"export-":"";
        auto* format=fieldControls.value(prefix+"format");
        auto* width=fieldControls.value(prefix+"width");
        auto* gifWidth=fieldControls.value(prefix+"gif-width");
        gifWidth->setToolTip("只改变 GIF 的宽度，高度按比例计算。0 跟随最大宽度。多格式导出的图像序列保留处理后的分辨率。");
        fieldControls.value(prefix+"gif-mb")->setToolTip("0 表示不限。1 MB 为 1,000,000 字节。试编码后检查实际大小，不截断动图。");
        fieldControls.value(prefix+"gif-auto-fps")->setToolTip("优先保留全部帧。超限时可降低 GIF 帧数并保持时长，不影响视频与图像序列。关闭时仅调整调色板与抖动。");
        auto updateFormats=[=]{
            const auto list=format->value().toString().split(',');
            const bool gif=list.contains("gif"),mp4=list.contains("mp4");
            setFieldVisible(prefix+"fps",gif||mp4);
            setFieldVisible(prefix+"width",mp4||!gif||!gifWidth->value().toInt());
            for(auto key:{"gif-width","gif-mb","gif-fps","gif-auto-fps"})setFieldVisible(prefix+key,gif);
        };
        connect(format,&ParameterControl::valueChanged,pane,updateFormats);
        connect(gifWidth,&ParameterControl::valueChanged,pane,updateFormats);
        updateFormats();
    }
    if(auto* outputFormat=fieldControls.value("stack-output")){
        auto* useUtc=new QPushButton(pane);
        useUtc->setObjectName("stackUtcHint");
        useUtc->setToolTip("使用浮点 FITS 保留有效的拍摄中点，方便随后自转校正。没有 UTC 的素材不会被补写时间。");
        form->addRow("",useUtc);
        auto timed=std::make_shared<bool>(false);
        auto updateHint=[=]{
            const bool fits=outputFormat->value()=="浮点 FITS（含可用 UTC）";
            form->setRowVisible(useUtc,*timed);
            useUtc->setText(fits?"检测到 UTC · FITS 将保存拍摄中点":"检测到 UTC · 改用 FITS 保留拍摄中点");
            useUtc->setEnabled(!fits);
        };
        auto inspectTime=[=](const QString& path){
            *timed=false;
            const auto info=QFileInfo(path);const auto suffix=info.suffix().toLower();
            if(isSequence(path)&&(suffix=="ser"||suffix=="smslist"||info.isDir()))try{
                const sms::SerReader reader(path.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
                if(reader.info.frames){
                    if(reader.info.hasTimestamps)*timed=reader.timestamp(reader.info.frames/2)>0;
                    else *timed=sms::readObservation(reader.imagePath(0)).ticks>0;
                }
            }catch(const std::exception&){}
            updateHint();
        };
        connect(input,&AssetInput::pathChanged,pane,inspectTime);
        connect(outputFormat,&ParameterControl::valueChanged,pane,updateHint);
        connect(useUtc,&QPushButton::clicked,pane,[=]{outputFormat->setValue("浮点 FITS（含可用 UTC）");});
        inspectTime(input->path());
    }
    if(scriptPanel){
        scriptPanel->loadPreset=setParameters;
        auto* selection=fieldControls.value("selection");
        auto* ranking=pane->findChild<FileParameter*>("file_ranking");
        auto* top=fieldControls.value("top");
        auto* percent=fieldControls.value("percent");
        auto* selectionHint=new QLabel;
        selectionHint->setObjectName("stackSelectionHint");
        selectionHint->setWordWrap(true);
        scriptPanel->section("percent")->addRow(selectionHint);
        auto updateStages=[=]{
            const bool global=selection->value()=="全局排名选帧";
            scriptPanel->review->setSelection(percent->value().toDouble(),top->value().toInt(),global);
            auto* rankingRow=ranking->parentWidget();rankingRow->setEnabled(global);
            const bool fixedCount=global&&top->value().toInt()>0;
            top->setEnabled(global);
            percent->setEnabled(!fixedCount);
            selectionHint->setText(!global?
                "比例应用于每个 AP 点。全图处理帧数是各点入选帧与全局兜底帧去重后的合计。":
                fixedCount?"正按指定帧数全局筛选。将指定帧数设为 0 后，才会使用保留比例。":
                "先按全局质量排名保留指定比例的有效帧。后面的配准与叠加只用已入选的录像片段。");
            const bool useRange=!global||ranking->path().isEmpty();
            for(const auto* key:{"first","last","step"}){
                fieldControls.value(QString::fromLatin1(key))->setEnabled(useRange);
            }
            rankingRow->setToolTip("使用已有记录时，选帧范围取自该记录");
        };
        connect(selection,&ParameterControl::valueChanged,pane,updateStages);
        connect(top,&ParameterControl::valueChanged,pane,updateStages);
        connect(percent,&ParameterControl::valueChanged,pane,updateStages);
        connect(ranking,&FileParameter::pathChanged,pane,updateStages);updateStages();
        auto* raw=new PreviewWindow(previewClient);
        raw->setObjectName("stackPreview");raw->setWindowFlags(Qt::Widget|Qt::FramelessWindowHint);
        raw->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
        scriptPanel->sourcePreview->addWidget(raw,1);
        const auto* color=fieldControls.value("color");
        auto showRaw=[=,&tool]{
            const auto path=input->path();
            const auto pattern=color->value().toString();
            const auto index=QStringList{"rggb","grbg","gbrg","bggr"}.indexOf(pattern);
            if(!accepts(tool,path)){raw->requestJob({}, {},pane,false);return;}
            raw->requestSequenceFrame(path,index>=0?8+int(index):pattern=="mono"?0:-1,pane);
        };
        connect(color,&ParameterControl::valueChanged,pane,showRaw);
        connect(input,&AssetInput::pathChanged,pane,showRaw);showRaw();
        auto updateStackMethod=[=,&tool]{
            const auto path=input->path();
            auto params=values();params.remove("post-steps");
            const auto stages=workflowStages({&tool,params});
            scriptPanel->describeStack(accepts(tool,path)?path:QString(),stages.back().process);
        };
        auto* cfaAlignment=fieldControls.value("cfa-rgb-align");
        auto* cfaChoices=cfaAlignment->findChild<QButtonGroup*>("value_cfa-rgb-align");
        const auto* scale=fieldControls.value("scale");
        auto updateCfaAlignment=[=]{
            const bool supported=scriptPanel->isBayerDrizzle();
            const bool requested=cfaAlignment->value()=="启用"&&scale->value().toDouble()>1;
            setFieldVisible("cfa-rgb-align",supported||requested);
            cfaChoices->button(1)->setEnabled(supported);
            cfaAlignment->setToolTip(supported?QString("在原始感光点投影时，把 R、B 的位置和大小校正到 G。"):
                QString("此校正需要原始 Bayer Drizzle。可调整素材设置，或关闭此校正。"));
        };
        connect(scriptPanel,&StackScriptPanel::bayerDrizzleChanged,pane,updateCfaAlignment);
        connect(cfaAlignment,&ParameterControl::valueChanged,pane,updateCfaAlignment);
        connect(scale,&ParameterControl::valueChanged,pane,updateCfaAlignment);
        updateCfaAlignment();
        connect(scriptPanel,&StackScriptPanel::alignmentActivated,pane,updateStackMethod);
        connect(input,&AssetInput::pathChanged,pane,updateStackMethod);
        for(const auto* key:{"scale","color","drizzle-kernel","blur-x","blur-y","row-noise","column-noise","background-adu"})
            if(auto* control=fieldControls.value(key))connect(control,&ParameterControl::valueChanged,pane,updateStackMethod);
        for(auto* file:fileControls)if(file->objectName()=="file_dark"||file->objectName()=="file_flat")
            connect(file,&FileParameter::pathChanged,pane,updateStackMethod);

    }
    auto* state=new QLabel("就绪");state->setTextFormat(Qt::PlainText);state->setWordWrap(true);state->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if(tool.id=="extract-channel"){
        auto* channels=fieldControls.value("channel");auto* shortcuts=new QHBoxLayout;
        for(const auto& [label,selection]:{std::pair{QString("仅 RGB"),QString("红,绿,蓝")},
                                           std::pair{QString("全选 LRGB"),QString("红,绿,蓝,亮度")}}){
            auto* button=new QPushButton(label);shortcuts->addWidget(button);
            connect(button,&QPushButton::clicked,pane,[channels,selection]{channels->setValue(selection);});
        }
        shortcuts->addStretch();form->addRow("",shortcuts);
    }
    if(tool.id=="rgb-combine"||tool.id=="lrgb"){
        const bool split=tool.id=="rgb-combine";
        auto* loadGroup=new QPushButton(split?"载入同组 LRGB":"载入同组 L");loadGroup->setObjectName("loadChannelGroup");
        loadGroup->setToolTip("按拍摄组与处理版本匹配同目录和已打开的素材；如有多个候选会列出供选择。");
        choose->addWidget(loadGroup);
        connect(loadGroup,&QPushButton::clicked,pane,[=,this]{
            const auto selected=input->path().isEmpty()?selectedAsset():input->path();
            const QFileInfo origin(selected);
            auto anchor=channelIdentity(selected);
            if(!split&&anchor.group.isEmpty()&&origin.isFile())
                anchor.group=origin.dir().absoluteFilePath(origin.completeBaseName()).toCaseFolded();
            if(anchor.group.isEmpty()){state->setText("请先选择一个带 L/R/G/B 后缀或含通道来源记录的素材");return;}
            auto candidates=assets();
            for(const auto& name:origin.dir().entryList(QDir::Files)){
                const auto path=origin.dir().absoluteFilePath(name);
                if(isImage(path)||isSequence(path))candidates<<path;
            }
            candidates.removeDuplicates();
            QMap<QString,QStringList> matches;
            const auto* anchorWindow=assetWindow(selected);
            const auto size=anchorWindow?anchorWindow->property("rasterSize").toSize():QSize();
            for(const auto& path:candidates){
                if(!(isSequence(selected)?isSequence(path):isImage(path)))continue;
                const auto id=channelIdentity(path);
                if(id.letter.size()!=1||id.group!=anchor.group||id.version!=anchor.version)continue;
                const auto* other=assetWindow(path);
                const auto otherSize=other?other->property("rasterSize").toSize():QSize();
                if(size.isValid()&&otherSize.isValid()&&otherSize!=size)continue;
                matches[id.letter]<<path;
            }
            bool cancelled=false;
            auto match=[&](const QString& letter)->QString {
                if(anchor.letter==letter)return selected;
                const auto choices=matches.value(letter);
                if(choices.size()<2)return choices.value(0);
                QStringList readable;
                for(const auto& choice:choices)readable<<assetName(choice)+" · "+QDir::toNativeSeparators(QFileInfo(choice).absolutePath());
                bool ok=false;
                const auto choice=QInputDialog::getItem(pane,"选择同组 "+letter+" 通道",
                    "有多个同组、同参数的候选。请选择要使用的结果：",readable,0,false,&ok);
                if(!ok){cancelled=true;return {};}
                return choices.value(readable.indexOf(choice));
            };
            if(split){
                if((anchor.letter!="R"&&matches.value("R").isEmpty())||
                   (anchor.letter!="G"&&matches.value("G").isEmpty())||
                   (anchor.letter!="B"&&matches.value("B").isEmpty())){
                    state->setText("同组同版本 R/G/B 不齐，或画幅不一致。可打开其余通道，或手动拖入对应输入框");return;
                }
                const auto red=match("R"),green=match("G"),blue=match("B"),luma=match("L");
                if(cancelled)return;
                input->setPath(red,true);setParameters({{"green",green},{"blue",blue},{"luma",luma}});
                state->setText((luma.isEmpty()?"已载入 R、G、B · ":"已载入 R、G、B、L · ")+anchor.label);
            }else{
                const auto luma=match("L");if(cancelled)return;
                if(luma.isEmpty()){state->setText("找不到同组同版本 L，可将亮度素材拖入 L 输入框");return;}
                setParameters({{"luma",luma}});state->setText("已载入同组 L");
            }
        });
        if(split){
            auto* luma=pane->findChild<FileParameter*>("file_luma");
            auto showLumaOptions=[=]{
                for(const auto* key:{"blend","luma-gain","luma-registration"})form->setRowVisible(fieldControls.value(key),!luma->path().isEmpty());
            };
            connect(luma,&FileParameter::pathChanged,pane,showLumaOptions);showLumaOptions();
        }
    }
    if(tool.id=="satellite-offset"){
        auto* adopt=new QPushButton;adopt->setObjectName("adoptDiskScale");form->addRow(adopt);
        auto describe=[=,this]{
            const auto r=calibrationFor(input->path());const bool valid=r["arcsec_per_px"].toDouble()>0;
            adopt->setEnabled(valid);adopt->setToolTip(r["record_path"].toString());
            adopt->setText(valid?QString("采用同图定标 %1 ″/px · %2").arg(r["arcsec_per_px"].toDouble()).arg(r.contains("sky_north")?"含天球方向":"方向请手填"):"无匹配的角尺度 · 手动填写尺度与方向");
        };
        connect(adopt,&QPushButton::clicked,pane,[=,this]{
            const auto r=calibrationFor(input->path());
            if(r["arcsec_per_px"].toDouble()>0)fieldControls["scale"]->setValue(r["arcsec_per_px"].toDouble());
            if(r["sky_north"].isDouble()&&r["mirrored"].isBool()){
                fieldControls["north"]->setValue(r["sky_north"].toDouble());
                fieldControls["east"]->setValue(r["mirrored"].toBool()?"顺时针 90°":"逆时针 90°");
            }
        });
        connect(input,&AssetInput::pathChanged,pane,describe);describe();
    }
    if(tool.id=="satellite-offset"||tool.id=="panel-clone"||tool.id=="intensity-profile"){
        const bool clone=tool.id=="panel-clone",profile=tool.id=="intensity-profile";
        auto* pick=new QPushButton("在预览上取两点…");pick->setObjectName("pickTwoPoints");choose->addWidget(pick);
        connect(pick,&QPushButton::clicked,pane,[=,this]{
            const auto source=input->path();if(!accepts(tool,source)){state->setText("请选择待处理素材");return;}
            showPreview(source,nullptr,{},pick,false,frameForPreview(source));auto points=std::make_shared<QVector<QPoint>>();
            state->setText(clone?"依次点击取样中心和修补目标。":profile?"依次点击剖面的起点和终点。":"依次点击参考点和卫星中心。");
            preview->editPoints(pick,{},[=,this](QPoint pt,Qt::MouseButton button){
                if(input->path()!=source){state->setText("输入已改变，请重新取点。");return;}
                if(button!=Qt::LeftButton)return;
                if(points->size()==2)points->clear();points->append(pt);const auto n=QString::number(points->size());
                pane->findChild<QDoubleSpinBox*>("value_x"+n)->setValue(pt.x());pane->findChild<QDoubleSpinBox*>("value_y"+n)->setValue(pt.y());
                QVector<QRect> marks;for(auto pos:*points)marks<<QRect(pos-QPoint(3,3),QSize(7,7));preview->setPointMarkers(pick,marks);
                if(points->size()==1)state->setText(clone?"请点击修补目标。":profile?"请点击剖面终点。":"请点击卫星中心。");
                else state->setText(clone?"取样位置已设置，可预览笔刷效果。":profile?"剖面已设置，应用后可打开曲线和测量表。":"两点已设置。核对像元尺度和天球北方向，再拖到图像上生成测量表。");
            });
        });
    }
    if(tool.id=="panel-notch"){
        auto* pick=new QPushButton("在频谱上选噪声峰…");pick->setObjectName("selectNoisePeak");choose->addWidget(pick);
        auto* residual=new QPushButton("查看移除量");choose->addWidget(residual);
        connect(residual,&QPushButton::clicked,pane,[=,this]{
            if(!accepts(tool,input->path()))return;
            auto p=values();p["show-removed"]="1";
            showPreview(input->path(),findTool("panel-notch"),p,residual,false,frameForPreview(input->path()));
            state->setText("移除量预览 · 中灰为零 · 放大 4 倍，仅用于检查");
        });
        connect(pick,&QPushButton::clicked,pane,[=,this]{
            const auto source=input->path();if(!accepts(tool,source)){state->setText("请先选择图像或录像");return;}
            showPreview(source,findTool("panel-spectrum"),{},pick,false,frameForPreview(source));
            state->setText("在频谱上点击一个噪声峰。对称峰会一并处理。");
            preview->editPoints(pick,{},[=,this](QPoint pt,Qt::MouseButton button){
                const auto size=preview->imageSize();if(button!=Qt::LeftButton||size.isEmpty())return;
                const double fx=double(pt.x()-size.width()/2)/size.width(),fy=double(pt.y()-size.height()/2)/size.height();
                if(fx==0&&fy==0){state->setText("中心点是直流分量，请选择其他位置。");return;}
                if(auto* amount=pane->findChild<QDoubleSpinBox*>("value_strength");!amount->value())amount->setValue(1);
                pane->findChild<QDoubleSpinBox*>("value_fx")->setValue(fx);pane->findChild<QDoubleSpinBox*>("value_fy")->setValue(fy);
                preview->setPointMarkers(pick,{QRect(pt-QPoint(4,4),QSize(9,9))});
                state->setText("点击「固定当前峰」可继续选峰。固定后可逐项关闭或取回调整。");
            });
        });
    }
    if(tool.id=="crop"||tool.id=="local-enhance"){
        pane->setProperty("cropForm",true);auto* select=new QPushButton("在原图上框选…");choose->addWidget(select);
        select->setText(tool.id=="local-enhance"?"框选正式蒙版范围…":"框选裁切范围…");
        connect(select,&QPushButton::clicked,pane,[=,this,pick=stepForm?stepForm->pickRegion:std::function<void(QString)>{}]{
            if(pick){state->setText("在画布上按 Shift 拖框，松开后写入本步骤。");pick("crop");return;}
            const auto source=input->path();if(!accepts(tool,source)){state->setText("请先选择需要裁切的素材");return;}
            showPreview(source,nullptr,{},pane,false,frameForPreview(source));preview->showStatistics();state->setText("在原图预览中按住 Shift 拖选，再将选区坐标带入此窗口。");
        });
    }
    if(tool.id=="color-calibrate"){
        auto sampler=[&](const QString& kind,const QString& label){
            auto* button=new QPushButton(label);button->setObjectName("select-"+kind+"-region");choose->addWidget(button);
            connect(button,&QPushButton::clicked,pane,[=,this,pick=stepForm?stepForm->pickRegion:std::function<void(QString)>{}]{
                if(pick){state->setText("在画布上按 Shift 拖出采样区。");pick(kind);return;}
                const auto source=input->path();
                if(!accepts(tool,source)){state->setText("请先选择 RGB 图像");return;}
                pane->setProperty("sampleRegionKind",kind);
                showPreview(source,nullptr,{},pane,false);
                preview->showStatistics();
                state->setText("按住 Shift 拖出采样框，再点击预览中的带入选区。");
            });
        };
        sampler("white","框选白点…");
        sampler("background","框选背景…");
    }
    if(auto* points=pane->findChild<FileParameter*>("file_aps")){
        auto* edit=new QPushButton("在原片上手工选点…");edit->setObjectName("editAlignmentPoints");
        if(scriptPanel)scriptPanel->section("ap-size")->addRow(edit);
        else choose->addWidget(edit);
        connect(edit,&QPushButton::clicked,pane,[=,this]{
            const auto source=input->path();if(!accepts(*findTool("stack"),source)){state->setText("请选择录像或图像序列");return;}
            editSamplePoints(source,values()["ap-size"].toInt(),points,false,fieldControls.value("edge-aps"));
        });
    }
    if(auto* threshold=fieldControls.value("ap-center-brightness");
       threshold&&(tool.command=="stack"||tool.engine==Engine::Script)){
        auto* points=pane->findChild<FileParameter*>("file_aps");
        Q_ASSERT(points);
        auto* anchor=scriptPanel?threshold:fieldControls.value("ap-size",threshold);
        auto* section=scriptPanel?scriptPanel->section("ap-size"):fieldForms.value("ap-size",form);
        auto* button=new QPushButton("在独立预览窗口编辑 AP");
        button->setObjectName("previewAutomaticAp");
        int row=0;QFormLayout::ItemRole role;
        section->getWidgetPosition(anchor,&row,&role);
        section->insertRow(row+1,QString(),button);
        auto* apView=new StackAlignmentView(pane);
        auto* apHistory=new QUndoStack(points);
        apHistory->setObjectName("alignmentHistory");apHistory->setUndoLimit(80);
        apView->setHistory(apHistory);
        connect(input,&AssetInput::pathChanged,apHistory,&QUndoStack::clear);
        connect(points,&FileParameter::pathChanged,apHistory,[apHistory]{
            if(!apHistory->property("applyingEdit").toBool())apHistory->clear();
        });
        apView->saveAlignment=[this,points](const QVector<QRect>* boxes){return storeAlignmentPoints(points,boxes);};
        if(scriptPanel)scriptPanel->alignmentLayout->addWidget(apView,1);
        else{
            auto* expand=new QToolButton;expand->setObjectName("showEmbeddedAp");expand->setCheckable(true);
            expand->setText("在此显示 AP 参考图");expand->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            expand->setArrowType(Qt::RightArrow);
            section->insertRow(row+2,QString(),expand);section->insertRow(row+3,apView);
            section->setRowVisible(apView,false);
            connect(expand,&QToolButton::toggled,pane,[=](bool on){
                expand->setArrowType(on?Qt::DownArrow:Qt::RightArrow);section->setRowVisible(apView,on);
            });
        }
        auto* apSession=pane->findChild<FileParameter*>("file_session");
        auto update=[=,this,&tool](bool open){
            const bool canEdit=!apSession||apSession->path().isEmpty();
            apView->setRequest(input->path(),{&tool,values()},canEdit);
            if(!open&&(!preview||!preview->followsAlignment(pane)))return;
            if(!canEdit){
                if(preview&&preview->followsAlignment(pane))preview->close();
                return;
            }
            if(preparePreview(pane,!open))preview->requestAlignmentPoints(input->path(),{&tool,values()},pane,
                [this,points](const QVector<QRect>* boxes){return storeAlignmentPoints(points,boxes);});
        };
        connect(button,&QPushButton::clicked,pane,[update]{update(true);});
        auto refresh=[update]{update(false);};
        if(scriptPanel)scriptPanel->review->exclusionsChanged=refresh;
        connect(input,&AssetInput::pathChanged,pane,refresh);
        for(auto* control:fieldControls)connect(control,&ParameterControl::valueChanged,pane,refresh);
        for(auto* control:fileControls)connect(control,&FileParameter::pathChanged,pane,refresh);
        if(auto* session=pane->findChild<FileParameter*>("file_session")){
            auto availability=[=]{
                const bool automatic=session->path().isEmpty();
                button->setEnabled(automatic);
                button->setToolTip(automatic?QString():QString("清空已有会话后可预览自动打点。"));
                refresh();
            };
            connect(session,&FileParameter::pathChanged,pane,availability);availability();
        }else refresh();
    }
    if(auto* samples=pane->findChild<FileParameter*>("file_samples")){
        auto* edit=new QPushButton("在预览上选背景…");edit->setObjectName("editBackgroundSamples");choose->addWidget(edit);
        connect(edit,&QPushButton::clicked,pane,[=,this]{
            const auto source=input->path();
            if(!accepts(tool,source)){state->setText("请先选择需要校正背景的素材");return;}
            editSamplePoints(source,16,samples,true);
        });
    }
    if(tool.id=="drift-pair"){
        for(int i=1;i<=2;++i){
            auto* button=new QPushButton(i==1?"预览测量早图盘面":"预览测量晚图盘面");form->addRow("",button);
            connect(button,&QPushButton::clicked,pane,[=,this]{
                fieldControls.value("projection")->setValue("原始盘面");
                measureDisk(pane,input,state,QString("d%1-").arg(i));
            });
        }
    }
    if(pane->findChild<QDoubleSpinBox*>("value_cx")&&
       pane->findChild<QDoubleSpinBox*>("value_ratio")){
        if(tool.id=="disk-atlas"){
            auto* ephem=new QPushButton("生成星历时间表…");form->addRow("",ephem);
            connect(ephem,&QPushButton::clicked,pane,[=,this]{openTool(ephemerisTableTool(),{},input->path());});
        }
        auto* measure=new QPushButton("预览三点测量");measure->setObjectName("measureDisk");form->addRow("",measure);
        connect(measure,&QPushButton::clicked,pane,[=,this]{measureDisk(pane,input,state);});
        auto* load=new QPushButton("载入盘面测量…");load->setObjectName("loadDiskMeasurement");choose->addWidget(load);
        connect(load,&QPushButton::clicked,pane,[pane,state,mode=fieldControls.value("geometry-mode")]{
            auto path=QFileDialog::getOpenFileName(pane,"载入盘面测量",{},"盘面测量 (*.geometry.json)");
            if(path.isEmpty())return;
            QFile file(path);if(!file.open(QIODevice::ReadOnly)){state->setText(file.errorString());return;}
            const auto m=QJsonDocument::fromJson(file.readAll()).object();
            for(const auto* key:{"cx","cy","equatorial_radius_px","apparent_polar_radius_px","north_clockwise_deg","disk_center_latitude_deg"})
                if(!m[key].isDouble()){state->setText("测量文件缺少有效的盘面参数");return;}
            const double r=m["equatorial_radius_px"].toDouble();
            if(r<=0){state->setText("测量半径无效");return;}
            const QMap<QString,double> values{{"cx",m["cx"].toDouble()},{"cy",m["cy"].toDouble()},{"radius",r},
                {"ratio",m["apparent_polar_radius_px"].toDouble()/r},{"pa",m["north_clockwise_deg"].toDouble()},{"latitude",m["disk_center_latitude_deg"].toDouble()}};
            for(auto i=values.begin();i!=values.end();++i){
                auto* field=pane->findChild<QDoubleSpinBox*>("value_"+i.key());
                if(!field||i.value()<field->minimum()||i.value()>field->maximum()){state->setText("盘面参数超出支持范围");return;}
            }
            if(mode)mode->setValue("manual");
            for(auto i=values.begin();i!=values.end();++i)pane->findChild<QDoubleSpinBox*>("value_"+i.key())->setValue(i.value());
            state->setText("已载入盘面测量  "+QFileInfo(path).fileName());
        });
    }
    form->setRowVisible(chooseRow,choose->count()>0);
    const bool derotation=tool.id=="script-derotation"||tool.id=="derotate-combine";
    if(derotation){
        auto* adjust=new QPushButton("逐图复核盘缘与北向…");adjust->setObjectName("reviewPlanetFits");
        (sequencePanel?sequencePanel->section("calibrations"):form)->addRow(adjust);
        connect(adjust,&QPushButton::clicked,pane,[=]{
            auto* table=pane->findChild<QTableView*>("derotationFrames");
            reviewPlanetFits(pane,values()["calibrations"].toString(),table?table->currentIndex().row():0,
                [setParameters](QString path){setParameters({{"calibrations",path}});});
        });
        auto satellite=[=]{
            const bool enabled=fieldControls["satellite-radius"]->value().toDouble()>0;
            for(auto key:{"satellite-x","satellite-y"})setFieldVisible(key,enabled);
        };
        connect(fieldControls["satellite-radius"],&ParameterControl::valueChanged,pane,satellite);satellite();
        auto* review=createDerotationFrames(input,fieldControls.value("weights"),fieldControls.value("reference-utc"),
            [this,pane](const QString& path){showPreview(path,nullptr,{},pane);});
        if(sequencePanel)sequencePanel->section("weights")->addRow(review);
        else{
            review->findChild<QTableView*>("derotationFrames")->setMaximumHeight(164);
            layout->addWidget(review);
        }
    }
    if(stepForm){
        if(!tool.fields.isEmpty()){
            auto* strip=new QHBoxLayout;
            auto* reset=new QToolButton;reset->setText("复位此步");strip->addWidget(reset);strip->addStretch();
            strip->addWidget(presetButton(pane,settings,tool.id,tool.name,values,setParameters));
            layout->addLayout(strip);
            connect(reset,&QToolButton::clicked,pane,[&tool,setParameters]{QVariantMap d;for(const auto& f:tool.fields)d[f.key]=f.initial;setParameters(d);});
        }
        state->clear();
        layout->addWidget(state);
        stepForm->widget=pane;
        stepForm->values=values;
        const auto change=[edited,values]{edited(values());};
        for(auto* control:fieldControls)connect(control,&ParameterControl::valueChanged,pane,change);
        for(auto* file:fileControls)connect(file,&FileParameter::pathChanged,pane,change);
        if(auto* curve=pane->findChild<ToneCurve*>())connect(curve,&ToneCurve::pointsChanged,pane,change);
        return nullptr;
    }
    state->setObjectName("processState");
    layout->addWidget(state);
    auto* applyRow=new QHBoxLayout;layout->addLayout(applyRow);
    auto* handle=new ProcessHandle(pane);applyRow->addWidget(handle);
    if(sequencePanel||scriptPanel||solarPanel){
        auto* hint=new QLabel("拖入配套程序可带入步骤参数");
        hint->setStyleSheet("font-size: 11px");
        hint->setToolTip(sequencePanel?(tool.id=="script-preprocess"?
            "可拖入筛帧、居中、锚点跟踪、裁切、转向或合像素程序。":
            "可拖入盘面定标、去自转合成或通道合成程序。"):
            scriptPanel?"可拖入质量分析、排名结果、叠加或 Drizzle 程序。":
                        "可拖入筛帧、上色、裁切、缩放或动画导出程序。");
        applyRow->addWidget(hint);
    }
    auto* sourceMode=new QComboBox;sourceMode->setObjectName("inputSourceMode");
    sourceMode->addItems({"可见合成","当前像素图层","原始背景"});
    auto* destinationMode=new QComboBox;destinationMode->setObjectName("outputTargetMode");
    destinationMode->addItems({"新建独立窗口","替换图像或像素层","叠加为新结果图层","添加为调整图层"});
    auto* copy=new QCheckBox("生成副本");copy->setObjectName("createCopy");
    copy->setChecked(preset.value("createCopy",true).toBool());
    const bool fileOnly=tool.id=="animate"||tool.id=="as3"||tool.id=="segment-plan"||tool.id=="derotation-calibrate";
    copy->setToolTip(fileOnly?"勾选时另开导出结果窗口；取消时在本处理窗口查看输出目录":
                             "勾选时打开新的结果窗口；取消时在目标窗口继续处理，磁盘原图保留");
    if(qualityReview)copy->setToolTip("用于择优帧导出。质量分析会单独显示参考图，录像窗口继续保留原素材。");
    applyRow->addStretch();applyRow->addWidget(sourceMode);applyRow->addWidget(destinationMode);applyRow->addWidget(copy);
    const bool canLayer=Layers::compatible(tool)&&!edited;
    auto preference="layerTargets/"+tool.id+"/";
    sourceMode->setCurrentIndex(settings.value(preference+"input",0).toInt());
    destinationMode->setCurrentIndex(preset.contains("createCopy")?(copy->isChecked()?0:1):settings.value(preference+"output",0).toInt());
    auto showTargets=[=,this]{
        bool on=canLayer&&isImage(input->path())&&assetWindow(input->path());
        sourceMode->setVisible(on);destinationMode->setVisible(on);copy->setVisible(!on);
    };
    connect(input,&AssetInput::pathChanged,pane,showTargets);showTargets();
    connect(sourceMode,&QComboBox::currentIndexChanged,pane,[=,this](int i){settings.setValue(preference+"input",i);refreshJointPreview();});
    connect(destinationMode,&QComboBox::currentIndexChanged,pane,[=,this](int i){
        settings.setValue(preference+"output",i);QSignalBlocker block(copy);copy->setChecked(i!=1);
    });
    connect(copy,&QCheckBox::toggled,pane,[=](bool on){QSignalBlocker block(destinationMode);destinationMode->setCurrentIndex(on?0:1);});
    auto* actions=new QHBoxLayout;layout->addLayout(actions);
    auto* save=new QPushButton("保存为桌面图标…");
    auto* reset=new QPushButton("重置");reset->setObjectName("resetParameters");reset->setToolTip("将所有参数恢复为默认值");
    auto* run=new QPushButton("运行");auto* stop=new QPushButton("停止");
    run->setObjectName("run");stop->setObjectName("stop");stop->setEnabled(false);
    actions->addWidget(save);if(!tool.fields.isEmpty())actions->addWidget(reset);else reset->hide();
    if(!tool.fields.isEmpty())actions->addWidget(presetButton(pane,settings,tool.id,tool.name,[=]{
        auto data=values();data["createCopy"]=copy->isChecked();return data;
    },[=](const QVariantMap& data){
        if(post&&!data.contains("post-steps"))post->setSteps({});
        setParameters(data);copy->setChecked(data.value("createCopy",true).toBool());
        state->setText("已载入预设");
    },[solarPanel,post](const QVariantMap& data){
        if(post&&data.contains("post-steps")&&!validSolarDetailRecipe(data.value("post-steps")))return false;
        return !solarPanel||!data.contains("detail-steps")||validSolarDetailRecipe(data.value("detail-steps"));
    }));
    if(solarPanel||(tool.engine==Engine::Image&&tool.input==Input::Image&&!tool.fields.isEmpty()))
        actions->addWidget(parameterCompare(pane,*this,tool,[input]{return input->path();},values,setParameters));
    actions->addStretch();actions->addWidget(stop);actions->addWidget(run);
    auto* resume=solarPanel?new QPushButton("继续上次",pane):nullptr;
    if(resume){
        resume->setObjectName("resumeSolarScript");
        resume->setToolTip("左键按上次参数继续。右键可查看断点、设置缓存目录或按当前参数复用完整阶段。");
        actions->insertWidget(actions->indexOf(run),resume);
        resume->setContextMenuPolicy(Qt::CustomContextMenu);
    }
    connect(reset,&QPushButton::clicked,pane,[&tool,setParameters,state,solarPanel]{
        QVariantMap defaults;
        for(const auto& f:tool.fields)defaults.insert(f.key,f.initial);
        if(solarPanel)defaults.insert(solarPanel->haDefaults);
        setParameters(defaults);
        state->setText("已恢复默认参数");
    });
    if(scriptPanel)run->setText("开始叠加");
    if(solarPanel)run->setText("运行脚本");
    if(qualityReview)run->setText("分析帧质量");
    QPushButton* join=nullptr;
    join=new QPushButton("预览");join->setObjectName("previewButton");actions->insertWidget(actions->indexOf(stop),join);
    bindPreviewButton(join,tool,input,values);
    if(post){
        auto* list=post->findChild<QListWidget*>("scriptPostSteps");
        auto* prefix=new QPushButton("预览至选中项");
        prefix->setObjectName("previewPostPrefix");
        prefix->setToolTip("先执行主流程，再依次执行到选中项为止的已勾选程序。");
        prefix->setEnabled(list->currentRow()>=0);
        post->layout()->addWidget(prefix);
        connect(list,&QListWidget::currentRowChanged,prefix,[prefix](int row){prefix->setEnabled(row>=0);});
        connect(prefix,&QPushButton::clicked,pane,[=,this,&tool]{
            if(!accepts(tool,input->path())){state->setText("请先选择兼容的素材");return;}
            const int row=list->currentRow();
            if(row<0)return;
            auto p=values();
            p["post-steps"]=post->steps().mid(0,row+1);
            if(filePanel)showPreview(input->path(),&tool,p,pane,false,frameForPreview(input->path()));
            else showPreview(input->path(),nullptr,{},pane,false,-1,{{&tool,p}});
        });
    }
    if(sequencePanel)sequencePanel->previewStage=[=,this,&tool](const QVariantMap& settings){
        if(!accepts(tool,input->path())){state->setText("请先选择兼容的录像或图像序列");return;}
        showPreview(input->path(),nullptr,{},pane,false,-1,{{&tool,settings}});
    };
    if(solarPanel){
        join->hide();
        auto* animate=solarPanel->previewAnimation;
        auto* range=solarPanel->animationRange;
        connect(animate,&QPushButton::clicked,pane,[=,this,&tool]{
            const auto path=input->path();
            if(!accepts(tool,path)){state->setText("请选择太阳图像序列或 SER");return;}
            const auto segment=pane->property("timelinePreview").toMap();
            const auto data=segment.isEmpty()?values():segment;
            // An ordered companion list is indexed from the first frame of the
            // stage. A cropped preview would silently bind it to the wrong rows.
            const bool ordered=QJsonDocument::fromVariant(data.value("layer-recipe")).toJson(QJsonDocument::Compact)
                .contains("\"binding\":\"ordered\"");
            const auto recipe=solarAnimationStages({&tool,data},!segment.isEmpty()||ordered||range->currentData().toBool());
            if(preparePreview(animate,false))
                preview->requestJob(path,recipe,animate,false,false,data.value("export-fps").toDouble(),
                                    !segment.isEmpty()?segment["range-title"].toString():ordered?QString("逐帧同步 · 完整序列"):range->currentText());
        });
        auto animationStale=[=,this]{if(preview)preview->markAnimationStale(animate);};
        connect(range,&QComboBox::currentIndexChanged,pane,animationStale);
        for(auto it=fieldControls.cbegin();it!=fieldControls.cend();++it){
            const auto& key=it.key();
            if((!key.startsWith("export-")&&key!="enable-export")||key=="export-fps")
                connect(it.value(),&ParameterControl::valueChanged,pane,animationStale);
        }
        for(auto* control:fileControls)connect(control,&FileParameter::pathChanged,pane,animationStale);
        connect(solarPanel,&SolarScriptPanel::detailsChanged,pane,animationStale);
        if(screenFrames)connect(screenFrames,&SolarFrameList::selectionChanged,pane,animationStale);
        connect(input,&AssetInput::pathChanged,pane,animationStale);
        auto representative=[=,this,&tool](bool debounce){
            const auto path=input->path();
            if(!accepts(tool,path)){if(!debounce)state->setText("请选择太阳图像序列或 SER");return;}
            const auto p=values();
            QVariantList effects;
            for(const auto& step:solarPreviewStages({&tool,p}))
                effects<<QVariantMap{{"id",step.tool->command},{"name",step.tool->name},{"values",step.values}};
            const int frame=p.value("reference",1).toInt()-1;
            showPreview(path,effects.isEmpty()?nullptr:findTool("process-container"),{{"steps",effects},{"solar-sequence",true}},pane,debounce,frame);
        };
        connect(solarPanel->previewFrame,&QPushButton::clicked,pane,[=]{representative(false);});
        connect(solarPanel,&SolarScriptPanel::pageChanged,pane,[=,this](int page){
            if((page==3||page==4||page==5)&&(!preview||!preview->follows(pane))&&accepts(tool,input->path()))representative(false);
        });
        auto* live=new QTimer(pane);live->setSingleShot(true);live->setInterval(55);
        connect(live,&QTimer::timeout,pane,[=,this]{
            if(!preview||!preview->follows(pane))return;
            if(preview->rendering()){live->start();return;}
            representative(true);
        });
        auto queuePreview=[live]{if(!live->isActive())live->start();};
        for(auto* control:fieldControls)connect(control,&ParameterControl::valueChanged,pane,queuePreview);
        for(auto* control:fileControls)connect(control,&FileParameter::pathChanged,pane,queuePreview);
        connect(solarPanel,&SolarScriptPanel::detailsChanged,pane,queuePreview);
        connect(input,&AssetInput::pathChanged,pane,[=]{live->stop();representative(true);});
    }
    QPushButton* qualityExport=nullptr;
    if(qualityReview){
        qualityExport=new QPushButton("导出择优帧");qualityExport->setObjectName("qualityExport");
        actions->addWidget(qualityExport);
    }
    auto updateQualityActions=[=]{
        if(!qualityReview)return;
        const bool hasRanking=qualityReview->matchesSource(input->path());
        const bool canExport=hasRanking&&run->isEnabled();
        qualityExport->setEnabled(canExport);copy->setEnabled(canExport);
        run->setText(hasRanking?"重新分析":"分析帧质量");
        handle->setToolTip(hasRanking?"拖到原录像可导出择优帧，拖到叠加脚本或程序容器可复用排名":
                                     "拖到录像或序列可分析帧质量，拖到程序容器可加入分析步骤");
        if(!qualityReview->source().isEmpty()){
            qualityReview->setVisible(hasRanking);
            if(!hasRanking)analysisParameters->setChecked(true);
        }
    };
    if(qualityReview){
        connect(input,&AssetInput::pathChanged,pane,updateQualityActions);
        updateQualityActions();
    }
    auto changed=[=,this,&tool]{
        if(edited){auto p=values();p["createCopy"]=copy->isChecked();edited(p);}
        if(join&&join->isChecked())updatePreviewStep(join,values());
    };
    for(auto* control:fieldControls)connect(control,&ParameterControl::valueChanged,pane,changed);
    for(auto* edit:fileControls)connect(edit,&FileParameter::pathChanged,pane,changed);
    if(solarPanel)connect(solarPanel,&SolarScriptPanel::detailsChanged,pane,changed);
    if(post)connect(post,&ScriptEffectList::changed,pane,changed);
    if(screenFrames)connect(screenFrames,&SolarFrameList::selectionChanged,pane,changed);
    connect(copy,&QCheckBox::toggled,pane,changed);
    connect(input,&AssetInput::pathChanged,pane,[=,this,&tool]{
        if (!join->isChecked() || previewSteps.isEmpty() || !preview) return;
        if ((previewSteps.front().input == input || tool.id == "rgb-combine") &&
            preview->property("source") != input->path()) {
            refreshJointPreview();
        }
    });
    // Include the selector in the first layout pass, before the subwindow is displayed.
    QComboBox* modes=nullptr;
    auto title=tool.name;
    if(const auto* family=modesFor(tool.id);family&&!edited){
        modes=new QComboBox;modes->setObjectName("processMode");
        for(const auto& id:family->ids)if(const auto* mode=findTool(id))modes->addItem(mode->name,id);
        modes->setCurrentIndex(modes->findData(tool.id));form->insertRow(0,"处理模式",modes);
        if(family->title!=tool.name)title=family->title+" · "+tool.name;
    }
    const int availableHeight=currentDesk()->viewport()->height()-10;
    auto* window=openSubWindow(pane,title,scriptPanel?QSize(qBound(755,currentDesk()->viewport()->width()-16,1060),qBound(545,availableHeight,770)):
        sequencePanel?QSize(900,qBound(555,availableHeight,770)):
        filePanel?QSize(795,qBound(490,availableHeight,665)):
        solarPanel?QSize(810,qBound(560,availableHeight,780)):
        tool.id=="solar-colorize"?QSize(565,qBound(490,availableHeight,695)):
        qualityReview?QSize(635,490):derotation?QSize(625,635):
        QSize(tool.fields.size()>7?540:480,qBound(260,220+((useAdvancedGroup?basicCount+1:int(tool.fields.size()))+(modes?1:0))*36,600)));
    bindToolIcon(window,tool);
    if(scriptPanel){
        auto* ranking=pane->findChild<FileParameter*>("file_ranking");
        auto* review=scriptPanel->review;
        auto load=[=]{
            window->setProperty("qualityLoaded",false);
            scriptPanel->setReport(ranking->path());
        };
        review->preview=[this,pane](const QualityRanking& data,int frame){
            showPreview(data.source,nullptr,{{"source-stamp",QString::number(data.stamp)}},pane,false,frame);
        };
        review->chooseLimit=[=](int rank){
            if(!review->matchesSource(input->path()))return;
            setParameters({{"selection","全局排名选帧"},{"ranking",scriptPanel->report},{"top",rank}});
        };
        review->ready=[=,this](const QString& path,const QualityRanking& data){
            recordSources.insert(path,data.source);recordSources.insert(data.path,data.source);
            if(!review->matchesSource(input->path())){
                scriptPanel->clearReport();window->setProperty("qualityLoaded",false);
                if(input->path().isEmpty())return;
                if(!edited)ranking->setPath({});
                state->setText("质量记录与当前素材不符，请重新分析或选择同一份录像的记录。");return;
            }
            window->setProperty("qualityLoaded",true);
        };
        scriptPanel->setQualitySource(input->path());
        if(preset.contains("excluded"))setParameters({{"excluded",preset.value("excluded")},{"excluded-source",preset.value("excluded-source")}});
        connect(ranking,&FileParameter::pathChanged,scriptPanel,load);
        connect(input,&AssetInput::pathChanged,scriptPanel,[=,this](const QString& path){
            scriptPanel->setQualitySource(path);window->setProperty("qualityLoaded",false);
            review->setExcludedFrames({});
            // Opening a sequence or activating the same source must not edit a saved
            // container step. A transient empty selection is not a different recording.
            if(path.isEmpty()||ranking->path().isEmpty())return;
            const auto owner=recordSources.value(QFileInfo(ranking->path()).absoluteFilePath());
            if(!edited&&!owner.isEmpty()&&QFileInfo(owner)!=QFileInfo(path))ranking->setPath({});
            else load();
        });
        for(const auto* key:{"first","last","step","target","quality","noise"}){
            connect(fieldControls.value(key),&ParameterControl::valueChanged,scriptPanel,[=]{
                if(!ranking->path().isEmpty())ranking->setPath({});
                else {scriptPanel->clearReport();window->setProperty("qualityLoaded",false);}
            });
        }
        if(!ranking->path().isEmpty())load();
    }
    auto loadRanking=[=](const QString& path){
        window->setProperty("loaded",false);window->setProperty("rankingReport",QFileInfo(path).absoluteFilePath());
        window->setProperty("rankingFile",QVariant());
        qualityReview->load(path);updateQualityActions();
    };
    if(qualityReview){
        qualityReview->preview=[this,qualityReview](const QualityRanking& ranking,int frame){
            showPreview(ranking.source,nullptr,{{"source-stamp",QString::number(ranking.stamp)}},qualityReview,false,frame);
        };
        qualityReview->ready=[=,this](const QString& path,const QualityRanking& ranking){
            recordSources.insert(path,ranking.source);recordSources.insert(ranking.path,ranking.source);
            window->setProperty("rankingReport",path);window->setProperty("rankingFile",ranking.path);window->setProperty("loaded",true);
            if(accepts(tool,ranking.source))input->setPath(ranking.source);
            analysisParameters->setChecked(false);updateQualityActions();
        };
        const auto path=preset.value("ranking").toString();
        if(!path.isEmpty())loadRanking(path);
        connect(openRanking,&QPushButton::clicked,pane,[=]{
            const auto path=QFileDialog::getOpenFileName(pane,"打开质量分析记录",{},"质量排名 (*.pprank *.json)");
            if(!path.isEmpty())loadRanking(path);
        });
    }
    if(scriptPanel){
        window->setProperty("stackWorkspace",true);
        auto* result=new QPushButton("正式结果",pane);result->setObjectName("stackResultView");
        auto* finish=new QPushButton("精修此结果",pane);finish->setObjectName("finishStackResult");
        result->hide();finish->hide();
        applyRow->addWidget(result);applyRow->addWidget(finish);
        connect(result,&QPushButton::clicked,pane,[this,result]{openAsset(result->property("path").toString());});
        connect(finish,&QPushButton::clicked,pane,[this,pane,result]{
            const auto path=result->property("path").toString();
            if(isImage(path))openFinishing(path,pane->property("returnRecipe").toMap());
        });
        connect(input,&AssetInput::pathChanged,pane,[result,finish]{result->hide();finish->hide();});
    }
    if(modes){
        connect(modes,&QComboBox::activated,pane,[=,this,&tool](int row){
            const auto* next=findTool(modes->itemData(row).toString());if(!next||next->id==tool.id)return;
            auto saved=window->property("modeParameters").toMap();saved[tool.id]=values();
            auto params=saved.value(next->id).toMap();params["createCopy"]=copy->isChecked();
            const bool follow=preview&&preview->follows(pane);
            const bool followAlignment=follow&&preview->followsAlignment(pane);
            const auto geometry=window->geometry();
            auto* replacement=openTool(*next,params,input->path());replacement->setProperty("modeParameters",saved);
            if(join&&join->isChecked()){
                const auto it=std::find_if(previewSteps.begin(),previewSteps.end(),[join](const PreviewStep& step){return step.toggle==join;});
                const int index=int(it-previewSteps.begin());
                join->setChecked(false);
                if(auto* toggle=replacement->findChild<QPushButton*>("previewButton")){
                    toggle->setChecked(true);
                    previewSteps.move(previewSteps.size()-1,qMin(index,int(previewSteps.size())-1));refreshJointPreview(false,index);
                }
            }
            replacement->setGeometry(geometry);window->close();
            if(follow){
                if(auto* button=replacement->findChild<QPushButton*>(followAlignment?"previewAutomaticAp":"previewButton");button&&button->isEnabled())button->click();
                else preview->close();
            }
        });
    }
    if(!edited)new FormState(window,tool.id,[values,copy,qualityReview,screenFrames]{
        auto p=values();p["createCopy"]=copy->isChecked();
        if(qualityReview)p.insert(qualityReview->exportParameters());
        if(screenFrames&&screenFrames->property("timelineState").isValid())p["timeline-state"]=screenFrames->property("timelineState");
        if(screenFrames&&!screenFrames->property("solarReport").toString().isEmpty())p["solar-report"]=screenFrames->property("solarReport");
        return p;
    });
    connect(save,&QPushButton::clicked,pane,[this,&tool,pane,values,copy]{bool ok=false;auto title=QInputDialog::getText(pane,"保存处理实例","图标名称",QLineEdit::Normal,tool.name,&ok);
        if(ok&&!title.trimmed().isEmpty()){
            auto preset=values();preset["createCopy"]=copy->isChecked();pin(tool,preset,title.trimmed());
        }});
    auto* proc=worker(pane);
    auto* jobProgress=new ProgressPanel(pane);
    layout->insertWidget(layout->indexOf(state)+1,jobProgress);
    auto progressStream=std::make_shared<ProgressStream>();
    ProgressStream::enable(*proc);
    auto* scriptRunner=tool.engine==Engine::Script?new ContainerRun(pane):nullptr;
    if(scriptRunner){
        scriptRunner->setProgressPanel(jobProgress);
        scriptRunner->retainCache=[this](const QString& path){return protectedResultJob(path,resultCacheReferences());};
        scriptRunner->progress=[=,this](const QString& text){state->setText(text);note(text);};
        if(scriptPanel)scriptRunner->rankingReady=[=](const QString& source,const QString& report){
            if(QFileInfo(input->path())==QFileInfo(source)){
                window->setProperty("qualityLoaded",false);scriptPanel->setReport(report);
            }
        };
        scriptRunner->publish=[this,window,pane,scriptPanel,input](const JobTarget& target,const Tool& step,const QString& output,const QByteArray& bytes,bool makeCopy){
            if(scriptPanel&&step.id=="analyze"){
                if(QFileInfo(input->path())!=QFileInfo(target.path))return;
                const auto path=QDir(output).filePath("analysis.json");
                auto* ranking=pane->findChild<FileParameter*>("file_ranking");
                if(window->property("qualityGlobal").toBool()&&ranking->path()!=path)ranking->setPath(path);
                else scriptPanel->setReport(path);
                return;
            }
            addResult(step,output,bytes,target.destination(),target.path,makeCopy);
            const auto results=productPaths(step,output,bytes);
            const auto result=results.value(0);
            if(scriptPanel&&step.engine==Engine::Stack&&step.command=="stack"){
                const auto settings=pane->property("submittedStackSettings").toMap();
                for(const auto& path:results){
                    QSaveFile file(path+".stack-workspace.json");
                    const auto data=QJsonDocument(QJsonObject{{"product",path},{"source",target.path},{"parameters",QJsonObject::fromVariantMap(settings)}}).toJson(QJsonDocument::Compact);
                    if(!file.open(QIODevice::WriteOnly)||file.write(data)!=data.size()||!file.commit())note("未能保存叠加工作台参数 · "+file.errorString());
                }
            }
            if(scriptPanel&&isImage(result)&&QFileInfo(input->path())==QFileInfo(target.path)){
                auto* action=pane->findChild<QPushButton*>("stackResultView");
                action->setProperty("path",result);action->show();
                pane->findChild<QPushButton*>("finishStackResult")->show();
                const auto recipe=pane->property("returnRecipe").toMap();
                if(!recipe.isEmpty())openFinishing(result,recipe);
            }
            window->setProperty("stackSummary",stackFramesSummary(result,window->property("globallyRanked").toBool())+drizzleSummary(result));
        };
        scriptRunner->finished=[=](int,int errors,bool cancelled){
            window->setProperty("completed",!errors&&!cancelled);stop->setEnabled(false);
            run->setEnabled(true);handle->setEnabled(true);if(scriptPanel)scriptPanel->setEnabled(true);
            if(resume)resume->setEnabled(true);
            if(solarPanel)solarPanel->setEnabled(true);
            if(sequencePanel)sequencePanel->setEnabled(true);
            if(cancelled)state->setText("已停止。");
            else if(!errors&&window->property("qualityOnly").toBool())state->setText("分析完成。拖动质量曲线查看原帧，可按排名设置保留帧数。");
            else if(!errors)state->setText(scriptPanel?"叠加完成。"+window->property("stackSummary").toString():QString("流程完成。")+scriptRunner->cleanupNotice);
        };
        connect(stop,&QPushButton::clicked,scriptRunner,&ContainerRun::cancel);
    }
    if(modes)connect(proc,&QProcess::stateChanged,modes,[modes](QProcess::ProcessState state){modes->setEnabled(state==QProcess::NotRunning);});
    auto* folderResult=fileOnly?new QPushButton("打开输出目录",pane):nullptr;
    if(folderResult){
        layout->insertWidget(layout->indexOf(state)+1,folderResult);folderResult->hide();
        connect(folderResult,&QPushButton::clicked,pane,[proc]{QDesktopServices::openUrl(QUrl::fromLocalFile(proc->property("job").toString()));});
    }
    auto* useAlignment=tool.id=="rgbalign"?new QPushButton("带入 RGB 微调",pane):nullptr;
    if(useAlignment){
        useAlignment->setObjectName("reuseRgbAlignment");
        layout->insertWidget(layout->indexOf(state)+1,useAlignment);useAlignment->hide();
        connect(useAlignment,&QPushButton::clicked,pane,[this,useAlignment]{
            const auto report=useAlignment->property("alignment").toMap();
            QVariantMap params;
            for(const QString channel:{"red","blue"}){
                const auto measured=report.value(channel).toMap();
                if(!measured.value("valid").toBool())continue;
                params[channel+"-x"]=measured.value("dx");
                params[channel+"-y"]=measured.value("dy");
                params[channel+"-scale"]=measured.value("sampling_scale");
            }
            const auto source=report.value("source").toString();
            if(!params.isEmpty()&&isImage(source))openTool(*findTool("rgb-shift"),params,source)->raise();
        });
    }
    struct RunDestination { const Tool* tool=nullptr; JobTarget target; QString input; bool copy=true; int layerTarget=0; };
    auto destination=std::make_shared<RunDestination>();
    connect(stop,&QPushButton::clicked,pane,[=]{
        proc->setProperty("cancelled",true);
        if(cancelQueuedProcessing(*proc)){
            markDiscardedResult(proc->property("job").toString());
            jobProgress->finish(false,true);state->setText("已取消排队。");
            run->setEnabled(true);handle->setEnabled(true);stop->setEnabled(false);
            if(modes)modes->setEnabled(true);
            if(qualityReview){openRanking->setEnabled(true);updateQualityActions();}
        }else if(proc->state()!=QProcess::NotRunning)proc->kill();
    });
    connect(proc,&QProcess::started,pane,[proc]{if(proc->property("cancelled").toBool())proc->kill();});
    auto readProgress=[=](bool end){progressStream->append(proc->readAllStandardError(),
        [=](const JobProgress& event){jobProgress->updateProgress(event);},end);};
    connect(proc,&QProcess::readyReadStandardError,pane,[=]{readProgress(false);});
    auto execute=[=,this](const Tool& jobTool,QMdiSubWindow* targetWindow,const QVariantMap& params,bool createCopy,QString source={},
                          std::optional<SolarCheckpoint> checkpoint={},int frozenMode=-1,int frozenSource=-1){
        if(!run->isEnabled()||proc->state()!=QProcess::NotRunning)return;
        const QString selected=targetWindow?targetWindow->property("asset").toString():
            (source.isEmpty()?input->path():source);
        QString path=selected.isEmpty()?QString():QFileInfo(selected).absoluteFilePath();
        if(!targetWindow&&input->document&&input->document->property("asset")==path)
            targetWindow=qobject_cast<QMdiSubWindow*>(input->document.data());
        if(!targetWindow)targetWindow=assetWindow(path);
        if(!targetWindow)for(auto* w:workspaceWindows()){
            if(!path.isEmpty()&&QFileInfo(w->property("asset").toString())==QFileInfo(path)){targetWindow=w;break;}
        }
        auto reason=targetProblem(jobTool,path,targetWindow);
        if(reason.isEmpty())reason=recordProblem({&jobTool,params},path);
        if(!reason.isEmpty()){state->setText(reason);return;}
        if(input->path()!=path||scriptPanel)input->setPath(path,scriptPanel||input->hasHeldPath());
        if(scriptRunner){
            const auto error=parameterProblem(jobTool,params);if(!error.isEmpty()){state->setText(error);return;}
            if(scriptPanel&&jobTool.id=="script-as4")pane->setProperty("submittedStackSettings",params);
            window->setProperty("globallyRanked",params.value("selection")=="全局排名选帧");
            window->setProperty("qualityOnly",jobTool.id=="analyze");
            window->setProperty("stackSummary",QVariant());
            window->setProperty("completed",false);run->setEnabled(false);handle->setEnabled(false);
            if(resume)resume->setEnabled(false);
            stop->setEnabled(true);if(scriptPanel)scriptPanel->setEnabled(false);
            if(solarPanel)solarPanel->setEnabled(false);
            if(sequencePanel)sequencePanel->setEnabled(false);
            auto root=resultsDir;
            if(jobTool.id=="script-solar-timelapse"){
                root=checkpoint?QFileInfo(checkpoint->folder).absolutePath():settings.value("solarCacheRoot",defaultSolarCacheRoot()).toString();
                if(!checkpoint){window->setProperty("resumeFolder",{});window->setProperty("resumeRoot",{});}
            }
            scriptRunner->start({{path,targetWindow}},{{&jobTool,params,createCopy}},createCopy,root,-1,false,std::move(checkpoint));return;
        }
        int layerTarget=0;
        if(auto* doc=dynamic_cast<AssetWindow*>(targetWindow);doc&&isImage(path)&&jobTool.engine==Engine::Image){
            int mode=frozenMode>=0?frozenMode:canLayer?destinationMode->currentIndex():createCopy?0:1;
            int from=frozenSource>=0?frozenSource:canLayer?sourceMode->currentIndex():0;
            auto items=Layers::stack(doc);auto id=doc->property("targetLayerId").toString();
            auto layer=items.value(Layers::index(items,id)).toMap();
            bool stacked=doc->property("manifest").isValid();
            if(mode==3){
                if(from!=0){state->setText("调整图层需要可见合成作为输入");return;}
                layersPanel->addAdjustment(doc,jobTool,params);state->setText("已添加可编辑调整图层");window->setProperty("completed",true);return;
            }
            if(mode==1&&stacked&&(from!=1||layer["locked"].toBool()||layer["kind"]!="pixel")){
                state->setText("请选择未锁定的像素层和「当前像素图层」，或新建结果图层");return;
            }
            if(from==1&&stacked&&layer["kind"]!="pixel"){state->setText("当前选择为调整层，请改用可见合成");return;}
            if(from==2)path=doc->history.front().path;
            else if(from==1&&stacked)path=layer["imagePath"].toString();
            else if(stacked)path=visibleSource(doc);
            if(path.isEmpty()){state->setText("无法合成图层，请检查外部资源");return;}
            if(mode==2||mode==1&&stacked){layerTarget=mode;createCopy=true;}
            else createCopy=mode!=1;
        }
        auto resolved=params;
        const auto timingProblem=resolveSolarNorthTime(jobTool,path,resolved);
        if(!timingProblem.isEmpty()){state->setText(timingProblem);return;}
        QString job,output;const auto error=prepareJob(jobTool,path,resolved,createCopy,processingResultRoot(jobTool,path,resultsDir),job,output);
        if(!error.isEmpty()){state->setText(error);return;}
        auto args=argumentsFor(jobTool,path,output,resolved);
        proc->setProperty("output",output);proc->setProperty("job",job);proc->setProperty("cancelled",false);
        *destination={&jobTool,{path,targetWindow},path,createCopy,layerTarget};
        if(folderResult)folderResult->hide();
        if(useAlignment)useAlignment->hide();
        run->setEnabled(false);handle->setEnabled(false);stop->setEnabled(true);window->setProperty("completed",false);state->setText("正在处理…");
        progressStream->clear();
        jobProgress->start();
        if(qualityReview){openRanking->setEnabled(false);updateQualityActions();}
        proc->setWorkingDirectory(job);
        if(modes)modes->setEnabled(false);
        const auto cancel=[stop]{stop->click();};
        if(queueProcessing(*proc,pp::workerPath(engineName(jobTool.engine)),args,{jobTool.name,path,cancel,cancel})){
            state->setText("正在排队…");jobProgress->updateProgress({"等待处理任务"});
        }
        note(jobTool.name+"  ·  "+QFileInfo(path).fileName());
    };
    connect(run,&QPushButton::clicked,pane,[=,&tool]{execute(tool,nullptr,values(),qualityReview||copy->isChecked());});
    if(scriptPanel){
        auto* stages=scriptPanel->findChild<QListWidget*>("stackWorkflowSteps");
        auto* percent=fieldControls.value("percent");
        connect(stages,&QListWidget::currentRowChanged,pane,[=](int page){
            if(page!=1||!scriptPanel->report.isEmpty()||scriptRunner->busy()||!accepts(*findTool("script-as4"),input->path()))return;
            percent->setEnabled(false);
            QTimer::singleShot(100,pane,[=]{
                if(stages->currentRow()==1&&scriptPanel->report.isEmpty()&&!scriptRunner->busy())scriptPanel->analyze->click();
                percent->setEnabled(fieldControls.value("selection")->value()!="全局排名选帧"||fieldControls.value("top")->value().toInt()<=0);
            });
        });
    }
    if(scriptPanel)connect(scriptPanel->analyze,&QPushButton::clicked,pane,[=]{
        scriptPanel->showQuality();
        const auto settings=values();
        window->setProperty("qualityLoaded",false);
        window->setProperty("qualityGlobal",settings.value("selection")=="全局排名选帧");
        execute(*findTool("analyze"),nullptr,scriptAnalysisParameters(settings),true);
    });
    auto resumeRecord=[=,this]{
        auto root=window->property("resumeRoot").toString();
        if(root.isEmpty())root=settings.value("solarCacheRoot",defaultSolarCacheRoot()).toString();
        const auto folder=window->property("resumeFolder").toString();
        auto saved=latestSolarCheckpoint(root,input->path(),folder);
        if(!saved&&folder.isEmpty()&&root!=defaultSolarCacheRoot())saved=latestSolarCheckpoint(defaultSolarCacheRoot(),input->path());
        return saved;
    };
    auto transferCheckpoint=[=,this](const std::optional<SolarCheckpoint>& checkpoint){
        if(!checkpoint)return;
        const auto root=settings.value("solarCacheRoot",defaultSolarCacheRoot()).toString();
        const auto path=QFileDialog::getExistingDirectory(this,"复制已完成的阶段，保留原断点",root);
        if(path.isEmpty())return;
        resume->setEnabled(false);run->setEnabled(false);
        state->setText("正在复制和验证已完成的阶段，原始素材留在原位置。");
        using CopyResult=std::pair<QString,QString>;
        auto* watcher=new QFutureWatcher<CopyResult>(pane);
        connect(watcher,&QFutureWatcher<CopyResult>::finished,pane,[=,this]{
            auto [folder,reason]=watcher->result();watcher->deleteLater();
            resume->setEnabled(true);run->setEnabled(true);
            if(folder.isEmpty()){state->setText(reason);return;}
            settings.setValue("solarCacheRoot",path);
            window->setProperty("resumeRoot",path);window->setProperty("resumeFolder",QFileInfo(folder).fileName());
            state->setText("新断点校验通过，点击继续上次从新目录运行。原断点保留在原目录。");
        });
        watcher->setFuture(QtConcurrent::run([saved=*checkpoint,path]{return copySolarCheckpoint(saved,path);}));
    };
    if(solarPanel){
        auto* estimate=new QPushButton("导出预估…");
        estimate->setToolTip("核对输出尺寸、两处磁盘空间、可复用阶段和单帧试算耗时");
        estimate->setObjectName("estimateExport");
        auto* actions=new QHBoxLayout;actions->addWidget(estimate);
        auto* cacheChoice=new QPushButton("缓存选盘…");actions->addWidget(cacheChoice);
        cacheChoice->setObjectName("chooseSolarCache");
        cacheChoice->setToolTip("比较新任务缓存盘的读写速度和可用空间，保留现有断点和输出位置。");
        connect(cacheChoice,&QPushButton::clicked,pane,[=,this]{
            const auto current=settings.value("solarCacheRoot",defaultSolarCacheRoot()).toString();
            chooseSolarCache(pane,input->path(),values(),current,defaultSolarCacheRoot(),[=,this](const QString& path){
                if(path==defaultSolarCacheRoot())settings.remove("solarCacheRoot");else settings.setValue("solarCacheRoot",path);
                state->setText("新任务使用 "+QDir::toNativeSeparators(path)+"。原有断点保留在原目录。");
            });
        });
        if(lastSolarReview){
            actions->addWidget(lastSolarReview);
            lastSolarReview->setVisible(!screenFrames->property("solarReport").toString().isEmpty());
            scriptRunner->solarReportSaved=[=](const QString& source,const QString& report,int pending){
                if(input->path().isEmpty()||QFileInfo(source)!=QFileInfo(input->path()))return;
                screenFrames->setProperty("solarReport",report);
                lastSolarReview->setText(pending?QString("复核上次成片（%1 帧）…").arg(pending):QString("复核上次成片…"));
                lastSolarReview->show();
            };
        }
        solarPanel->section("export-format")->addRow(actions);
        connect(estimate,&QPushButton::clicked,pane,[=,this,&tool]{
            auto source=input->path();
            if(source.isEmpty()){state->setText("请先选择太阳序列");return;}
            auto checkpoint=resumeRecord();
            const auto root=settings.value("solarCacheRoot",defaultSolarCacheRoot()).toString();
            const auto p=values();
            showSolarEstimate(pane,source,p,root,checkpoint,
                [=,this]{manageResultCache(this,root,[this]{return resultCacheReferences();});},
                [=]{transferCheckpoint(checkpoint);},
                [=,&tool](bool reuse){
                    if(run->isEnabled()&&input->path()==source)
                        execute(tool,nullptr,p,copy->isChecked(),source,reuse?checkpoint:std::nullopt);
                });
        });
    }
    if(resume)connect(resume,&QWidget::customContextMenuRequested,pane,[=,this,&tool]{
        auto checkpoint=resumeRecord();
        QMenu menu;
        if(checkpoint)menu.addSection(QString("%1 · 已完成 %2 个阶段，继续前会重新校验")
            .arg(QFileInfo(checkpoint->folder).fileName()).arg(checkpoint->completed.size()));
        auto* restore=menu.addAction("仅恢复上次参数");
        auto* rerun=menu.addAction("按当前参数复用相同的已完成阶段");
        restore->setEnabled(bool(checkpoint));rerun->setEnabled(bool(checkpoint));
        const auto root=settings.value("solarCacheRoot",defaultSolarCacheRoot()).toString();
        const QStorageInfo disk(root);
        menu.addSection(QDir::toNativeSeparators(root)+(disk.isReady()?QString(" · 剩余 %1 GB").arg(disk.bytesAvailable()/1073741824.,0,'f',1):QString()));
        auto* transfer=menu.addAction("复制断点到其他磁盘…");transfer->setEnabled(bool(checkpoint));
        auto* change=menu.addAction("选择新任务的缓存目录…");
        auto* reset=menu.addAction("跟随结果目录");
        auto* clear=menu.addAction("查看可清理项和可继续任务…");
        auto* action=menu.exec(QCursor::pos());
        if(action==transfer)transferCheckpoint(checkpoint);
        else if(action==change||action==reset){
            auto path=action==change?QFileDialog::getExistingDirectory(this,"选择太阳流程缓存目录",root):defaultSolarCacheRoot();
            if(path.isEmpty())return;
            if(action==reset)settings.remove("solarCacheRoot");else settings.setValue("solarCacheRoot",path);
            state->setText("新任务的缓存目录为 "+QDir::toNativeSeparators(path)+"。原有断点保留在原目录。");
        }else if(action==clear)manageResultCache(this,root,[this]{return resultCacheReferences();});
        else if(action==restore){setParameters(checkpoint->parameters);copy->setChecked(checkpoint->createCopy);}
        else if(action==rerun){
            const auto src=checkpoint->source;
            execute(tool,nullptr,values(),copy->isChecked(),src,std::move(checkpoint));
        }
    });
    if(resume)connect(resume,&QPushButton::clicked,pane,[=,this,&tool]{
        auto checkpoint=resumeRecord();
        if(!checkpoint){state->setText("当前素材没有可继续的太阳流程。请先选择上次使用的原始素材。");return;}
        auto restored=checkpoint->parameters;
        for(const auto& field:tool.fields)restored[field.key]=checkpoint->parameters.value(field.key,field.initial);
        setParameters(restored);copy->setChecked(checkpoint->createCopy);
        const auto source=checkpoint->source;
        const auto parameters=checkpoint->parameters;
        const auto createCopy=checkpoint->createCopy;
        execute(tool,nullptr,parameters,createCopy,source,std::move(checkpoint));
    });
    if(solarPanel)connect(solarPanel->screenOnly,&QPushButton::clicked,pane,[=]{
        execute(*findTool("solar-screen"),nullptr,solarScreenParameters(values()),true);
    });
    if(qualityReview)connect(qualityExport,&QPushButton::clicked,pane,[=]{
        if(qualityReview->matchesSource(input->path()))
            execute(*findTool("ranked-export"),nullptr,qualityReview->exportParameters(),copy->isChecked(),qualityReview->source());
    });
    handle->snapshot=[=,&tool]()->ApplyDrop*{
        if(qualityReview&&qualityReview->matchesSource(input->path())){
            const auto params=qualityReview->exportParameters();
            auto* result=new ParameterDrop(handle,{"analyze","ranked-export","script-as4"},params,qualityReview->source());
            const auto* exporter=findTool("ranked-export");
            const bool makeCopy=copy->isChecked();
            result->steps.push_back({exporter,params,makeCopy});
            result->runOnAsset=[execute,exporter,params,makeCopy](QMdiSubWindow* target){execute(*exporter,target,params,makeCopy);};
            return result;
        }
        auto* request=new ProcessDrop(tool,handle,values(),qualityReview||copy->isChecked());
        int out=canLayer?destinationMode->currentIndex():-1,in=canLayer?sourceMode->currentIndex():-1;
        request->run=[execute,&tool,out,in](QMdiSubWindow* target,const QVariantMap& params,bool copy){execute(tool,target,params,copy,{},{},out,in);};
        return request;
    };
    pane->receive=[=,this,&tool](const ApplyDrop& drop,bool submit){
        if(!run->isEnabled()||!drop.availableIn(this))return false;
        if(const auto* batch=dynamic_cast<const ImageBatchDrop*>(&drop)){
            return batch->apply({{&tool,values(),copy->isChecked()}},copy->isChecked(),submit);
        }
        if(const auto* process=dynamic_cast<const ProcessDrop*>(&drop);process&&process->steps.size()==1&&
           (sequencePanel||scriptPanel||solarPanel)){
            const auto stage=stageSettings(tool,process->steps.front());
            if(stage.index<0||stage.changes.isEmpty())return false;
            if(submit){
                setParameters(stage.changes);
                auto* steps=pane->findChild<QListWidget*>(scriptPanel?"stackWorkflowSteps":
                    sequencePanel?"sequenceScriptSteps":"solarWorkflowSteps");
                if(steps)steps->setCurrentRow(stage.index);
                state->setText("已将「"+process->tool.name+"」的参数带入对应步骤。");
            }
            return true;
        }
        const auto* result=dynamic_cast<const ParameterDrop*>(&drop);
        if(!result||result->handle==handle||!result->tools.contains(tool.id))return false;
        if(!result->input.isEmpty()&&!accepts(tool,result->input))return false;
        for(const auto& field:tool.fields){
            if(field.file&&result->values.contains(field.key)&&!QFileInfo(result->values[field.key].toString()).isFile())return false;
        }
        if(submit){
            if(!result->input.isEmpty())input->setPath(result->input,scriptPanel!=nullptr);
            if(scriptPanel&&result->values.contains("ranking"))setParameters({{"selection","全局排名选帧"}});
            setParameters(result->values);
            if(qualityReview&&result->values.contains("ranking")){
                loadRanking(result->values.value("ranking").toString());
                qualityReview->setExportParameters(result->values);
            }
            state->setText("已载入拖入的参数，可以运行。");
        }
        return true;
    };
    connect(proc,&QProcess::errorOccurred,pane,[=,this](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart){state->setText(proc->errorString());run->setEnabled(true);handle->setEnabled(true);stop->setEnabled(false);
            markDiscardedResult(proc->property("job").toString());
            if(modes)modes->setEnabled(true);
            jobProgress->finish(false);
            if(qualityReview){openRanking->setEnabled(true);updateQualityActions();}
            note(state->text());}
    });
    connect(proc,&QProcess::finished,pane,[=,this](int code,QProcess::ExitStatus result){
        readProgress(true);
        const bool stopped=proc->property("cancelled").toBool();
        jobProgress->finish(!stopped&&!code&&result==QProcess::NormalExit,stopped);
        const auto& jobTool=*destination->tool;
        run->setEnabled(true);handle->setEnabled(true);stop->setEnabled(false);const auto bytes=proc->readAllStandardOutput();
        if(qualityReview){openRanking->setEnabled(true);updateQualityActions();}
        const QString job=proc->property("job").toString();
        if(proc->property("cancelled").toBool()){markDiscardedResult(job);state->setText("已停止。");state->setToolTip(job);note(jobTool.name+" 已停止");return;}
        if(code||result!=QProcess::NormalExit){
            markDiscardedResult(job);
            const auto detail=solarProcessError(progressStream->lastMessage(),proc->arguments());
            state->setText(detail.isEmpty()?QString("处理引擎异常退出"):"处理失败  "+detail);note(state->text());return;
        }
        const auto output=proc->property("output").toString();
        auto* bound=dynamic_cast<AssetWindow*>(destination->target.destination());
        if(bound&&destination->layerTarget&&isImage(output)){
            Layers::addPixels(bound,{output},destination->layerTarget==1?destination->target.targetLayerId:QString());
            activatePane("layers-dock");layersPanel->refresh();updateHistoryActions();
        }else addResult(jobTool,output,bytes,bound,destination->input,destination->copy,!qualityReview);
        const auto recipe=pane->property("returnRecipe").toMap();
        if(!recipe.isEmpty()&&jobTool.engine==Engine::Stack&&jobTool.command=="stack"){
            const auto product=productPaths(jobTool,output,bytes).value(0);
            if(isImage(product))openFinishing(product,recipe);
        }
        if(useAlignment){
            const auto alignment=QJsonDocument::fromJson(bytes).object().value("alignment").toObject();
            const bool measured=alignment["red"].toObject()["valid"].toBool()||alignment["blue"].toObject()["valid"].toBool();
            useAlignment->setProperty("alignment",alignment.toVariantMap());
            useAlignment->setVisible(measured&&isImage(alignment["source"].toString()));
        }
        if(qualityReview&&jobTool.id=="analyze"){
            loadRanking(QDir(output).filePath("analysis.json"));
            activateDocument(window);
        }
        if(qualityReview&&jobTool.id=="ranked-export")input->setPath(destination->input);
        if(folderResult&&(!destination->copy||jobTool.id=="derotation-calibrate"))folderResult->show();
        QStringList names;for(const auto& path:productPaths(jobTool,output,bytes))if(!path.isEmpty())names<<QFileInfo(path).fileName();
        QString message="完成";if(!names.isEmpty())message+=" · "+names.join("、");
        if(jobTool.command=="stack"){
            if(job.startsWith(session.files.path()+"/"))message+=" · 退出时清理，保留请导出图像";
            const auto products=productPaths(jobTool,output,bytes);
            if(products.size()==1)message+=stackFramesSummary(products.front())+drizzleSummary(products.front());
        }
        if(jobTool.id=="derotate-windows"){
            const auto report=QJsonDocument::fromJson(bytes).object();
            message+=QString(" · %1 张定标，%2 张叠加").arg(report["source_frames"].toInt()).arg(report["frames"].toInt());
        }
        if((jobTool.id=="diskgrid"||jobTool.id=="disk-calibration")&&!isSequence(output)){
            const auto m=QJsonDocument::fromJson(bytes).object()["geometry"].toObject();
            message+=QString("\n圆心 (%1, %2)  ·  赤道半径 %3 px").arg(m["cx"].toDouble(),0,'f',1).arg(m["cy"].toDouble(),0,'f',1).arg(m["equatorial_radius_px"].toDouble(),0,'f',1);
        }
        state->setText(message);state->setToolTip(job);note(jobTool.name+" · "+message);window->setProperty("completed",true);
    });
    return window;
}
