#include "native_paths.h"
#include "workspace_support.h"
#include "core.h"
#include "stack_script_panel.h"
#include "catalog.h"
#include "tool_icon_registry.h"
#include "quality_review.h"
#include "quality_ranking.h"
#include "script_picture.h"

StackScriptPanel::StackScriptPanel(QWidget* parent,ToolIconRegistry* icons,PreviewClient* client):QWidget(parent){
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* row=new QHBoxLayout;layout->addLayout(row);
    auto* presets=new QToolButton;presets->setText("载入预设");presets->setPopupMode(QToolButton::InstantPopup);
    auto* menu=new QMenu(presets);presets->setMenu(menu);
    auto* quick=new QPushButton("快速彩色叠加");quick->setObjectName("quickColorStack");
    quick->setToolTip("用原始 Bayer／彩色录像直接叠加，无需拆 LRGB。按对齐点保留 20%，输出浮点 FITS。");
    row->addWidget(quick);row->addWidget(presets);row->addStretch();
    connect(quick,&QPushButton::clicked,this,[this]{
        loadPreset({{"target","planet"},{"selection","对齐点局部择优"},{"percent",20},{"ap-size",48},{"scale","1"},
                    {"stack-output","浮点 FITS（含可用 UTC）"},{"top",0},{"aps",QString()},{"ranking",QString()},
                    {"edge-aps","启用"},{"expand","关闭"},{"quality","gradient"},{"noise",4},{"preview-range","自动抽样"}});
    });
    analyze=new QPushButton("分析帧质量");analyze->setObjectName("scriptAnalyze");row->addWidget(analyze);
    auto preset=[this,menu](QString title,QString target,QString selection,int percent,int ap,QString scale){
        menu->addAction(title,this,[=,this]{
            loadPreset({{"target",target},{"selection",selection},{"percent",percent},{"ap-size",ap},{"scale",scale},
                        {"edge-aps","启用"},{"expand","关闭"},
                        {"quality","gradient"},{"noise",4},{"top",0},{"ranking",QString()},{"aps",QString()},
                        {"drizzle-kernel","auto-gaussian"}});
        });
    };
    preset("行星 · 全局择优","planet","全局排名选帧",30,48,"1");
    preset("月面／日面 · 局部择优","surface","对齐点局部择优",40,64,"1");
    preset("行星 · 1.5× Drizzle","planet","全局排名选帧",25,48,"1.5");
    auto* body=new QHBoxLayout;layout->addLayout(body,1);
    stages=new QListWidget;stages->setObjectName("stackWorkflowSteps");stages->setFixedWidth(147);
    stages->setSpacing(2);stages->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);body->addWidget(stages);
    tabs=new QTabWidget;tabs->setObjectName("scriptStages");tabs->tabBar()->hide();body->addWidget(tabs,1);
    auto page=[this](const QString& title){
        auto* entry=new QListWidgetItem(QString::number(stages->count()+1)+". "+title,stages);
        entry->setToolTip(title);entry->setSizeHint(QSize(130,qMax(31,fontMetrics().height()+11)));
        auto* content=new QWidget;tabs->addTab(content,title);
        auto* column=new QVBoxLayout(content);column->setContentsMargins(7,6,7,6);
        auto* label=new QLabel(title);auto f=label->font();f.setBold(true);label->setFont(f);column->addWidget(label);
        return column;
    };
    auto tab=[&](const QString& title,QVBoxLayout** extra=nullptr){
        auto* column=page(title);
        auto* fields=new QWidget;auto* form=new QFormLayout(fields);form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setContentsMargins(2,3,4,3);
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(fields);
        if(extra){
            auto* split=new QSplitter;split->setChildrenCollapsible(false);split->addWidget(scroll);
            auto* viewer=new QWidget;*extra=new QVBoxLayout(viewer);(*extra)->setContentsMargins(3,0,0,0);
            split->addWidget(viewer);split->setSizes({407,435});column->addWidget(split,1);
        }else column->addWidget(scroll,1);
        return form;
    };
    QVBoxLayout* right=nullptr;
    source=tab("素材与标定",&sourcePreview);quality=tab("质量与参考帧",&right);
    picture=new ScriptPicture(client,false);picture->setObjectName("stackQualityFrame");
    review=new QualityReview({},nullptr,true);review->setObjectName("stackQualityReview");
    right->addWidget(picture,1);right->addWidget(review);
    review->frameChanged=[this](int index){if(review->matchesSource(currentSource))selectFrame(index);};
    review->choosePercent=[this](int pct){
        if(loadPreset&&review->matchesSource(currentSource))loadPreset({{"top",0},{"percent",pct}});
    };
    stack=tab("对齐与叠加",&alignmentLayout);corrections=tab("高级与校正");
    effectsLayout=page("追加处理");
    connect(stages,&QListWidget::currentRowChanged,tabs,&QTabWidget::setCurrentIndex);
    connect(tabs,&QTabWidget::currentChanged,stages,[this](int i){stages->setCurrentRow(i);});
    auto refresh=[icons,this]{
        int i=0;
        for(const auto* id:{"calibrate","analyze","stack","rgbalign","process-container"}){
            if(const auto* t=findTool(id)){
                const auto icon=icons->render(*t);
                tabs->setTabIcon(i,icon);stages->item(i)->setIcon(icon);
            }
            ++i;
        }
    };
    connect(icons,&ToolIconRegistry::iconsChanged,tabs,refresh);refresh();
    stages->setCurrentRow(0);
    stackMethod=new QLabel;stackMethod->setObjectName("stackSamplingMode");stackMethod->setWordWrap(true);
    stackMethod->setTextFormat(Qt::PlainText);stack->addRow("叠加方式",stackMethod);
    connect(tabs,&QTabWidget::currentChanged,this,[this](int index){if(index==2)emit alignmentActivated();});
    describeProcess=worker(this);
    describeDelay.setSingleShot(true);describeDelay.setInterval(120);
    connect(&describeDelay,&QTimer::timeout,this,&StackScriptPanel::startStackDescription);
    connect(describeProcess,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if(error!=QProcess::FailedToStart)return;
        if(runningDescription!=requestedDescription){
            if(!describeDelay.isActive())startStackDescription();
            return;
        }
        stackMethod->setText("无法确认叠加方式");stackMethod->setToolTip(describeProcess->errorString());
        requestedDescription.clear();
    });
    connect(describeProcess,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        const auto reply=QJsonDocument::fromJson(describeProcess->readAllStandardOutput()).object();
        const auto error=QString::fromUtf8(describeProcess->readAllStandardError()).trimmed();
        if(runningDescription!=requestedDescription){
            if(!describeDelay.isActive())startStackDescription();
            return;
        }
        if(code!=0||status!=QProcess::NormalExit||!reply["color"].isDouble()||!reply["raw_bayer"].isBool()){
            stackMethod->setText("无法确认叠加方式");stackMethod->setToolTip(error);
            requestedDescription.clear();return;
        }
        const int color=reply["color"].toInt();
        const bool rawBayer=reply["raw_bayer"].toBool()&&sms::isBayerColor(color);
        if(rawBayer){
            const auto pattern=QStringList{"RGGB","GRBG","GBRG","BGGR"}.at(color-8);
            stackMethod->setText("Bayer Drizzle · "+pattern);
            stackMethod->setToolTip("直接重建原始 CFA 感光像素。");
        }else if(color==0){
            const bool untaggedAvi=reply["color_override"].toInt()==-1&&QFileInfo(runningDescription.value(1)).suffix().compare("avi",Qt::CaseInsensitive)==0;
            stackMethod->setText(untaggedAvi?"单通道 Drizzle · AVI 未标注 Bayer":"单通道 Drizzle");
            if(untaggedAvi)stackMethod->setToolTip("彩色相机的原始录像可在「素材与标定 → 像素排列」中选择拍摄时的 Bayer 排列。");
        }else if(sms::isMosaicColor(color)){
            stackMethod->setText("RGB Drizzle · 逐帧解码");
            stackMethod->setToolTip("当前排列或校正设置会先解码，再以三通道影像进入 Drizzle。");
        }else stackMethod->setText("RGB Drizzle");
        setBayerDrizzle(rawBayer);
    });
}
void StackScriptPanel::showQuality(){stages->setCurrentRow(1);}
void StackScriptPanel::selectFrame(int index){picture->setFrame(currentSource,index);}
void StackScriptPanel::clearReport(){
    review->clear();report.clear();selectFrame(0);
}
void StackScriptPanel::setQualitySource(const QString& path){
    if(currentSource==path)return;
    currentSource=path;clearReport();
}
void StackScriptPanel::setReport(const QString& path){
    if(path.isEmpty()){clearReport();return;}
    report=path;review->load(path);
}
void StackScriptPanel::describeStack(const QString& path,const ProcessStep& step){
    if(tabs->currentIndex()!=2)return;
    if(path.isEmpty()||step.tool->id=="stack"){
        requestedDescription.clear();describeDelay.stop();
        stackMethod->setText(path.isEmpty()?"请选择素材":"普通叠加 · 1×");
        stackMethod->setToolTip(path.isEmpty()?QString():QString("Bayer Drizzle 使用原始 Bayer 素材，输出倍率从 1.5× 起。"));
        setBayerDrizzle(false);
        return;
    }
    auto parameters=step.values;
    // Frame selection does not affect the sampling method and may need a job-only sidecar.
    parameters.remove("excluded");
    parameters.remove("cfa-rgb-align");
    parameters.remove("drizzle-recenter");
    auto arguments=argumentsFor(*step.tool,path,{},parameters);arguments[0]="describe-stack";
    if(arguments==requestedDescription)return;
    requestedDescription=std::move(arguments);
    stackMethod->setText("正在确认叠加方式…");stackMethod->setToolTip({});
    setBayerDrizzle(false);
    describeDelay.start();
}
void StackScriptPanel::setBayerDrizzle(bool active){
    if(active==bayerDrizzle)return;
    bayerDrizzle=active;emit bayerDrizzleChanged();
}
void StackScriptPanel::startStackDescription(){
    if(requestedDescription.isEmpty()||describeProcess->state()!=QProcess::NotRunning)return;
    runningDescription=requestedDescription;
    describeProcess->start(pp::workerPath(engineName(Engine::Stack)),runningDescription);
}
QFormLayout* StackScriptPanel::section(const QString& key) const{
    if(QStringList{"color","target","first","last","step","preview-range","dark","flat","defect-map"}.contains(key))return source;
    if(QStringList{"selection","quality","noise","ranking","percent","top","reference","reference-auto","reference-center",
                   "double-reference","blur-x","blur-y","pre-gain"}.contains(key))return quality;
    if(QStringList{"field-rotation","rotation-endpoints","reverse-field-rotation","sigma-clip","sigma-passes",
                   "row-noise","column-noise","background-percentile","background-adu","extra-percentages","also-count",
                   "sharpen","sharp-raw-blend","normalize","normalize-rgb","rgb-align","transparency-recovery"}.contains(key))return corrections;
    return stack;
}
