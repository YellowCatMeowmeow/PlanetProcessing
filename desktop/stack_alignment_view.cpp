#include "stack_alignment_view.h"
#include "core.h"
#include "image_view.h"
#include "preview_pixels.h"
#include "process_job.h"
#include <QtConcurrentRun>
#include <QtWidgets>

namespace {
QPoint apCenter(const QRect& box){return box.topLeft()+QPoint(box.width()/2,box.height()/2);}

struct Sample {
    ProcessStep step;
    int limit=240,sampled=0;
    QString description;
};

Sample sampleReference(ProcessStep step,const QString& source){
    Sample sample{step};
    const bool script=step.tool->id=="script-as4";
    const auto& p=step.values;
    const bool global=script&&p.value("selection","全局排名选帧")=="全局排名选帧";
    const bool reuse=global&&!p.value("ranking").toString().isEmpty();
    if(p.value("preview-range")=="完整帧范围"||reuse||(global&&p.value("top").toInt()>0)){
        sample.limit=0;
        sample.description=reuse?"按已有质量记录":"完整帧范围";
        return sample;
    }
    // Global selection must sample *before* ranking. For other inputs the
    // reference engine already limits the number of evaluated frames.
    const bool stride=script||std::any_of(step.tool->fields.cbegin(),step.tool->fields.cend(),
                                          [](const Field& f){return f.key=="step";});
    if(!stride)return sample;
    try{
        const sms::SerReader reader(source.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
        const qint64 from=p.value("first",0).toInt(),last=p.value("last",-1).toInt(),every=p.value("step",1).toInt();
        const auto to=last<0?qint64(reader.info.frames)-1:last;
        if(every>0&&from>=0&&to>=from&&to<reader.info.frames){
            const auto total=(to-from)/every+1;
            const auto multiple=(total+sample.limit-1)/sample.limit;
            if(multiple>1&&every*multiple<=100000){
                sample.step.values["step"]=every*multiple;
                sample.sampled=int((total+multiple-1)/multiple);
                sample.description=QString("抽样 %1 / %2 帧").arg(sample.sampled).arg(total);
            }
        }
    }catch(const std::exception&){/* Let the processing engine report source errors. */}
    return sample;
}

struct Reference {
    QImage raster;
    std::shared_ptr<const sms::Image> image;
    QString error;
};
}

// One task per source and reference recipe, shared only while editors use it.
// Parameter changes do not retain an unbounded cache of full-sensor images.
class StackReferenceJob final : public QObject {
    Q_OBJECT
public:
    explicit StackReferenceJob(QVariantMap key):settings(std::move(key)){}
    ~StackReferenceJob() override{
        if(runner.busy()){
            runner.finished=[](int,int,bool){};
            runner.cancel();
        }
    }
    static std::shared_ptr<StackReferenceJob> acquire(const QVariantMap& settings){
        static QList<std::weak_ptr<StackReferenceJob>> active;
        active.removeIf([](const auto& p){return p.expired();});
        for(const auto& p:active)if(auto job=p.lock();job&&job->settings==settings&&job->result.error.isEmpty())return job;
        auto job=std::make_shared<StackReferenceJob>(settings);
        active.push_back(job);
        return job;
    }
    void start(const QString& source,const ProcessStep& step,ProgressPanel* panel){
        if(started)return;
        started=true;
        if(!directory->isValid()){fail("无法创建参考图临时目录");return;}
        runner.setProgressPanel(panel);
        runner.progress=[this](const QString& text){status=text;emit changed();};
        runner.publish=[this](const JobTarget&,const Tool& tool,const QString& output,const QByteArray& reply,bool){
            file=productPaths(tool,output,reply).value(0);
            const auto meta=QJsonDocument::fromJson(reply).object();
            if(sample.description.isEmpty())sample.description=QString("估质 %1 帧").arg(meta["evaluated_frames"].toInt());
            sample.description+=QString(" · %1 帧合成参考图").arg(meta["reference_frames"].toInt());
            if(meta["initial_reference_only"].toBool())sample.description+="（初次）";
        };
        runner.finished=[this](int,int failures,bool stopped){
            if(failures||stopped||file.isEmpty()){
                fail(stopped?"已停止生成参考图":failures?status:"处理引擎没有生成参考图");return;
            }
            connect(&decode,&QFutureWatcherBase::finished,this,[this]{result=decode.future().takeResult();emit changed();});
            decode.setFuture(QtConcurrent::run([path=file,lease=directory]{
                Reference r;
                try{
                    auto image=sms::readImage(path.toStdWString());
                    const auto size=sms::RasterSize{image.w,image.h}.fit({2400,1800});
                    r.raster=previewPixels(image,{size.w,size.h});
                    r.image=std::make_shared<sms::Image>(sms::gray(std::move(image)));
                }catch(const std::exception& e){r.error=QString::fromUtf8(e.what());}
                return r;
            }));
        };
        connect(&probe,&QFutureWatcherBase::finished,this,[this,source]{
            sample=probe.result();
            runner.start({{source,{}}},{sample.step},true,directory->path(),sample.limit,true);
        });
        probe.setFuture(QtConcurrent::run(sampleReference,step,source));
    }
    const QVariantMap settings;
    QString status="正在准备参考图…",file;
    Sample sample{};
    Reference result;
signals:
    void changed();
private:
    bool started=false;
    void fail(const QString& text){result.error=text.isEmpty()?"生成参考图失败":text;emit changed();}
    std::shared_ptr<QTemporaryDir> directory=std::make_shared<QTemporaryDir>();
    QFutureWatcher<Sample> probe;
    QFutureWatcher<Reference> decode;
    ContainerRun runner{nullptr};
};

StackAlignmentView::StackAlignmentView(QWidget* parent,QWidget* previewHost):QWidget(parent),host(previewHost){
    setObjectName(host?"detachedAlignmentView":"stackAlignmentView");
    setMinimumSize(300,285);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(5);
    auto* header=new QHBoxLayout;layout->addLayout(header);
    count=new QLabel("AP 对齐点");count->setObjectName(host?"automaticApCount":"stackApCount");
    count->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);header->addWidget(count,1);
    background=new QPushButton; background->setObjectName(host?"apFilterSky":"stackApFilterSky");
    background->hide();header->addWidget(background);
    connect(background,&QPushButton::clicked,this,[this]{
        const auto apply=setCenterThreshold;
        if(!apply||!reference||!property("loaded").toBool()||!dragged.isEmpty()||
           !parameters.value("aps").toString().isEmpty())return;
        const auto threshold=background->property("threshold").toDouble();
        if(threshold>0)apply(threshold);
    });
    reset=new QPushButton("恢复自动打点");reset->setObjectName(host?"resetAutomaticAp":"stackApReset");
    reset->setEnabled(false);header->addWidget(reset);
    retry=new QPushButton("重试");retry->hide();header->addWidget(retry);
    pages=new QStackedWidget;layout->addWidget(pages,1);
    message=new QLabel("请选择录像或图像序列");message->setAlignment(Qt::AlignCenter);
    message->setTextFormat(Qt::PlainText);message->setWordWrap(true);message->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    pages->addWidget(message);
    view=new ImageView;view->setObjectName("stackApPicture");pages->addWidget(view);setFocusProxy(view);
    progress=new ProgressPanel(this);layout->addWidget(progress);
    if(!host)for(auto* c:progress->findChildren<QWidget*>())if(!c->objectName().isEmpty())
        c->setObjectName("stackAp_"+c->objectName());
    sampling=new QLabel;sampling->setWordWrap(true);sampling->setTextFormat(Qt::PlainText);layout->addWidget(sampling);
    sampling->setToolTip("仅参考图预览使用抽样。正式叠加按设置的帧范围与选帧方式运行。");
    const QString prefix=host?"ap":"stackAp";
    auto* controls=new QHBoxLayout;controls->setSpacing(5);layout->addLayout(controls);
    auto button=[&](QHBoxLayout* row,const QString& text,const QString& key,const QString& help){
        auto* b=new QToolButton;b->setText(text);b->setObjectName(prefix+key);
        b->setToolTip(help);b->setAccessibleName(help);row->addWidget(b);return b;
    };
    outlines=new QCheckBox("AP 方框");outlines->setObjectName(host?"automaticApOutlines":"stackApOutlines");
    outlines->setChecked(true);
    outlines->setToolTip("按每个 AP 实际尺寸绘制方框。取消勾选仅保留中心标记。");
    gaps=new QCheckBox("盲区");gaps->setObjectName(host?"apGaps":"stackApGaps");
    gaps->setToolTip("用红色标出所有对齐框都没有覆盖的部分，包含背景。");
    for(auto* c:{outlines,gaps})controls->addWidget(c);
    original=button(controls,"按住看原图","Original","暂时隐藏所有标记（空格）");
    connect(original,&QToolButton::pressed,view,[this]{view->setOverlayHidden(true);});
    connect(original,&QToolButton::released,view,[this]{view->setOverlayHidden(false);});
    controls->addStretch();
    undo=button(controls,"撤销","Undo","撤销上一步布点操作（Ctrl+Z）");
    redo=button(controls,"重做","Redo","重做布点操作（Ctrl+Y）");
    undo->setEnabled(false);redo->setEnabled(false);
    connect(undo,&QToolButton::clicked,this,[this]{if(history)history->undo();});
    connect(redo,&QToolButton::clicked,this,[this]{if(history)history->redo();});
    auto* tools=new QHBoxLayout;tools->setSpacing(4);layout->addLayout(tools);
    mode=new QComboBox;mode->setObjectName(prefix+"Mode");
    mode->addItems({"单点编辑","框选加密","框选删除","平移画面"});
    mode->setToolTip("Shift 拖框加密，Ctrl 拖框删除。按住鼠标中键可随时平移。");
    tools->addWidget(mode);tools->addStretch();
    connect(mode,&QComboBox::currentIndexChanged,this,[this]{cancelEdit();refreshHint();});
    auto* out=button(tools,"−","ZoomOut","缩小（−）");
    zoomLabel=new QLabel;zoomLabel->setAlignment(Qt::AlignCenter);zoomLabel->setObjectName(prefix+"Zoom");
    zoomLabel->setMinimumWidth(fontMetrics().horizontalAdvance("6400%"));tools->addWidget(zoomLabel);
    auto* in=button(tools,"+","ZoomIn","放大（+），滚轮以鼠标为中心缩放");
    auto* actual=button(tools,"1:1","Actual","按原始像素显示（1）");
    auto* fit=button(tools,"适应","Fit","完整显示参考图（0）");
    connect(out,&QToolButton::clicked,view,[this]{view->zoomBy(.8,view->rect().center());});
    connect(in,&QToolButton::clicked,view,[this]{view->zoomBy(1.25,view->rect().center());});
    connect(actual,&QToolButton::clicked,view,&ImageView::actualSize);
    connect(fit,&QToolButton::clicked,view,&ImageView::fit);
    hint=new QLabel;hint->setTextFormat(Qt::PlainText);hint->setWordWrap(true);
    hint->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    hint->setToolTip("黄色实框为当前 AP，虚框为待添加范围。坐标从 0 开始。Esc 取消拖动。");
    layout->addWidget(hint);
    view->viewChanged=[this]{
        zoomLabel->setText(reference?QString::number(qRound(100*view->zoom()))+"%":QString());
        clearPointer();
    };
    view->installEventFilter(this);
    bindEditing();
    connect(outlines,&QCheckBox::toggled,this,[this]{clearPointer();showMarkers();});
    connect(gaps,&QCheckBox::toggled,this,[this]{showMarkers();});
    connect(reset,&QPushButton::clicked,this,[this]{
        if(!saveAlignment)return;
        const auto error=saveAlignment(nullptr);
        if(!error.isEmpty())hint->setText(error);
    });
    connect(retry,&QPushButton::clicked,this,[this]{releaseReference();prepareReference();});
    debounce.setSingleShot(true);debounce.setInterval(320);
    connect(&debounce,&QTimer::timeout,this,&StackAlignmentView::prepareReference);
    refresh.setSingleShot(true);refresh.setInterval(40);
    connect(&refresh,&QTimer::timeout,this,&StackAlignmentView::scanPoints);
    connect(&scanner,&QFutureWatcherBase::finished,this,[this]{
        busy=false;
        auto future=scanner.future();
        auto result=future.takeResult();
        if(reference==result.reference&&parameters==result.parameters){
            if(!dragged.isEmpty())pending=true;
            else{
                boxes=std::move(result.boxes);uncovered=std::move(result.uncovered);
                setMetric("apCoverage",result.coverage);
                setMetric("loaded",true);
                if(setCenterThreshold&&result.error.isEmpty()&&result.suggestedCount>0){
                    background->setText(QString("滤除背景点 %1 → %2").arg(boxes.size()).arg(result.suggestedCount));
                    background->setToolTip(QString("按参考图边缘噪声估计，将 AP 中心最低亮度改为 %1。点击后生效，可在参数栏微调以保留暗环或卫星。")
                        .arg(result.suggestedThreshold,0,'f',3));
                    background->setProperty("threshold",result.suggestedThreshold);
                    background->setProperty("kept",result.suggestedCount);
                    background->show();
                }else background->hide();
                showMarkers();
                if(!result.error.isEmpty())hint->setText("无法载入 AP · "+result.error);
            }
        }
        scanPoints();
    });
}

StackAlignmentView::~StackAlignmentView(){
    if(job)disconnect(job.get(),nullptr,this,nullptr);
    view->removeEventFilter(this);
    view->viewChanged={};
}

void StackAlignmentView::setHistory(QUndoStack* stack){
    if(history==stack)return;
    if(history)disconnect(history,nullptr,this,nullptr);
    history=stack;
    undo->setEnabled(stack&&stack->canUndo());redo->setEnabled(stack&&stack->canRedo());
    if(stack){
        connect(stack,&QUndoStack::canUndoChanged,this,[this](bool on){undo->setEnabled(on);});
        connect(stack,&QUndoStack::canRedoChanged,this,[this](bool on){redo->setEnabled(on);});
        connect(stack,&QObject::destroyed,this,[this]{undo->setEnabled(false);redo->setEnabled(false);});
    }
}

bool StackAlignmentView::eventFilter(QObject* watched,QEvent* event){
    if(watched!=view)return false;
    if(event->type()==QEvent::FocusOut)view->setOverlayHidden(false);
    if(event->type()==QEvent::KeyPress||event->type()==QEvent::KeyRelease||event->type()==QEvent::ShortcutOverride){
        auto* key=static_cast<QKeyEvent*>(event);
        const bool space=key->key()==Qt::Key_Space&&key->modifiers()==Qt::NoModifier;
        const bool back=key->matches(QKeySequence::Undo);
        const bool forward=key->matches(QKeySequence::Redo)||key->keyCombination().toCombined()==(Qt::CTRL|Qt::SHIFT|Qt::Key_Z);
        const bool escape=key->key()==Qt::Key_Escape;
        if(!space&&!back&&!forward&&!escape)return false;
        event->accept();
        if(event->type()==QEvent::ShortcutOverride)return true;
        if(space){
            if(!key->isAutoRepeat())view->setOverlayHidden(event->type()==QEvent::KeyPress);
        }else if(event->type()==QEvent::KeyPress){
            cancelEdit();
            if(back&&history)history->undo();
            if(forward&&history)history->redo();
        }
        return true;
    }
    return false;
}

void StackAlignmentView::cancelEdit(){
    if(!dragged.isEmpty()){
        boxes=beforeDrag;beforeDrag.clear();dragged.clear();showMarkers();
    }
    selectingArea=false;
    view->cancelPointerAction();
    if(pending&&isVisible())scheduleScan();
}

void StackAlignmentView::refreshHint(){
    if(!reference)return;
    switch(mode->currentIndex()){
    case 1:hint->setText("拖框加密，Esc 取消。");break;
    case 2:hint->setText("拖框删除范围内的 AP 中心，Esc 取消。");break;
    case 3:hint->setText("拖动画面平移，滚轮缩放。");break;
    default:
        if(boxes.isEmpty())hint->setText("无 AP。左击加点或调整自动打点参数。");
        else hint->setText(parameters.value("aps").toString().isEmpty()?
            "左击加点，右击删点，拖动中心移动。":"手工布点 · 恢复自动后可按阈值更新。");
    }
}

void StackAlignmentView::clearPointer(){
    view->setLandmarkFocus({});
    if(property("hoverAp").isValid()){
        setProperty("hoverAp",{});refreshHint();
    }
}

void StackAlignmentView::updatePointer(QPoint position){
    if(!reference||!property("loaded").toBool()||mode->currentIndex()!=0)return;
    const auto hit=pointAt(position);
    const int side=parameters.value("ap-size",48).toInt();
    const QRect box=hit>=0?boxes[hit]:QRect(position-QPoint(side/2,side/2),QSize(side,side));
    const auto center=apCenter(box);
    setProperty("hoverAp",box);
    view->setCursor(hit>=0?Qt::SizeAllCursor:Qt::CrossCursor);
    view->setLandmarkFocus(outlines->isChecked()?box:QRect{},hit<0);
    hint->setText(QString("%1  (%2, %3)  ·  %4 × %4 px").arg(hit<0?QString("新增"):QString("AP %1").arg(hit+1))
                  .arg(center.x()).arg(center.y()).arg(box.width()));
}

void StackAlignmentView::setMetric(const char* key,const QVariant& value){
    setProperty(key,value);
    if(host)host->setProperty(key,value);
}

void StackAlignmentView::showMessage(const QString& text){
    message->setText(text);message->setToolTip(text);pages->setCurrentWidget(message);
}

void StackAlignmentView::releaseReference(){
    debounce.stop();refresh.stop();pending=false;
    if(job)disconnect(job.get(),nullptr,this,nullptr);
    job.reset();reference.reset();progress->reset();
    boxes.clear();beforeDrag.clear();dragged.clear();uncovered={};
    cancelEdit();view->setOverlayHidden(false);
    view->setUncoveredRegion({});view->setLandmarks({});
    view->setFrame({},{});
    setMetric("loaded",false);
    for(const auto* key:{"apCount","apCoverage","apReference","sampledFrames","samplingDescription","rasterSize"})
        setMetric(key,{});
    hint->clear();sampling->clear();retry->hide();background->hide();
    count->setText("AP 对齐点");showMessage("正在准备参考图…");
}

void StackAlignmentView::clear(){
    releaseReference();settings.clear();parameters.clear();path.clear();recipe={};
    saveAlignment={};reset->setEnabled(false);setHistory(nullptr);mode->setCurrentIndex(0);
    if(host)view->setObjectName("stackApPicture");
}

void StackAlignmentView::setRequest(const QString& source,ProcessStep step,bool available){
    if(host)view->setObjectName("previewPicture");
    QVariantMap ap;
    for(const auto* key:{"ap-size","ap-brightness","ap-contrast","ap-center-brightness","edge-aps","aps"})
        if(step.values.contains(key))ap.insert(key,step.values.take(key));
    ap["target"]=step.values.value("target","planet");
    // Only inputs to the initial reference matter. Post-processing must not
    // turn a later filter into the reference-preview stage of a container.
    for(const auto* key:{"post-steps","stack-output","drizzle-kernel","pixfrac","drizzle-sigma","drizzle-quality-weights",
                         "drizzle-flux-normalize","rgb-align","sharpen","sharp-raw-blend","extra-percentages",
                         "also-count","percent-2","percent-3","percent-4"})step.values.remove(key);
    const bool global=step.tool->id=="script-as4"&&step.values.value("selection","全局排名选帧")=="全局排名选帧";
    if(!global)for(const auto* key:{"percent","top","ranking"})step.values.remove(key);
    auto key=step.values;
    const QFileInfo file(source);
    key["source"]=source;key["size"]=file.size();key["modified"]=file.lastModified();
    key["tool"]=step.tool->id;key["available"]=available;
    const bool regenerate=key!=settings;
    const bool rescan=parameters!=ap;
    parameters=std::move(ap);
    reset->setEnabled(!parameters.value("aps").toString().isEmpty());
    if(regenerate){
        releaseReference();settings=std::move(key);path=source;recipe=std::move(step);
        if(!available){showMessage("清空已有会话后可编辑 AP");return;}
        if(!accepts(*recipe.tool,path)){showMessage("请选择录像或图像序列");return;}
        if(isVisible())debounce.start();
    }else if(rescan){
        background->hide();
        if(!saving){cancelEdit();setMetric("loaded",false);}
        scheduleScan();
    }
}

void StackAlignmentView::showEvent(QShowEvent* e){
    QWidget::showEvent(e);
    if(!job&&!path.isEmpty()&&settings.value("available").toBool()&&accepts(*recipe.tool,path))debounce.start();
    if(pending)scheduleScan();
}

void StackAlignmentView::hideEvent(QHideEvent* e){
    debounce.stop();refresh.stop();
    cancelEdit();view->setOverlayHidden(false);
    if(job&&!reference)releaseReference();
    QWidget::hideEvent(e);
}

void StackAlignmentView::prepareReference(){
    if(!isVisible()||path.isEmpty())return;
    retry->hide();
    job=StackReferenceJob::acquire(settings);
    connect(job.get(),&StackReferenceJob::changed,this,&StackAlignmentView::presentReference);
    job->start(path,recipe,progress);
    presentReference();
}

void StackAlignmentView::presentReference(){
    if(!job)return;
    const auto& result=job->result;
    if(!result.error.isEmpty()){
        showMessage(result.error);progress->reset();retry->show();count->setText("参考图生成失败");return;
    }
    if(!result.image){showMessage(job->status);return;}
    reference=result.image;
    progress->reset();
    const QSize size(reference->w,reference->h);
    setMetric("rasterSize",size);setMetric("apReference",job->file);
    setMetric("sampledFrames",job->sample.sampled);setMetric("samplingDescription",job->sample.description);
    sampling->setText(job->sample.description);
    view->setFrame(result.raster,size);pages->setCurrentWidget(view);
    scheduleScan();
}

void StackAlignmentView::scheduleScan(){
    if(!reference)return;
    pending=true;
    if(isVisible()&&!refresh.isActive())refresh.start();
}

void StackAlignmentView::scanPoints(){
    if(!isVisible()||busy||!pending||refresh.isActive()||!reference||!dragged.isEmpty())return;
    busy=true;pending=false;
    scanner.setFuture(QtConcurrent::run([image=reference,params=parameters]{
        Scan result;result.reference=image;result.parameters=params;
        try{
            sms::Options options;
            options.apSize=params.value("ap-size",48).toInt();
            options.apMinBrightness=params.value("ap-brightness",.04).toFloat();
            options.apMinContrast=params.value("ap-contrast",.002).toFloat();
            options.apMinCenterBrightness=params.value("ap-center-brightness",.04).toFloat();
            options.apCloseToEdge=params.value("edge-aps")=="启用";
            const auto pointsFile=params.value("aps").toString();
            if(!pointsFile.isEmpty()){
                options.manualAPMode=true;
                options.manualAPs=sms::readAPs(pointsFile.toStdWString());
            }
            options.target=params.value("target")=="surface"?sms::Options::Target::Surface:sms::Options::Target::Planet;
            sms::APBackgroundHint suggestion;
            const auto points=sms::makeAPs(*image,options,&suggestion);
            result.suggestedThreshold=suggestion.centerThreshold;
            result.suggestedCount=suggestion.kept;
            const QRect bounds(0,0,image->w,image->h);
            result.boxes.reserve(qsizetype(points.size()));
            QRegion footprint;
            for(const auto& p:points){
                const QRect box(p.x-p.size/2,p.y-p.size/2,p.size,p.size);
                result.boxes.push_back(box);footprint+=box.intersected(bounds);
            }
            result.uncovered=QRegion(bounds).subtracted(footprint);
            qint64 area=0;
            for(const auto& box:footprint)area+=qint64(box.width())*box.height();
            result.coverage=double(area)/(qint64(image->w)*image->h);
        }catch(const std::exception& error){result.error=QString::fromUtf8(error.what());}
        return result;
    }));
}

void StackAlignmentView::showMarkers(bool dragging){
    if(!reference||!property("loaded").toBool())return;
    const bool manual=!parameters.value("aps").toString().isEmpty();
    const auto label=QString(manual?"自定义 AP %1 个":"自动 AP %1 个").arg(boxes.size());
    count->setText(label+QString(" · 覆盖 %1%").arg(property("apCoverage").toDouble()*100,0,'f',1));
    count->setToolTip(label+"。覆盖率按对齐框并集占全画幅的比例计算。");
    refreshHint();
    setMetric("apCount",int(boxes.size()));
    view->setUncoveredRegion(gaps->isChecked()&&!dragging?uncovered:QRegion());
    if(outlines->isChecked())view->setLandmarks(boxes,true);
    else{
        QVector<QRect> centers;centers.reserve(boxes.size());
        for(const auto& box:boxes)centers.push_back({apCenter(box),QSize(1,1)});
        view->setLandmarks(std::move(centers),true);
    }
}
int StackAlignmentView::pointAt(QPoint position) const{
    const auto width=view->imageRect().width();
    if(width<=0)return -1;
    double distance=6.*property("rasterSize").toSize().width()/width;
    int closest=-1;
    for(int i=0;i<boxes.size();++i){
        const auto delta=apCenter(boxes[i])-position;
        const double length=std::hypot(delta.x(),delta.y());
        if(length<distance){closest=i;distance=length;}
    }
    return closest;
}
void StackAlignmentView::saveEdit(const QVector<QRect>& before){
    if(boxes==before){showMarkers();return;}
    const auto save=saveAlignment;
    const QScopedValueRollback<bool> editing(saving,true);
    const auto problem=save?save(&boxes):QString("处理窗口已关闭");
    if(!problem.isEmpty())boxes=before;
    showMarkers();
    if(!problem.isEmpty())hint->setText("无法保存 AP · "+problem);
}
void StackAlignmentView::bindEditing(){
    view->pointerMoved=[this](QPoint point){updatePointer(point);};
    view->pointerLeft=[this]{clearPointer();};
    view->panOnly=[this]{return mode->currentIndex()==3||original->isDown();};
    view->startRegion=[this](Qt::KeyboardModifiers mods){
        if(!property("loaded").toBool()||!saveAlignment)return false;
        clearPointer();
        const int action=mode->currentIndex();
        deleteArea=mods.testFlag(Qt::ControlModifier)||(!mods.testFlag(Qt::ShiftModifier)&&action==2);
        selectingArea=deleteArea||mods.testFlag(Qt::ShiftModifier)||action==1;
        return selectingArea;
    };
    view->regionSelected=[this](QRect area){
        view->setInspectionRegion({});
        if(!selectingArea||!reference||!property("loaded").toBool()||!saveAlignment)return;
        selectingArea=false;
        if(!deleteArea){densify(area);return;}
        const auto before=boxes;
        boxes.removeIf([area](const QRect& box){return area.contains(apCenter(box));});
        saveEdit(before);
    };
    view->pointPicked=[this](QPoint position,Qt::MouseButton button){
        if(!property("loaded").toBool()||!saveAlignment||mode->currentIndex()!=0||!dragged.isEmpty())return;
        clearPointer();
        const int hit=pointAt(position);
        const auto before=boxes;
        if(button==Qt::RightButton){
            if(hit<0)return;
            const auto center=apCenter(boxes[hit]);
            boxes.removeIf([center](const QRect& box){return apCenter(box)==center;});
        }else{
            if(hit>=0)return;
            const int side=parameters.value("ap-size",48).toInt(),half=side/2;
            const auto size=property("rasterSize").toSize();
            if(parameters.value("edge-aps")!="启用"&&
               (position.x()<half||position.y()<half||position.x()+half>=size.width()||position.y()+half>=size.height())){
                hint->setText("对齐框超出画面边缘。可缩小尺寸或启用边缘对齐点。");return;
            }
            boxes.push_back({position-QPoint(half,half),QSize(side,side)});
        }
        saveEdit(before);
    };
    view->beginPointDrag=[this](QPoint position){
        if(!property("loaded").toBool()||!saveAlignment)return false;
        const int hit=pointAt(position);
        if(hit<0)return false;
        dragStart=position;beforeDrag=boxes;dragged.clear();
        const auto center=apCenter(boxes[hit]);
        for(int i=0;i<boxes.size();++i)if(apCenter(boxes[i])==center)dragged<<i;
        return true;
    };
    view->movePointDrag=[this](QPoint position,bool finished){
        if(dragged.isEmpty())return;
        const auto center=apCenter(beforeDrag[dragged.front()]);
        auto destination=center+position-dragStart;
        int margin=0;
        if(parameters.value("edge-aps")!="启用")
            for(int i:dragged)margin=qMax(margin,beforeDrag[i].width()/2);
        const auto size=property("rasterSize").toSize();
        if(size.width()>2*margin&&size.height()>2*margin){
            destination.setX(std::clamp(destination.x(),margin,size.width()-1-margin));
            destination.setY(std::clamp(destination.y(),margin,size.height()-1-margin));
            if(destination==center||std::none_of(beforeDrag.cbegin(),beforeDrag.cend(),
                                                [destination](const QRect& box){return apCenter(box)==destination;})){
                for(int i:dragged)boxes[i]=beforeDrag[i].translated(destination-center);
            }
        }
        if(!finished){
            showMarkers(true);
            const auto box=boxes[dragged.front()];
            view->setLandmarkFocus(outlines->isChecked()?box:QRect{});
            const auto point=apCenter(box);
            hint->setText(QString("移动到 (%1, %2) · Esc 取消").arg(point.x()).arg(point.y()));
            return;
        }
        clearPointer();
        dragged.clear();
        saveEdit(beforeDrag);
        beforeDrag.clear();
        scanPoints();
    };
}
void StackAlignmentView::densify(QRect r){
    if(!reference||!saveAlignment||!property("loaded").toBool())return;
    int side=parameters.value("ap-size",48).toInt(),half=side/2;
    if(side<2)return;
    auto area=r.intersected(QRect(0,0,reference->w,reference->h));
    if(parameters.value("edge-aps")!="启用")
        area=area.intersected(QRect(half,half,reference->w-2*half,reference->h-2*half));
    if(area.isEmpty())return;
    auto before=boxes;
    const auto step=qMax(1,side/3);
    QSet<QPair<int,int>> occupied;
    for(auto box:before)occupied.insert(qMakePair((box.x()+box.width()/2)/step,(box.y()+box.height()/2)/step));
    for(int y=area.top();y<=area.bottom();y+=step)for(int x=area.left();x<=area.right();x+=step){
        if(occupied.contains(qMakePair(x/step,y/step)))continue;
        boxes.push_back(QRect(x-half,y-half,side,side));
    }
    saveEdit(before);
}

#include "stack_alignment_view.moc"
