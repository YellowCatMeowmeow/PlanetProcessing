#include "stack_script_panel.h"
#include "core.h"
#include "native_paths.h"
#include "quality_review.h"
#include "workspace_support.h"
#include <QJsonDocument>
#include <QJsonObject>

StackScriptPanel::StackScriptPanel(QWidget* parent):QWidget(parent){
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* row=new QHBoxLayout;layout->addLayout(row);
    auto* presets=new QToolButton;presets->setText("载入预设");presets->setPopupMode(QToolButton::InstantPopup);
    auto* menu=new QMenu(presets);presets->setMenu(menu);
    auto* quick=new QPushButton("彩色预设");quick->setObjectName("quickColorStack");
    quick->setToolTip("用原始 Bayer／彩色录像直接叠加，无需拆 LRGB。按对齐点保留 20%，输出浮点 FITS。");
    row->addWidget(quick);row->addWidget(presets);row->addStretch();
    connect(quick,&QPushButton::clicked,this,[this]{
        loadPreset({{"target","planet"},{"selection","对齐点局部择优"},{"percent",20},{"ap-size",48},{"scale","1"},
                    {"stack-output","浮点 FITS（含可用 UTC）"},{"top",0},{"aps",QString()},{"ranking",QString()},
                    {"edge-aps","启用"},{"expand","关闭"},{"quality","gradient"},{"noise",4},{"preview-range","自动抽样"}});
    });
    analyze=new QPushButton("分析帧质量");analyze->setObjectName("scriptAnalyze");row->addWidget(analyze);
    analyze->setToolTip("分析当前素材，完成后在本工作台查看质量曲线和选帧");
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
    tabs=new QTabWidget;tabs->setObjectName("scriptStages");layout->addWidget(tabs);
    auto tab=[this](const QString& title){
        auto* page=new QWidget;auto* column=new QVBoxLayout(page);
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(page);tabs->addTab(scroll,title);return column;
    };
    auto addForm=[](QBoxLayout* column){
        auto* form=new QFormLayout;form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        column->addLayout(form);return form;
    };
    auto details=[addForm](QVBoxLayout* column,const QString& title,const QString& name){
        auto* toggle=new QToolButton;toggle->setText(title);toggle->setCheckable(true);
        toggle->setObjectName(name);
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);toggle->setArrowType(Qt::RightArrow);
        column->addWidget(toggle,0,Qt::AlignLeft);
        auto* body=new QWidget;auto* inner=new QVBoxLayout(body);inner->setContentsMargins(0,0,0,0);
        column->addWidget(body);body->hide();
        connect(toggle,&QToolButton::toggled,body,[=](bool expanded){
            body->setVisible(expanded);toggle->setArrowType(expanded?Qt::DownArrow:Qt::RightArrow);
        });
        return addForm(inner);
    };
    auto* sourcePage=tab("素材与标定");source=addForm(sourcePage);
    sourceDetails=details(sourcePage,"帧范围与校准","stackSourceOptions");sourcePage->addStretch();
    auto* selectionPage=tab("分析与选帧");quality=addForm(selectionPage);
    review=new QualityReview({},nullptr,true);selectionPage->addWidget(review);
    analysisDetails=details(selectionPage,"选帧设置","stackSelectionOptions");
    selectionPage->addStretch();
    auto* alignmentPage=tab("对齐与叠加");
    auto* previewActions=new QHBoxLayout;alignmentPage->addLayout(previewActions);
    reviewAlignment=new QPushButton("查看对齐点");reviewAlignment->setObjectName("stackReviewAlignment");
    reviewAlignment->setToolTip("在左侧参考图上查看软件用于跟踪的区域。可直接编辑点位。");
    tryStack=new QPushButton("试算叠加");tryStack->setObjectName("stackTryPreview");
    tryStack->setToolTip("用当前选帧和倍率设置试算，在左侧检查叠加效果。");
    previewActions->addWidget(reviewAlignment);previewActions->addWidget(tryStack);previewActions->addStretch();
    stack=addForm(alignmentPage);
    stackMethod=new QLabel;stackMethod->setObjectName("stackSamplingMode");stackMethod->setWordWrap(true);
    stackMethod->setTextFormat(Qt::PlainText);
    stack->addRow("叠加方式",stackMethod);
    alignmentDetails=details(alignmentPage,"对齐点设置","stackAlignmentOptions");
    corrections=details(alignmentPage,"高级校正与输出","stackCorrectionOptions");
    alignmentPage->addStretch();
    connect(tabs,&QTabWidget::currentChanged,this,[this](int index){
        emit frameSelectionChanged(isSelectingFrames());
        if(index==2)emit alignmentActivated();
    });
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
void StackScriptPanel::showFrameSelection(){tabs->setCurrentIndex(1);}
void StackScriptPanel::showAlignmentSettings(){tabs->setCurrentIndex(2);}
bool StackScriptPanel::isSelectingFrames() const{return tabs->currentIndex()==1;}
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
    if(key=="color"||key=="target")return source;
    if(QStringList{"first","last","step","dark","flat","defect-map"}.contains(key))return sourceDetails;
    if(key=="percent")return quality;
    if(QStringList{"selection","quality","noise","ranking","top","blur-x","blur-y","pre-gain"}.contains(key))return analysisDetails;
    if(key.startsWith("ap-")||key.startsWith("reference")||
       QStringList{"edge-aps","aps","double-reference"}.contains(key))return alignmentDetails;
    return key=="scale"||key=="stack-output"||key=="cfa-rgb-align"?stack:corrections;
}
