#include "workspace.h"
#include "native_paths.h"
#include "workspace_state.h"
#include "workspace_support.h"
#include "catalog_consolidation.h"
#include "asset_input.h"
#include "channel_names.h"
#include "process_drag.h"
#include "preview_window.h"
#include "process_job.h"
#include "derotation_frames.h"
#include "processing_queue.h"
#include "stack_script_panel.h"
#include "quality_review.h"
#include "quality_ranking.h"
#include "parameter_control.h"
#include "core.h"
#include "observation.h"
#include <QtWidgets>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSaveFile>

static const QString imageFilter="图像 (*.tif *.tiff *.fit *.fits *.fts *.png *.bmp *.jpg *.jpeg)";
static const QString sequenceFilter="录像与序列 (*.ser *.avi *.smslist *.mp4 *.mov *.mkv *.m4v *.mpg *.mpeg *.wmv *.webm)";
struct InlineStackAnalysis {
    QString report;
    QVariantMap settings,pending;
};

static QToolButton* presetButton(QWidget* parent,QSettings& settings,const Tool& tool,
                                std::function<QVariantMap()> capture,std::function<void(const QVariantMap&)> load){
    auto* button=new QToolButton(parent);button->setObjectName("toolPresets");
    button->setText("预设");button->setPopupMode(QToolButton::InstantPopup);
    auto* menu=new QMenu(button);button->setMenu(menu);
    const auto key="toolPresets/"+tool.id;
    const auto lastKey="lastLoadedPreset/"+tool.id;
    const auto toolName=tool.name;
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
QMdiSubWindow* Workspace::openTool(const Tool& tool,const QVariantMap& preset,const QString& target,
                                   std::function<void(QVariantMap)> edited){
    if(tool.id=="wj-original"||tool.id=="diskgrid"||tool.id=="wj-measure"){
        auto params=preset;return openTool(*restoreTool(tool.id,params,target),params,target,std::move(edited));
    }
    rememberRecent("recentTools",tool.id);
    if(tool.id==ephemerisTool().id||tool.id==ephemerisTableTool().id){
        auto p=preset;const auto src=target.isEmpty()?selectedAsset():target;
        if(auto* doc=assetWindow(src)){
            if(!p.contains("utc"))p["utc"]=doc->property("frameUtc");
            const auto body=observationBody(doc->property("observedObject").toString()+" "+src);
            if(!p.contains("body")&&!body.isEmpty())p["body"]=body;
        }
        return openEphemeris(p,tool.id==ephemerisTableTool().id);
    }
    if(tool.id=="observation-planner"||tool.id=="surface-atlas"||tool.id=="satellite-view")return openObserving(tool,preset,target);
    if(tool.command.isEmpty())return openContainer(tool,preset,target);
    auto* pane=new ProcessPane;
    QWidget* settingsPane=pane;
    PreviewWindow* stackPreview=nullptr;
    QPushButton *stackRaw=nullptr,*stackAlignment=nullptr,*stackTrial=nullptr,*stackResult=nullptr;
    if(tool.id=="script-as4"){
        pane->setProperty("documentPreview",true);
        auto* surface=new QVBoxLayout(pane);
        surface->setContentsMargins(0,0,0,0);
        auto* splitter=new QSplitter(Qt::Horizontal,pane);
        splitter->setObjectName("stackWorkspaceSplit");
        splitter->setChildrenCollapsible(false);
        surface->addWidget(splitter);
        auto* viewer=new QWidget;
        auto* viewing=new QVBoxLayout(viewer);
        viewing->setSizeConstraint(QLayout::SetNoConstraint);
        viewing->setContentsMargins(6,7,4,4);
        viewing->setSpacing(5);
        viewer->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Expanding);
        viewer->setMinimumWidth(290);
        auto* views=new QHBoxLayout;
        views->setSpacing(4);
        auto viewButton=[views](const QString& label,const QString& name){
            auto* button=new QPushButton(label);
            button->setObjectName(name);
            button->setProperty("stackView",true);
            button->setCheckable(true);
            views->addWidget(button);
            return button;
        };
        stackRaw=viewButton("单帧验色","stackRawView");
        stackRaw->setToolTip("在当前帧比较像素排列，使用右侧当前选择显示颜色");
        stackAlignment=viewButton("对齐点","previewAutomaticAp");
        stackTrial=viewButton("叠加预览","previewButton");
        stackResult=viewButton("正式结果","stackResultView");
        stackResult->hide();
        views->addStretch();
        viewing->addLayout(views);
        stackPreview=new PreviewWindow(previewClient);
        stackPreview->setObjectName("stackPreview");
        stackPreview->setProperty("inlineStackView",true);
        stackPreview->setWindowFlags(Qt::Widget|Qt::FramelessWindowHint);
        stackPreview->assetName=[this](const QString& path){return assetName(path);};
        viewing->addWidget(stackPreview,1);
        settingsPane=new QWidget;
        settingsPane->setObjectName("stackSettings");
        splitter->addWidget(viewer);
        splitter->addWidget(settingsPane);
        splitter->setStretchFactor(0,1);
        splitter->setStretchFactor(1,0);
        splitter->setSizes({650,440});
    }
    auto* layout=new QVBoxLayout(settingsPane);layout->setContentsMargins(16,13,16,12);
    layout->setSpacing(9);
    auto* form=new QFormLayout;
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    QFormLayout* analysisForm=nullptr;
    QFormLayout* advancedForm=nullptr;
    QWidget* advancedBox=nullptr;
    QToolButton* advancedToggle=nullptr;
    StackScriptPanel* scriptPanel=nullptr;
    QualityReview* qualityReview=nullptr;
    QPushButton* openRanking=nullptr;
    QToolButton* analysisParameters=nullptr;
    const int advancedCount=int(std::count_if(tool.fields.cbegin(),tool.fields.cend(),[](const Field& f){return f.advanced;}));
    const int basicCount=int(tool.fields.size())-advancedCount;
    const bool useAdvancedGroup=tool.id!="analyze"&&tool.id!="script-as4"&&advancedCount>0;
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
        layout->addLayout(form);scriptPanel=new StackScriptPanel(pane);layout->addWidget(scriptPanel,1);
    }else if(tool.fields.size()>7||useAdvancedGroup){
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
            advancedForm->setContentsMargins(8,2,0,2);advancedBox->hide();
            container->addWidget(advancedBox);
            connect(advancedToggle,&QToolButton::toggled,advancedBox,[=](bool expanded){
                advancedBox->setVisible(expanded);
                advancedToggle->setArrowType(expanded?Qt::DownArrow:Qt::RightArrow);
            });
        }
        container->addStretch();
        scroll->setWidget(fields);layout->addWidget(scroll,1);
    }else layout->addLayout(form);
    auto* stackReview=scriptPanel?scriptPanel->review:nullptr;
    auto* input=new AssetInput(tool,[this](const QString& path){return assetName(path);});
    const auto storedSource=preset.value("excluded-source").toString();
    const auto current=target.isEmpty()?(accepts(tool,storedSource)?storedSource:selectedAsset()):target;
    input->updateAssets(assets(),selectedAsset());
    if(accepts(tool,current))input->setPath(current,stackPreview!=nullptr);
    connect(this,&Workspace::assetSelectionChanged,input,&AssetInput::updateAssets);
    auto* inputRowWidget=new QWidget;auto* inputRow=new QHBoxLayout(inputRowWidget);inputRow->setContentsMargins(0,0,0,0);inputRow->setSpacing(6);
    inputRow->addWidget(input,1);
    if(tool.input!=Input::Folder){
        auto* browse=new QPushButton("文件…");browse->setToolTip("选择输入文件");inputRow->addWidget(browse);
        connect(browse,&QPushButton::clicked,pane,[=]{const auto filter=acceptsStillAndSequence(tool)?mediaFileFilter():tool.input==Input::Image?imageFilter:sequenceFilter;
            auto p=QFileDialog::getOpenFileName(pane,"选择输入",{},filter);if(!p.isEmpty())input->setPath(p,true);});
    }
    if(tool.input!=Input::Image||acceptsStillAndSequence(tool)){
        auto* folder=new QPushButton("目录…");folder->setToolTip("选择图像序列目录");inputRow->addWidget(folder);
        connect(folder,&QPushButton::clicked,pane,[=]{auto p=QFileDialog::getExistingDirectory(pane,"选择图像序列");if(!p.isEmpty())input->setPath(p,true);});
    }
    form->addRow(tool.id=="rgb-combine"?"R · 红色":tool.id=="lrgb"?"RGB · 彩色底图":"输入素材",inputRowWidget);
    auto* chooseRow=new QWidget;auto* choose=new QHBoxLayout(chooseRow);choose->setContentsMargins(0,0,0,0);
    form->addRow("",chooseRow);
    QVariantMap seededPreset=preset;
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
        QVariant val=seededPreset.value(f.key,f.initial);
        if(f.key=="drizzle-kernel"&&seededPreset.contains("pixfrac")&&!seededPreset.contains(f.key))val=QString("square");
        auto* section=scriptPanel?scriptPanel->section(f.key):(analysisForm?analysisForm:(f.advanced&&advancedForm?advancedForm:form));
        fieldForms.insert(f.key,section);
        if(f.file){FileParameter* edit=nullptr;auto* row=fileField(edit,f,this);edit->setPath(val.toString());section->addRow(f.label,row);getters<<[edit]{return edit->path();};
            fieldRows.insert(f.key,row);
            fileControls.append(edit);
            setters.insert(f.key,[edit](const QVariant& v){edit->setPath(v.toString());});}
        else{
            auto* control=new ParameterControl(f,val,pane);
            fieldRows.insert(f.key,control);
            if(kernelMatrix&&f.key.size()==3&&f.key.startsWith('k')&&f.key[1]>='0'&&f.key[1]<='4'&&f.key[2]>='0'&&f.key[2]<='4'){
                if(auto* s=control->findChild<QSlider*>("slider_"+f.key))s->hide();
                if(auto* b=control->findChild<QDoubleSpinBox*>("value_"+f.key)){b->setMinimumWidth(62);b->setButtonSymbols(QAbstractSpinBox::NoButtons);}
                kernelMatrix->addWidget(control,f.key[1].digitValue(),f.key[2].digitValue());
            }else section->addRow(f.label,control);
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
    if(auto* format=fieldControls.value("sequence-output")){
        auto updateFormat=[=](const QString& path){setFieldVisible("sequence-output",isSequence(path.trimmed()));};
        updateFormat(input->path());connect(input,&AssetInput::pathChanged,pane,updateFormat);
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
        auto* scale=fieldControls.value("scale");
        kernel->setToolTip("根据入选帧的亚像素位移自动估计核宽，或手动设定。原始 Bayer 优先按感光像素分别投影 R、G、B。");
        auto updateKernel=[=]{
            const bool drizzle=!scale||scale->value()!="1";
            for(const auto* key:{"drizzle-kernel","drizzle-quality-weights","drizzle-flux-normalize"})
                setFieldVisible(key,drizzle);
            setFieldVisible("pixfrac",drizzle&&kernel->value()=="square");
            setFieldVisible("drizzle-sigma",drizzle&&kernel->value()=="gaussian");
        };
        connect(kernel,&ParameterControl::valueChanged,pane,updateKernel);
        if(scale)connect(scale,&ParameterControl::valueChanged,pane,updateKernel);
        updateKernel();
    }
    auto* stackRanking=scriptPanel?pane->findChild<FileParameter*>("file_ranking"):nullptr;
    auto stackAnalysis=std::make_shared<InlineStackAnalysis>();
    if(stackReview){
        const auto exclusionSource=preset.value("excluded-source").toString();
        if(!input->path().isEmpty()&&(exclusionSource.isEmpty()||QFileInfo(exclusionSource)==QFileInfo(input->path())))
            stackReview->setExcludedFrames(preset.value("excluded").toList());
        if(preset.contains("analysis-settings")){
            stackAnalysis->report=stackRanking->path();stackAnalysis->settings=preset.value("analysis-settings").toMap();
        }
    }
    auto values=[&tool,getters,stackReview,stackAnalysis,input]{
        QVariantMap data;
        for(int i=0;i<getters.size();++i)data[tool.fields[i].key]=getters[i]();
        if(stackReview){
            const auto excluded=stackReview->excludedFrames();
            if(!excluded.isEmpty()){
                data["excluded"]=excluded;
                data["excluded-source"]=QFileInfo(input->path()).absoluteFilePath();
            }
            if(!stackAnalysis->report.isEmpty()&&stackAnalysis->report==data.value("ranking"))
                data["analysis-settings"]=stackAnalysis->settings;
        }
        return data;
    };
    if(auto* variant=fieldControls.value(variantControl(tool.id))){
        auto update=[id=tool.id,variant,fieldRows,fieldForms]{
            const auto mode=variant->value().toString();
            for(auto it=fieldRows.begin();it!=fieldRows.end();++it)
                fieldForms.value(it.key())->setRowVisible(it.value(),variantFieldVisible(id,it.key(),mode));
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
    auto setParameters=[setters,stackReview,stackAnalysis,stackRanking,input](const QVariantMap& params){
        for(auto it=params.cbegin();it!=params.cend();++it){
            const auto setter=setters.constFind(it.key());if(setter!=setters.cend())setter.value()(it.value());
        }
        if(stackReview&&params.contains("analysis-settings")&&params.value("ranking")==stackRanking->path()){
            stackAnalysis->report=stackRanking->path();stackAnalysis->settings=params.value("analysis-settings").toMap();
        }
        if(stackReview&&params.contains("excluded")){
            const auto source=params.value("excluded-source").toString();
            stackReview->setExcludedFrames(source.isEmpty()||QFileInfo(source)==QFileInfo(input->path())?
                params.value("excluded").toList():QVariantList{});
            if(stackReview->exclusionsChanged)stackReview->exclusionsChanged();
        }
    };
    if(auto* outputFormat=fieldControls.value("stack-output")){
        auto* outputForm=scriptPanel?scriptPanel->section("stack-output"):form;
        auto* useUtc=new QPushButton(pane);
        useUtc->setObjectName("stackUtcHint");
        useUtc->setToolTip("使用浮点 FITS 保留有效的拍摄中点，方便随后自转校正。没有 UTC 的素材不会被补写时间。");
        outputForm->addRow("",useUtc);
        auto timed=std::make_shared<bool>(false);
        auto updateHint=[=]{
            const bool fits=outputFormat->value()=="浮点 FITS（含可用 UTC）";
            outputForm->setRowVisible(useUtc,*timed);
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
    std::function<void()> refreshStackControls;
    if(scriptPanel){
        scriptPanel->loadPreset=setParameters;
        auto* selection=fieldControls.value("selection");
        auto* top=fieldControls.value("top");
        auto* percent=fieldControls.value("percent");
        auto* selectionHint=new QLabel;
        selectionHint->setObjectName("stackSelectionHint");
        selectionHint->setWordWrap(true);
        scriptPanel->section("percent")->addRow(selectionHint);
        fieldControls.value("scale")->setToolTip("1× 沿用素材分辨率。选择更高倍率时使用 Drizzle 重建。");
        fieldControls.value("stack-output")->setToolTip("TIFF 适合常规查看和后期。FITS 保留浮点像素和可用拍摄时间。");
        selection->setToolTip("全局模式按整帧质量选帧。局部模式由每个对齐点独立选帧。");
        auto updateStages=[=,&tool]{
            const bool global=selection->value()=="全局排名选帧";
            auto* rankingRow=stackRanking->parentWidget();
            const bool fixedCount=global&&top->value().toInt()>0;
            const bool awaitingScores=scriptPanel->isSelectingFrames()&&!stackReview->matchesSource(input->path());
            top->setEnabled(global&&!awaitingScores);percent->setEnabled(!fixedCount&&!awaitingScores);
            selectionHint->setVisible(fixedCount);
            selectionHint->setText(fixedCount?"正按指定帧数全局筛选。将指定帧数设为 0 后，才会使用保留比例。":QString());
            const auto report=stackRanking->path();
            const bool imported=!report.isEmpty()&&report!=stackAnalysis->report;
            for(const auto* key:{"first","last","step"})fieldControls.value(key)->setEnabled(!global||!imported);
            rankingRow->setToolTip("全局择优时，导入的质量记录决定候选帧范围");
            stackReview->setStackRetention(percent->value().toDouble(),fixedCount?top->value().toInt():0,!global);
            scriptPanel->analyze->setText(report.isEmpty()?"分析帧质量":"重新分析");
            const bool hasSource=accepts(tool,input->path());
            scriptPanel->analyze->setEnabled(hasSource);
            scriptPanel->reviewAlignment->setEnabled(hasSource);scriptPanel->tryStack->setEnabled(hasSource);
        };
        refreshStackControls=updateStages;
        auto loadStackRanking=[=]{
            const auto report=stackRanking->path();
            if(report!=stackAnalysis->report){stackAnalysis->report.clear();stackAnalysis->settings.clear();}
            if(QFileInfo(report).isFile())stackReview->load(report);
            else{
                stackReview->clear();
                if(!report.isEmpty())stackReview->setAnalysisStatus("质量记录不可用。可点「重新分析」生成曲线。");
            }
            updateStages();
        };
        auto invalidateAnalysis=[=]{
            if(!stackAnalysis->report.isEmpty()&&scriptAnalysisParameters(values())!=stackAnalysis->settings)
                stackRanking->setPath({});
        };
        for(const auto* key:{"color","target","quality","noise","first","last","step"})
            connect(fieldControls.value(key),&ParameterControl::valueChanged,pane,invalidateAnalysis);
        auto suggestTarget=[=,autoTarget=!preset.contains("target"),autoSelection=!preset.contains("selection")](const QString& path){
            if(!autoTarget||path.isEmpty())return;
            const auto name=QFileInfo(path).completeBaseName();const auto body=observationBody(name);
            if(body=="Moon"||body=="Sun"||name=="月亮"){
                fieldControls.value("target")->setValue("surface");
                if(autoSelection)selection->setValue("对齐点局部择优");
            }
        };
        connect(input,&AssetInput::pathChanged,pane,[=](const QString& path){
            if(!stackAnalysis->report.isEmpty())stackRanking->setPath({});
            else loadStackRanking();
            stackReview->setExcludedFrames({});suggestTarget(path);
        });
        connect(selection,&ParameterControl::valueChanged,pane,updateStages);
        connect(top,&ParameterControl::valueChanged,pane,updateStages);
        connect(percent,&ParameterControl::valueChanged,pane,updateStages);
        connect(stackRanking,&FileParameter::pathChanged,pane,loadStackRanking);
        connect(scriptPanel,&StackScriptPanel::frameSelectionChanged,pane,[=](bool active){
            if(active)stackReview->showQualityCurve();
            updateStages();
        });
        connect(scriptPanel->reviewAlignment,&QPushButton::clicked,stackAlignment,&QPushButton::click);
        connect(scriptPanel->tryStack,&QPushButton::clicked,stackTrial,[stackTrial]{if(!stackTrial->isChecked())stackTrial->click();});
        auto updateStackMethod=[=,&tool]{
            const auto path=input->path();
            const auto stages=workflowStages({&tool,values()});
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
        suggestTarget(input->path());loadStackRanking();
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
        connect(pick,&QPushButton::clicked,pane,[=,this]{
            const auto source=input->path();if(!accepts(tool,source)){state->setText("请先选择图像或录像");return;}
            showPreview(source,findTool("panel-spectrum"),{},pick,false,frameForPreview(source));
            state->setText("在频谱上点击一个噪声峰。对称峰会一并处理。");
            preview->editPoints(pick,{},[=,this](QPoint pt,Qt::MouseButton button){
                const auto size=preview->imageSize();if(button!=Qt::LeftButton||size.isEmpty())return;
                const double fx=double(pt.x()-size.width()/2)/size.width(),fy=double(pt.y()-size.height()/2)/size.height();
                if(fx==0&&fy==0){state->setText("中心点是直流分量，请选择其他位置。");return;}
                pane->findChild<QDoubleSpinBox*>("value_fx")->setValue(fx);pane->findChild<QDoubleSpinBox*>("value_fy")->setValue(fy);
                preview->setPointMarkers(pick,{QRect(pt-QPoint(4,4),QSize(9,9))});
                state->setText("已设置频率。点击预览查看当前陷波结果，或拖到目标图像应用。");
            });
        });
    }
    if(tool.id=="crop"||tool.id=="local-enhance"){
        pane->setProperty("cropForm",true);auto* select=new QPushButton("在原图上框选…");choose->addWidget(select);
        connect(select,&QPushButton::clicked,pane,[=,this]{
            const auto source=input->path();if(!accepts(tool,source)){state->setText("请先选择需要裁切的素材");return;}
            showPreview(source,nullptr,{},pane,false,frameForPreview(source));preview->showStatistics();state->setText("在原图预览中按住 Shift 拖选，再将选区坐标带入此窗口。");
        });
    }
    if(tool.id=="color-calibrate"){
        auto sampler=[&](const QString& kind,const QString& label){
            auto* button=new QPushButton(label);button->setObjectName("select-"+kind+"-region");choose->addWidget(button);
            connect(button,&QPushButton::clicked,pane,[=,this]{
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
    if(auto* points=pane->findChild<FileParameter*>("file_aps");points&&!stackPreview){
        auto* edit=new QPushButton("在预览上选对齐点…");edit->setObjectName("editAlignmentPoints");choose->addWidget(edit);
        connect(edit,&QPushButton::clicked,pane,[=,this]{
            const auto source=input->path();if(!accepts(*findTool("stack"),source)){state->setText("请选择录像或图像序列");return;}
            editSamplePoints(source,values()["ap-size"].toInt(),points,false,fieldControls.value("edge-aps"));
        });
    }
    std::function<void()> refreshAlignment;
    if(auto* threshold=fieldControls.value("ap-center-brightness");
       threshold&&(tool.command=="stack"||tool.engine==Engine::Script)){
        auto* points=pane->findChild<FileParameter*>("file_aps");
        Q_ASSERT(points);
        auto* anchor=scriptPanel?threshold:fieldControls.value("ap-size",threshold);
        auto* section=scriptPanel?scriptPanel->section("ap-size"):fieldForms.value("ap-size",form);
        auto* button=stackAlignment;
        if(!button){
            button=new QPushButton("预览与编辑 AP");
            button->setObjectName("previewAutomaticAp");
            int row=0;QFormLayout::ItemRole role;
            section->getWidgetPosition(anchor,&row,&role);
            section->insertRow(row+1,QString(),button);
        }
        auto update=[=,this,&tool](bool open){
            auto* view=stackPreview?stackPreview:preview.data();
            if(!open&&(!view||!view->followsAlignment(pane)))return;
            if(!button->isEnabled()){
                if(view&&view->followsAlignment(pane)){if(stackRaw)stackRaw->click();else view->close();}
                return;
            }
            if(stackPreview){
                if(open){
                    leaveJointPreview();
                    stackRaw->setChecked(false);stackResult->setChecked(false);stackAlignment->setChecked(true);
                    scriptPanel->showAlignmentSettings();
                }
            }else{
                if(!preparePreview(pane,!open))return;
                view=preview;
            }
            view->requestAlignmentPoints(input->path(),{&tool,values()},pane,
                [this,points](const QVector<QRect>* boxes){return storeAlignmentPoints(points,boxes);});
        };
        connect(button,&QPushButton::clicked,pane,[update]{update(true);});
        auto refresh=[update]{update(false);};
        refreshAlignment=refresh;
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
        }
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
        layout->addWidget(createDerotationFrames(input,fieldControls.value("weights"),fieldControls.value("reference-utc"),
            [this,pane](const QString& path){showPreview(path,nullptr,{},pane);}));
    }
    state->setObjectName("processState");
    layout->addWidget(state);if(tool.fields.size()<=7&&!qualityReview&&!useAdvancedGroup)layout->addStretch();
    auto* footer=new QFrame(pane);
    footer->setObjectName("processActions");
    auto* footerLayout=new QVBoxLayout(footer);
    footerLayout->setContentsMargins(0,8,0,0);
    footerLayout->setSpacing(7);
    layout->addWidget(footer);
    auto* applyRow=new QHBoxLayout;footerLayout->addLayout(applyRow);
    auto* handle=new ProcessHandle(pane);handle->setIcon(glyph(tool));applyRow->addWidget(handle);
    auto* copy=new QCheckBox("生成副本");copy->setObjectName("createCopy");
    copy->setChecked(preset.value("createCopy",true).toBool());
    const bool fileOnly=tool.id=="animate"||tool.id=="as3"||tool.id=="segment-plan"||tool.id=="derotation-calibrate";
    copy->setToolTip(fileOnly?"勾选时另开导出结果窗口；取消时在本处理窗口查看输出目录":
                             "勾选时打开新的结果窗口；取消时在目标窗口继续处理，磁盘原图保留");
    if(qualityReview)copy->setToolTip("用于择优帧导出。质量分析会单独显示参考图，录像窗口继续保留原素材。");
    applyRow->addStretch();applyRow->addWidget(copy);
    auto* actions=new QHBoxLayout;footerLayout->addLayout(actions);
    auto* save=new QPushButton("保存为桌面图标…");
    auto* reset=new QPushButton("重置");reset->setObjectName("resetParameters");reset->setToolTip("将所有参数恢复为默认值");
    auto* run=new QPushButton("运行");auto* stop=new QPushButton("停止");
    run->setObjectName("run");stop->setEnabled(false);
    actions->addWidget(save);if(!tool.fields.isEmpty())actions->addWidget(reset);else reset->hide();
    if(!tool.fields.isEmpty())actions->addWidget(presetButton(pane,settings,tool,[=]{
        auto data=values();data["createCopy"]=copy->isChecked();return data;
    },[=](const QVariantMap& data){
        setParameters(data);copy->setChecked(data.value("createCopy",true).toBool());
        state->setText("已载入预设");
    }));
    actions->addStretch();actions->addWidget(stop);actions->addWidget(run);
    connect(reset,&QPushButton::clicked,pane,[&tool,setParameters,state,stackReview]{
        QVariantMap defaults;
        for(const auto& f:tool.fields)defaults.insert(f.key,f.initial);
        if(stackReview)defaults.insert("excluded",QVariantList{});
        setParameters(defaults);
        state->setText("已恢复默认参数");
    });
    if(scriptPanel)run->setText("开始叠加");
    if(qualityReview)run->setText("分析帧质量");
    auto* join=stackTrial;
    if(!join){
        join=new QPushButton("预览");join->setObjectName("previewButton");actions->insertWidget(actions->indexOf(stop),join);
    }
    bindPreviewButton(join,tool,input,values,stackPreview);
    if(stackPreview){
        auto* color=fieldControls.value("color");
        color->setToolTip("切换后立即用当前帧验色。自动模式按素材标注解码，未标注的单通道录像可选择拍摄时的 Bayer 排列。");
        auto showRaw=[=,this,&tool](int frame=-1){
            const auto path=input->path();
            const bool sameView=stackRaw->isChecked()&&stackPreview->property("source")==path;
            stackRaw->setChecked(true);stackAlignment->setChecked(false);stackResult->setChecked(false);
            if(!accepts(tool,path)){stackPreview->requestJob({}, {},pane,false);return;}
            if(frame<0&&!sameView)
                frame=pane->property("lastVerifiedSource")==path?pane->property("lastVerifiedFrame").toInt():frameForPreview(path);
            const auto pattern=color->value().toString();
            const auto index=QStringList{"rggb","grbg","gbrg","bggr"}.indexOf(pattern);
            const int overrideColor=index>=0?8+int(index):pattern=="mono"?0:-1;
            stackPreview->requestSequenceFrame(path,overrideColor,pane,frame);
        };
        connect(stackRaw,&QPushButton::clicked,pane,[=]{
            if(join->isChecked())join->setChecked(false);else showRaw();
        });
        connect(color,&ParameterControl::valueChanged,pane,[=,this,&tool]{
            if(!accepts(tool,input->path()))return;
            if(join->isChecked())leaveJointPreview();
            showRaw();
        });
        connect(join,&QPushButton::toggled,pane,[=](bool on){
            if(on){stackRaw->setChecked(false);stackAlignment->setChecked(false);stackResult->setChecked(false);}
            else showRaw();
        });
        connect(stackResult,&QPushButton::clicked,pane,[=,this]{
            const auto path=stackResult->property("path").toString();
            if(path.isEmpty())return;
            leaveJointPreview();
            stackRaw->setChecked(false);stackAlignment->setChecked(false);stackResult->setChecked(true);
            stackPreview->request(path,nullptr,{},pane,false);
        });
        connect(input,&AssetInput::pathChanged,pane,[=]{
            const bool wasShowingResult=stackResult->isChecked();
            stackResult->setProperty("path",{});
            stackResult->hide();
            if(stackRaw->isChecked()||wasShowingResult)showRaw();
        });
        stackPreview->sequenceFrameShown=[=](int frame){
            if(!stackRaw->isChecked())return;
            pane->setProperty("lastVerifiedSource",input->path());pane->setProperty("lastVerifiedFrame",frame);
            stackReview->selectSourceFrame(frame);
        };
        stackReview->preview=[=,this](const QualityRanking& ranking,int frame){
            if(QFileInfo(ranking.source)!=QFileInfo(input->path()))return;
            if(join->isChecked())leaveJointPreview();
            showRaw(frame);
        };
        stackReview->ready=[=,this](const QString& report,const QualityRanking& ranking){
            recordSources.insert(report,ranking.source);recordSources.insert(ranking.path,ranking.source);
            if(!input->path().isEmpty()&&QFileInfo(ranking.source)!=QFileInfo(input->path())){
                if(report==stackAnalysis->report)stackRanking->setPath({});else stackReview->clear();
                stackReview->setAnalysisStatus("质量记录属于另一份素材。可点「重新分析」读取当前素材。");
                state->setText("这份质量记录属于另一份素材。");return;
            }
            if(pane->property("lastVerifiedSource")==input->path()&&pane->property("lastVerifiedFrame").isValid())
                stackReview->selectSourceFrame(pane->property("lastVerifiedFrame").toInt());
            refreshStackControls();
        };
        QTimer::singleShot(0,pane,[=]{if(!join->isChecked()&&!stackAlignment->isChecked())showRaw();});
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
    if(stackReview)stackReview->exclusionsChanged=[changed,refreshAlignment]{
        changed();if(refreshAlignment)refreshAlignment();
    };
    for(auto* control:fieldControls)connect(control,&ParameterControl::valueChanged,pane,changed);
    for(auto* edit:fileControls)connect(edit,&FileParameter::pathChanged,pane,changed);
    connect(copy,&QCheckBox::toggled,pane,changed);
    connect(input,&AssetInput::pathChanged,pane,[=,this,&tool]{
        auto* view=jointPreview();
        if (!join->isChecked() || previewSteps.isEmpty() || !view) return;
        if ((previewSteps.front().input == input || tool.id == "rgb-combine") &&
            view->property("source") != input->path()) {
            refreshJointPreview();
        }
    });
    const auto available=area->viewport()->size();
    const QSize splitSize(qBound(700,available.width()-16,1320),qBound(470,available.height()-16,820));
    auto* window=openSubWindow(pane,tool.name,stackPreview?splitSize:qualityReview?QSize(635,490):derotation?QSize(625,635):
        QSize(tool.fields.size()>7?540:480,qBound(260,220+(useAdvancedGroup?basicCount+1:int(tool.fields.size()))*36,600)));
    if(stackPreview){
        window->setProperty("stackWorkspace",true);
        window->move(8,8);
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
    QComboBox* modes=nullptr;
    if(const auto* family=modesFor(tool.id);family&&!edited){
        modes=new QComboBox;modes->setObjectName("processMode");
        modes->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        modes->setMinimumContentsLength(14);
        for(const auto& id:family->ids)if(const auto* mode=findTool(id))modes->addItem(mode->name,id);
        modes->setCurrentIndex(modes->findData(tool.id));form->insertRow(0,"处理模式",modes);
        if (family->title!=tool.name) window->setWindowTitle(family->title+" · "+tool.name);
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
    if(!edited)new FormState(window,tool.id,[values,copy,qualityReview]{
        auto p=values();p["createCopy"]=copy->isChecked();
        if(qualityReview)p.insert(qualityReview->exportParameters());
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
    auto setScriptBusy=[=](bool busy){
        run->setEnabled(!busy);handle->setEnabled(!busy);stop->setEnabled(busy);
        if(scriptPanel){scriptPanel->setEnabled(!busy);inputRowWidget->setEnabled(!busy);reset->setEnabled(!busy);}
    };
    if(scriptRunner){
        scriptRunner->setProgressPanel(jobProgress);
        scriptRunner->progress=[=,this](const QString& text){state->setText(text);note(text);};
        scriptRunner->publish=[=,this](const JobTarget& target,const Tool& step,const QString& output,const QByteArray& bytes,bool makeCopy){
            if(stackReview&&step.id=="analyze"){
                if(QFileInfo(input->path())==QFileInfo(target.path)&&scriptAnalysisParameters(values())==stackAnalysis->pending){
                    stackAnalysis->report=QDir(output).filePath("analysis.json");
                    stackAnalysis->settings=stackAnalysis->pending;
                    stackRanking->setPath(stackAnalysis->report);
                }
                return;
            }
            addResult(step,output,bytes,target.window,target.path,makeCopy);
            const auto result=productPaths(step,output,bytes).value(0);
            window->setProperty("stackSummary",stackFramesSummary(result,window->property("globallyRanked").toBool())+drizzleSummary(result));
            if(stackResult&&isImage(result)){
                stackResult->setProperty("path",result);
                stackResult->show();
                stackResult->click();
                area->setActiveSubWindow(window);
                window->raise();
            }
        };
        scriptRunner->finished=[=,this](int,int errors,bool cancelled){
            const bool wasAnalysis=!stackAnalysis->pending.isEmpty();stackAnalysis->pending.clear();
            if(!wasAnalysis)window->setProperty("completed",!errors&&!cancelled);
            setScriptBusy(false);
            if(cancelled){
                if(wasAnalysis)stackReview->setAnalysisStatus("分析已停止。可点「分析帧质量」重试。");
                state->setText("已停止。");
            }
            else if(wasAnalysis&&!errors){
                jobProgress->reset();state->setText("点击曲线或帧列表验看。");note("帧质量分析完成");
            }
            else if(wasAnalysis)stackReview->setAnalysisStatus("分析未完成。检查下方消息后可重试。");
            else if(!errors)state->setText(scriptPanel?"叠加完成。"+window->property("stackSummary").toString():QString("流程完成。"));
        };
        connect(stop,&QPushButton::clicked,scriptRunner,&ContainerRun::cancel);
        if(scriptPanel){
            auto* analyzeDelay=new QTimer(pane);analyzeDelay->setSingleShot(true);analyzeDelay->setInterval(180);
            auto queueAnalysis=[=,&tool]{
                analyzeDelay->stop();
                if(!scriptPanel->isSelectingFrames()||scriptRunner->busy()||!stackRanking->path().isEmpty()||!accepts(tool,input->path()))return;
                stackReview->setAnalysisStatus("正在准备帧质量分析…");analyzeDelay->start();
            };
            connect(scriptPanel,&StackScriptPanel::frameSelectionChanged,pane,queueAnalysis);
            connect(input,&AssetInput::pathChanged,pane,queueAnalysis);
            connect(stackRanking,&FileParameter::pathChanged,pane,queueAnalysis);
            connect(analyzeDelay,&QTimer::timeout,scriptPanel->analyze,&QPushButton::click);
            connect(scriptPanel->analyze,&QPushButton::clicked,pane,[=,this]{
                analyzeDelay->stop();
                if(scriptRunner->busy())return;
                const auto* analyze=findTool("analyze");
                const auto path=input->path();auto parameters=scriptAnalysisParameters(values());
                auto error=targetProblem(*analyze,path,assetWindow(path));
                if(error.isEmpty())error=parameterProblem(*analyze,parameters);
                if(!error.isEmpty()){state->setText(error);stackReview->setAnalysisStatus(error);return;}
                input->setPath(path,true);
                if(!stackRaw->isChecked())stackRaw->click();
                stackAnalysis->pending=parameters;
                setScriptBusy(true);
                stackReview->setAnalysisStatus("正在分析帧质量…");
                scriptPanel->showFrameSelection();analyzeDelay->stop();
                scriptRunner->start({{path,{}}},{{analyze,std::move(parameters)}},true,resultsDir);
            });
        }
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
    struct RunDestination { const Tool* tool=nullptr; QPointer<QMdiSubWindow> window; QString input; bool copy=true; };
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
    auto execute=[=,this](const Tool& jobTool,QMdiSubWindow* targetWindow,const QVariantMap& params,bool createCopy,QString source={}){
        if(!run->isEnabled()||proc->state()!=QProcess::NotRunning)return;
        const QString selected=targetWindow?targetWindow->property("asset").toString():
            (source.isEmpty()?input->path():source);
        const QString path=selected.isEmpty()?QString():QFileInfo(selected).absoluteFilePath();
        if(!targetWindow)for(auto* w:area->subWindowList()){
            if(!path.isEmpty()&&QFileInfo(w->property("asset").toString())==QFileInfo(path)){targetWindow=w;break;}
        }
        auto reason=targetProblem(jobTool,path,targetWindow);
        if(reason.isEmpty())reason=recordProblem({&jobTool,params},path);
        if(!reason.isEmpty()){state->setText(reason);return;}
        if(input->path()!=path||scriptPanel)input->setPath(path,scriptPanel||input->hasHeldPath());
        if(scriptRunner){
            const auto error=parameterProblem(jobTool,params);if(!error.isEmpty()){state->setText(error);return;}
            window->setProperty("globallyRanked",params.value("selection")=="全局排名选帧");
            window->setProperty("stackSummary",QVariant());
            window->setProperty("completed",false);setScriptBusy(true);
            if(scriptPanel)scriptPanel->showAlignmentSettings();
            scriptRunner->start({{path,targetWindow}},{{&jobTool,params,createCopy}},createCopy,resultsDir);return;
        }
        QString job,output;const auto error=prepareJob(jobTool,path,params,createCopy,resultsDir,job,output);
        if(!error.isEmpty()){state->setText(error);return;}
        auto args=argumentsFor(jobTool,path,output,params);
        proc->setProperty("output",output);proc->setProperty("job",job);proc->setProperty("cancelled",false);
        *destination={&jobTool,targetWindow,path,createCopy};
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
        request->run=[execute,&tool](QMdiSubWindow* target,const QVariantMap& params,bool copy){execute(tool,target,params,copy);};
        return request;
    };
    pane->receive=[=,this,&tool](const ApplyDrop& drop,bool submit){
        if(!run->isEnabled()||!drop.availableIn(this))return false;
        if(const auto* batch=dynamic_cast<const ImageBatchDrop*>(&drop)){
            return batch->apply({{&tool,values(),copy->isChecked()}},copy->isChecked(),submit);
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
            const auto detail=progressStream->lastMessage();
            state->setText(detail.isEmpty()?QString("处理引擎异常退出"):"处理失败  "+detail);note(state->text());return;
        }
        const auto output=proc->property("output").toString();
        addResult(jobTool,output,bytes,destination->window,destination->input,destination->copy,!qualityReview);
        if(useAlignment){
            const auto alignment=QJsonDocument::fromJson(bytes).object().value("alignment").toObject();
            const bool measured=alignment["red"].toObject()["valid"].toBool()||alignment["blue"].toObject()["valid"].toBool();
            useAlignment->setProperty("alignment",alignment.toVariantMap());
            useAlignment->setVisible(measured&&isImage(alignment["source"].toString()));
        }
        if(qualityReview&&jobTool.id=="analyze"){
            loadRanking(QDir(output).filePath("analysis.json"));
            area->setActiveSubWindow(window);
        }
        if(qualityReview&&jobTool.id=="ranked-export")input->setPath(destination->input);
        if(folderResult&&(!destination->copy||jobTool.id=="derotation-calibrate"))folderResult->show();
        QStringList names;for(const auto& path:productPaths(jobTool,output,bytes))if(!path.isEmpty())names<<QFileInfo(path).fileName();
        QString message="完成";if(!names.isEmpty())message+=" · "+names.join("、");
        if(jobTool.command=="stack"){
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
