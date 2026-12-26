#include "native_paths.h"
#include <QSignalSpy>
#include "appearance.h"
#include "appearance_checks.h"
#include "display_font.h"
#include "image_view.h"
#include "process_drag.h"
#include "process_job.h"
#include "workspace.h"
#include "workspace_state.h"
#include "workspace_support.h"
#include "catalog_consolidation.h"
#include "gradient_map_control.h"
#include "script_workflow.h"
#include "processing_queue.h"
#include "asset_input.h"
#include "core.h"
#include "segment_plan.h"
#include "job_progress.h"
#include <QtWidgets>
#include <QtTest/QTest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QTimeZone>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <source_location>
#include <thread>

static void require(bool value,const char* message) {
    if(!value)throw std::runtime_error(message);
}
class FileDialogInput final : public QObject {
public:
    explicit FileDialogInput(QString path):FileDialogInput([path=std::move(path)](QFileDialog& dialog){
        dialog.selectFile(path);QMetaObject::invokeMethod(&dialog,"accept");
    }){}
    explicit FileDialogInput(std::function<void(QFileDialog&)> input):input(std::move(input)){qApp->installEventFilter(this);}
    ~FileDialogInput() override{qApp->removeEventFilter(this);}
protected:
    bool eventFilter(QObject* target,QEvent* event) override{
        if(event->type()==QEvent::Show){
            if(auto* dialog=qobject_cast<QFileDialog*>(target)){
                qApp->removeEventFilter(this);
                QTimer::singleShot(0,dialog,[dialog,input=input]{input(*dialog);});
            }
        }
        return false;
    }
private:
    std::function<void(QFileDialog&)> input;
};

static void until(const std::function<bool()>& condition,const std::source_location location=std::source_location::current(),int timeoutMs=15000) {
    QElapsedTimer timer;timer.start();
    while(!condition() && timer.elapsed()<timeoutMs){
        QApplication::processEvents(QEventLoop::AllEvents,30);
        QThread::msleep(5);
    }
    if(!condition()){
        QStringList messages;
        for(auto* widget:QApplication::allWidgets())if(auto* label=qobject_cast<QLabel*>(widget);label&&label->isVisible())messages<<label->text();
        throw std::runtime_error(QString("Desktop wait at line %1 timed out. %2").arg(location.line()).arg(messages.join(" | ")).toStdString());
    }
}

static QMdiSubWindow* asset(Workspace& host,const QString& path) {
    auto* desk=host.findChild<QMdiArea*>();
    for(auto* w:desk->subWindowList())if(w->property("asset").toString()==path)return w;
    return nullptr;
}

static void clickTitleBar(QMdiSubWindow* window,QStyle::SubControl control,bool doubleClick=false) {
    QStyleOptionTitleBar title;
    title.initFrom(window);
    title.titleBarFlags=window->windowFlags();
    title.titleBarState=window->windowState();
    title.subControls=QStyle::SC_All;
    title.rect=QRect(0,0,window->width(),window->contentsMargins().top());
    const auto target=window->style()->subControlRect(QStyle::CC_TitleBar,&title,control,window);
    require(target.isValid(),"subwindow title-bar control is missing");
    const QPoint pos=target.center();
    QMouseEvent hover(QEvent::MouseMove,pos,window->mapToGlobal(pos),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(window,&hover);
    auto send=[&](QEvent::Type type,Qt::MouseButtons buttons) {
        QMouseEvent event(type,pos,window->mapToGlobal(pos),Qt::LeftButton,buttons,Qt::NoModifier);
        QApplication::sendEvent(window,&event);
    };
    send(doubleClick?QEvent::MouseButtonDblClick:QEvent::MouseButtonPress,Qt::LeftButton);
    send(QEvent::MouseButtonRelease,Qt::NoButton);
    QApplication::processEvents();
}

static void checkInPlaceCollapse(QMdiSubWindow* window) {
    const auto before=window->geometry();
    clickTitleBar(window,QStyle::SC_TitleBarShadeButton);
    require(window->isShaded() && window->pos()==before.topLeft() && window->height()<before.height() &&
        !window->widget()->isVisible(),"subwindow did not fold in its original position");
    clickTitleBar(window,QStyle::SC_TitleBarLabel,true);
    // A recording can have a larger minimum width once its controls are laid out.
    if (window->isShaded() || window->pos()!=before.topLeft() || window->width()<before.width() ||
        window->height()<before.height() || !window->widget()->isVisible()) {
        const auto actual=window->geometry();
        throw std::runtime_error(QString("Double-click restore: folded %1, body %2, expected %3/%4 %5x%6, actual %7/%8 %9x%10")
            .arg(window->isShaded()).arg(window->widget()->isVisible()).arg(before.x()).arg(before.y()).arg(before.width()).arg(before.height())
            .arg(actual.x()).arg(actual.y()).arg(actual.width()).arg(actual.height()).toStdString());
    }
}

static bool dropAt(const QMimeData* request,QWidget* picture) {
    QPoint position=picture->rect().center();
    QDragEnterEvent enter(position,Qt::CopyAction,request,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(picture,&enter);
    if(!enter.isAccepted())return false;
    QDragMoveEvent move(position,Qt::CopyAction,request,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(picture,&move);
    if(!move.isAccepted())return false;
    QDropEvent release(position,Qt::CopyAction,request,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(picture,&release);
    return release.isAccepted();
}
static bool drop(const QMimeData* request,QMdiSubWindow* window){
    return dropAt(request,window->findChild<QWidget*>("picture"));
}

static std::unique_ptr<QMimeData> mediaRows(QListWidget* list,std::initializer_list<int> rows){
    QModelIndexList indexes;
    for(int row:rows)indexes<<list->model()->index(row,0);
    return std::unique_ptr<QMimeData>(list->model()->mimeData(indexes));
}

static void checkContainerHandoff(Workspace& host,const QString& a,const QString& b,const QString& manifest){
    QVariantList entries;
    for(const auto& path:QStringList{b,manifest,a,a+".missing.png"})entries<<QVariantMap{{"path",path}};
    auto* source=host.openTool(*findTool("image-container"),{{"results",entries},{"showResults",true}});
    auto* results=source->findChild<QListWidget*>("containerResults");
    auto* inputs=source->findChild<QListWidget*>("containerList");
    auto* tabs=source->findChild<QTabWidget*>("imageContainerTabs");
    require(results->count()==4&&inputs->count()==0&&tabs->currentIndex()==1,"result fixture");
    auto pair=mediaRows(results,{2,0});
    require(pair&&pair->hasFormat(assetDragMime)&&pair->urls()==QList<QUrl>{QUrl::fromLocalFile(b),QUrl::fromLocalFile(a)},
            "multi-selection drag did not preserve visible order");
    tabs->setCurrentIndex(0);
    require(!dropAt(pair.get(),inputs->viewport())&&!inputs->count(),"results returned to their own input list");
    tabs->setCurrentIndex(1);
    auto* receiver=host.openTool(*findTool("image-container"))->findChild<QListWidget*>("containerList");
    require(dropAt(pair.get(),receiver->viewport())&&dropAt(pair.get(),receiver->viewport())&&receiver->count()==2&&
            receiver->item(0)->data(Qt::UserRole)==b&&receiver->item(1)->data(Qt::UserRole)==a,"container handoff or deduplication");
    require(dropAt(mediaRows(results,{1}).get(),receiver->viewport())&&receiver->count()==3&&
            receiver->item(2)->data(Qt::UserRole)==manifest,"workbench sequence expanded during handoff");
    require(!dropAt(mediaRows(results,{3}).get(),receiver->viewport())&&receiver->count()==3,"missing result accepted");
    auto* input=host.openTool(*findTool("stretch"))->findChild<AssetInput*>("input");
    auto one=mediaRows(results,{2});
    QDragEnterEvent move(input->rect().center(),Qt::MoveAction,one.get(),Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(input,&move);
    require(!move.isAccepted()&&!dropAt(pair.get(),input)&&dropAt(one.get(),input)&&input->path()==a&&input->hasHeldPath(),
            "single-file input must only accept a reference to one result");
    auto* sequence=results->findChild<QAction*>("openSelectedSequence");
    require(sequence,"selected sequence action missing");
    results->item(2)->setSelected(true);results->item(0)->setSelected(true);sequence->trigger();
    QFile exported(host.selectedAsset());
    require(exported.open(QIODevice::ReadOnly)&&exported.readAll()==b.toUtf8()+'\n'+a.toUtf8()+'\n',"selected sequence order");
    results->item(3)->setSelected(true);sequence->trigger();
    require(host.selectedAsset()==exported.fileName()&&results->count()==4&&!inputs->count(),"partial sequence or modified source");
}

static std::unique_ptr<ApplyDrop> dragPayload(QMdiSubWindow* tool,const char* name="processDrag") {
    auto* handle=dynamic_cast<ProcessHandle*>(tool->findChild<QToolButton*>(name));
    require(handle && handle->isEnabled(),"drag handle missing or disabled");
    require(handle->text()=="拖拽应用","unexpected drag label");
    return std::unique_ptr<ApplyDrop>(handle->snapshot());
}
static std::unique_ptr<ProcessDrop> request(QMdiSubWindow* tool) {
    auto payload=dragPayload(tool);
    require(dynamic_cast<ProcessDrop*>(payload.get()),"expected processing steps");
    return std::unique_ptr<ProcessDrop>(static_cast<ProcessDrop*>(payload.release()));
}

static void dragFromHandle(QMdiSubWindow* tool,QWidget* target,const char* name="processDrag") {
    auto* handle=dynamic_cast<ProcessHandle*>(tool->findChild<QToolButton*>(name));
    auto snapshot=handle->snapshot;
    QPointer<ApplyDrop> captured;
    handle->snapshot=[&]{captured=snapshot();return captured.data();};
    const QPoint pressPos=handle->rect().center();
    const QPoint dragPos=pressPos+QPoint(QApplication::startDragDistance()+2,0);
    QMouseEvent press(QEvent::MouseButtonPress,pressPos,handle->mapToGlobal(pressPos),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(handle,&press);
    require(handle->isDown(),"mouse press missed the process handle");
    bool delivered=false;
    QTimer deliver;
    deliver.setSingleShot(true);
    QObject::connect(&deliver,&QTimer::timeout,[&]{
        auto* active=handle->findChild<QDrag*>();
        if(active && active->mimeData()){
            // Native bridges can return a new MIME object containing the data.
            QMimeData bridge;
            for(const auto& type:active->mimeData()->formats())bridge.setData(type,active->mimeData()->data(type));
            delivered=dropAt(&bridge,target);
        }
        QDrag::cancel();
    });
    deliver.start(20);
    QMouseEvent move(QEvent::MouseMove,dragPos,handle->mapToGlobal(dragPos),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(handle,&move);
    handle->snapshot=snapshot;
    require(captured,"moving the pressed handle did not create a drag payload");
    // A headless platform is allowed to return from exec() immediately. In
    // that case replay the actual gesture's payload through Qt's target events.
    if(deliver.isActive()){deliver.stop();delivered=dropAt(captured,target);}
    QMouseEvent release(QEvent::MouseButtonRelease,dragPos,handle->mapToGlobal(dragPos),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(handle,&release);
    require(delivered,"pressing and moving the live handle did not deliver its request");
}

static QJsonObject recipe(const QString& output) {
    QFile file(QFileInfo(output).dir().filePath("process.json"));
    require(file.open(QIODevice::ReadOnly),"missing result recipe");
    return QJsonDocument::fromJson(file.readAll()).object();
}

static double luminance(QColor color) {
    auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
    return .2126*linear(color.redF())+.7152*linear(color.greenF())+.0722*linear(color.blueF());
}

static void readable(QWidget* widget,QPalette::ColorRole fg,QPalette::ColorRole bg,QPalette::ColorGroup group=QPalette::Active) {
    widget->ensurePolished();
    auto p=widget->palette();
    double a=luminance(p.color(group,fg)),b=luminance(p.color(group,bg));
    if((std::max(a,b)+.05)/(std::min(a,b)+.05)<4.5)
        throw std::runtime_error(QString("Contrast below 4.5 for %1 (%2 on %3)").arg(widget->metaObject()->className(),
            p.color(group,fg).name(),p.color(group,bg).name()).toStdString());
}

static void checkParameterControls(Workspace& host){
    QVector<const Tool*> forms;
    for(const auto& tool:catalog())forms<<&tool;
    forms<<findTool("disk-calibration");
    for(const auto* entry:forms){
        const auto& tool=*entry;
        // Exercise the underlying field defaults here. The new H-alpha startup
        // preset and its reset/load behavior are checked separately.
        QVariantMap baseline;
        if(tool.id=="script-solar-timelapse")for(const auto& f:tool.fields)baseline.insert(f.key,f.initial);
        auto* window=host.openTool(tool,baseline);
        require(window->findChild<QPushButton*>("previewButton"),"processing program has no preview");
        if(request(window)->tool.id!=tool.id){window->close();continue;}
        auto defaults=request(window)->values;
        for(const auto& f:tool.fields){
            if(f.file)continue;
            if(f.key=="more-records"||f.key=="curve-points"||f.key=="track-points"){
                auto* data=window->findChild<QLineEdit*>("value_"+f.key);
                require(data&&defaults[f.key]==f.initial,"list editor lost its default parameters");
                const auto text=f.key=="more-records"?"[\"second.drift.json\"]":f.key=="curve-points"?"[[0,0],[0.22,0.33],[1,1]]":"[[0,358],[2,1]]";
                data->setText(text);require(request(window)->values[f.key].toString()==text,"drag payload lost list data");
                continue;
            }
            auto* slider=window->findChild<QSlider*>("slider_"+f.key);
            if(f.key=="post-steps"){
                auto* rows=window->findChild<QListWidget*>("scriptPostSteps");
                auto* prefix=window->findChild<QPushButton*>("previewPostPrefix");
                require(!slider&&rows&&rows->count()==0&&defaults[f.key]==f.initial,
                        "script post-processing list lost the empty default");
                require(prefix&&!prefix->isEnabled(),"cannot preview an unselected effect");
                continue;
            }
            if(f.key=="screen-selection"){
                require(!slider&&window->findChild<QTableView*>("solarScreenFrames")&&defaults[f.key]==f.initial,
                    "manual screening list lost its default selection");
                continue;
            }
            if(f.multiple){
                auto* group=window->findChild<QWidget*>("value_"+f.key);
                require(!slider&&group&&defaults[f.key]==f.initial,"multi-choice control lost its default");
                auto boxes=group->findChildren<QCheckBox*>();
                require(boxes.size()==f.choices.size(),"missing multiselect options");
                for(auto* box:boxes)box->setChecked(true);
                require(request(window)->values[f.key]==f.choices.join(f.selectionSeparator),"checked choices were not saved together");
                continue;
            }
            if(!f.choices.isEmpty()){
                require(!slider&&defaults[f.key]==f.initial,"enumeration has a slider or the wrong default");
                if(f.switchFlag&&f.choices==QStringList{"0","1"}){
                    auto* box=window->findChild<QCheckBox*>("value_"+f.key);
                    require(box&&box->isChecked()==(f.initial.toString()=="1"),"missing binary checkbox");
                    box->click();
                    require(request(window)->values[f.key]==f.choices[int(box->isChecked())],"checkbox choice was not saved");
                }else if(f.choices.size()<=4){
                    auto* group=window->findChild<QButtonGroup*>("value_"+f.key);
                    require(group&&group->buttons().size()==f.choices.size(),"missing radio options");
                    if(f.key=="drizzle-recenter"){
                        // The previous control has just visited every kernel and ended on square.
                        auto* kernel=window->findChild<QButtonGroup*>("value_drizzle-kernel");
                        require(kernel&&!group->button(1)->isEnabled(),"Square drops enabled Bayer recentering");
                        kernel->button(0)->click();
                        require(group->button(1)->isEnabled(),"Gaussian drops did not enable Bayer recentering");
                    }
                    for(int i=0;i<f.choices.size();++i){
                        auto* option=qobject_cast<QRadioButton*>(group->button(i));
                        require(option&&option->text()==f.choiceLabels.value(i,f.choices[i]),"wrong radio label");
                        option->click();
                        const auto stored=request(window)->values[f.key].toString();
                        if(group->checkedId()!=i||stored!=f.choices[i])
                            throw std::runtime_error(QString("%1/%2: expected %3, stored %4, checked button %5 (enabled %6)")
                                .arg(tool.id,f.key,f.choices[i],stored).arg(group->checkedId()).arg(option->isEnabled()).toStdString());
                    }
                }else{
                    auto* box=window->findChild<QComboBox*>("value_"+f.key);
                    require(box&&!box->isEditable()&&box->count()==f.choices.size(),"missing dropdown options");
                    for(int i=0;i<box->count();++i){
                        box->setCurrentIndex(i);
                        require(box->currentText()==f.choiceLabels.value(i,f.choices[i])&&
                                request(window)->values[f.key]==f.choices[i],"dropdown lost option");
                    }
                }
                continue;
            }
            if(f.initial.metaType().id()==QMetaType::QString){
                if(f.key=="gong-utc"){
                    require(!slider&&window->findChild<QPushButton*>("chooseGongUtc")&&
                            request(window)->values[f.key].toString().isEmpty(),"GONG time must default to the reference filename");
                    continue;
                }
                if(f.key=="gradient-stops"){
                    auto* gradient=window->findChild<GradientMapControl*>();
                    require(!slider&&gradient&&QJsonDocument::fromJson(gradient->value().toUtf8()).array().size()>=2,
                        "missing default solar gradient");
                    gradient->setValue(R"([{"pos":0,"color":"#000000","mid":0.25},{"pos":1,"color":"#ff6020","mid":0.5}])");
                    require(request(window)->values[f.key].toString()==gradient->value(),"gradient was lost on drag");
                    continue;
                }
                auto* edit=window->findChild<QLineEdit*>("value_"+f.key);
                require(!slider&&edit&&edit->text()==f.initial.toString(),"wrong text parameter control");
                const auto typed=f.key=="utc"?QString("2026-12-01T06:39:18Z"):QString("Tycho");
                edit->setText(typed);
                require(request(window)->values[f.key].toString()==typed,"text parameter lost on drag");
                continue;
            }
            if(!slider)throw std::runtime_error((tool.id+"/"+f.key+": missing numeric slider").toStdString());
            {
                auto* box=window->findChild<QDoubleSpinBox*>("value_"+f.key);
                require(box && defaults[f.key].toDouble()==f.initial.toDouble(),"wrong initial numeric value");
                slider->setValue(slider->maximum());
                require(box->value()==f.maximum,"slider did not reach field maximum");
                box->setValue(f.minimum);box->stepUp();
                require(std::abs(box->value()-box->minimum()-box->singleStep())<1e-9,"numeric arrow step");
                if(slider->value()!=1)throw std::runtime_error((tool.id+"/"+f.key+": numeric arrow did not move the slider").toStdString());
                if(f.key=="black"){
                    auto* text=box->findChild<QLineEdit*>();text->selectAll();text->insert(box->locale().toString(.1234,'f',4));
                    require(request(window)->values[f.key].toDouble()==.1234 && slider->value()==qRound((.1234-box->minimum())/box->singleStep()),"typed fine adjustment lost before drag");
                }
                if(f.maximum==1000000000){
                    box->setValue(123456789);require(request(window)->values[f.key].toInt()==123456789,"long sequence frame was rounded");
                }
            }
            const QPoint pos=slider->rect().center();
            QMouseEvent reset(QEvent::MouseButtonDblClick,pos,slider->mapToGlobal(pos),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(slider,&reset);
            require(request(window)->values[f.key]==defaults[f.key],"double-click did not reset the parameter");
        }
        window->close();
    }
}

static void checkImageView(Workspace& host,QDir dir){
    require(dir.mkdir("sequence"),"create zoom test folder");dir.cd("sequence");
    QImage frame(1600,800,QImage::Format_RGB32);
    for(const auto& color:{Qt::red,Qt::green,Qt::blue}){
        frame.fill(color);require(frame.save(dir.filePath(QString::number(int(color))+".png")),"write test sequence");
    }
    host.openAsset(dir.absolutePath());auto* window=asset(host,dir.absolutePath());
    auto* view=dynamic_cast<ImageView*>(window->findChild<QWidget*>("picture"));
    auto* frameNumber=window->findChild<QSpinBox*>("frameNumber");
    auto* frameSlider=window->findChild<QSlider*>("frameSlider");
    auto* label=window->findChild<QLabel*>("zoomPercent");
    auto button=[&](QString name){window->findChild<QToolButton*>(name)->click();};
    require(view && frameNumber && frameSlider && label,"missing image controls");
    until([&]{return window->property("loaded").toBool();});
    require(view->fitting() && frameNumber->maximum()==3,"initial fit or sequence length");
    button("zoomActual");
    require(view->zoom()==1. && label->text()=="100%","1:1 button");
    until([&]{return !view->needsDetail();});
    auto key=[&](Qt::Key k){
        QKeyEvent event(QEvent::KeyPress,k,Qt::NoModifier);QApplication::sendEvent(view,&event);
    };
    key(Qt::Key_Plus);require(view->zoom()==1.25,"keyboard zoom in");
    key(Qt::Key_Minus);require(view->zoom()==1.,"keyboard zoom out");
    auto anchor=view->rect().center()+QPoint(40,-26);
    auto sample=[&]{
        auto r=view->imageRect();return QPointF((anchor.x()-r.x())/r.width(),(anchor.y()-r.y())/r.height());
    };
    const auto before=sample();
    QWheelEvent wheel(anchor,view->mapToGlobal(anchor),{},QPoint(0,120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
    QApplication::sendEvent(view,&wheel);
    require(view->zoom()==1.25 && (sample()-before).manhattanLength()<1e-8,"mouse-wheel anchor moved");
    auto pan=[&](QEvent::Type type,QPoint pos,Qt::MouseButton button,Qt::MouseButtons buttons){
        QMouseEvent event(type,pos,view->mapToGlobal(pos),button,buttons,Qt::NoModifier);
        QApplication::sendEvent(view,&event);
    };
    const auto left=view->imageRect().left();
    pan(QEvent::MouseButtonPress,anchor,Qt::LeftButton,Qt::LeftButton);
    pan(QEvent::MouseMove,anchor+QPoint(17,0),Qt::NoButton,Qt::LeftButton);
    pan(QEvent::MouseButtonRelease,anchor+QPoint(17,0),Qt::LeftButton,Qt::NoButton);
    require(std::abs(view->imageRect().left()-left-17)<1e-6,"panning did not follow pointer");
    auto position=view->imageRect();
    frameSlider->setValue(2);frameNumber->setValue(3);
    until([&]{return window->property("loaded").toBool() && !view->needsDetail();});
    require(frameSlider->value()==3 && position==view->imageRect(),"frame jump lost viewport");
    require(window->property("previewTransport")=="service"&&window->property("displayedFrame")==3&&
        window->property("sourceChannels")==3&&!window->property("hasFrameUtc").toBool(),"sequence review lost resident frame metadata");
    auto raster=view->grab().toImage();auto color=raster.pixelColor(raster.rect().center());
    require(color.blue()>220 && color.green()<10,"stale frame shown after fast navigation");
    QWheelEvent back(anchor,view->mapToGlobal(anchor),{},QPoint(0,-120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
    QApplication::sendEvent(view,&back);require(view->zoom()==1.,"scroll down did not zoom out");
    key(Qt::Key_0);require(view->fitting(),"keyboard fit");const double fit=view->zoom();
    button("zoomIn");require(std::abs(view->zoom()-fit*1.25)<1e-8,"zoom in button");
    button("zoomOut");require(std::abs(view->zoom()-fit)<1e-8,"zoom out button");
    key(Qt::Key_1);require(view->zoom()==1. && !view->fitting(),"keyboard actual size");
    require(std::abs(view->imageRect().width()*view->devicePixelRatioF()-1600)<1e-7,"1:1 did not map to physical pixels");
    pan(QEvent::MouseButtonDblClick,anchor,Qt::LeftButton,Qt::LeftButton);require(view->fitting(),"double-click fit");
    require(!window->findChild<QPushButton*>("currentFrameEphemeris")->isEnabled(),"untimed images acquired a UTC");
    window->findChild<QPushButton*>("extractCurrentFrame")->click();
    until([&]{return host.selectedAsset().endsWith("extract-frame.fits");});
    require(recipe(host.selectedAsset())["parameters"].toObject()["number"].toInt()==3,"extract current used wrong frame");
    window->close();
}

static void clickRow(QListWidget* list,int row){
    auto pos=list->visualItemRect(list->item(row)).center();auto* viewport=list->viewport();
    QMouseEvent press(QEvent::MouseButtonPress,pos,viewport->mapToGlobal(pos),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(viewport,&press);
    QMouseEvent release(QEvent::MouseButtonRelease,pos,viewport->mapToGlobal(pos),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(viewport,&release);
}
static void checkContainers(Workspace& host,QString a,QString b){
    auto* desk=host.findChild<QMdiArea*>();
    auto* library=host.findChild<QTreeWidget*>("processLibrary");
    for(const auto& t:containerTools())require(library->findItems(t.name,Qt::MatchExactly|Qt::MatchRecursive).size()==1,"missing library entry");
    auto* stretch=host.openTool(*findTool("stretch"),{{"mid",.22}},a);
    auto* usm=host.openTool(*findTool("unsharp"),{{"amount",.42}},a);
    stretch->findChild<QPushButton*>("previewButton")->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    require(preview && preview->windowFlags().testFlag(Qt::WindowStaysOnTopHint),"preview not pinned over images");
    until([&]{return preview->property("loaded").toBool();});
    auto sample=[&]{auto frame=preview->findChild<QWidget*>("previewPicture")->grab().toImage();return frame.pixelColor(frame.rect().center());};
    const auto light=sample();stretch->findChild<QDoubleSpinBox*>("value_mid")->setValue(.7);
    until([&]{return preview->property("loaded").toBool() && sample().red()<light.red();});
    auto* compare=preview->findChild<QCheckBox*>("compareOriginal");auto* divider=preview->findChild<QSlider*>("compareDivider");
    require(compare&&divider&&compare->isVisible(),"comparison controls unavailable");
    const auto processed=sample();compare->click();until([&]{return preview->property("loaded").toBool();});
    divider->setValue(100);require(sample()==QColor(90,40,20),"before view has wrong pixels");
    divider->setValue(0);require(sample()==processed,"after view was recalculated incorrectly");
    divider->setValue(50);
    auto* split=static_cast<ImageView*>(preview->findChild<QWidget*>("previewPicture"));
    split->zoomBy(2.,split->rect().center());
    auto across=split->grab().toImage();const auto middle=across.rect().center();
    require(across.pixelColor(middle-QPoint(24,0))==QColor(90,40,20)&&across.pixelColor(middle+QPoint(24,0))==processed,"split comparison failed while zoomed");
    QKeyEvent hold(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier),release(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
    const auto viewport=split->imageRect();QApplication::sendEvent(split,&hold);
    require(split->grab().toImage().pixelColor(middle+QPoint(24,0))==QColor(90,40,20),"temporary original view");
    QApplication::sendEvent(split,&release);
    require(split->grab().toImage().pixelColor(middle+QPoint(24,0))==processed&&split->imageRect()==viewport,"comparison release changed viewport");
    compare->click();
    auto* document=asset(host,b);desk->setActiveSubWindow(document);
    require(desk->subWindowList(QMdiArea::StackingOrder).back()==preview,"activating an image covered the preview");
    require(host.assets().size()==2 && !QFileInfo::exists(host.resultsDir),"preview created a published result");
    stretch->findChild<QDoubleSpinBox*>("value_mid")->setValue(.22);
    auto* images=host.openTool(*findTool("image-container"));auto* imageList=images->findChild<QListWidget*>("containerList");
    auto* imageResults=images->findChild<QListWidget*>("containerResults");
    auto* imageTabs=images->findChild<QTabWidget*>("imageContainerTabs");
    QMimeData files;files.setUrls({QUrl::fromLocalFile(a),QUrl::fromLocalFile(b)});
    require(dropAt(&files,imageList->viewport()),"file drop rejected");images->findChild<QPushButton*>("addOpen")->click();
    require(imageList->count()==2,"image collection lost or duplicated inputs");
    clickRow(imageList,0);clickRow(imageList,1);
    stretch->findChild<QDoubleSpinBox*>("value_mid")->setValue(.23);
    until([&]{return preview->property("loaded").toBool() && preview->property("source")==b;});
    require(sample()==QColor(45,112,96),"wrong pixels after switching preview owner");
    preview->close();usm->findChild<QPushButton*>("previewButton")->click();
    until([&]{return preview->isVisible() && preview->property("loaded").toBool();});
    require(host.findChildren<QMdiSubWindow*>("sharedPreview").size()==1,"duplicate preview window");
    auto* chain=host.openTool(*findTool("process-container"));auto* steps=chain->findChild<QListWidget*>();
    require(dropAt(request(stretch).get(),steps->viewport()) && dropAt(request(usm).get(),steps->viewport()),"step insertion failed");
    require(steps->count()==2,"lost pipeline steps");
    require(!steps->item(0)->icon().isNull()&&!steps->item(1)->icon().isNull(),"pipeline steps missing tool icons");
    clickRow(steps,0);
    auto* editor=desk->activeSubWindow();
    require(editor && editor!=stretch && editor->windowTitle().contains("程序容器"),"single-click did not open a step editor");
    auto* mid=editor->findChild<QDoubleSpinBox*>("value_mid");require(mid && mid->value()==.23,"step did not restore captured parameters");
    mid->setValue(.63);chain->findChild<QPushButton*>("down")->click();
    require(steps->item(0)->text().startsWith(findTool("unsharp")->name),"step reorder failed");
    clickRow(steps,1);require(desk->activeSubWindow()==editor,"duplicate step editor");
    auto chainDrop=request(chain);
    require(chainDrop->steps.size()==2 && chainDrop->steps[1].values["mid"].toDouble()==.63,"edits did not follow reordered row");
    mid->setValue(.31);require(drop(chainDrop.get(),document),"pipeline drop on image rejected");
    until([&]{return chain->widget()->property("completed").toBool() && host.assets().size()==3;});
    const auto result=host.selectedAsset();auto last=recipe(result);auto first=recipe(last["input"].toString());
    require(last["tool"]=="stretch" && last["parameters"].toObject()["mid"].toDouble()==.63 && first["tool"]=="unsharp" && first["input"]==b,
        "pipeline did not use captured order, previous output and parameters");
    std::unique_ptr<ProcessDrop> batch=request(chain);
    require(dropAt(batch.get(),imageList->viewport()),"pipeline drop on collection rejected");
    until([&]{return images->widget()->property("completed").toBool() && imageResults->count()==2;});
    require(imageList->count()==2&&imageTabs->currentIndex()==0,"batch results changed the input queue or interrupted its view");
    require(host.assets().size()==3,"batch flooded the desktop with result windows");
    for(int i=0;i<2;++i){
        auto record=recipe(imageResults->item(i)->data(Qt::UserRole).toString());
        require(record["parameters"].toObject()["mid"].toDouble()==.31 && recipe(record["input"].toString())["input"]==imageList->item(i)->data(Qt::UserRole).toString(),"batch used the wrong input or editor revision");
    }
    imageTabs->setCurrentIndex(1);
    const auto firstOutput=imageResults->item(0)->data(Qt::UserRole).toString();
    const auto secondOutput=imageResults->item(1)->data(Qt::UserRole).toString();
    imageResults->setCurrentRow(0);imageResults->item(1)->setSelected(true);
    images->findChild<QPushButton*>("openSelected")->click();
    require(asset(host,firstOutput)&&asset(host,secondOutput),"opening selected results did not open both documents");
    asset(host,firstOutput)->close();asset(host,secondOutput)->close();
    until([&]{return host.assets().size()==3;});
    imageTabs->setCurrentIndex(0);
    usm->findChild<QCheckBox*>("createCopy")->setChecked(false);
    require(dropAt(request(usm).get(),imageList->viewport()),"in-place batch rejected");
    until([&]{return images->widget()->property("completed").toBool();});
    require(imageList->count()==2 && imageResults->count()==2 && imageList->item(0)->data(Qt::UserRole)!=a && document->property("asset")!=b,"in-place batch failed to update documents and rows");
    require(QImage(b).pixelColor(0,0)==QColor(45,112,96),"batch overwrote original source");
    auto* failTool=host.openTool(*findTool("stretch"),{{"white",.2},{"black",.9}},a);
    require(dropAt(request(failTool).get(),steps->viewport()),"failed to add last step");
    chain->findChild<QCheckBox*>("createCopy")->setChecked(false);const auto original=document->property("asset");
    require(drop(request(chain).get(),document),"failure test rejected");
    until([&]{return chain->findChild<QLabel*>("containerState")->text().contains("失败 1");});
    require(document->property("asset")==original && host.assets().size()==3,"failing final step published a partial result");
    auto* savedChain=host.openTool(*findTool("process-container"),{{"steps",storeSteps(batch->steps)},{"createCopy",false}});
    auto restored=request(savedChain);
    require(!restored->copy && restored->steps[0].tool->id=="unsharp" && restored->steps[1].values["mid"].toDouble()==.31,"saved chain did not round-trip");
    QVariantList sources{QVariantMap{{"path",a+".missing"}},QVariantMap{{"path",a},{"label","图像 A"}}};
    auto* mixed=host.openTool(*findTool("image-container"),{{"images",sources}});auto* rows=mixed->findChild<QListWidget*>("containerList");
    require(rows->count()==2 && rows->item(1)->text()=="图像 A","saved image list did not round-trip");
    require(dropAt(restored.get(),rows->viewport()),"restored container drop rejected");
    until([&]{return mixed->findChild<QLabel*>("containerState")->text().contains("成功 1，失败 1");});
    require(rows->item(0)->data(Qt::UserRole)==a+".missing" && rows->item(1)->data(Qt::UserRole)!=a,"a failed target prevented processing of the next image");
    const auto beforeStop=document->property("asset");
    require(drop(restored.get(),document),"cancellation test rejected");
    savedChain->findChild<QPushButton*>("stop")->click();
    until([&]{return savedChain->findChild<QLabel*>("containerState")->text().startsWith("已停止");});
    require(document->property("asset")==beforeStop,"cancelled chain published a partial result");
    auto* good=host.openTool(*findTool("image-container"),{{"images",QVariantList{QVariantMap{{"path",a}}}}});
    auto collection=dragPayload(good);auto* sequenceTool=host.openTool(*findTool("stack"));
    require(!dropAt(collection.get(),sequenceTool->widget()),"image batch accepted by sequence process");
    require(dropAt(collection.get(),usm->widget()),"image container could not apply a processing form");
    until([&]{return good->widget()->property("completed").toBool();});
}

static void checkPreviewPlayback(Workspace& host,const QDir& dir,const QString& realSource){
    const auto source=dir.filePath("frames");require(QDir().mkpath(source),"playback source folder");
    for(int i=0;i<16;++i){
        QImage frame(96,80,QImage::Format_RGB32);
        frame.fill(QColor(25+10*i,55,80-i));
        require(frame.save(QDir(source).filePath(QString("%1.png").arg(i,2,10,QChar('0')))),"playback source frame");
    }
    host.show();host.openAsset(source);
    auto* exposure=host.openTool(*findTool("pipp-exposure"),{{"gain",1.25}},source);
    auto* exposurePreview=exposure->findChild<QPushButton*>("previewButton");exposurePreview->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    auto* slider=preview->findChild<QSlider*>("previewSeek");
    auto* number=preview->findChild<QSpinBox*>("previewFrameNumber");
    auto* picture=preview->findChild<QWidget*>("previewPicture");
    auto* play=preview->findChild<QPushButton*>("previewPlay");
    auto shown=[=]{return preview->property("sequenceFrame").toInt();};
    auto color=[=]{const auto image=picture->grab().toImage();return image.pixelColor(image.rect().center());};
    auto ready=[=]{return preview->property("loaded").toBool()&&slider->isVisible()&&slider->maximum()==16;};
    until(ready);
    auto closeTo=[&](int frame){
        require(std::abs(color().red()-qRound((25+10*frame)*1.25))<=2,"preview did not show processed frame pixels");
    };
    closeTo(0);
    play->click();until([&]{return shown()>=2;});
    require(play->text()=="暂停","play did not enter the playing state");
    play->click();
    const int paused=shown();
    QEventLoop loop;QTimer::singleShot(170,&loop,&QEventLoop::quit);loop.exec();
    require(play->text()=="播放"&&shown()==paused,"pause advanced the presented frame");
    preview->findChild<QPushButton*>("previewNext")->click();until([&]{return shown()==paused+1;});
    preview->findChild<QPushButton*>("previewPrevious")->click();until([&]{return shown()==paused;});
    number->setValue(3);until([&]{return shown()==2;});
    closeTo(2);
    auto handleCenter=[=](int frame){
        QStyleOptionSlider option;option.initFrom(slider);option.orientation=Qt::Horizontal;
        option.minimum=slider->minimum();option.maximum=slider->maximum();option.sliderPosition=frame;
        option.sliderValue=frame;
        return slider->style()->subControlRect(QStyle::CC_Slider,&option,QStyle::SC_SliderHandle,slider).center();
    };
    auto mouse=[=](QEvent::Type event,const QPoint& pos,Qt::MouseButton button,Qt::MouseButtons buttons){
        QMouseEvent input(event,pos,slider->mapToGlobal(pos),button,buttons,Qt::NoModifier);
        QApplication::sendEvent(slider,&input);
    };
    mouse(QEvent::MouseButtonPress,handleCenter(3),Qt::LeftButton,Qt::LeftButton);
    require(slider->isSliderDown(),"simulated drag missed the preview handle");
    for(int frame:{8,14,5}){
        mouse(QEvent::MouseMove,handleCenter(frame),Qt::NoButton,Qt::LeftButton);
        until([&]{return shown()==frame-1;});
        require(slider->isSliderDown(),"frame was only updated after mouse release");
        closeTo(frame-1);
    }
    mouse(QEvent::MouseButtonRelease,handleCenter(5),Qt::LeftButton,Qt::NoButton);
    require(!slider->isSliderDown()&&shown()==4,"release lost the final drag position");
    exposurePreview->click();

    for(const QString format:{"gif","mp4"}){
        auto* animation=host.openTool(*findTool("animate"),{{"format",format},{"mode","none"},{"fps",10}},source);
        auto* toggle=animation->findChild<QPushButton*>("previewButton");toggle->click();
        until(ready);
        const auto first=color();
        number->setValue(15);until([&]{return shown()==14;});
        require(color()!=first,"animation seek reused first-frame pixels");
        number->setValue(1);until([&]{return shown()==0;});
        require(color()==first,"animation backward seek returned another frame");
        play->click();until([&]{return shown()>0;});play->click();
        toggle->click();
    }
    require(!QFileInfo::exists(host.resultsDir),"playback published a temporary process result");
    if(!realSource.isEmpty()){
        const auto path=QFileInfo(realSource).absoluteFilePath();host.openAsset(path);
        auto* recording=asset(host,path);
        until([&]{return recording&&recording->property("loaded").toBool();});
        recording->findChild<QPushButton*>("openRecordingPreview")->click();
        until([&]{return preview->property("loaded").toBool()&&slider->isVisible()&&slider->maximum()>100;});
        QElapsedTimer latency;latency.start();
        const int target=slider->maximum()*3/4;
        number->setValue(target);until([&]{return shown()==target-1;});
        std::cout<<"Observed SER: "<<slider->maximum()<<" frames; distant seek "<<latency.elapsed()<<" ms\n";
    }
}

static void checkFramewiseSequence(Workspace& host,const QDir& dir){
    const auto source=dir.filePath("录像.ser");QFile raw(source);
    require(raw.open(QIODevice::WriteOnly),"create timed video input");
    QByteArray header(178,'\0');header.replace(0,14,"LUCAM-RECORDER");
    header[26]=80;header[30]=64;header[34]=16;header[38]=4;
    raw.write(header);
    QDataStream data(&raw);data.setByteOrder(QDataStream::LittleEndian);
    for(int frame=0;frame<4;++frame)for(int pixel=0;pixel<80*64;++pixel)data<<quint16(9000*(frame+1));
    const quint64 first=638886534561234567ULL;
    for(int frame=0;frame<4;++frame)data<<quint64(first+frame*1000000);
    raw.close();
    host.show();host.openAsset(source);auto* recording=asset(host,source);
    until([&]{return recording&&recording->property("loaded").toBool();});
    checkInPlaceCollapse(recording);
    auto* crop=host.openTool(*findTool("crop"),{{"crop-width",42},{"crop-height",34},{"createCopy",false}},source);
    require(crop->findChild<AssetInput*>("input")->path()==source,"video not selectable in common image tools");
    auto* toggled=crop->findChild<QPushButton*>("previewButton");toggled->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    auto* position=preview->findChild<QSpinBox*>("previewFrameNumber");
    until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize").toSize()==QSize(42,34)&&position->maximum()==4;});
    position->setValue(4);
    until([&]{return preview->property("sequenceFrame").toInt()==3;});
    const auto picture=preview->findChild<QWidget*>("previewPicture")->grab().toImage();
    require(std::abs(picture.pixelColor(picture.rect().center()).red()-140)<=1,"preview did not show the selected processed frame");
    require(!QFileInfo::exists(host.resultsDir),"video preview wrote a permanent job");
    toggled->click();
    require(drop(request(crop).get(),recording),"crop would not apply to video");
    until([&]{return crop->property("completed").toBool()&&recording->property("asset").toString()!=source;});
    const auto cropped=recording->property("asset").toString();
    QFile exported(cropped);require(exported.open(QIODevice::ReadOnly),"open cropped recording");
    require(exported.size()==178+4*(42*34*2+8)&&exported.seek(178+4*42*34*2),"output frame count or size changed");
    QDataStream timestamps(&exported);timestamps.setByteOrder(QDataStream::LittleEndian);
    for(int frame=0;frame<4;++frame){
        quint64 ticks=0;timestamps>>ticks;require(ticks==first+frame*1000000,"video processing lost frame UTC");
    }
    host.openAsset(source);auto* original=asset(host,source);
    const auto steps=storeSteps({{findTool("panel-arithmetic"),{{"operation","减"},{"value",.2}}},
                                  {findTool("extract-frame"),{{"number",3}}}});
    auto* chain=host.openTool(*findTool("process-container"),{{"steps",steps}},source);
    require(drop(request(chain).get(),original),"video rejected a mixed workflow");
    until([&]{return chain->widget()->property("completed").toBool();});
    require(isImage(host.selectedAsset())&&recipe(host.selectedAsset())["input"].toString().endsWith(".smslist"),
            "next step did not consume the floating-point sequence");

    auto* collection=host.openTool(*findTool("image-container"));
    auto* list=collection->findChild<QListWidget*>("containerList");
    auto* results=collection->findChild<QListWidget*>("containerResults");
    QMimeData video;video.setUrls({QUrl::fromLocalFile(source)});video.setData(assetDragMime,"1");
    require(dropAt(&video,list->viewport())&&list->count()==1&&list->item(0)->data(Qt::UserRole)==source,
            "image container did not accept the recording as one item");
    require(!collection->findChild<QPushButton*>("openSequence")->isEnabled(),"video-only list enabled still sequence creation");
    list->setCurrentRow(0);collection->findChild<QPushButton*>("previewSelected")->click();
    until([&]{return preview->property("loaded").toBool()&&preview->property("source")==source&&position->isVisible()&&position->maximum()==4;});
    position->setValue(3);until([&]{return preview->property("sequenceFrame").toInt()==2;});
    auto* batch=host.openTool(*findTool("crop"),{{"crop-width",42},{"crop-height",34}},source);
    require(dropAt(request(batch).get(),list->viewport()),"image container would not process a recording");
    until([&]{return collection->widget()->property("completed").toBool()&&results->count()==1;});
    const auto batchOutput=results->item(0)->data(Qt::UserRole).toString();
    require(list->count()==1&&isSequence(batchOutput)&&recipe(batchOutput)["input"].toString()==source,"video output did not stay apart from the input");
    collection->findChild<QTabWidget*>("imageContainerTabs")->setCurrentIndex(1);
    results->setCurrentRow(0);collection->findChild<QPushButton*>("previewSelected")->click();
    until([&]{return preview->property("loaded").toBool()&&preview->property("source")==batchOutput&&preview->property("rasterSize").toSize()==QSize(42,34);});
    results->itemDoubleClicked(results->item(0));
    require(asset(host,batchOutput),"double-click did not open the video result");
    auto* next=batch->findChild<AssetInput*>("input");
    require(dropAt(mediaRows(results,{0}).get(),next)&&next->path()==batchOutput&&next->hasHeldPath()&&results->count()==1,
            "processed recording could not be dragged to the next program");
}

static void checkChannelOutputs(Workspace& host,const QDir& dir,const QString& still){
    host.show();host.openAsset(still);
    auto* original=asset(host,still);
    require(original->findChild<QToolButton*>("assetDrag"),"image is missing its drag button");
    require(!original->findChild<QToolButton*>("renameAsset"),"rename still occupies the asset toolbar");
    QTimer answer;QString name="右键木星";
    QObject::connect(&answer,&QTimer::timeout,&host,[&]{
        if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){
            answer.stop();dialog->setTextValue(name);dialog->accept();
        }
    });
    auto* view=original->findChild<QWidget*>("picture");
    const auto center=view->rect().center();
    QContextMenuEvent rightClick(QContextMenuEvent::Mouse,center,view->mapToGlobal(center));
    QApplication::sendEvent(view,&rightClick);
    auto* menu=original->systemMenu();auto* rename=menu->findChild<QAction*>("renameAssetMenu");
    require(rightClick.isAccepted()&&menu->isVisible()&&rename,"right click did not open the asset rename menu");
    menu->hide();answer.start(10);rename->trigger();
    require(original->windowTitle()=="右键木星","context menu did not rename the asset");
    name="试验木星";answer.start(10);
    const QPoint title(original->width()/2,original->widget()->geometry().top()/2);
    QMouseEvent press(QEvent::MouseButtonPress,title,original->mapToGlobal(title),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease,title,original->mapToGlobal(title),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(original,&press);QApplication::sendEvent(original,&release);
    until([&]{return original->windowTitle()=="试验木星";});
    require(original->windowTitle()=="试验木星"&&original->property("asset")==still,"window rename changed the source or did not appear");
    const auto* tool=findTool("extract-channel");
    auto* panel=host.openTool(*tool,{},still);
    auto* input=panel->findChild<AssetInput*>("input");
    QMimeData imageDrag;imageDrag.setUrls({QUrl::fromLocalFile(still)});imageDrag.setData(assetDragMime,"1");
    require(dropAt(&imageDrag,input)&&input->path()==still&&input->currentText()=="试验木星","asset drop did not preserve path and show alias");
    auto* choices=panel->findChild<QWidget*>("value_channel");
    for(auto* box:choices->findChildren<QCheckBox*>())box->setChecked(false);
    require(!drop(request(panel).get(),asset(host,still)),"empty channel selection accepted a drop");
    for(auto* box:choices->findChildren<QCheckBox*>())box->setChecked(box->text().startsWith("R")||box->text().startsWith("B"));
    require(request(panel)->values["channel"]=="红,蓝","channel drag snapshot lost a checkbox");
    auto* toggle=panel->findChild<QPushButton*>("previewButton");toggle->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    auto* outputs=preview->findChild<QComboBox*>("previewOutputs");
    auto pixel=[&]{const auto raster=preview->findChild<QWidget*>("previewPicture")->grab().toImage();return raster.pixelColor(raster.rect().center()).red();};
    until([&]{return preview->property("loaded").toBool()&&outputs->count()==2;});
    require(outputs->isVisible()&&outputs->itemText(0).contains("红")&&pixel()==90,"red still preview");
    outputs->setCurrentIndex(1);until([&]{return preview->property("loaded").toBool();});
    require(outputs->itemText(1).contains("蓝")&&pixel()==20,"blue still preview");
    toggle->click();
    require(drop(request(panel).get(),asset(host,still)),"multiple channels could not be dropped");
    until([&]{return panel->property("completed").toBool()&&host.assets().size()==3;});
    QString redPath,bluePath;
    for(const auto& path:host.assets()){
        if(path.endsWith("_R.fits"))redPath=path;
        if(path.endsWith("_B.fits"))bluePath=path;
    }
    require(!redPath.isEmpty()&&!bluePath.isEmpty(),"channel windows lack distinct names");
    require(QFileInfo(redPath).fileName()=="A_R.fits"&&QFileInfo(bluePath).fileName()=="A_B.fits","channel names lost the source base");
    auto* merge=host.openTool(*findTool("rgb-combine"),{},redPath);
    auto* sources=merge->findChild<QToolButton*>("open_blue")->menu();
    QMetaObject::invokeMethod(sources,"aboutToShow");
    for(auto* action:sources->actions())if(action->toolTip()==bluePath)action->trigger();
    require(request(merge)->values["blue"]==bluePath,"auxiliary input could not select an open result");

    const auto source=dir.filePath("color.ser");QFile raw(source);
    require(raw.open(QIODevice::WriteOnly),"create RGB video");
    QByteArray header(178,'\0');header.replace(0,14,"LUCAM-RECORDER");
    header[18]=100;header[26]=20;header[30]=20;header[34]=16;header[38]=3;
    raw.write(header);QDataStream data(&raw);data.setByteOrder(QDataStream::LittleEndian);
    const quint64 epoch=638886534561234567ULL;
    for(int frame=0;frame<3;++frame)for(int px=0;px<400;++px)
        data<<quint16((90+frame)*257)<<quint16((70+frame)*257)<<quint16((40+frame)*257);
    for(int frame=0;frame<3;++frame)data<<quint64(epoch+frame*1000000);
    raw.close();host.openAsset(source);
    auto* video=host.openTool(*tool,{{"channel","绿,蓝"},{"sequence-output","浮点 FITS 序列"}},source);
    auto* recording=asset(host,source);
    require(recording->findChild<QToolButton*>("assetDrag"),"video is missing its drag button");
    QMimeData videoDrag;videoDrag.setUrls({QUrl::fromLocalFile(source)});videoDrag.setData(assetDragMime,"1");
    require(dropAt(&videoDrag,video->findChild<AssetInput*>("input")),"video drag was rejected by the sequence-capable input");
    auto* stillReference=host.openTool(*findTool("register"),{},still)->findChild<FileParameter*>("file_reference");
    require(!dropAt(&videoDrag,stillReference),"video drop was accepted by a still-only reference field");
    auto* blueField=merge->findChild<FileParameter*>("file_blue");
    require(dropAt(&videoDrag,blueField)&&blueField->path()==source&&blueField->text()=="color.ser","video drop failed at a compatible auxiliary field");
    auto* videoToggle=video->findChild<QPushButton*>("previewButton");videoToggle->click();
    auto* frame=preview->findChild<QSpinBox*>("previewFrameNumber");
    until([&]{return preview->property("loaded").toBool()&&outputs->count()==2&&frame->maximum()==3;});
    frame->setValue(3);until([&]{return preview->property("sequenceFrame").toInt()==2;});
    require(pixel()==72,"green preview at frame three");
    outputs->setCurrentIndex(1);until([&]{return preview->property("loaded").toBool();});
    require(preview->property("sequenceFrame").toInt()==2&&pixel()==42,"switching channel restarted preview or showed the wrong frame");
    videoToggle->click();
    const auto steps=storeSteps({{tool,{{"channel","红,蓝"}}},{findTool("extract-frame"),{{"number",3}}}});
    auto* chain=host.openTool(*findTool("process-container"),{{"steps",steps}},source);
    require(drop(request(chain).get(),asset(host,source)),"RGB video could not receive a split workflow");
    until([&]{return chain->widget()->property("completed").toBool()&&host.assets().size()==6;});
    int verified=0;
    for(const auto& path:host.assets())if(path.endsWith("_extract-frame_R.fits")||path.endsWith("_extract-frame_B.fits")){
        const auto input=recipe(path)["input"].toString();
        require(input.endsWith("_R.ser")||input.endsWith("_B.ser"),"workflow did not process a split branch");
        QFile channel(input);require(channel.open(QIODevice::ReadOnly)&&channel.seek(178+3*20*20*2+16),"invalid monochrome video or trailer");
        QDataStream time(&channel);time.setByteOrder(QDataStream::LittleEndian);
        quint64 ticks=0;time>>ticks;require(ticks==epoch+2000000,"split video lost UTC");++verified;
    }
    require(verified==2,"split workflow did not publish both branches");
    QVariantMap legacy{{"channel","G"}};
    require(restoreTool("imppg-channel",legacy)==tool&&legacy["channel"]=="绿","legacy extraction could not be restored");
    const auto workspace=dir.filePath("aliases.ppworkspace");QString details;
    require(host.saveWorkspace(workspace,details),"could not save project with alias");
    Workspace loaded(dir.filePath("restored-aliases.ini"));loaded.resultsDir=host.resultsDir;
    require(loaded.loadWorkspace(workspace,details)&&asset(loaded,still)->windowTitle()=="试验木星","workspace did not restore renamed asset");
}

static void observedLrgb(Workspace& host,const QString& source,const QString& destination){
    require(isSequence(source)&&!destination.isEmpty()&&QDir().mkpath(destination),"needs a recording and output directory");
    host.resultsDir=QFileInfo(destination).absoluteFilePath();host.show();host.openAsset(source);
    auto* recording=asset(host,source);require(recording,"cannot open observed recording");
    const QVector<ProcessStep> steps{{findTool("extract-channel"),{{"channel","红,绿,蓝,亮度"}}},
                                    {findTool("script-as4"),{{"selection","对齐点局部择优"},{"percent",20},{"ap-size",48}}}};
    auto* chain=host.openTool(*findTool("process-container"),{{"steps",storeSteps(steps)}},source);
    auto* state=chain->findChild<QLabel*>("containerState");
    QTimer progress;QString previous;
    QObject::connect(&progress,&QTimer::timeout,&host,[&]{
        if(previous!=state->text()){previous=state->text();std::cout<<previous.toStdString()<<'\n';}
    });
    progress.start(1000);
    require(drop(request(chain).get(),recording),"split and AS4 workflow could not receive the observed recording");
    until([&]{return chain->widget()->property("completed").toBool()||state->text().contains("失败 1");},std::source_location::current(),480000);
    require(chain->widget()->property("completed").toBool(),"observed stacking failed");progress.stop();
    QMap<QString,QString> channels;
    for(const auto& path:host.assets())if(isImage(path)){
        const auto letter=QFileInfo(path).completeBaseName().right(1);
        if(QStringList{"R","G","B","L"}.contains(letter))channels[letter]=path;
    }
    require(channels.size()==4,"the script did not publish four named separate stacks");
    for(auto it=channels.cbegin();it!=channels.cend();++it)std::cout<<it.key().toStdString()<<" "<<it.value().toStdString()<<'\n';
    auto* merge=host.openTool(*findTool("rgb-combine"),{{"registration","平移到绿色"},{"luma-registration","平移到 RGB"},
        {"blend",.65},{"red-gain",1.0},{"green-gain",1.0},{"blue-gain",1.0}},channels["R"]);
    merge->findChild<QPushButton*>("loadChannelGroup")->click();
    auto mergeValues=request(merge)->values;
    require(mergeValues["green"]==channels["G"]&&mergeValues["blue"]==channels["B"]&&mergeValues["luma"]==channels["L"],
        "cannot select the observed four stacks from their suffixes");
    merge->findChild<QPushButton*>("run")->click();
    until([&]{return merge->property("completed").toBool();});
    const auto final=host.selectedAsset();require(final.endsWith("_LRGB.fits"),"aligned color result is missing");
    QFile alignment(final+".alignment.json");require(alignment.open(QIODevice::ReadOnly),"alignment record is missing");
    std::cout<<"FINAL "<<final.toStdString()<<'\n'<<alignment.readAll().toStdString()<<'\n';
    QString message;require(host.saveWorkspace(QDir(host.resultsDir).filePath("木星-LRGB.ppworkspace"),message),"cannot save observed workspace");
}

static void checkChannelHandoff(Workspace& host,const QDir& dir,const QStringList& args){
    QMap<QString,QString> inputs;
    const bool observed=!args.value(2).isEmpty();
    if(observed){
        QDirIterator stacks(args[2],{"*.tif","*.fits"},QDir::Files,QDirIterator::Subdirectories);
        while(stacks.hasNext()){
            const auto path=stacks.next();const auto stem=QFileInfo(path).completeBaseName();const auto letter=stem.right(1);
            if(stem.endsWith("_"+letter)&&QStringList{"L","R","G","B"}.contains(letter))inputs[letter]=path;
        }
        if(!args.value(3).isEmpty())host.resultsDir=args[3];
    }else{
        for(const auto& letter:QStringList{"L","R","G","B"}){
            const auto path=dir.filePath("capture_"+letter+".png");
            QImage mono(64,48,QImage::Format_Grayscale8);mono.fill(56);
            require(mono.save(path),"make mono fixture");inputs[letter]=path;
        }
    }
    require(inputs.size()==4,"four stack sources required");
    host.show();
    QVariantList items;for(const auto& path:inputs){host.openAsset(path);items<<QVariantMap{{"path",path}};}
    auto* container=host.openTool(*findTool("image-container"),{{"images",items}});
    auto* rows=container->findChild<QListWidget*>("containerList");
    auto* detail=host.openTool(*findTool("wavelet-layers"),{{"layer-1",36},{"layer-2",18},{"layer-3",9},{"noise",20}});
    require(dropAt(request(detail).get(),rows->viewport()),"container would not accept wavelets");
    auto* done=container->findChild<QListWidget*>("containerResults");
    until([&]{return done->count()==4;});container->findChild<QTabWidget*>("imageContainerTabs")->setCurrentIndex(1);done->selectAll();
    container->findChild<QPushButton*>("openSelected")->click();
    QMap<QString,QString> after;
    for(const auto& path:host.assets())if(path.contains("_wavelet-layers_"))after[QFileInfo(path).completeBaseName().right(1)]=path;
    require(after.size()==4,"sharpened channels did not keep named LRGB identities");
    auto* assembly=host.openTool(*findTool("rgb-combine"),{{"blend",.65}},after["R"]);
    assembly->findChild<QPushButton*>("loadChannelGroup")->click();
    const auto params=request(assembly)->values;
    require(params["green"]==after["G"]&&params["blue"]==after["B"]&&params["luma"]==after["L"],
            "automatic pairing mixed the unprocessed and sharpened channels");
    assembly->findChild<QPushButton*>("run")->click();
    until([&]{return assembly->property("completed").toBool();});
    require(host.selectedAsset().endsWith("_LRGB.fits"),"sharpened color merge did not publish a color FITS");
    if(!observed){
        auto* duplicate=host.openTool(*findTool("wavelet-layers"),{{"layer-1",36},{"layer-2",18},{"layer-3",9},{"noise",20}},inputs["G"]);
        duplicate->findChild<QPushButton*>("run")->click();until([&]{return duplicate->property("completed").toBool();});
        bool prompted=false;QTimer timer;
        QObject::connect(&timer,&QTimer::timeout,&host,[&]{
            if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){
                prompted=dialog->comboBoxItems().size()==2;dialog->reject();timer.stop();
            }
        });timer.start(10);
        auto* repeat=host.openTool(*findTool("rgb-combine"),{},after["R"]);
        repeat->findChild<QPushButton*>("loadChannelGroup")->click();timer.stop();
        require(prompted&&request(repeat)->values["blue"].toString().isEmpty(),"ambiguous version not offered or cancel partially changed values");
    }else std::cout<<"Four observed stacks sharpened, automatically matched, and combined: "<<host.selectedAsset().toStdString()<<"\n";
}
static QStringList resultProgress(QWidget* owner){
    // An embedded single-frame preview has its own progress panel.
    if(auto* progress=owner->findChild<QWidget*>("jobProgress",Qt::FindDirectChildrenOnly))owner=progress;
    else if(auto* window=qobject_cast<QMdiSubWindow*>(owner)){
        if(auto* progress=window->widget()->findChild<QWidget*>("jobProgress",Qt::FindDirectChildrenOnly))owner=progress;
    }
    const auto* bar=owner->findChild<QProgressBar*>("progressPercent");
    const auto* time=owner->findChild<QLabel*>("progressTime");
    const auto* list=owner->findChild<QTreeWidget*>("progressDetails");
    require(bar&&time&&list&&bar->value()==100&&time->text().contains("总耗时"),"completed job did not retain progress and duration");
    QStringList names;
    for(int i=0;i<list->topLevelItemCount();++i)names<<list->topLevelItem(i)->text(0);
    return names;
}
static void checkProgressPanel(Workspace& host){
    ProgressStream stream;
    QVector<JobProgress> records;
    auto receive=[&](const JobProgress& event){records.push_back(event);};
    const auto part=QString("@pp-progress\t3\t10\t帧质量分析\n").toUtf8();
    stream.append(part.left(part.size()-2),receive);
    require(records.isEmpty(),"partial UTF-8 progress line was consumed too early");
    stream.append(part.right(2)+"@pp-progress\t11\t10\tinvalid\nengine error",receive,true);
    require(records.size()==1&&records[0].done==3&&records[0].stage=="帧质量分析"&&stream.lastMessage()=="engine error",
            "progress parser lost a real update or confused an error with progress");

    QWidget pane;ProgressPanel panel(&pane);pane.show();panel.start();
    auto* bar=panel.findChild<QProgressBar*>("progressPercent");
    auto* time=panel.findChild<QLabel*>("progressTime");
    require(bar->maximum()==0&&time->text().contains("预计剩余 —"),"unknown progress displayed a guessed percentage or ETA");
    panel.updateProgress({"Quality analysis",0,10});
    panel.updateProgress({"Quality analysis",2,10});
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    panel.updateProgress({"Quality analysis",3,10});
    require(bar->value()==30&&time->text().contains("当前 ")&&time->text().contains("预计完成 ")&&
            !time->text().contains("预计剩余 —"),"determinate progress did not show percentage, clock and a measured ETA");
    panel.finish(false,true);
    require(bar->value()==30&&panel.findChild<QLabel*>("progressStage")->text()=="已停止",
            "cancellation incorrectly marked work complete");
    panel.start();
    panel.updateProgress({"Building reference",1,2});
    require(bar->value()==50&&time->text().contains("预计剩余 —"),"next job reused a stale ETA");
    panel.finish(true);
    require(resultProgress(&panel).contains("生成参考图"),"completion lost the stage history");
    panel.start();
    panel.updateProgress({"Stack 1/2: Local alignment and stacking [per-ap=3]",4,10});
    const auto stage=panel.findChild<QLabel*>("progressStage")->text();
    require(stage.contains("每点 3 帧")&&stage.contains("全图处理 4 / 10")&&bar->value()==40,
            "AP quota and full-image stack progress were not distinguished");
    const auto exe=pp::workerPath("pp_image");
    QProcess first,second,discarded;
    auto* dock=host.findChild<QDockWidget*>("processingQueueDock");
    auto* table=dock->findChild<QTableWidget*>("processingQueueTable");
    auto* cancel=dock->findChild<QPushButton*>("cancelQueuedTask");
    host.show();dock->toggleViewAction()->trigger();
    require(dock->isVisible(),"compute queue cannot be opened from the window menu");
    bool cancelled=false,stopped=false;
    require(!queueProcessing(first,exe,{"--serve"},{"工序一","A.ser",{},[&]{stopped=true;first.kill();}})&&queueProcessing(second,exe,{"--serve"},{"工序二","B.ser"})&&
        queueProcessing(discarded,exe,{"--serve"},{"待取消","C.ser",[&]{cancelled=cancelQueuedProcessing(discarded);}}),
        "concurrent heavy workers were not queued");
    until([&]{return first.state()==QProcess::Running;});
    require(table->rowCount()==3&&table->item(0,2)->text()=="运行中"&&table->item(2,0)->text()=="待取消"&&
        table->item(2,1)->text()=="C.ser"&&table->item(2,2)->text()=="等待中","compute queue omitted job metadata");
    table->selectRow(2);require(cancel->isEnabled(),"queued task cannot be cancelled from dock");
    cancel->click();
    require(cancelled&&table->rowCount()==2,"queued worker could not be cancelled");
    require(second.state()==QProcess::NotRunning&&discarded.state()==QProcess::NotRunning,"workers ran concurrently");
    table->selectRow(0);require(cancel->isEnabled()&&cancel->text().contains("运行"),"running task cannot be stopped from dock");
    cancel->click();require(stopped,"running task stop callback was not called");
    until([&]{return first.state()==QProcess::NotRunning&&second.state()==QProcess::Running;});
    second.closeWriteChannel();
    until([&]{return !processingQueuedOrRunning();});
    require(discarded.state()==QProcess::NotRunning&&table->rowCount()==0,"cancelled worker was started or queue rows were retained");
}
static void checkQueueExitProtection(Workspace& host){
    host.show();
    const auto exe=pp::workerPath("pp_image");
    QProcess running,waiting,plain;
    QStringList cancellations;
    bool pendingStarted=false;
    for(auto* worker:{&waiting,&plain})QObject::connect(worker,&QProcess::started,&host,[&]{pendingStarted=true;});
    queueProcessing(running,exe,{"--serve"},{"运行任务",{}, {},[&]{cancellations<<"running";running.kill();}});
    queueProcessing(waiting,exe,{"--serve"},{"排队任务",{},[&]{cancellations<<"waiting";cancelQueuedProcessing(waiting);}});
    queueProcessing(plain,exe,{"--serve"});
    until([&]{return running.state()==QProcess::Running;});

    auto closeWith=[&](QMessageBox::StandardButton choice){
        bool sawCounts=false;
        QTimer answer;answer.setSingleShot(true);
        QObject::connect(&answer,&QTimer::timeout,&host,[&]{
            if(auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){
                sawCounts=box->objectName()=="confirmQueueExit"&&box->text().contains("运行中 1 项")&&box->text().contains("排队中 2 项");
                box->button(choice)->click();
            }
        });
        answer.start(0);
        const bool closed=host.close();
        require(sawCounts,"queue exit prompt did not show the running and waiting counts");
        return closed;
    };
    require(!closeWith(QMessageBox::Cancel)&&host.isVisible()&&cancellations.isEmpty()&&
        ProcessingQueue::instance().tasks().size()==3,"cancelling close did not leave the queue intact");
    require(closeWith(QMessageBox::Yes)&&!host.isVisible(),"confirmed queue shutdown did not close the workspace");
    until([&]{return !processingQueuedOrRunning();});
    require(cancellations==QStringList{"waiting","running"}&&!pendingStarted&&plain.state()==QProcess::NotRunning,
        "exit failed to cancel pending work before stopping the running worker");
    host.show();
    require(host.close(),"empty work queue prevented close");
}
static void checkResultCache(Workspace& host,const QDir& dir){
    const auto& wavelet=*findTool("wavelet");
    auto nameFixture=[&](const QString& name){
        QFile file(dir.filePath(name));require(file.open(QIODevice::WriteOnly),"write naming fixture");
        return file.fileName();
    };
    const auto fits=nameFixture("Jupiter 01.fits"),ser=nameFixture("capture.ser");
    require(QFileInfo(outputPath(wavelet,dir.path(),fits)).fileName()=="Jupiter_01_wavelet.fits"&&
        QFileInfo(outputPath(wavelet,dir.path(),fits,{},false)).fileName()=="wavelet.fits"&&
        QFileInfo(outputPath(wavelet,dir.path(),ser)).fileName().startsWith("capture_wavelet."),
        "copy output names did not preserve the source stem and tool suffix");
    const auto longName=QFileInfo(outputPath(wavelet,dir.path(),nameFixture(QString(90,'x')+".fits"))).fileName();
    require(longName.size()>QString("_wavelet.fits").size()&&longName.size()<=48+QString("_wavelet.fits").size()&&longName.endsWith("_wavelet.fits"),
        "long source name replaced the result suffix");
    const auto aged=sms::fs::file_time_type::clock::now()-std::chrono::hours(24*9);
    auto result=[&](const QString& id,bool complete,const QString& input={}){
        QDir folder(QDir(host.resultsDir).filePath("20260101-000000-000-wavelet-"+id));
        require(QDir().mkpath(folder.absolutePath()),"write result cache fixture");
        const auto output=folder.filePath("wavelet.png");
        QFile f(folder.filePath("process.json"));
        const auto bytes=QJsonDocument(QJsonObject{{"tool","wavelet"},{"output",output},{"input",input},{"createCopy",true}}).toJson();
        require(f.open(QIODevice::WriteOnly)&&f.write(bytes)==bytes.size(),"write cache manifest");f.close();
        if(complete){
            QImage image(56,40,QImage::Format_RGB32);image.fill(Qt::gray);
            require(image.save(output),"write cache output");
            sms::fs::last_write_time(output.toStdWString(),aged);
        }
        sms::fs::last_write_time(f.fileName().toStdWString(),aged);
        sms::fs::last_write_time(folder.absolutePath().toStdWString(),aged);
        return output;
    };
    result("00000001",false);
    result("00000002",true);
    const auto open=result("00000003",true);
    const auto saved=result("00000004",true);
    const auto upstream=result("00000005",true);
    result("00000006",true,upstream);
    host.openAsset(saved);
    QString error;
    require(host.saveWorkspace(dir.filePath("recent.ppworkspace"),error),"save cache reference workspace");
    asset(host,saved)->close();
    host.openAsset(open);
    host.show();
    QStringList failed,old;
    bool status=false;
    QTimer poll;poll.setInterval(20);
    QTimer::singleShot(5000,&poll,[&]{if(auto* dialog=host.findChild<QDialog*>("resultCacheDialog"))dialog->reject();});
    QObject::connect(&poll,&QTimer::timeout,&host,[&]{
        auto* dialog=host.findChild<QDialog*>("resultCacheDialog");
        if(!dialog)return;
        auto* tabs=dialog->findChild<QTabWidget*>("resultCacheTabs");
        if(!tabs||!tabs->isEnabled())return;
        auto read=[&](int tab,QStringList& names){
            auto* list=tabs->widget(tab)->findChild<QTreeWidget*>();
            for(int i=0;i<list->topLevelItemCount();++i){
                const auto* row=list->topLevelItem(i);
                if(row->checkState(0)==Qt::Unchecked&&row->text(1)==findTool("wavelet")->name&&row->text(2).endsWith(" MB"))
                    names<<row->text(0).right(8);
            }
        };
        read(0,failed);read(1,old);old.sort();
        const auto buttons=tabs->widget(1)->findChildren<QPushButton*>();
        auto* summary=dialog->findChild<QLabel*>("resultCacheSummary");
        if(buttons.size()==2){
            buttons[0]->click();
            status=summary->text().contains("已选 2 项");
            buttons[1]->click();
            status=status&&summary->text().contains("已选 0 项");
        }
        dialog->reject();
    });
    poll.start();
    host.findChild<QAction*>("manageResultCache")->trigger();
    require(failed==QStringList{"00000001"}&&old==QStringList{"00000002","00000006"}&&status,
            "result cache missed task sizes, selection controls or a protected job");
}
static void checkObservedWorkflow(Workspace& host,const QDir& dir,const QStringList& args){
    auto source=args.value(2);
    const bool observed=!source.isEmpty();
    if(!observed){
        source=dir.filePath("timed-color.ser");QFile ser(source);
        require(ser.open(QIODevice::WriteOnly),"create timed regression SER");
        QByteArray header(178,'\0');header.replace(0,14,"LUCAM-RECORDER");
        header[18]=100;header[26]=48;header[30]=48;header[34]=8;header[38]=char(300%256);header[39]=1;ser.write(header);
        for(int k=0;k<300;++k){
            QByteArray frame;
            for(int y=0;y<48;++y)for(int x=0;x<48;++x){
                const int v=std::hypot(x-24-k%2,y-24)<17?int(106+42*std::sin(.57*y)+30*std::cos(.35*x)):2;
                frame.append(char(v));frame.append(char(v/2+4));frame.append(char(v/3));
            }
            ser.write(frame);
        }
        QDataStream times(&ser);times.setByteOrder(QDataStream::LittleEndian);
        for(int k=0;k<300;++k)times<<quint64(639316632000000000ull+k*170000ull);
    }
    if(!args.value(3).isEmpty())host.resultsDir=args[3];
    source=QFileInfo(source).absoluteFilePath();host.show();host.openAsset(source);
    const auto* scriptTool=findTool("script-as4");auto* script=host.openTool(*scriptTool,{{"last",299}},source);
    auto* quick=script->findChild<QPushButton*>("quickColorStack");
    require(quick,"missing direct color entry");
    auto* utcHint=script->findChild<QPushButton*>("stackUtcHint");
    require(utcHint&&utcHint->isVisible()&&utcHint->isEnabled(),"timed SER did not get a FITS recommendation");
    quick->click();
    const auto quickSettings=request(script)->values;
    require(quickSettings["selection"]=="对齐点局部择优"&&quickSettings["percent"].toDouble()==20.&&
        quickSettings["stack-output"]=="浮点 FITS（含可用 UTC）"&&!utcHint->isEnabled(),"quick direct color preset settings");
    auto* quickPreview=script->findChild<QPushButton*>("previewButton");quickPreview->click();
    auto* shared=host.findChild<QMdiSubWindow*>("sharedPreview");
    until([&]{return shared->property("loaded").toBool();});
    require(shared->property("sampledFrames").toInt()==150,"sample did not enforce a deterministic preview budget");
    require(resultProgress(shared).join("\n").contains("对齐点配准与叠加"),"sequence preview lost its real processing phases");
    quickPreview->click();
    auto startAndWait=[&](QMdiSubWindow* p){
        p->findChild<QPushButton*>("run")->click();until([&]{return p->property("completed").toBool();});
    };
    startAndWait(script);
    const auto direct=host.selectedAsset();
    require(direct.endsWith(".fits")&&recipe(QFileInfo(direct).absolutePath())["parameters"].toObject()["last"]==299,
            "quick FITS production inherited the sampled preview range");
    const QFileInfo directFile(direct);
    QFile directReport(directFile.dir().filePath(directFile.completeBaseName()+".json"));
    require(directReport.open(QIODevice::ReadOnly),"missing local stack selection report");
    const auto local=QJsonDocument::fromJson(directReport.readAll()).object();
    require(local["evaluated_frames"]==300&&local["frames"]==60&&local["contributing_frames"].toInt()>=60&&
            script->property("stackSummary").toString().contains("全图处理"),"local 20 percent selection did not reach the AP stage");
    auto jobs=[&](const QString& id){return QDir(host.resultsDir).entryList({"*-"+id+"-*"},QDir::Dirs,QDir::Name);};
    require(jobs("analyze").isEmpty()&&jobs("ranked-export").isEmpty(),"quick direct color unnecessarily exported ranked video");
    auto* global=host.openTool(*scriptTool,{{"preview-range","完整帧范围"},{"percent",25},{"last",79}},source);
    auto* top=global->findChild<QDoubleSpinBox*>("value_top");
    auto* percent=global->findChild<QDoubleSpinBox*>("value_percent");
    require(top&&percent&&percent->isEnabled(),"percentage should be available with global ranking");
    top->setValue(5);
    require(!percent->isEnabled()&&global->findChild<QLabel*>("stackSelectionHint")->text().contains("才会使用保留比例"),
            "fixed frame count did not make its precedence visible");
    top->setValue(0);
    require(percent->isEnabled(),"percentage did not return after clearing fixed frame count");
    auto* fullPreview=global->findChild<QPushButton*>("previewButton");fullPreview->click();
    until([&]{return shared->property("loaded").toBool();});fullPreview->click();
    startAndWait(global);
    require(resultProgress(global).join("\n").contains("写入择优帧 SER"),"AS4 script did not report its SER export stage");
    require(global->property("stackSummary").toString().contains("全局择优后进入叠加 20 帧"),
            "global 25 percent selection did not visibly restrict the stack to the selected 20 of 80 frames");
    require(jobs("analyze").size()==1,"missing durable report for reused full analysis");
    QString notes;
    for(auto* log:host.findChildren<QPlainTextEdit*>())notes+=log->toPlainText();
    require(notes.contains("复用同一素材、帧范围和分析参数"),"production did not reuse exact matching preview analysis");
    auto* changed=host.openTool(*scriptTool,{{"percent",25},{"last",81}},source);
    startAndWait(changed);
    QString later;
    for(auto* log:host.findChildren<QPlainTextEdit*>())later+=log->toPlainText();
    require(jobs("analyze").size()==2&&notes.count("复用同一素材")==later.count("复用同一素材"),"reused ranking from a different frame range");
    auto* multi=host.openTool(*findTool("multi-stack"),
        {{"last",69},{"percent",15},{"percent-2",30},{"percent-3",60},{"stack-output","浮点 FITS（含可用 UTC）"}},source);
    startAndWait(multi);
    const auto stages=resultProgress(multi);
    const auto stackStages=stages.join("\n");
    require(stages.contains("帧质量分析")&&stages.contains("生成参考图")&&stages.contains("稳像与对齐点质量分析")&&
            stackStages.contains("叠加 1/3 · 对齐点配准与叠加 · ")&&stages.contains("叠加 3/3 · 写入叠加结果"),
            "multi-ratio stack did not distinguish analysis, alignment and output stages");
    auto* results=host.findChild<QTableWidget*>("stackResultTable");
    require(results&&results->rowCount()==3&&results->item(0,0)->text()=="15%"&&results->item(1,0)->text()=="30%"&&
        results->item(2,0)->text()=="60%"&&results->item(0,3)->text().contains(" UTC"),"missing multi-stack ratio or UTC result metadata");
    results->selectRow(0);
    results->selectionModel()->select(results->model()->index(2,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
    results->parentWidget()->findChild<QPushButton*>("compareStackResults")->click();
    auto* a=dynamic_cast<ImageView*>(host.findChild<QWidget*>("stackCompareLeft"));
    auto* b=dynamic_cast<ImageView*>(host.findChild<QWidget*>("stackCompareRight"));
    require(a&&b,"two-output comparison did not open");
    until([&]{return a->property("loaded").toBool()&&b->property("loaded").toBool();});
    a->actualSize();a->zoomBy(2.,a->rect().center());
    require(std::abs(a->zoom()-b->zoom())<.001,"comparison does not synchronize zoom");
    QVariantMap rotation{{"first",25},{"last",145},{"step",8}};
    if(!observed)rotation.insert({{"cx",24},{"cy",24},{"radius",16}});
    auto* rotate=host.openTool(*findTool("derotate-stack"),rotation,source);
    auto* rp=rotate->findChild<QPushButton*>("previewButton");rp->click();
    until([&]{return shared->property("loaded").toBool();});rp->click();startAndWait(rotate);
    require(resultProgress(rotate).contains("序列自转校正与叠加"),"derotation did not report measured frame progress");
    const auto rotated=host.selectedAsset();
    QFile geometry(rotated+".geometry.json");
    require(geometry.open(QIODevice::ReadOnly),"sequence derotation did not publish its geometry record");
    const auto g=QJsonDocument::fromJson(geometry.readAll()).object();
    require(g["frames"].toInt()==16&&g["reference_frame_zero_based"].toInt()==89&&g["time_source"]=="SER UTC"&&
        !g["reference_utc_ticks"].toString().isEmpty(),"UI timed sequence derotation range or UTC handoff");
    if(observed)std::cout<<"Observed sample, exact ranking reuse, timed comparisons, and UI derotation preview/run passed\n";
}
static void checkStackBayerPreview(Workspace& host,const QDir& dir){
    const auto source=dir.filePath("untagged-bayer.ser");
    QFile raw(source);
    require(raw.open(QIODevice::WriteOnly),"create untagged Bayer recording");
    QByteArray header(178,'\0');header.replace(0,14,"LUCAM-RECORDER");
    header[26]=64;header[30]=64;header[34]=8;header[38]=3;
    raw.write(header);
    for(int frame=0;frame<3;++frame){
        QByteArray pixels(64*64,'\0');
        const int cfa[]={180,100,100,40};
        for(int y=0;y<64;++y)for(int x=0;x<64;++x)
            pixels[y*64+x]=char(cfa[(y%2)*2+x%2]+5*frame);
        raw.write(pixels);
    }
    raw.close();

    host.show();
    auto* script=host.openTool(*findTool("script-as4"),{},source);
    auto* view=script->findChild<QMdiSubWindow*>("stackPreview");
    auto* picture=dynamic_cast<ImageView*>(view->findChild<QWidget*>("previewPicture"));
    auto* pattern=script->findChild<QComboBox*>("value_color");
    auto* frame=script->findChild<QSpinBox*>("previewFrameNumber");
    require(pattern&&picture&&frame,"missing live color preview controls");
    auto pixel=[&]{return picture->currentFrame().pixelColor(32,32);};
    until([&]{return view->property("loaded").toBool()&&frame->maximum()==3;});
    frame->setValue(2);
    until([&]{return view->property("sequenceFrame").toInt()==1;});
    require(pixel()==QColor(185,185,185),"automatic preview guessed an untagged pattern");
    picture->zoomBy(2.,picture->rect().center());const auto zoom=picture->zoom();
    QElapsedTimer delay;delay.start();
    pattern->setCurrentIndex(pattern->findText("Bayer RGGB"));
    while(pixel()!=QColor(185,105,45)&&delay.elapsed()<1500){
        QApplication::processEvents();
        QThread::msleep(5);
    }
    require(pixel()==QColor(185,105,45),"Bayer RGGB did not debayer the current frame");
    pattern->setCurrentIndex(pattern->findText("Bayer GRBG"));
    pattern->setCurrentIndex(pattern->findText("Bayer BGGR"));
    until([&]{return pixel()==QColor(45,105,185);});
    pattern->setCurrentIndex(pattern->findText("单通道"));
    until([&]{return pixel()==QColor(185,185,185);});
    require(frame->value()==2&&picture->zoom()==zoom&&!QFileInfo::exists(host.resultsDir),
            "color preview changed frames or zoom or started a processing job");

    auto* stages=script->findChild<QTabWidget*>("scriptStages");
    auto* sampling=script->findChild<QLabel*>("stackSamplingMode");
    auto* scale=script->findChild<QComboBox*>("value_scale");
    auto* blur=script->findChild<QDoubleSpinBox*>("value_blur-x");
    auto* cfa=script->findChild<QButtonGroup*>("value_cfa-rgb-align");
    auto* recenter=script->findChild<QButtonGroup*>("value_drizzle-recenter");
    require(stages&&sampling&&scale&&blur&&cfa,"missing stack sampling or Bayer correction controls");
    stages->setCurrentIndex(2);
    require(sampling->isVisible()&&sampling->text()=="普通叠加 · 1×","1x stack was not identified as ordinary stacking");
    scale->setCurrentIndex(scale->findData("2"));
    until([&]{return sampling->text()=="单通道 Drizzle";});
    pattern->setCurrentIndex(pattern->findData("rggb"));
    until([&]{return sampling->text()=="Bayer Drizzle · RGGB";});
    require(cfa->button(1)->isVisible()&&cfa->button(1)->isEnabled()&&cfa->button(0)->isChecked(),
            "Bayer correction should be available and opt-in");
    require(recenter&&recenter->button(1)->isVisible()&&recenter->button(1)->isEnabled()&&
            recenter->button(0)->isChecked(),"Bayer recentering should be available and opt-in");
    recenter->button(1)->click();
    cfa->button(1)->click();
    const auto selected=request(script);
    const auto stagesForBayer=workflowStages({findTool("script-as4"),selected->values});
    const auto& projection=stagesForBayer.back().process;
    const auto flags=argumentsFor(*projection.tool,source,{},projection.values);
    require(flags.contains("--cfa-rgb-align")&&flags.contains("--drizzle-recenter"),
            "The stack script lost a Bayer correction before projection");
    blur->setValue(.5);
    until([&]{return sampling->text()=="RGB Drizzle · 逐帧解码";});
    require(!cfa->button(1)->isEnabled()&&cfa->button(0)->isEnabled(),"RGB Drizzle accepted the raw Bayer correction control");
    require(!recenter->button(1)->isEnabled(),"RGB Drizzle accepted Bayer recentering");
    recenter->button(0)->click();
    cfa->button(0)->click();
    require(!cfa->button(1)->isVisible(),"unused Bayer correction should be hidden for RGB Drizzle");
    blur->setValue(0);
    pattern->setCurrentIndex(pattern->findData("bggr"));
    until([&]{return sampling->text()=="Bayer Drizzle · BGGR";});
    scale->setCurrentIndex(scale->findData("1"));
    require(sampling->text()=="普通叠加 · 1×"&&!QFileInfo::exists(host.resultsDir),
            "inspecting the actual stack method wrote a processing result");
}

static void checkInlineStackReview(Workspace& host,const QDir& dir){
    const auto source=dir.filePath("review.ser");
    QFile raw(source);require(raw.open(QIODevice::WriteOnly),"create timed stack review input");
    QByteArray header(178,'\0');header.replace(0,14,"LUCAM-RECORDER");
    header[26]=96;header[30]=96;header[34]=8;header[38]=8;
    raw.write(header);
    const quint64 epoch=638886534561234567ULL;
    for(int frame=0;frame<8;++frame){
        QByteArray pixels(96*96,4);
        for(int y=0;y<96;++y)for(int x=0;x<96;++x)if(std::hypot(x-48-frame%2,y-48)<30)
            pixels[y*96+x]=char(120+int(50*std::sin(.45*y)+25*std::cos(.4*x))+frame);
        raw.write(pixels);
    }
    QDataStream times(&raw);times.setByteOrder(QDataStream::LittleEndian);
    for(int frame=0;frame<8;++frame)times<<quint64(epoch+frame*1000000);
    raw.close();

    host.show();auto* script=host.openTool(*findTool("script-as4"),{{"percent",100}},source);
    auto* view=script->findChild<QMdiSubWindow*>("stackPreview");
    auto* desk=host.findChild<QMdiArea*>();auto* run=script->findChild<QPushButton*>("run");
    auto* review=script->findChild<QTableView*>("stackFrameList");
    auto* reviewPages=script->findChild<QTabWidget*>("stackFrameReview");
    auto* stages=script->findChild<QTabWidget*>("scriptStages");
    auto* curve=script->findChild<QWidget*>("qualityPlot");
    auto* percent=script->findChild<QDoubleSpinBox*>("value_percent");
    auto* exclude=script->findChild<QPushButton*>("stackExcludeFrame");
    auto* counts=script->findChild<QLabel*>("stackFrameCounts");
    auto* ranking=script->findChild<FileParameter*>("file_ranking");
    require(view&&desk&&run&&review&&reviewPages&&stages&&curve&&percent&&exclude&&counts&&ranking,
            "stack workspace is missing frame selection");
    until([&]{return view->property("loaded").toBool();});
    const int windowCount=desk->subWindowList().size();
    stages->setCurrentIndex(1);
    const bool waitedForScores=!percent->isEnabled();
    until([&]{return run->isEnabled()&&review->model()->rowCount()==8&&curve->isVisible();},std::source_location::current(),5000);
    require(waitedForScores&&percent->isEnabled()&&reviewPages->currentWidget()==curve,
            "retention was editable before the real quality curve, or the curve was not shown first");
    require(desk->subWindowList().size()==windowCount&&stages->currentIndex()==1,
            "analysis opened a separate workspace or failed to show frame selection");
    require(script->findChild<QWidget*>("stackQualityFrame")->isVisible()&&counts->text().contains("预计叠加 8 帧"),
            "analysis did not retain the image or report the expected selection");
    const auto report=ranking->path();require(QFileInfo(report).isFile(),"inline analysis is missing its reusable report");
    stages->setCurrentIndex(0);stages->setCurrentIndex(1);
    percent->setValue(50);
    require(ranking->path()==report&&counts->text().contains("预计叠加 4 帧")&&reviewPages->currentWidget()==curve,
            "changing retention or revisiting the selection page lost the current quality curve");
    percent->setValue(100);
    reviewPages->setCurrentWidget(review);
    const auto row=review->model()->index(4,0);
    const int discarded=review->model()->data(row).toInt()-1;
    review->setCurrentIndex(row);
    until([&]{return script->findChild<QWidget*>("stackQualityFrame")->property("frameNumber").toInt()==discarded+1;});
    exclude->click();
    require(counts->text().contains("候选 7 帧")&&counts->text().contains("预计叠加 7 帧")&&
            review->model()->data(review->model()->index(4,2))=="已剔除",
            "marking a frame did not update the displayed candidates");
    percent->setValue(70); // Keep 5 of 7, skipping the excluded rank 5.
    script->findChild<QPushButton*>("qualityJumpCut")->click();
    require(review->currentIndex().row()==5,"The retention boundary still includes a discarded frame");
    review->setCurrentIndex(row);
    percent->setValue(100);
    script->findChild<QPushButton*>("stackRestoreFrames")->click();
    require(counts->text().contains("候选 8 帧"),"restore did not return the frame to the selection");
    exclude->click();
    run->click();until([&]{return script->property("completed").toBool();});
    QDir results(host.resultsDir);
    require(results.entryList({"*-analyze-*"},QDir::Dirs).size()==1,"stack reanalyzed instead of using the reviewed ranking");
    const auto exports=results.entryList({"*-ranked-export-*"},QDir::Dirs);
    require(exports.size()==1,"global stack did not export the selected frames");
    QDir exportJob(results.filePath(exports.front()));const auto output=exportJob.entryList({"*.ser"},QDir::Files);
    require(output.size()==1,"selected recording missing");
    const sms::SerReader selected(exportJob.filePath(output.front()).toStdWString());
    require(selected.info.frames==7,"excluded frame reached the global stack");
    for(uint32_t i=0;i<selected.info.frames;++i)
        require(selected.timestamp(i)!=epoch+discarded*1000000,"global stack exported the excluded source frame");

    auto* selection=script->findChild<QButtonGroup*>("value_selection");
    for(auto* button:selection->buttons())if(button->text()=="对齐点局部择优")button->click();
    require(counts->text().contains("每个对齐点保留"),"local mode presented a global cutoff");
    run->click();until([&]{return script->property("completed").toBool();});
    const auto localResult=script->findChild<QPushButton*>("stackResultView")->property("path").toString();
    const auto stack=recipe(QFileInfo(localResult).absolutePath())["parameters"].toObject();
    require(stack["excluded"].toArray().size()==1&&stack["excluded"].toArray().at(0).toInt()==discarded,
            "local stack lost the original frame index");
    const QFileInfo localFile(localResult);
    QFile localReport(localFile.dir().filePath(localFile.completeBaseName()+".json"));
    require(localReport.open(QIODevice::ReadOnly)&&QJsonDocument::fromJson(localReport.readAll()).object()["evaluated_frames"].toInt()==7,
            "local registration evaluated the manually excluded frame");
    script->findChild<QDoubleSpinBox*>("value_last")->setValue(6);
    require(ranking->path().isEmpty()&&review->model()->rowCount()==0,"changing the frame range kept a stale ranking");
}

static void writePlanetSequence(const QString& source){
    require(QDir().mkpath(source),"create script sequence");
    for(int k=0;k<12;++k){
        QImage frame(96,96,QImage::Format_RGB32);
        for(int y=0;y<96;++y)for(int x=0;x<96;++x){
            const int v=std::hypot(x-48-k%2,y-48)<30?int(120+50*std::sin(.45*y)+25*std::cos(.4*x)):4;
            frame.setPixel(x,y,qRgb(v,v/2,v/3));
        }
        require(frame.save(QDir(source).filePath(QString("%1.png").arg(k,2,10,QChar('0')))),"write script fixture");
    }
}
static void scriptShot(QWidget* w,const QString& name);
static void checkEmbeddedStackAp(QMdiSubWindow* script,QListWidget* stages){
    auto* editor=script->findChild<QWidget*>("stackAlignmentView");
    require(editor&&!editor->property("loaded").toBool(),"AP reference ran before the alignment page opened");
    stages->setCurrentRow(2);
    until([&]{return editor->property("loaded").toBool()&&editor->property("apCount").isValid();});
    const auto reference=editor->property("apReference").toString();
    const int initial=editor->property("apCount").toInt();
    require(initial>0&&QFileInfo(reference).isFile()&&editor->property("apCoverage").toDouble()>0,
            "embedded AP reference, coverage, or automatic points missing");
    auto* picture=dynamic_cast<ImageView*>(editor->findChild<QWidget*>("stackApPicture"));
    auto* reset=editor->findChild<QPushButton*>("stackApReset");
    auto* threshold=script->findChild<QSlider*>("slider_ap-brightness");
    auto* points=script->findChild<FileParameter*>("file_aps");
    require(picture&&picture->isVisible()&&reset&&threshold&&points,"embedded AP controls missing");
    auto* boxes=editor->findChild<QCheckBox*>("stackApOutlines");
    auto* undo=editor->findChild<QToolButton*>("stackApUndo");
    auto* redo=editor->findChild<QToolButton*>("stackApRedo");
    auto* mode=editor->findChild<QComboBox*>("stackApMode");
    require(boxes&&boxes->isChecked()&&mode&&undo&&redo&&!undo->isEnabled(),"APs must start as squares");
    auto overlay=picture->grab().toImage();
    boxes->click();require(overlay!=picture->grab().toImage(),"AP footprint not painted");boxes->click();
    QTest::keyPress(picture,Qt::Key_Space);
    require(overlay!=picture->grab().toImage(),"hold to hide markers did not show the raw image");
    QTest::keyRelease(picture,Qt::Key_Space);
    require(overlay==picture->grab().toImage(),"AP overlay lost after key release");
    const auto fit=picture->zoom();
    editor->findChild<QToolButton*>("stackApZoomIn")->click();
    require(picture->zoom()>fit,"AP zoom in");
    editor->findChild<QToolButton*>("stackApFit")->click();
    require(picture->fitting(),"AP fit");
    scriptShot(script,"stack-aps");
    const int original=threshold->value();
    threshold->setSliderDown(true);threshold->setSliderPosition(threshold->maximum());
    until([&]{return editor->property("apCount").isValid()&&editor->property("apCount").toInt()==0;});
    require(editor->property("apReference")==reference&&threshold->isSliderDown(),
            "embedded AP update reran the reference or blocked until release");
    threshold->setSliderDown(false);
    const auto rect=picture->imageRect();
    const auto start=rect.center(),end=start+QPointF(rect.width()*.12,rect.height()*.10);
    auto send=[&](QEvent::Type type,QPointF pos,Qt::MouseButton button,Qt::MouseButtons held){
        QMouseEvent event(type,pos,picture->mapToGlobal(pos),button,held,Qt::NoModifier);
        QApplication::sendEvent(picture,&event);
    };
    send(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
    send(QEvent::MouseButtonRelease,start,Qt::LeftButton,Qt::NoButton);
    require(reset->isEnabled()&&!points->path().isEmpty()&&request(script)->values["aps"]==points->path(),
            "embedded AP insertion missing from run parameters");
    const auto first=points->path();
    const auto added=sms::readAPs(first.toStdWString());
    send(QEvent::MouseMove,start,Qt::NoButton,Qt::NoButton);
    require(added.size()==1&&editor->property("hoverAp").toRect().size()==QSize(added[0].size,added[0].size),
            "hover square did not use the saved AP side length");
    send(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
    send(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);
    QTest::keyClick(picture,Qt::Key_Escape);
    send(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton);
    require(points->path()==first,"Esc failed to cancel the move");
    send(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
    send(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);
    require(points->path()==first,"embedded AP drag committed before release");
    send(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton);
    const auto moved=sms::readAPs(points->path().toStdWString());
    require(added.size()==1&&moved.size()==1&&added.front().x!=moved.front().x,"embedded AP move failed");
    const auto second=points->path();
    QTest::keyClick(picture,Qt::Key_Z,Qt::ControlModifier);
    until([&]{return points->path()==first&&editor->property("loaded").toBool();});
    require(redo->isEnabled(),"AP redo disabled");
    redo->click();until([&]{return points->path()==second&&editor->property("loaded").toBool();});
    mode->setCurrentIndex(2);
    send(QEvent::MouseButtonPress,end-QPointF(10,10),Qt::LeftButton,Qt::LeftButton);
    send(QEvent::MouseButtonRelease,end+QPointF(10,10),Qt::LeftButton,Qt::NoButton);
    require(editor->property("apCount").toInt()==0,"area delete did not use AP center");
    undo->click();until([&]{return points->path()==second&&editor->property("loaded").toBool();});
    mode->setCurrentIndex(1);
    send(QEvent::MouseButtonPress,rect.topLeft()+QPointF(2,2),Qt::LeftButton,Qt::LeftButton);
    send(QEvent::MouseButtonRelease,rect.bottomRight()-QPointF(2,2),Qt::LeftButton,Qt::NoButton);
    require(editor->property("apCount").toInt()>1,"area densification did not add APs");
    undo->click();until([&]{return points->path()==second&&editor->property("loaded").toBool();});
    mode->setCurrentIndex(0);
    send(QEvent::MouseButtonPress,end,Qt::RightButton,Qt::RightButton);
    send(QEvent::MouseButtonRelease,end,Qt::RightButton,Qt::NoButton);
    require(editor->property("apCount").toInt()==0,"embedded AP delete failed");
    reset->click();threshold->setValue(original);
    until([&]{return points->path().isEmpty()&&editor->property("apCount").toInt()==initial;});
    require(!reset->isEnabled()&&request(script)->values["aps"].toString().isEmpty()&&
            editor->property("apReference")==reference,"AP reset did not restore automatic stacking");
    stages->setCurrentRow(0);
}

static void checkEmbeddedStackQuality(Workspace& host,const QString& source){
    // A different range from the formal stack tests the Analyze action itself.
    auto* panel=host.openTool(*findTool("script-as4"),{{"first",2},{"last",9},{"percent",50.}},source);
    auto* stages=panel->findChild<QListWidget*>("stackWorkflowSteps");
    auto* review=panel->findChild<QWidget*>("stackQualityReview");
    auto* picture=panel->findChild<QWidget*>("stackQualityFrame");
    auto* analyze=panel->findChild<QPushButton*>("scriptAnalyze");
    require(stages&&review&&analyze&&picture,"embedded ranking controls missing");
    analyze->click();
    until([&]{return panel->property("qualityLoaded").toBool();});
    auto* plot=review->findChild<QWidget*>("qualityPlot");
    auto* slider=review->findChild<QSlider*>("qualityPosition");
    auto* order=review->findChild<QComboBox*>("qualityOrder");
    auto* use=review->findChild<QPushButton*>("useQualityRank");
    auto* selection=panel->findChild<QButtonGroup*>("value_selection");
    require(stages->currentRow()==1&&plot&&plot->isVisible()&&slider&&slider->maximum()==8&&order&&use&&selection,
            "Analyze did not show the selected 8-frame quality curve in the script");
    QTest::mouseClick(plot,Qt::LeftButton,{},QPoint(plot->width()-2,plot->height()/2));
    require(slider->value()==8,"click on quality plot did not select the last rank");
    const QPointF location=plot->rect().center();
    QMouseEvent hover(QEvent::MouseMove,location,plot->mapToGlobal(location),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(plot,&hover);
    require(plot->property("hoverRank").toInt()>0&&plot->property("hoverRank").toInt()<8&&
            review->property("selectedRank")==8,"hover changed the quality selection");
    QEvent leave(QEvent::Leave);QApplication::sendEvent(plot,&leave);
    require(!plot->property("hoverFrame").isValid(),"quality hover not cleared");
    QTest::keyClick(plot,Qt::Key_Home);QTest::keyClick(plot,Qt::Key_Right);
    require(slider->value()==2,"keyboard quality selection");
    slider->setSliderDown(true);slider->setSliderPosition(3);
    const int active=review->property("selectedFrame").toInt();
    until([&]{return picture->property("loaded").toBool()&&picture->property("frameNumber").toInt()==active;});
    require(active>=3&&active<=10&&slider->isSliderDown(),"rank preview used a relative or stale frame");
    scriptShot(panel,"stack-quality");
    slider->setSliderDown(false);order->setCurrentIndex(1);
    require(slider->value()==active-2&&review->property("selectedFrame").toInt()==active,
            "changing sort order lost the selected source frame");
    use->click();
    require(request(panel)->values["top"].toInt()==3&&review->property("retainedFrames").toInt()==3,
            "global retention used the sequence position instead of the quality rank");
    auto* jump=review->findChild<QPushButton*>("qualityJumpCut");
    require(jump&&jump->isEnabled(),"global quality cutoff disabled");
    slider->setValue(1);jump->click();
    require(review->property("selectedRank")==3,"cannot locate global cutoff by capture order");
    selection->button(1)->click();
    require(request(panel)->values["selection"]=="对齐点局部择优"&&review->property("retainedFrames").toInt()==0,
            "local AP selection incorrectly retained a single global cut");
    require(!jump->isEnabled()&&!review->property("cutoffQuality").isValid(),"local AP should have no global cutoff");
    selection->button(0)->click();
    auto* pct=review->findChild<QAction*>("qualityKeep25");require(pct,"quality percentage shortcut");
    pct->trigger();
    require(request(panel)->values["top"].toInt()==0&&review->property("retainedFrames").toInt()==2,
            "percentage did not replace manual frame count");
}

void checkStackToFinishing(Workspace&,QMdiSubWindow*);
static void checkStackScript(Workspace& host,const QDir& dir,const QStringList& args){
    QString source=args.value(2);
    if(source.isEmpty()){
        source=dir.filePath("planet");require(QDir().mkpath(source),"create script sequence");
        for(int k=0;k<12;++k){
            QImage frame(96,96,QImage::Format_RGB32);
            for(int y=0;y<96;++y)for(int x=0;x<96;++x){
                const int v=std::hypot(x-48-k%2,y-48)<30?int(120+50*std::sin(.45*y)+25*std::cos(.4*x)):4;
                frame.setPixel(x,y,qRgb(v,v/2,v/3));
            }
            require(frame.save(QDir(source).filePath(QString("%1.png").arg(k,2,10,QChar('0')))),"write script fixture");
        }
    }
    source=QFileInfo(source).absoluteFilePath();
    if(!args.value(4).isEmpty())host.resultsDir=args[4];
    host.show();host.openAsset(source);auto* recording=asset(host,source);require(recording,"script input document");
    auto* script=host.openTool(*findTool("script-as4"),{{"last",11},{"percent",50.}},source);
    auto* tabs=script->findChild<QTabWidget*>("scriptStages");
    auto* stages=script->findChild<QListWidget*>("stackWorkflowSteps");
    require(tabs&&stages&&stages->count()==5&&tabs->count()==5&&tabs->tabText(0)=="素材与标定"&&
        tabs->tabText(1)=="质量与参考帧"&&tabs->tabText(2)=="对齐与叠加"&&tabs->tabText(3)=="高级与校正"&&
        tabs->tabText(4)=="追加处理","script panels missing");
    for(int i=0;i<tabs->count();++i)require(!tabs->tabIcon(i).isNull()&&!stages->item(i)->icon().isNull(),
                                          "missing script stage icon");
    stages->setCurrentRow(4);
    require(tabs->currentIndex()==4,"workflow navigation did not open the post-processing page");
    stages->setCurrentRow(0);
    require(tabs->widget(0)->findChild<QWidget*>("open_dark")&&tabs->widget(0)->findChild<QWidget*>("open_flat")&&
        tabs->widget(0)->findChild<QWidget*>("open_defect-map")&&tabs->widget(1)->findChild<QWidget*>("value_pre-gain")&&
        tabs->widget(2)->findChild<QButtonGroup*>("value_stack-output")&&tabs->widget(3)->findChild<QWidget*>("value_sigma-clip"),
        "stack script parameters are in the wrong tabs");
    if(args.size()==2){
        auto* toggle=script->findChild<QPushButton*>("previewButton");
        toggle->click();
        auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
        until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize").toSize()==QSize(96,96);});
        auto* crop=host.openTool(*findTool("crop"),{{"crop-width",48},{"crop-height",44}});
        auto* cropPreview=crop->findChild<QPushButton*>("previewButton");cropPreview->click();
        until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize").toSize()==QSize(48,44);});
        require(!QFileInfo::exists(host.resultsDir)&&host.assets().size()==1,"script preview published production results");
        cropPreview->click();toggle->click();
        auto* animation=host.openTool(*findTool("animate"),{{"format","gif"},{"mode","none"}},source);
        auto* animatedPreview=animation->findChild<QPushButton*>("previewButton");animatedPreview->click();
        until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize").toSize()==QSize(96,96);});
        require(!QFileInfo::exists(host.resultsDir),"animation preview wrote to the results folder");
        animatedPreview->click();
    }
    checkEmbeddedStackAp(script,stages);
    require(drop(request(script).get(),recording),"script drop on sequence");
    until([&]{return script->property("completed").toBool();});
    const auto raw=host.selectedAsset();require(raw.endsWith(".tif",Qt::CaseInsensitive)&&isImage(raw),"missing stacked TIFF");
    require(recipe(QFileInfo(raw).absolutePath())["parameters"].toObject()["edge-aps"] == "启用",
        "Stacking script did not pass its default edge alignment setting");
    auto jobs=[&](const QString& id){return QDir(host.resultsDir).entryList({"*-"+id+"-*"},QDir::Dirs,QDir::Name);};
    require(jobs("analyze").size()==1&&jobs("ranked-export").size()==1&&jobs("stack").size()==1,"global ranking stages");
    const QDir exportJob(QDir(host.resultsDir).filePath(jobs("ranked-export").front()));
    const auto exports=exportJob.entryList({"*_ranked-export.ser"},QDir::Files);
    require(exports.size()==1,"script did not retain the input name in its ranked export");
    QFile selected(exportJob.filePath(exports.front()));
    require(selected.open(QIODevice::ReadOnly)&&selected.read(42).at(38)==6,"wrong number of selected script frames");selected.close();
    auto* image=asset(host,raw);require(!drop(request(script).get(),image),"script accepted single image");
    const auto ranking=args.value(3,QDir(host.resultsDir).filePath(jobs("analyze").front()+"/analyze/analysis.json"));
    auto* desk=host.findChild<QMdiArea*>();host.openAsset(ranking);auto* review=desk->activeSubWindow();
    until([&]{return review->property("loaded").toBool();});
    review->findChild<QDoubleSpinBox*>("value_percent")->setValue(args.size()>3?30.:50.);
    auto result=dragPayload(review);
    auto* exporter=host.openTool(*findTool("ranked-export"),{{"top",3}});
    require(dropAt(result.get(),exporter->widget()),"existing quality export did not accept review");
    require(dropAt(result.get(),script->widget()),"script did not accept ranking");
    require(QFileInfo(script->findChild<AssetInput*>("input")->path())==QFileInfo(source),"script lost recording");
    auto* chain=host.openTool(*findTool("process-container"));auto* list=chain->findChild<QListWidget*>();
    require(dropAt(request(script).get(),list->viewport())&&list->count()==1,"script not preserved as a container step");
    clickRow(list,0);auto* editor=desk->activeSubWindow();
    require(editor->findChild<QTabWidget*>("scriptStages")&&request(editor)->values["ranking"]==request(script)->values["ranking"],"lost script editor or parameters");
    auto* scales=editor->findChild<QComboBox*>("value_scale");
    scales->setCurrentIndex(scales->findData("1.5"));
    require(request(chain)->steps.front().values["scale"]=="1.5","script preset edit not saved");
    auto* next=host.openTool(*findTool("menu-invert"));
    require(dropAt(request(next).get(),list->viewport()),"cannot add downstream process");
    if(args.size()==2){
        desk->setActiveSubWindow(recording);
        auto* previewAction=chain->findChild<QPushButton*>("previewChain");previewAction->click();
        auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
        until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize").toSize()==QSize(144,144);});
        require(jobs("analyze").size()==1&&jobs("ranked-export").size()==1&&jobs("drizzle").isEmpty(),
                "container preview published intermediate jobs");
        previewAction->click();
    }
    require(drop(request(chain).get(),recording),"script chain drop rejected");
    until([&]{return chain->widget()->property("completed").toBool()||chain->findChild<QLabel*>("containerState")->text().contains("失败 1");},
          std::source_location::current(),args.size()>3?600000:15000);
    require(chain->widget()->property("completed").toBool(),"stacking script chain failed");
    const auto final=host.selectedAsset();require(isImage(final)&&recipe(final)["tool"]=="menu-invert","script result did not reach next step");
    require(jobs("analyze").size()==1&&jobs("ranked-export").size()==2&&jobs("drizzle").size()==1,"saved ranking not reused by nested script");
    const QFileInfo drizzled(recipe(final)["input"].toString());
    QFile drizzleReport(drizzled.dir().filePath(drizzled.completeBaseName()+".json"));
    require(drizzleReport.open(QIODevice::ReadOnly),"missing script Drizzle report");
    const auto kernel=QJsonDocument::fromJson(drizzleReport.readAll()).object()["drizzle"].toObject();
    require(kernel["method"]=="astrodrizzle-studio"&&kernel["kernel"]=="gaussian","nested script did not run the AstroDrizzle kernel");
    QString error;const auto file=dir.filePath("script.ppworkspace");
    require(host.saveWorkspace(file,error),"could not save script workspace");
    Workspace restored(dir.filePath("restored.ini"));
    require(restored.loadWorkspace(file,error),"cannot restore script workspace");
    QMdiSubWindow* restoredChain=nullptr;
    for(auto* window:restored.findChild<QMdiArea*>()->subWindowList())
        if(window->widget()->objectName()=="process-container")restoredChain=window;
    require(restoredChain&&request(restoredChain)->steps.size()==2,"restored script chain lost steps");
    const auto restoredStep=request(restoredChain)->steps.front();
    require(restoredStep.tool->id=="script-as4"&&restoredStep.values["scale"]=="1.5"&&
            QFileInfo(restoredStep.values["ranking"].toString())==QFileInfo(request(editor)->values["ranking"].toString()),"script preset or record path did not round-trip");
    for(auto* action:script->findChildren<QAction*>())if(action->text().contains("局部择优"))action->trigger();
    require(request(script)->values["selection"]=="对齐点局部择优"&&request(script)->values["ranking"].toString().isEmpty(),"local preset retained ranking");
    script->findChild<AssetInput*>("input")->setPath(source);
    script->findChild<QPushButton*>("run")->click();until([&]{return script->property("completed").toBool();});
    require(jobs("ranked-export").size()==2&&jobs("stack").size()==2,"unexpected local stacking stages");
    if(args.size()==2)checkStackToFinishing(host,script);
    if(args.size()>3){
        review->findChild<QPushButton*>("qualityExport")->click();
        until([&]{return review->property("completed").toBool();});
        QFile ser(host.selectedAsset());
        require(ser.open(QIODevice::ReadOnly)&&ser.seek(38),"could not read direct quality export");
        QDataStream header(&ser);header.setByteOrder(QDataStream::LittleEndian);
        quint32 frames=0;header>>frames;require(frames==1021,"wrong frame count for observed quality report");
        std::cout<<"Direct ranked export: "<<frames<<" frames\n";
    }
    checkEmbeddedStackQuality(host,source);
    std::cout<<"Stacked image: "<<raw.toStdString()<<"\nRanked drizzle image: "<<recipe(final)["input"].toString().toStdString()<<"\n";
}

static void checkDrizzleWorkflow(Workspace& host,const QDir& scratch,const QStringList& args){
    const bool observed=!args.value(2).isEmpty();
    auto source=args.value(2);
    if(!observed){
        source=scratch.filePath("drizzle-source");
        require(QDir().mkpath(source),"create test sequence");
        for(int i=0;i<8;++i){
            QImage image(64,52,QImage::Format_Grayscale8);
            for(int y=0;y<image.height();++y)for(int x=0;x<image.width();++x){
                const double px=x-32-.3*i,py=y-26+.2*i;
                image.scanLine(y)[x]=uchar(4+std::exp(-(px*px+py*py)/180)*(130+60*std::cos(px*.4)));
            }
            require(image.save(QDir(source).filePath(QString("frame%1.png").arg(i))),"save test frame");
        }
    }
    if(!args.value(3).isEmpty())host.resultsDir=args[3];
    source=QFileInfo(source).absoluteFilePath();
    host.show();host.openAsset(source);
    const QVariantMap common{{"drizzle-kernel","gaussian"},{"drizzle-sigma",.55},{"percent",30},{"ap-size",24},
        {"ap-brightness",.031},{"ap-contrast",.0018},{"ap-center-brightness",.027},
        {"preview-range","完整帧范围"},
        {"last",observed?95:7},{"stack-output","浮点 FITS（含可用 UTC）"}};
    auto standalone=common;standalone["drizzle"]="2.5";
    auto script=common;script["scale"]="2.5";script["selection"]="对齐点局部择优";
    auto run=[&](const QString& id,const QVariantMap& settings,bool preview,bool edit=false){
        const int jobTimeout=observed?180000:30000;
        auto* panel=host.openTool(*findTool(id),settings,source);
        auto* apButton=panel->findChild<QPushButton*>("previewAutomaticAp");
        require(apButton,"missing automatic AP preview");
        apButton->click();
        auto* shared=host.findChild<QMdiSubWindow*>("sharedPreview");
        until([&]{return shared&&shared->property("loaded").toBool()&&shared->property("apCount").isValid();},
              std::source_location::current(),jobTimeout);
        const int initialPoints=shared->property("apCount").toInt();
        const auto reference=shared->property("apReference").toString();
        require(initialPoints>0&&QFileInfo(reference).isFile(),"automatic AP preview has no reference or points");
        auto* outlines=shared->findChild<QCheckBox*>("automaticApOutlines");
        auto* picture=shared->findChild<QWidget*>("previewPicture");
        require(outlines&&outlines->isChecked(),"detached AP editor must default to boxes");
        const auto squares=picture->grab().toImage();
        outlines->click();
        require(picture->grab().toImage()!=squares,"hiding AP outlines did not update the reference overlay");
        outlines->click();
        for(const auto* name:{"slider_ap-brightness","slider_ap-contrast","slider_ap-center-brightness"}){
            auto* threshold=panel->findChild<QSlider*>(name);
            const auto original=threshold->value();
            threshold->setSliderDown(true);threshold->setSliderPosition(threshold->maximum());
            until([&]{return shared->property("apCount").isValid()&&shared->property("apCount").toInt()==0;});
            require(threshold->isSliderDown()&&shared->property("apReference").toString()==reference,
                    "threshold did not update before release on the same reference");
            threshold->setSliderPosition(original);threshold->setSliderDown(false);
            until([&]{return shared->property("apCount").toInt()==initialPoints;});
        }
        auto* size=panel->findChild<QSlider*>("slider_ap-size");
        const auto originalSize=size->value();
        size->setSliderDown(true);size->setSliderPosition(size->minimum());
        until([&]{return shared->property("apCount").toInt()!=initialPoints;});
        require(size->isSliderDown()&&shared->property("apReference").toString()==reference,
                "AP size did not update before release on the same reference");
        size->setSliderPosition(originalSize);size->setSliderDown(false);
        until([&]{return shared->property("apCount").toInt()==initialPoints;});
        QJsonArray expectedPoints;
        int expectedCount=initialPoints;
        if(edit){
            auto* asset=panel->findChild<AssetInput*>("input");
            asset->setPath(source,true);
            auto* pointsFile=panel->findChild<FileParameter*>("file_aps");
            auto* imageView=dynamic_cast<ImageView*>(shared->findChild<QWidget*>("previewPicture"));
            require(imageView,"AP preview image view missing");
            auto image=sms::readImage(reference.toStdWString());
            sms::Options options;options.apSize=24;options.apMinBrightness=.031f;options.apMinContrast=.0018f;
            options.apMinCenterBrightness=.027f;options.apCloseToEdge=true;
            const auto autos=sms::makeAPs(image,options);
            const QPoint removed(autos.front().x,autos.front().y);
            auto pos=[&](QPoint point){
                const auto rect=imageView->imageRect();
                return rect.topLeft()+QPointF((point.x()+.5)*rect.width()/image.w,(point.y()+.5)*rect.height()/image.h);
            };
            auto mouse=[&](QEvent::Type type,QPoint point,Qt::MouseButton button,Qt::MouseButtons held){
                const auto screen=pos(point);
                QMouseEvent event(type,screen,imageView->mapToGlobal(screen),button,held,Qt::NoModifier);
                QApplication::sendEvent(imageView,&event);
            };
            auto blank=[&](QPoint near){
                for(int y=4;y<image.h-4;++y)for(int x=4;x<image.w-4;++x){
                    QPoint candidate(x,y);
                    if((candidate-near).manhattanLength()<12)continue;
                    if(std::none_of(autos.cbegin(),autos.cend(),[&](const sms::AP& ap){
                        return QLineF(pos(candidate),pos({ap.x,ap.y})).length()<9.;
                    }))return candidate;
                }
                throw std::runtime_error("could not find free AP location");
            };
            const auto added=blank(removed),moved=blank(added);
            mouse(QEvent::MouseButtonPress,removed,Qt::RightButton,Qt::RightButton);
            mouse(QEvent::MouseButtonRelease,removed,Qt::RightButton,Qt::NoButton);
            auto reads=[&]{return sms::readAPs(pointsFile->path().toStdWString());};
            auto has=[](const std::vector<sms::AP>& list,QPoint p){
                return std::any_of(list.cbegin(),list.cend(),[p](const sms::AP& ap){return QPoint(ap.x,ap.y)==p;});
            };
            require(!pointsFile->path().isEmpty()&&!has(reads(),removed),"AP delete did not go into the process parameters");
            mouse(QEvent::MouseButtonPress,added,Qt::LeftButton,Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease,added,Qt::LeftButton,Qt::NoButton);
            require(has(reads(),added),"AP insertion did not go into the process parameters");
            const auto afterClick=pointsFile->path();
            mouse(QEvent::MouseButtonPress,added,Qt::LeftButton,Qt::LeftButton);
            mouse(QEvent::MouseMove,moved,Qt::NoButton,Qt::LeftButton);
            require(pointsFile->path()==afterClick&&has(reads(),added),"AP drag must commit on release");
            mouse(QEvent::MouseButtonRelease,moved,Qt::LeftButton,Qt::NoButton);
            const auto points=reads();
            require(!has(points,added)&&has(points,moved)&&!has(points,removed),"AP drag did not save the new coordinates");
            const auto committed=pointsFile->path();
            auto* inlineUndo=panel->findChild<QToolButton*>("stackApUndo");
            auto* detachedRedo=shared->findChild<QToolButton*>("apRedo");
            require(inlineUndo&&inlineUndo->isEnabled()&&detachedRedo,"AP edits missing from shared history");
            inlineUndo->click();
            until([&]{return pointsFile->path()==afterClick&&shared->property("loaded").toBool();});
            detachedRedo->click();
            until([&]{return pointsFile->path()==committed&&shared->property("loaded").toBool();});
            for(const auto& p:points)expectedPoints.append(QJsonArray{p.x,p.y,p.size});
            expectedCount=int(points.size());
            shared->close();apButton->click();
            until([&]{return shared->property("loaded").toBool()&&shared->property("apCount").isValid();});
            require(shared->property("apCount").toInt()==expectedCount,"edited AP list did not reload in the preview");
        }
        if(observed)std::cout<<id.toStdString()<<" AP "<<initialPoints<<" · "<<shared->windowTitle().toStdString()<<"\n";
        shared->close();
        if(preview){
            auto* toggle=panel->findChild<QPushButton*>("previewButton");toggle->click();
            auto* view=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return view&&view->property("loaded").toBool();},std::source_location::current(),jobTimeout);
            toggle->click();
        }
        panel->findChild<QPushButton*>("run")->click();
        until([&]{return panel->property("completed").toBool();},std::source_location::current(),jobTimeout);
        const QFileInfo result(host.selectedAsset());
        require(result.suffix()=="fits","Drizzle output isn't FITS");
        QFile metadata(result.dir().filePath(result.completeBaseName()+".json"));
        require(metadata.open(QIODevice::ReadOnly),"missing AstroDrizzle result report");
        const auto report=QJsonDocument::fromJson(metadata.readAll()).object();
        QFile analysis(result.dir().filePath("analysis.json"));
        require(analysis.open(QIODevice::ReadOnly),"missing AP analysis report");
        const auto record=QJsonDocument::fromJson(analysis.readAll()).object();
        const auto thresholds=record["processing"].toObject();
        const auto actualPoints=record["alignment_points"].toArray();
        require(actualPoints.size()==expectedCount,"full-range AP preview counts differ from the actual stack");
        if(edit)require(actualPoints==expectedPoints,"stack discarded edited AP coordinates or AP sizes");
        require(std::abs(thresholds["ap_min_brightness"].toDouble()-.031)<1e-6&&
                std::abs(thresholds["ap_min_contrast"].toDouble()-.0018)<1e-6&&
                std::abs(thresholds["ap_min_center_brightness"].toDouble()-.027)<1e-6,
                "requested automatic AP thresholds did not reach the stack engine");
        const auto drizzle=report["drizzle"].toObject();
        require(drizzle["method"]=="astrodrizzle-studio"&&drizzle["kernel"]=="gaussian"&&std::abs(drizzle["parameter"].toDouble()-.55)<1e-5,
                "requested kernel or sigma did not reach the stack engine");
        if(observed)require(!report["utc_midpoint"].toString().isEmpty(),"Drizzle lost SER observation UTC");
        else require(report["width"]==160&&report["height"]==130,"Drizzle output resolution does not match 2.5x");
        QFile fits(result.absoluteFilePath());
        require(fits.open(QIODevice::ReadOnly),"cannot read Drizzle FITS");
        if(observed)std::cout<<id.toStdString()<<" "<<result.filePath().toStdString()<<" "<<metadata.fileName().toStdString()<<"\n";
        if(edit){
            apButton->click();
            until([&]{return shared->property("loaded").toBool()&&shared->property("apCount").isValid();});
            shared->findChild<QPushButton*>("resetAutomaticAp")->click();
            until([&]{return panel->findChild<FileParameter*>("file_aps")->path().isEmpty()&&
                shared->findChild<QLabel*>("automaticApCount")->text().startsWith("自动 AP");});
            require(shared->property("apCount").toInt()==initialPoints,"reset did not restore automatic AP layout");
            shared->close();
        }
        return fits.readAll();
    };
    const auto individual=run("drizzle",standalone,true);
    require(run("script-as4",script,true)==individual,"standalone and AS4 selected different reconstruction pipelines");
    script["selection"]="全局排名选帧";
    run("script-as4",script,false,true);
}

static void runObservedScript(Workspace& host,const QString& presetPath){
    QFile preset(presetPath);
    require(preset.open(QIODevice::ReadOnly),"open observed stack preset");
    const auto record=QJsonDocument::fromJson(preset.readAll()).object();
    const auto path=record["input"].toString();
    host.resultsDir=record["results"].toString();
    host.show();host.openAsset(path);
    const auto params=record["parameters"].toObject().toVariantMap();
    auto* window=host.openTool(*findTool("script-as4"),params,path);
    window->findChild<AssetInput*>("input")->setPath(path,true);
    window->findChild<QPushButton*>("run")->click();
    until([&]{return window->property("completed").toBool();},std::source_location::current(),600000);
    std::cout<<host.selectedAsset().toStdString()<<"\n";
}

static void checkWorkspaceComfort(const QDir& dir){
    const auto config=dir.filePath("comfort.ini");
    Workspace host(config);host.show();
    auto* tool=host.openTool(*findTool("stretch"),{{"mid",.23},{"createCopy",false}});
    auto* mid=tool->findChild<QDoubleSpinBox*>("value_mid");
    auto* presets=tool->findChild<QToolButton*>("toolPresets")->menu();
    auto refill=[=]{emit presets->aboutToShow();};
    refill();
    bool toolNameSuggested=false;
    QTimer::singleShot(0,&host,[&]{
        if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){
            toolNameSuggested=dialog->textValue()==findTool("stretch")->name;
            dialog->setTextValue("木星柔和");dialog->accept();
        }
    });
    presets->findChild<QAction*>("saveToolPreset")->trigger();
    require(toolNameSuggested,"new preset did not suggest the tool name");
    tool->findChild<QPushButton*>("resetParameters")->click();
    tool->findChild<QCheckBox*>("createCopy")->setChecked(true);
    refill();
    auto* load=presets->findChild<QMenu*>("loadToolPreset");
    require(load->actions().size()==1&&load->actions().front()->text()=="木星柔和","named tool preset was not saved");
    load->actions().front()->trigger();
    require(std::abs(mid->value()-.23)<1e-8&&!tool->findChild<QCheckBox*>("createCopy")->isChecked(),"named preset did not restore parameters");
    bool lastNameSuggested=false;
    QTimer::singleShot(0,&host,[&]{
        if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){
            lastNameSuggested=dialog->textValue()=="木星柔和";dialog->reject();
        }
    });
    presets->findChild<QAction*>("saveToolPreset")->trigger();
    require(lastNameSuggested,"save did not suggest the last loaded preset");
    auto* other=host.openTool(*findTool("wavelet"));
    auto* otherMenu=other->findChild<QToolButton*>("toolPresets")->menu();
    emit otherMenu->aboutToShow();
    require(otherMenu->findChild<QMenu*>("loadToolPreset")->actions().isEmpty(),"preset leaked to another tool id");

    QImage fixture(8,8,QImage::Format_RGB32);fixture.fill(Qt::darkGray);
    QStringList paths;
    for(int i=0;i<12;++i){
        const auto path=dir.filePath(QString("recent %1.png").arg(i));
        require(fixture.save(path),"write recent asset");
        paths<<path;host.openAsset(path);
    }
    host.openAsset(paths[4]);
    auto* recent=host.findChild<QMenu*>("recentAssetFiles");
    emit recent->aboutToShow();
    require(recent->actions().front()->data()==paths[4]&&recent->actions().at(1)->data()==paths[11]&&recent->actions().size()==12,
        "recent asset order, deduplication or limit is wrong");
    QString error;
    const auto session=dir.filePath("Recent workspace.ppworkspace");
    require(host.saveWorkspace(session,error),"save recent workspace");
    QSettings(config,QSettings::IniFormat).sync();
    Workspace restored(config);
    auto* recentSessions=restored.findChild<QMenu*>("recentWorkspaceFiles");
    auto* restoredRecent=restored.findChild<QMenu*>("recentAssetFiles");
    require(recentSessions->actions().front()->data()==session&&restoredRecent->actions().front()->data()==paths[4],
        "recent file menus were not persisted");
    auto* same=restored.openTool(*findTool("stretch"));
    auto* sameMenu=same->findChild<QToolButton*>("toolPresets")->menu();emit sameMenu->aboutToShow();
    require(sameMenu->findChild<QMenu*>("loadToolPreset")->actions().size()==1,"named presets were not persisted");
    auto* deleteMenu=sameMenu->findChild<QMenu*>("deleteToolPreset");
    auto removePreset=[&](QMessageBox::StandardButton choice){
        bool asked=false;
        QTimer::singleShot(0,&restored,[&]{
            if(auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){
                asked=box->text().contains("木星柔和");box->button(choice)->click();
            }
        });
        deleteMenu->actions().front()->trigger();
        require(asked,"preset deletion did not ask for confirmation");
        emit sameMenu->aboutToShow();
    };
    removePreset(QMessageBox::Cancel);
    require(deleteMenu->actions().size()==1,"cancelling preset deletion changed the saved presets");
    removePreset(QMessageBox::Yes);
    emit sameMenu->aboutToShow();
    require(sameMenu->findChild<QMenu*>("loadToolPreset")->actions().isEmpty(),"named preset could not be deleted");
    restoredRecent->findChild<QAction*>("clearRecent")->trigger();emit restoredRecent->aboutToShow();
    require(restoredRecent->actions().size()==1&&!restoredRecent->actions().front()->isEnabled()&&
        recentSessions->actions().front()->data()==session,"clear recent affected the wrong menu");
    auto* quick=host.findChild<QToolButton*>("quickPrograms");quick->click();
    auto* programs=host.findChild<QListWidget*>("recentPrograms");
    require(programs->count()>0&&programs->item(0)->data(Qt::UserRole)=="wavelet","recent tools not updated in the quick section");
    auto invokeMenu=[&](const QString& menuName,const QString& actionName,const auto& popup){
        bool invoked=false;
        QTimer activation;activation.setSingleShot(true);
        QObject::connect(&activation,&QTimer::timeout,&host,[&]{
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if(!menu)return;
            if(menu->objectName()==menuName)
                if(auto* action=menu->findChild<QAction*>(actionName)){action->trigger();invoked=true;}
            menu->close();
        });
        activation.start(0);popup();
        require(invoked,"popup action was unavailable");
    };
    auto* library=host.findChild<QTreeWidget*>("processLibrary");
    auto* search=host.findChild<QLineEdit*>("processSearch");
    search->setText("rgb-shift");library->scrollToItem(library->currentItem());
    auto favorite=[&]{emit library->customContextMenuRequested(library->visualItemRect(library->currentItem()).center());};
    invokeMenu("programLibraryMenu","toggleProgramFavorite",favorite);
    auto* favorites=host.findChild<QListWidget*>("favoritePrograms");
    require(favorites->count()==1&&favorites->item(0)->data(Qt::UserRole)=="rgb-shift","library could not add a favorite");
    invokeMenu("programLibraryMenu","toggleProgramFavorite",favorite);
    require(favorites->count()==0&&library->topLevelItemCount()==12,"library could not remove a favorite independently of the categories");

    host.resultsDir=dir.filePath("shortcut-results");
    host.pin(*findTool("stretch"),{{"mid",.21}},"试算图标");
    auto* mdi=host.findChild<QMdiArea*>();
    const auto icons=mdi->viewport()->findChildren<QToolButton*>(QRegularExpression("^desktopShortcut-"),Qt::FindDirectChildrenOnly);
    const auto icon=std::find_if(icons.begin(),icons.end(),[](const auto* button){return button->toolTip()=="试算图标";});
    require(icon!=icons.end(),"desktop shortcut is missing");
    auto iconMenu=[&]{emit (*icon)->customContextMenuRequested((*icon)->rect().center());};
    invokeMenu("desktopIconMenu","editDesktopIcon",iconMenu);
    auto* edit=mdi->activeSubWindow();
    require(edit&&edit->findChild<QPushButton*>("updateDesktopIcon"),"desktop shortcut has no update control");
    edit->findChild<QDoubleSpinBox*>("value_mid")->setValue(.37);
    edit->findChild<QPushButton*>("updateDesktopIcon")->click();
    auto* target=asset(host,paths[4]);
    auto* picture=target->findChild<QWidget*>("picture");
    QMimeData mime;mime.setData(mimePin,(*icon)->objectName().toUtf8());
    const auto point=picture->rect().center();
    QDragEnterEvent enter(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::ControlModifier);
    QApplication::sendEvent(picture,&enter);
    QDropEvent drop(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::ControlModifier);
    QApplication::sendEvent(picture,&drop);
    require(enter.isAccepted()&&drop.isAccepted(),"Ctrl shortcut drop was rejected");
    until([&]{return host.selectedAsset().endsWith("stretch.fits");});
    require(std::abs(recipe(host.selectedAsset())["parameters"].toObject()["mid"].toDouble()-.37)<1e-8,
        "Ctrl shortcut did not run with the updated settings");
}

static void checkReleaseHelp(Workspace& host,const QDir& dir){
    QSettings settings(dir.filePath("settings.ini"),QSettings::IniFormat);
    QStringList defaults;
    for(const auto& pin:settings.value("pins").toList())defaults<<pin.toMap().value("id").toString();
    require(defaults==QStringList{"script-as4","script-derotation","wavelet","wiener","rgbalign","stretch"},
        "fresh workspace shortcuts are not the release defaults");
    auto checkDialog=[&](const QString& actionName,const QString& dialogName,const auto& inspect){
        auto* action=host.findChild<QAction*>(actionName);
        require(action,"release help action is missing");
        bool checked=false;
        QTimer inspectDialog;inspectDialog.setSingleShot(true);
        QObject::connect(&inspectDialog,&QTimer::timeout,&host,[&]{
            if(auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())){
                checked=dialog->objectName()==dialogName&&inspect(dialog);
                dialog->accept();
            }
        });
        inspectDialog.start(0);action->trigger();
        require(checked,"release help dialog is missing or incomplete");
    };
    checkDialog("shortcutGuide","shortcutGuideDialog",[](QDialog* dialog){
        const auto* guide=dialog->findChild<QTextBrowser*>("shortcutGuideText");
        if(!guide||!guide->isReadOnly())return false;
        const auto text=guide->toPlainText();
        for(const auto* key:{"Ctrl+K","Ctrl+A","Ctrl+S","Ctrl+Shift+S","Ctrl+Z","Ctrl+Y","1 / 0","+ / -","Space","Shift+拖选","Ctrl+拖拽桌面图标"})
            if(!text.contains(key))return false;
        return true;
    });
    checkDialog("aboutPlanetProcessing","aboutPlanetProcessingDialog",[&](QDialog* dialog){
        const auto* label=dialog->findChild<QLabel*>("aboutPlanetProcessingText");
        return label&&label->text().contains("PlanetProcessing "+QStringLiteral(PP_VERSION_STRING))&&label->text().contains("MIT")&&
            label->text().contains("第三方")&&host.windowTitle().contains(QStringLiteral(PP_VERSION_STRING))&&
            dialog->findChild<QPushButton*>("openLicense")&&dialog->findChild<QPushButton*>("openThirdPartyNotices");
    });
    require(host.findChild<QAction*>("quickStartGuide"),"quick start action was not installed");
    const auto saveAs=QKeySequence(Qt::CTRL|Qt::SHIFT|Qt::Key_S);
    int matching=0;
    for(auto* action:host.findChildren<QAction*>())if(action->shortcuts().contains(saveAs))++matching;
    require(matching==1,"workspace Save As shortcut is ambiguous");
}

static void scriptShot(QWidget* w,const QString& name){
    const auto dir=qEnvironmentVariable("PP_SCRIPT_SHOTS");
    if(!dir.isEmpty()){
        QApplication::processEvents();
        require(w->grab().save(QDir(dir).filePath(name+".png")),"save script capture");
    }
}

static void checkScriptStudio(Workspace& host,const QDir& dir,const QString& a){
    const auto write=[&](const QString& name,const QByteArray& data){
        QFile file(dir.filePath(name));require(file.open(QIODevice::WriteOnly)&&file.write(data)==data.size(),"script file");
        return file.fileName();
    };
    const auto json=write("flow.json",R"([{"id":"menu-invert","name":"反转亮度","values":{}},{"id":"wavelet","name":"小波锐化","values":{"hfGain":"120"}}])");
    const auto xml=write("tone.xml","<imppg><tone_curve smooth='false'>0;0;1;0.75;</tone_curve></imppg>");
    const auto lua=write("sample.lua","local im=imppg.load_image(PP_INPUT); im:multiply(0.7); return im");
    host.show();host.openAsset(a);auto* doc=asset(host,a);
    require(doc,"script studio source not opened");
    until([&]{return doc->property("loaded").toBool();});
    auto* usm=host.openTool(*findTool("unsharp"));
    auto* wavelet=host.openTool(*findTool("wavelet"),{{"hfGain",139}});
    auto* crop=host.openTool(*findTool("crop"),{{"crop-x",3},{"crop-y",5},{"crop-width",42},{"crop-height",32}});
    auto* preparation=host.openTool(*findTool("script-preprocess"));
    auto* prepSteps=preparation->findChild<QListWidget*>("sequenceScriptSteps");
    require(dropAt(request(crop).get(),preparation->widget())&&prepSteps->currentRow()==2&&
            request(preparation)->values["crop-width"]==42&&request(preparation)->values["use-crop"]=="启用",
            "crop instance did not configure the matching preprocessing stage");
    auto* bin=host.openTool(*findTool("menu-bin"),{{"factor",3}});
    require(dropAt(request(bin).get(),preparation->widget())&&prepSteps->currentRow()==3&&
            request(preparation)->values["bin-factor"]==3,"bin stage handoff");
    auto* sun=host.openTool(*findTool("script-solar-timelapse"));
    require(dropAt(request(crop).get(),sun->widget())&&request(sun)->values["enable-crop"]=="1"&&
            request(sun)->values["crop-x"]==3,"solar geometry handoff");
    auto* standalone=host.openTool(*findTool("stack"),{{"percent",27.},{"ap-size",48}});
    auto* stack=host.openTool(*findTool("script-as4"));
    require(dropAt(request(standalone).get(),stack->widget())&&request(stack)->values["percent"].toDouble()==27.&&
            request(stack)->values["selection"]=="对齐点局部择优","standalone stack handoff");
    auto* rotate=host.openTool(*findTool("script-derotation"));
    auto* measure=host.openTool(*findTool("derotation-calibrate"),{{"target","Mars"}});
    require(dropAt(request(measure).get(),rotate->widget())&&request(rotate)->values["target"]=="Mars",
            "calibration settings handoff");
    require(!dropAt(request(crop).get(),rotate->widget()),"unrelated stage accepted crop");
    for(auto* w:{crop,bin,sun,standalone,stack,measure,rotate,preparation})w->close();
    QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    auto* other=host.openTool(*findTool("process-container"));
    auto* chain=other->findChild<QListWidget*>("containerList");
    require(chain&&dropAt(request(wavelet).get(),chain->viewport())&&dropAt(request(usm).get(),chain->viewport()),"build chain");
    for(const QString path:{json,xml,lua}){
        const auto id=path==json?"wj-macro":"imppg-original";
        auto* script=host.openTool(*findTool(id),{{"preset",path}},a);
        auto* steps=script->findChild<QListWidget*>("fileScriptSteps");
        auto* picture=script->findChild<QWidget*>("fileScriptInput");
        auto* text=script->findChild<QPlainTextEdit*>("fileScriptText");
        require(steps&&picture&&text&&steps->count()==3,"file script stages");
        until([&]{return picture->property("loaded").toBool();});
        if(path==json){
            auto* canvas=picture->findChild<QWidget*>("scriptImageView");
            require(canvas,"missing file input zoom view");
            QTest::keyClick(canvas,Qt::Key_1);
            until([&]{return !picture->property("fitMode").toBool()&&picture->property("zoomScale").toDouble()==1.;});
            QTest::keyClick(canvas,Qt::Key_0);
            require(picture->property("fitMode").toBool(),"input preview did not return to fit");
            scriptShot(script,"file-input");
        }
        steps->setCurrentRow(1);
        if(path==json){
            auto* flow=script->findChild<QListWidget*>("fileRecipeSteps");require(flow&&flow->count()==2,"JSON step count");
            flow->setCurrentRow(1);require(text->toPlainText().contains("hfGain"),"JSON parameter view stale");
            scriptShot(script,"file-inspection");
            flow->setCurrentRow(0);
            auto* previous=script->findChild<QToolButton*>("previewFilePrevious");
            auto* next=script->findChild<QToolButton*>("previewFileNext");
            require(previous&&next&&!previous->isEnabled()&&next->isEnabled(),"step preview navigation unavailable");
            next->click();
            require(flow->currentRow()==1&&!next->isEnabled()&&previous->isEnabled(),"next step preview selection");
            auto* pv=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return pv&&pv->property("loaded").toBool();});pv->close();
        }else require(text->toPlainText().contains(path==xml?"tone_curve":"multiply"),"script source inspection");
        steps->setCurrentRow(2);
        auto* list=script->findChild<QListWidget*>("scriptPostSteps");require(list&&list->isVisible(),"file script post list unavailable");
        require(dropAt(request(other).get(),list->viewport())&&list->count()==2,"drop whole process container");
        require(!dropAt(request(script).get(),list->viewport())&&list->count()==2,"recursive script drop");
        list->setCurrentRow(1);script->findChild<QPushButton*>("scriptPostUp")->click();
        list->item(0)->setCheckState(Qt::Unchecked);
        require(script->findChild<QLabel*>("scriptPostSummary")->text().contains("1/2"),"effect count stale");
        auto payload=request(script);
        const auto recipe=payload->values["post-steps"].toList();
        require(recipe.size()==2&&recipe[0].toMap()["id"]=="unsharp"&&!recipe[0].toMap()["enabled"].toBool()
            &&recipe[1].toMap()["values"].toMap()["hfGain"].toInt()==139,"reordered script snapshot");
        scriptShot(script,"post-effects");
        if(path==json){
            list->setCurrentRow(1);
            script->findChild<QPushButton*>("previewPostPrefix")->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return preview&&preview->property("loaded").toBool();});
            require(request(script)->values["post-steps"].toList()==recipe,"preview changed saved script");
            preview->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
            QString error;const auto project=dir.filePath("effects.ppworkspace");
            require(host.saveWorkspace(project,error),"save file script workspace");
            Workspace second(dir.filePath("roundtrip.ini"));second.show();
            require(second.loadWorkspace(project,error),"restore file script workspace");
            auto* restored=second.findChild<QListWidget*>("scriptPostSteps");
            require(restored&&restored->count()==2&&restored->item(0)->checkState()==Qt::Unchecked,
                    "file script effects lost in workspace");
        }
        script->findChild<QPushButton*>("resetParameters")->click();
        require(list->count()==0,"reset must clear all effects");
        script->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    }
}

static void checkLibrary(Workspace& host) {
    host.show();
    auto* library=host.findChild<QTreeWidget*>("processLibrary");
    auto* search=host.findChild<QLineEdit*>("processSearch");
    auto* desk=host.findChild<QMdiArea*>();
    require(library->topLevelItemCount()==12,"quick tools altered the 12 library categories");
    const auto marked=[](const QString& name){return name.endsWith("（实验）")&&name.count("（实验）")==1;};
    const auto clean=[](const QString& name){return !name.contains("（实验）");};
    QSet<QString> opened;
    for(int i=0;i<library->topLevelItemCount();++i){
        auto* group=library->topLevelItem(i);
        for(int j=0;j<group->childCount();++j){
            auto* item=group->child(j);
            const auto primary=item->data(0,Qt::UserRole+1).toString();
            const auto* family=modesFor(primary);
            require(clean(item->text(0)),"library entry has unexpected experimental suffix");
            for(const auto& id:family?family->ids:QStringList{primary}){
                const auto* tool=findTool(id);
                require(tool&&tool->group==group->text(0),"mode in wrong library category");
                require(!opened.contains(id)&&!isCompatibilityTool(id),"duplicate or obsolete library entry");
                search->setText(id);
                require(library->currentItem()==item&&!item->isHidden()&&item->data(0,Qt::UserRole)==id,
                        qPrintable("wrong search result for "+id));
                emit search->returnPressed();
                auto* window=desk->activeSubWindow();
                require(window,"library search did not open a window");
                require(tool->experimental?marked(window->windowTitle()):clean(window->windowTitle()),
                        qPrintable("program window experimental suffix mismatch for "+id));
                FormState* state=nullptr;
                for(auto* child:window->children())if(auto* form=dynamic_cast<FormState*>(child))state=form;
                require(state&&state->id==id,qPrintable("opened wrong form for "+id));
                if(family){
                    auto* modes=window->findChild<QComboBox*>("processMode");
                    require(modes&&modes->count()==family->ids.size()&&modes->currentIndex()==family->ids.indexOf(id),
                            qPrintable("wrong selected mode for "+id));
                    for(int index=0;index<modes->count();++index){
                        const auto* modeTool=findTool(modes->itemData(index).toString());
                        require(!modes->itemIcon(index).isNull(),"missing process mode icon");
                        require(modeTool&&(modeTool->experimental?marked(modes->itemText(index)):clean(modes->itemText(index))),
                                "mode experimental suffix mismatch");
                    }
                }
                opened.insert(id);
                std::cout<<"LIBRARY "<<QJsonDocument(QJsonObject{{"group",tool->group},{"entry",item->text(0)},
                    {"id",id},{"mode",tool->name},{"framewise",acceptsStillAndSequence(*tool)}}).toJson(QJsonDocument::Compact).constData()<<"\n";
                window->close();
                QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
            }
        }
    }
    for(const auto& t:catalog()+containerTools()+scriptTools()+observingTools()+QVector<Tool>{ephemerisTool(),ephemerisTableTool()}){
        require(opened.contains(t.id)||isCompatibilityTool(t.id),qPrintable("missing library program "+t.id));
        require(t.experimental?marked(t.name):clean(t.name),qPrintable("program name experimental suffix mismatch "+t.id));
    }
    search->setText("RGB 通道微调");
    require(library->currentItem()&&library->currentItem()->data(0,Qt::UserRole)=="rgb-shift","search by unsuffixed mode name");
    search->setText("盘面自动测量");
    require(library->currentItem()&&library->currentItem()->data(0,Qt::UserRole)=="disk-calibration","disk measurement search");
    search->clear();
    for(QTreeWidgetItemIterator it(library);*it;++it)
        require(!(*it)->isHidden()&&(*it)->data(0,Qt::UserRole)==(*it)->data(0,Qt::UserRole+1),"clearing search left a mode selected");

    QTemporaryDir temp;
    require(temp.isValid(),"temporary shortcut settings directory");
    auto* hint=host.findChild<QLabel*>("processSearchHint");
    auto* matches=host.findChild<QListWidget*>("workspaceSearchMatches");
    auto* before=library->topLevelItem(0)->child(0);
    auto* folded=library->topLevelItem(3);
    library->setCurrentItem(before);folded->setExpanded(false);
    auto selected=[&]{return library->currentItem()?library->currentItem()->data(0,Qt::UserRole).toString():QString();};
    search->setFocus();search->setText("去网格");
    require(selected()=="panel-notch"&&folded->isExpanded()&&hint->text().contains("1/1")&&
            hint->text().contains("傅里叶周期噪声抑制"),"alias did not reveal the matching grouped mode");
    search->setText("去薄云");require(selected()=="solar-photometry","cloud correction alias");
    search->setText("修自转 RGB");require(selected()=="derotate-rgb","derotation mode alias");
    search->setText("太阳延时");require(selected()=="script-solar-timelapse","timelapse alias");
    search->setText("容器");require(selected()=="image-container"&&hint->text().contains("1/2"),"program count");
    QTest::keyClick(search,Qt::Key_Up);
    require(selected()=="process-container"&&hint->text().contains("2/2"),"up arrow did not wrap to the last program");
    QTest::keyClick(search,Qt::Key_Down);require(selected()=="image-container","down arrow did not wrap");
    QTest::keyClick(search,Qt::Key_Down);QTest::keyClick(search,Qt::Key_Return);
    auto* program=desk->activeSubWindow();
    require(program&&program->widget()->objectName()=="process-container","Enter opened a different program");
    program->close();search->setFocus();
    search->setText("没有这样的程序");QTest::keyClick(search,Qt::Key_Down);
    require(!library->currentItem()&&hint->text().contains("没有匹配"),"no-match navigation selected a hidden row");
    search->setText("去网格");QTest::keyClick(search,Qt::Key_Escape);
    require(search->text().isEmpty()&&hint->isHidden()&&!folded->isExpanded()&&library->currentItem()==before,
            "Escape failed to restore the previous category expansion and selection");
    QMenu probe("检索测试");host.menuBar()->addMenu(&probe);
    bool called=false;probe.addAction("第一项");probe.addAction("第二项",&probe,[&]{called=true;});
    search->setText("去网格");search->setText(">检索测试");QTest::keyClick(search,Qt::Key_Down);
    require(matches->currentRow()==1&&hint->text().contains("命令 2/2"),"command navigation");
    QTest::keyClick(search,Qt::Key_Return);
    require(called&&search->text().isEmpty()&&!folded->isExpanded(),"command invocation did not restore the tree");
    QImage fixture(32,32,QImage::Format_RGB32);fixture.fill(Qt::darkCyan);
    for(const auto& name:{"检索素材A.png","检索素材B.png"}){
        const auto file=temp.filePath(name);require(fixture.save(file),"search image fixture");host.openAsset(file);
        until([&]{return asset(host,file)->property("loaded").toBool();});
    }
    search->setFocus();search->setText("@检索素材");QTest::keyClick(search,Qt::Key_Down);
    require(matches->currentRow()==1&&hint->text().contains("素材 2/2"),"asset navigation");
    const auto target=matches->currentItem()->data(Qt::UserRole).toString();
    QTest::keyClick(search,Qt::Key_Return);
    require(search->text().isEmpty()&&host.selectedAsset()==target,"Enter did not activate the selected asset");
    for(const auto& path:host.assets())if(path.startsWith(temp.path()+"/"))asset(host,path)->close();
    const auto settingsPath=temp.filePath("legacy.ini");
    QSettings settings(settingsPath,QSettings::IniFormat);
    settings.setValue("pins",QVariantList{
        QVariantMap{{"id","analyze"},{"label","帧质量与择优导出（实验）"}},
        QVariantMap{{"id","stack"},{"label","月面流程"}}});
    settings.sync();
    Workspace restored(settingsPath);
    const auto pins=restored.findChild<QMdiArea*>()->viewport()->findChildren<QToolButton*>(QString(),Qt::FindDirectChildrenOnly);
    require(std::any_of(pins.cbegin(),pins.cend(),[&](auto* button){
        return button->toolTip()=="帧质量与择优导出"&&clean(button->text());
    }),"old experimental shortcut name did not migrate cleanly");
    require(std::any_of(pins.cbegin(),pins.cend(),[](auto* button){return button->text()=="月面流程";}),
            "custom shortcut name was changed");
}

static int checkCompressedStack(Workspace& host,const QDir& dir,QString video) {
    if(video.isEmpty()){
        const auto ffmpeg=QStandardPaths::findExecutable("ffmpeg");
        if(ffmpeg.isEmpty())return 77;
        video=dir.filePath("stack.mp4");
        require(QProcess::execute(ffmpeg,{"-loglevel","error","-f","lavfi","-i","testsrc2=size=96x96:rate=8",
                "-frames:v","16","-c:v","mpeg4",video})==0,"encode fixture video");
    }
    video=QFileInfo(video).absoluteFilePath();
    host.show();host.openAsset(video);auto* document=asset(host,video);
    until([&]{return document&&document->property("loaded").toBool();});
    for(const auto& tool:catalog()){
        if(!tool.id.startsWith("as4-"))continue;
        auto* panel=host.openTool(tool,{},video);
        require(panel->findChild<AssetInput*>("input")->path()==video,"compressed recording missing from stack inputs");
        require(drop(request(panel).get(),document),qPrintable("stack mode rejected recording "+tool.id));
        until([&]{return panel->property("completed").toBool();});
        const auto result=host.selectedAsset();
        require(isImage(result)&&!sms::readImage(result.toStdWString()).empty(),"missing stacked recording");
        auto job=QFileInfo(result).dir();
        require(job.cdUp(),"missing stack job directory");
        QFile record(job.filePath("process.json"));
        require(record.open(QIODevice::ReadOnly),"missing stack job record");
        const auto receipt=QJsonDocument::fromJson(record.readAll()).object();
        require(receipt["tool"]==tool.id&&QFileInfo(receipt["input"].toString())==QFileInfo(video),"wrong video or stack mode");
        std::cout<<"VIDEO "<<tool.id.toStdString()<<" "<<QFileInfo(result).fileName().toStdString()<<"\n";
        panel->close();
    }
    return 0;
}

static void checkSessionStorage(const QDir& dir){
    const auto config=dir.filePath("storage/workspace.ini");
    const auto capture=dir.filePath("capture"),legacy=dir.filePath("old-results");
    const auto savedImage=dir.filePath("saved.fits"),project=dir.filePath("saved.ppworkspace");
    writePlanetSequence(capture);
    require(dir.mkpath("old-results"),"create old results");
    QImage marker(8,8,QImage::Format_Grayscale8);marker.fill(42);
    require(marker.save(QDir(legacy).filePath("keep.png")),"create existing user file");
    QSettings(config,QSettings::IniFormat).setValue("results",legacy);
    const auto logFolder=dir.filePath("Logs/PlanetProcessing");
    const auto oldLogs=QFileInfo(config).absoluteDir().filePath("logs");
    require(QDir().mkpath(oldLogs),"create legacy logs folder");
    QFile oldJournal(QDir(oldLogs).filePath("earlier.log"));
    require(oldJournal.open(QIODevice::WriteOnly),"create legacy log");
    oldJournal.write("previous session\n");oldJournal.close();
    QString scratch,log,stack;
    {
        ProcessingSession storage(config,logFolder);
        scratch=storage.files.path();log=storage.journal.fileName();
        const QRegularExpression logName(R"(^处理日志 \d{4}-\d{2}-\d{2} \d{2}-\d{2}-\d{2}( \(\d+\))?\.log$)");
        require(QFileInfo(log).absolutePath()==logFolder&&logName.match(QFileInfo(log).fileName()).hasMatch(),"unreadable session log name or location");
        {
            ProcessingSession parallel(config,logFolder);
            require(parallel.journal.isOpen()&&parallel.journal.fileName()!=log,"simultaneous sessions share a log");
        }
        Workspace host(storage);host.show();
        auto* dock=host.findChild<QDockWidget*>("processingLogDock");
        host.findChild<QAction*>("viewProcessingLog")->trigger();
        require(dock->isVisible(),"view log action did not show current session");
        auto* logText=dock->findChild<QPlainTextEdit*>("processingLogText");
        dock->findChild<QPushButton*>("copyProcessingLog")->click();
        require(logText->toPlainText().contains("工作台已启动")&&QApplication::clipboard()->text()==logText->toPlainText(),"copy did not return the visible log");
        QTextBrowser urlReceiver;
        QSignalSpy opened(&urlReceiver,&QTextBrowser::anchorClicked);
        auto* folderAction=host.findChild<QAction*>("openProcessingLogFolder");
        require(host.findChild<QToolBar*>("workspaceToolbar")->actions().contains(folderAction),"cannot open the log folder from the toolbar");
        QDesktopServices::setUrlHandler("file",&urlReceiver,"anchorClicked");
        dock->findChild<QPushButton*>("openLogFolder")->click();
        dock->findChild<QPushButton*>("openLegacyLogFolder")->click();
        QDesktopServices::unsetUrlHandler("file");
        require(opened.size()==2&&opened[0][0].toUrl().toLocalFile()==logFolder&&opened[1][0].toUrl().toLocalFile()==oldLogs,
                "log folder buttons did not target the current and legacy folders");
        dock->hide();
        host.openAsset(capture);
        until([&]{return asset(host,capture)->property("loaded").toBool();});
        asset(host,capture)->findChild<QPushButton*>("openStackWorkspace")->click();
        auto* panel=host.findChild<QMdiArea*>()->activeSubWindow();
        panel->findChild<QPushButton*>("run")->click();
        until([&]{return panel->property("completed").toBool();});
        stack=panel->findChild<QPushButton*>("stackResultView")->property("path").toString();
        require(storage.contains(stack)&&QFileInfo(stack).isFile(),"stack was not held in session storage");
        require(QDir(legacy).entryList(QDir::Files|QDir::Dirs|QDir::NoDotAndDotDot)==QStringList{"keep.png"},
                "stack wrote to the old configured results directory");
        require(QDir(host.resultsDir).entryList({"*-ranked-export-*"},QDir::Dirs).size()==1,"missing intermediate SER job");
        panel->findChild<QPushButton*>("finishStackResult")->click();
        until([&]{return host.findChild<QMdiSubWindow*>("finishingWindow")!=nullptr;});
        auto* editor=host.findChild<QMdiSubWindow*>("finishingWindow");
        require(editor->findChild<AssetInput*>("input")->path()==stack,"finishing lost the temporary stack");
        QString error;int skipped=0;
        require(host.saveWorkspace(project,error,&skipped)&&skipped>0,"workspace did not report unsaved images");
        host.openAsset(stack);
        require(!QSettings(config,QSettings::IniFormat).value("recentAssetFiles").toStringList().contains(stack),"transient in recent files");
        {
            FileDialogInput save(savedImage);
            host.findChild<QAction*>("exportWorkspaceImage")->trigger();
        }
        until([&]{return QFileInfo::exists(savedImage);});
        require(host.saveWorkspace(project,error),"save exported image in project");
        require(host.close(),"idle workspace close failed");
    }
    require(!QFileInfo::exists(scratch)&&!QFileInfo::exists(stack),"session working files survived exit");
    require(QFileInfo::exists(dir.filePath("capture/00.png"))&&QFileInfo::exists(dir.filePath("old-results/keep.png")),
            "cleanup touched original data");
    require(sms::readImage(savedImage.toStdWString()).w>0,"explicitly exported image did not survive exit");
    QFile journal(log);
    require(journal.open(QIODevice::ReadOnly),"missing persistent log");
    const auto entries=journal.readAll();
    require(entries.contains(findTool("ranked-export")->name.toUtf8())&&entries.contains(findTool("stack")->name.toUtf8())&&
            entries.contains("叠加比例")&&entries.contains("已清理")&&entries.contains(savedImage.toUtf8())&&
            !entries.contains(scratch.toUtf8())&&!entries.contains("\"parameters\":"),
            "log omitted readable operations, parameters, export or cleanup");
    QFile workspace(project);require(workspace.open(QIODevice::ReadOnly),"read saved workspace");
    const auto bytes=workspace.readAll();
    require(!bytes.contains(scratch.toUtf8())&&bytes.contains("saved.fits"),"saved workspace references deleted files");
    ProcessingSession next(config,logFolder);
    Workspace restored(next);QString message;
    require(next.files.path()!=scratch&&restored.loadWorkspace(project,message)&&asset(restored,savedImage),
            "saved image did not reopen in a fresh session");
}

static void checkImageExport(const QDir& dir){
    require(dir.mkpath("素材")&&dir.mkpath("交付"),"create image export folders");
    const auto source=dir.filePath("素材/月亮.avi"),ranking=dir.filePath("analysis.pprank");
    const auto touch=[](const QString& path){QFile file(path);return file.open(QIODevice::WriteOnly);};
    require(touch(source)&&touch(ranking),"create process record inputs");

    const auto cache=dir.filePath("results"),config=dir.filePath("export.ini");
    QString job,ranked,products;
    require(prepareJob(*findTool("ranked-export"),source,{{"ranking",ranking}},true,cache,job,ranked).isEmpty()&&
        touch(ranked),"create intermediate ranking job");
    require(prepareJob(*findTool("drizzle"),ranked,{{"drizzle","2"}},true,cache,job,products).isEmpty()&&
        QDir().mkpath(products),"create stack job");
    const auto stack=QDir(products).filePath("lucky_n145_d200.fits");
    sms::Image expected(40,32,1);
    expected.at(2,3,0)=.37f;
    sms::writeFits(stack.toStdWString(),expected);

    const auto openStack=[&](Workspace& host){
        host.resultsDir=cache;host.show();host.openAsset(stack);
        until([&]{auto* window=asset(host,stack);return window&&window->property("loaded").toBool();});
        for(auto* action:host.findChildren<QAction*>())if(action->text()=="图像另存为…")return action;
        throw std::runtime_error("missing Save Image As action");
    };
    const auto delivery=dir.filePath("交付"),png=dir.filePath("交付/成品.png");
    const QString base="月亮_叠加_145帧_2x.fits";
    QString suggestion,format,chosenPath;
    {
        ProcessingSession hostStorage(config); Workspace host(hostStorage);
        auto* save=openStack(host);
        {
            FileDialogInput cancel([&](QFileDialog& dialog){
                dialog.setDirectory(delivery);dialog.reject();
            });
            save->trigger();
        }
        {
            FileDialogInput exportPng([&](QFileDialog& dialog){
                suggestion=dialog.selectedFiles().value(0);format=dialog.selectedNameFilter();
                dialog.setDirectory(delivery);
                if(auto* formats=dialog.findChild<QComboBox*>("fileTypeCombo"))QTest::keyClick(formats,Qt::Key_End);
                dialog.selectFile("成品");chosenPath=dialog.selectedFiles().value(0);
                QMetaObject::invokeMethod(&dialog,"accept");
            });
            save->trigger();
        }
        require(QFileInfo(suggestion)==QFileInfo(dir.filePath("素材/"+base))&&format.startsWith("浮点 FITS"),
                "first export should use original capture folder, a readable name and the source format");
        until([&]{return host.statusBar()->currentMessage().contains(chosenPath)||host.statusBar()->currentMessage().startsWith("导出失败");});
        if(!QFileInfo::exists(png))throw std::runtime_error(QString("PNG export selected %1, reported %2")
            .arg(chosenPath,host.statusBar()->currentMessage()).toStdString());
        const auto actual=sms::readImage(png.toStdWString());
        require(actual.w==expected.w&&actual.h==expected.h&&std::abs(actual.at(2,3,0)-.37f)<.00002f,"PNG export lost pixel data");
    }
    {
        ProcessingSession reopenedStorage(config); Workspace reopened(reopenedStorage);
        auto* save=openStack(reopened);
        FileDialogInput cancel([&](QFileDialog& dialog){suggestion=dialog.selectedFiles().value(0);dialog.reject();});
        save->trigger();
        require(QFileInfo(suggestion)==QFileInfo(dir.filePath("交付/"+base)),"export folder was not remembered across workspace instances");
    }
}

void checkImageFinishing(Workspace& host,const QDir& dir,const QString& source);
void checkLinkedHandoffs(Workspace&,const QDir&,const QString&);
void checkLinkedWorkbench(Workspace&,const QDir&,const QString&,const QString&);

#ifdef Q_OS_MACOS
bool macTitleBarMatchesTheme(QWidget&,WorkspaceTheme);
#endif
static void checkThemeSwitch(Workspace& host){
    host.resize(1300,900);host.show();QApplication::processEvents();
    auto* toggle=host.findChild<QAction*>("toggleTheme");
    require(toggle,"theme switch action");
    const auto font=qApp->font();
    for(int i=0;i<2;++i){
        const auto before=currentWorkspaceTheme();
        toggle->trigger();QApplication::processEvents();
        require(before!=currentWorkspaceTheme()&&font==qApp->font(),"theme switch changed font or failed to change palette");
#ifdef Q_OS_MACOS
        if(QGuiApplication::platformName()=="cocoa")
            require(QTest::qWaitFor([&]{return macTitleBarMatchesTheme(host,currentWorkspaceTheme());},2000),"macOS title bar appearance");
#endif
    }
}

static void checkSolarScreenScrolling(Workspace& host,const QDir& dir,const QStringList& sourceFrames){
    const auto path=dir.filePath("long-screening.smslist");
    QFile manifest(path);require(manifest.open(QIODevice::WriteOnly),"cannot write long screening fixture");
    for(int i=0;i<120;++i)manifest.write((sourceFrames.at(i%sourceFrames.size())+'\n').toUtf8());
    manifest.close();
    auto* window=host.openTool(*findTool("solar-screen"),{{"screen-mode","manual"}},path);
    auto* table=window->findChild<QTableView*>("solarScreenFrames");
    auto* picture=window->findChild<QWidget*>("solarScreenPicture");
    require(table&&picture,"manual screening needs an inline frame preview");
    until([&]{return table->isVisible()&&table->model()->rowCount()==120&&picture->property("previewedFrame").toInt()==1;});
    table->setFocus();
    auto scroll=[](QWidget* widget,int notches){
        const auto point=widget->rect().center();
        QWheelEvent event(point,widget->mapToGlobal(point),{},QPoint(0,notches*120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
        QApplication::sendEvent(widget,&event);
    };
    scroll(table->viewport(),-3);
    require(table->verticalScrollBar()->value()>0&&table->currentIndex().row()==0,"wheel did not scroll the table independently of selection");
    const QPoint pick(table->columnViewportPosition(1)+5,table->viewport()->height()/2);
    const int destination=table->indexAt(pick).row();
    require(destination>1,"long list did not reveal later frames");
    QTest::mouseClick(table->viewport(),Qt::LeftButton,Qt::ShiftModifier,pick);
    require(table->selectionModel()->selectedRows().size()==destination+1,"shift selection lost its anchor while scrolling");
    until([&]{return picture->property("previewedFrame").toInt()==destination+1;});
    scroll(picture,-1);
    require(table->currentIndex().row()==destination+1,"wheel over the preview did not step to the next frame");
    require(picture->property("previewedFrame").toInt()>0,"new selection cleared the displayed frame while decoding");
    until([&]{return picture->property("previewedFrame").toInt()==destination+2;});
    QTest::keyClick(table,Qt::Key_Up);
    require(table->currentIndex().row()==destination&&picture->property("previewedFrame").toInt()==destination+1,
        "returning to a cached frame did not display it immediately");
    const auto* popup=host.findChild<QMdiSubWindow*>("sharedPreview");
    require(!popup||!popup->isVisible(),"screening preview opened a window over the checklist");
    window->close();
}

static void checkManualSolarScreen(Workspace& host,const QDir& dir,const QString& source){
    const auto& tool=*findTool("script-solar-timelapse");
    auto* window=host.openTool(tool,{{"reference",2},{"enable-align","0"},{"enable-photometry","0"},
        {"enable-curve","0"},{"enable-detail","0"},{"enable-export","0"}},source);
    auto* steps=window->findChild<QListWidget*>("solarWorkflowSteps");
    auto* mode=window->findChild<QButtonGroup*>("value_screen-mode");
    auto* table=window->findChild<QTableView*>("solarScreenFrames");
    require(mode&&table&&steps,"missing manual frame controls");
    mode->button(1)->click();
    until([&]{return table->isVisible()&&table->model()->rowCount()>=4;});
    require(steps->item(0)->checkState()==Qt::Checked,"selecting manual mode did not enable screening");
    auto* frames=table->model();
    const int total=frames->rowCount();
    const auto secondPath=frames->index(1,2).data(Qt::ToolTipRole).toString();
    table->setCurrentIndex(frames->index(1,2));
    auto* picture=window->findChild<QWidget*>("solarScreenPicture");
    until([&]{return picture&&picture->property("previewedFrame").toInt()==2;});
    auto excluded=[window]{return request(window)->values["screen-selection"].toMap()["excluded"].toString();};
    table->setFocus();
    QTest::keyClick(table,Qt::Key_X);
    require(table->currentIndex().row()==2&&excluded()=="2","keyboard reject did not advance");
    QTest::keyClick(table,Qt::Key_R);
    until([&]{return window->findChild<QSpinBox*>("solarReference")->value()==3;});
    QTest::keyClick(table,Qt::Key_BracketLeft);
    require(table->currentIndex().row()==1,"cannot find a rejected frame");
    QTest::keyClick(table,Qt::Key_R);
    require(request(window)->values["reference"].toInt()==3,"reference set to excluded frame");
    QTest::keyClick(table,Qt::Key_Space);
    require(excluded().isEmpty()&&table->currentIndex().row()==1,"toggle must not advance");
    QTest::keyClick(table,Qt::Key_Z,Qt::ControlModifier);require(excluded()=="2","local screening undo");
    QTest::keyClick(table,Qt::Key_Y,Qt::ControlModifier);require(excluded().isEmpty(),"local screening redo");
    window->findChild<QPushButton*>("solarSetReference")->click();
    until([&]{return request(window)->values["reference"].toInt()==2;});
    QTest::keyClick(table,Qt::Key_P);
    require(table->currentIndex().row()==2&&excluded().isEmpty(),"keep and advance");
    table->setCurrentIndex(frames->index(1,2));
    require(frames->setData(frames->index(1,0),Qt::Unchecked,Qt::CheckStateRole),"exclude checkbox rejected edit");
    table->selectRow(2);
    window->findChild<QPushButton*>("solarExcludeFrames")->click();
    auto selected=[window]{return request(window)->values["screen-selection"].toMap();};
    require(selected()["excluded"]=="2-3"&&selected()["count"]==total,"manual frame selection did not retain original indices");
    window->findChild<QPushButton*>("solarRestoreFrames")->click();
    require(selected()["excluded"]=="2","restore selected frame failed");
    window->findChild<QPushButton*>("solarExcludeFrames")->click();

    const auto recipe=solarAnimationStages({&tool,request(window)->values},false);
    require(recipe.size()==1&&recipe.front().tool->id=="solar-screen"&&
        recipe.front().values["preview-frames"]==solarAnimationSampleFrames,"dynamic preview must use manual selections before sampling");
    require(!solarFrameExclusionRecord(recipe.front().values,source).isEmpty()&&
        solarFrameExclusionRecord(recipe.front().values,dir.absolutePath()).isEmpty(),"frame choices must be bound to the input sequence");
    steps->setCurrentRow(7);
    window->findChild<QPushButton*>("solarPreviewAnimation")->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    require(preview,"dynamic screening preview did not open");
    auto* seek=preview->findChild<QSlider*>("previewSeek");
    until([&]{return preview->property("loaded").toBool()&&seek->isVisible()&&seek->maximum()==total-2;},
        std::source_location::current(),30000);
    preview->close();

    auto* run=window->findChild<QPushButton*>("run");
    run->click();
    until([&]{return run->isEnabled()&&window->property("completed").toBool();},std::source_location::current(),30000);
    const auto output=host.selectedAsset();
    require(output.endsWith("screened.smslist"),"manual screening did not publish a sequence");
    QFile manifest(output);require(manifest.open(QIODevice::ReadOnly),"manual screening list unreadable");
    auto lines=QString::fromUtf8(manifest.readAll()).split('\n',Qt::SkipEmptyParts);
    require(lines.takeFirst()=="# pp-reference 1","excluded reference was not remapped to the nearest retained frame");
    QStringList originals;
    for(int i=1;i<=total;++i)if(i!=2&&i!=3)originals<<QString::number(i);
    require(lines.takeFirst()=="# pp-originals "+originals.join(' '),"original indices changed by screening");
    require(lines.size()==total-2&&!lines.contains(secondPath),"formal workflow did not exclude the selected frames");
    std::cout<<"Manual solar screening retained "<<lines.size()<<" / "<<total<<" frames.\n";
    QStringList sourceFrames;
    for(int row=0;row<total;++row)sourceFrames<<frames->index(row,2).data(Qt::ToolTipRole).toString();
    checkSolarScreenScrolling(host,dir,sourceFrames);
}

static void checkSolarAdaptivePreview(Workspace& host,const QDir& dir){
    const auto first=dir.filePath("adaptive-rgb.fits"),second=dir.filePath("adaptive-mono.fits");
    sms::writeFits(first.toStdWString(),sms::Image(83,73,3,.38f));
    sms::writeFits(second.toStdWString(),sms::Image(47,31,1,.28f));
    const auto list=dir.filePath("adaptive-solar.smslist");
    QFile manifest(list);require(manifest.open(QIODevice::WriteOnly),"could not write the mixed solar list");
    manifest.write("adaptive-rgb.fits\nadaptive-mono.fits\nmissing-solar.fits\n");manifest.close();
    auto* window=host.openTool(*findTool("script-solar-timelapse"),{{"reference",2}},list);
    auto* reference=window->findChild<QSpinBox*>("solarReference");
    window->findChild<QPushButton*>("solarPreviewFrame")->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    auto* problem=preview->findChild<QLabel*>("previewFrameProblem");
    auto* view=static_cast<ImageView*>(preview->findChild<QWidget*>("previewPicture"));
    require(problem&&view,"missing adaptive preview controls");
    until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize")==QSize(47,31);});
    const auto last=view->currentFrame();
    reference->setValue(3);
    until([&]{return problem->isVisible();});
    require(problem->text().contains("切换到其他帧")&&view->isVisible()&&view->currentFrame()==last,
        "An unreadable frame must preserve the last image and show a useful recovery message");
    reference->setValue(1);
    until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize")==QSize(83,73)&&!problem->isVisible();});
    preview->close();window->close();

    require(manifest.open(QIODevice::WriteOnly|QIODevice::Truncate),"could not update the mixed solar list");
    manifest.write("adaptive-rgb.fits\nadaptive-mono.fits\n");manifest.close();
    auto* animator=host.openTool(*findTool("animate"),{{"format","gif"},{"width",83},{"passthrough","启用"}},list);
    auto* run=animator->findChild<QPushButton*>("run");run->click();
    until([&]{return run->isEnabled()&&animator->property("completed").toBool();});
    const QDir movieRoot(dir.filePath("PlanetProcessing"));
    QDirIterator outputs(movieRoot.path(),{"animation.gif"},QDir::Files,QDirIterator::Subdirectories);
    require(outputs.hasNext(),"mixed-size frames must export to GIF beside the source list");
    const auto animation=outputs.next();
    QMdiSubWindow* movie=nullptr;
    until([&]{
        for(auto* window:host.findChildren<QMdiSubWindow*>("exportedAnimation"))
            if(QFileInfo(window->property("animationPath").toString())==QFileInfo(animation)&&window->isVisible()){movie=window;return true;}
        return false;
    });
    auto* next=movie->findChild<QPushButton*>("previewNext");
    auto* pixels=static_cast<ImageView*>(movie->findChild<QWidget*>("exportedAnimationPicture"));
    until([&]{return pixels->isVisible()&&next->isEnabled();});
    next->click();until([&]{return pixels->property("frameIndex").toInt()==1;});
    const auto image=pixels->currentFrame();
    require(image.size()==QSize(83,73)&&image.pixelColor(0,0).value()<image.pixelColor(image.rect().center()).value(),
            "the smaller frame should be centered on the video canvas");
    movie->close();animator->close();
}

static void checkSolarGradient(Workspace& host,const QDir& dir,QString source,const QString& output){
    host.show();
    if(source.isEmpty()){
        source=dir.filePath("ha4");
        require(QDir().mkpath(source),"test directory");
        for(int k=0;k<3;++k){
            sms::Image im(156,152,1);
            for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x)
                im.at(x,y)=std::hypot(x-78,y-76)<60?.32f+.12f*x/im.w+.003f*((x+y+k)%2):0.f;
            sms::writeFits(QDir(source).filePath(QString("sun-%1.fits").arg(k)).toStdWString(),im,sms::Observation{});
        }
    }
    if(!output.isEmpty()){host.resultsDir=output;QDir().mkpath(output);}
    const auto& tool=*findTool("script-solar-timelapse");
    auto* window=host.openTool(tool,{},source);
    auto* menu=window->findChild<QToolButton*>("solarWorkflowPresets")->menu();
    auto* pages=window->findChild<QListWidget*>("solarWorkflowSteps");
    auto* gradient=window->findChild<GradientMapControl*>();
    auto* presets=gradient->findChild<QComboBox*>("gradientPresets");
    const auto startup=request(window)->values;
    require(presets->currentText()=="Hα 绛红橙金"&&startup["map-adapt"]=="1"&&startup["enable-colorize"]=="1"&&
        startup["north-mode"]=="gong"&&startup["enable-geometry"]=="1"&&startup["export-fps"]==60&&
        startup["export-format"]=="mp4,gif,png"&&startup["export-gif-mb"]==20&&startup["export-gif-width"]==640&&
        startup["export-gif-auto-fps"]=="1","new H-alpha script lost its default preset");
    require(menu->actions().first()->text().contains("绛红橙金"),"default H-alpha preset is not first");
    auto* action=menu->actions().at(1);
    action->trigger();
    const auto initial=gradient->value();
    require(presets->currentText()=="Hα 四点橙金"&&
        QJsonDocument::fromJson(initial.toUtf8()).array().size()==4,"four-stop default");
    const int xihe=presets->findText("Hα 羲和号风格");
    require(xihe>0,"Xihe palette missing");
    presets->activated(xihe);
    require(QJsonDocument::fromJson(gradient->value().toUtf8()).array().size()==13,"Xihe stops changed");
    const int old=presets->findText("Hα 橙红");
    require(old>0,"original palette missing");
    presets->activated(old);
    const auto legacy=gradient->value();
    require(action->text().contains("四点橙金"),"four-stop workflow missing");
    action->trigger();
    pages->setCurrentRow(1);
    auto selectAlignment=[&](QString label,QString mode){
        for(auto* radio:window->findChildren<QRadioButton*>())if(radio->text()==label){radio->click();break;}
        require(request(window)->values["align-mode"]==mode,"alignment mode not applied");
    };
    auto* radius=window->findChild<QSlider*>("slider_jitter-radius");
    require(radius,"missing neighbor smoothing radius");
    selectAlignment("局部相位相关","texture");
    until([&]{return !radius->isVisible();});
    const auto localStages=solarAnimationStages({&tool,request(window)->values},true);
    require(!localStages.empty()&&localStages.first().values["meridian-flip"]=="0","local alignment cannot infer a full-disk flip");
    selectAlignment("整盘 + 邻帧互相关","hybrid");
    until([&]{return radius->isVisible();});
    const auto full=solarAnimationStages({&tool,request(window)->values},true);
    require(!full.empty()&&full.front().tool->id=="solar-photometry"&&
        full.front().values["mode"]=="hybrid"&&full.front().values["jitter-radius"].toInt()==10&&
        full.front().values["meridian-flip"]=="1",
        "adjacent correction parameters not forwarded");
    if(!output.isEmpty())window->grab().save(QDir(output).filePath("alignment.png"));
    if(!QCoreApplication::arguments().contains("hybrid")){
        selectAlignment("整盘轮廓","disk");
        until([&]{return !radius->isVisible();});
    }
    const auto params=request(window)->values;
    const auto steps=solarPreviewStages({&tool,params});
    require(steps.size()==4&&steps[0].tool->id=="stretch"&&steps[1].tool->id=="panel-notch"&&
            steps[2].tool->id=="wavelet"&&steps[3].tool->id=="solar-colorize","solar workflow order");
    const auto& wave=steps[2].values;
    require(wave["hfSize"]==1.&&wave["lfSize"]==1.5&&wave["hfGain"]==400&&wave["lfGain"]==400,"double wavelet levels");
    const auto& grid=steps[1].values;
    require(grid["fx"]==.5&&grid["fy"]==.5&&QJsonDocument::fromJson(grid["notches"].toByteArray()).array().size()==2,"grid peaks");
    require(presets->currentText()=="Hα 四点橙金"&&gradient->value()==initial&&gradient->value()!=legacy&&
        gradient->value()==steps[3].values["gradient-stops"],"workflow palette");
    pages->setCurrentRow(5);
    auto* levels=window->findChild<QWidget*>("gradientLevels");
    until([&]{return levels->isVisible()&&levels->property("histogramReady").toBool();},std::source_location::current(),30000);
    auto* in=levels->findChild<QWidget*>("inputLevelsStrip");
    auto* out=levels->findChild<QWidget*>("outputLevelsStrip");
    QTest::mouseClick(in,Qt::LeftButton,{},QPoint(in->width()/10,in->height()-5));
    QTest::mouseClick(out,Qt::LeftButton,{},QPoint(out->width()*4/5,out->height()-5));
    levels->findChild<QDoubleSpinBox*>("value_map-gamma")->setValue(1.23);
    const auto mapped=request(window)->values;
    require(mapped["map-black"].toDouble()>0&&mapped["map-out-white"].toDouble()<255&&mapped["map-gamma"]==1.23,"levels handles did not reach drag payload");
    auto* standalone=host.openTool(*findTool("solar-colorize"),mapped,{});
    const auto restored=request(standalone)->values;
    require(restored["map-gamma"]==1.23&&restored["gradient-stops"]==gradient->value()&&
        restored["map-out-white"]==mapped["map-out-white"],"standalone levels restore");
    standalone->close();
    levels->findChild<QPushButton*>("resetLevels")->click();
    require(request(window)->values["map-white"]==255&&request(window)->values["map-out-white"]==255&&
        request(window)->values["map-black"]==0&&request(window)->values["map-gamma"]==1.,"levels reset");
    auto* match=levels->findChild<QPushButton*>("matchSolarDisk");
    require(match&&match->isEnabled(),"solar histogram cannot be used for levels");
    match->click();
    auto fitted=request(window)->values;
    require(fitted["map-black"]==0&&fitted["map-white"]==255&&fitted["map-out-black"]==0&&
            fitted["map-out-white"].toInt()>0&&fitted["map-gamma"].toDouble()>=1.,"disk match limits");
    const bool adaptive=QCoreApplication::arguments().contains("--adaptive-color");
    const bool repair=adaptive||QCoreApplication::arguments().contains("--repair");
    if(output.isEmpty()||repair||QCoreApplication::arguments().contains("--selected")){
        auto load=[&](const QString& label){
            for(auto* a:menu->actions())if(a->text().endsWith(label)){a->trigger();return;}
            require(false,"missing H-alpha hybrid preset");
        };
        pages->setCurrentRow(0);
        auto* jump=window->findChild<QSlider*>("slider_screen-brightness-jump");
        auto* mode=window->findChild<QButtonGroup*>("value_screen-mode");
        auto* summary=window->findChild<QLabel*>("solarWorkflowSummary");
        require(mode&&jump&&summary,"missing automatic brightness controls");
        load("剔除亮度突变");
        until([&]{return jump->isVisible()&&pages->item(0)->checkState()==Qt::Checked&&summary->text().contains("12%");});
        const auto v=request(window)->values;
        const auto strict=solarAnimationStages({&tool,v},true);
        require(strict.size()==6&&strict[0].tool->id=="solar-screen"&&strict[0].values["threshold"]==60&&
            strict[0].values["brightness-jump"]==12&&strict[0].values["require-disk"]=="1"&&
            strict[1].values["mode"]=="hybrid"&&strict[1].values["jitter-radius"]==10&&strict[1].values["match"]==1.&&
            strict[1].values["temporal-flat"].toDouble()==0&&v["map-gamma"]==1.29&&v["detail-steps"]==params["detail-steps"]&&
            v["gradient-stops"]==initial&&v["export-format"]=="mp4"&&v["export-fps"]==15,"selected preset changed");
        mode->button(1)->click();
        until([&]{return !jump->isVisible();});
        load("邻帧平场修复");
        until([&]{return jump->isVisible()&&summary->text().contains("整盘修复");});
        const auto recovery=solarAnimationStages({&tool,request(window)->values},true);
        require(recovery.size()==6&&recovery[0].values["brightness-jump"]==0&&recovery[0].values["screen-mode"]=="auto"&&
            recovery[1].values["flat-recover"]=="1"&&recovery[1].values["temporal-flat"]==1.&&
            recovery[1].values["flat-radius"]==5&&recovery[1].values["flat-scale"]==.08,"repair preset dropped recovery settings");
        if(output.isEmpty()||adaptive){
            load("绛红橙金 · 日面自适应");
            pages->setCurrentRow(5);
            auto* capture=levels->findChild<QPushButton*>("captureDiskTones");
            auto* follow=levels->findChild<QCheckBox*>("value_map-adapt");
            require(follow&&capture,"missing disk color controls");
            until([&]{return levels->isVisible()&&levels->property("histogramReady").toBool()&&
                summary->text().contains("日面自适应");},std::source_location::current(),30000);
            const auto calibrated=request(window)->values;
            require(calibrated["export-format"]==startup["export-format"]&&calibrated["north-mode"]=="gong"&&
                calibrated["map-reference"]==startup["map-reference"]&&calibrated["detail-steps"]==startup["detail-steps"],
                "loading the H-alpha preset differs from a fresh script");
            const auto color=solarPreviewStages({&tool,calibrated}).last();
            require(follow->isChecked()&&!match->isVisible()&&presets->currentText()=="Hα 绛红橙金"&&
                color.values["map-adapt"]=="1"&&color.values["map-gamma"]==1.29&&
                color.values["map-reference"]==calibrated["map-reference"]&&
                color.values["gradient-stops"]==gradient->value(),"lost adaptive palette or reference");
            if(output.isEmpty()){
                require(capture->isEnabled(),"test disk not detected");
                follow->click();
                require(match->isVisible(),"legacy exposure control missing");
                capture->click();
                const auto custom=request(window)->values;
                require(custom["map-adapt"]=="1"&&custom["map-reference"]!=calibrated["map-reference"]&&
                    custom["gradient-stops"]==calibrated["gradient-stops"],"capture changed palette or ignored current disk");
                auto* restoredColor=host.openTool(*findTool("solar-colorize"),custom,{});
                require(request(restoredColor)->values["map-reference"]==custom["map-reference"],"lost captured reference");
                restoredColor->close();
            }
        }
        if(output.isEmpty()){
            action->trigger();
            const auto oldValues=request(window)->values;
            require(oldValues["screen-brightness-jump"]==0&&oldValues["flat-recover"]=="0"&&oldValues["enable-screen"]=="0"&&
                oldValues["map-adapt"]=="0",
                "new options leaked into old preset");
            return;
        }
        pages->setCurrentRow(0);
        if(!repair){
            load("剔除亮度突变");
            until([&]{return summary->text().contains("12%");});
        }
        window->grab().save(QDir(output).filePath("screen.png"));
        pages->setCurrentRow(2);
        window->grab().save(QDir(output).filePath("photometry.png"));
        pages->setCurrentRow(5);
    }else if(!QCoreApplication::arguments().contains("--match"))levels->findChild<QPushButton*>("resetLevels")->click();
    std::cout<<"H-alpha mapped gamma="<<request(window)->values["map-gamma"].toDouble()
             <<" output white="<<request(window)->values["map-out-white"].toInt()<<'\n';
    window->grab().save(QDir(output).filePath("levels.png"));
    pages->setCurrentRow(7);
    window->grab().save(QDir(output).filePath("export.png"));
    pages->setCurrentRow(4);
    window->grab().save(QDir(output).filePath("detail.png"));
    QFile file(QDir(output).filePath("ha4.json"));require(file.open(QIODevice::WriteOnly),"preset file");
    file.write(gradient->value().toUtf8());file.close();
    QFile parameters(QDir(output).filePath("solar-ha4.json"));
    require(parameters.open(QIODevice::WriteOnly),"solar preset export");
    parameters.write(QJsonDocument(QJsonObject{{"format","planetprocessing-parameters"},{"version",1},
        {"tool",tool.id},{"values",QJsonObject::fromVariantMap(request(window)->values)}}).toJson());parameters.close();
    if(QCoreApplication::arguments().contains("--preset-only"))return;
    auto* run=window->findChild<QPushButton*>("run");
    run->click();
    until([&]{return run->isEnabled()&&window->property("completed").toBool();},std::source_location::current(),420000);
}

static void checkSolarScript(Workspace& host,const QDir& dir,const QString& realSource,const QString& results){
    host.show();
    if(!results.isEmpty())host.resultsDir=results;
    QString source=realSource,firstImage;
    if(source.isEmpty()){
        source=dir.filePath("solar-frames");require(QDir().mkpath(source),"solar source folder");
        for(int i=0;i<6;++i){
            sms::Image image(169,149,1,.02f);
            for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){
                const auto rho=std::hypot(x-84-i%3,y-74+i%2)/49.;
                if(rho<1)image.at(x,y)=float(.17+.42*std::sqrt(1-rho*rho)+.035*std::sin(x*.61+y*.47));
            }
            const auto path=QDir(source).filePath(QString("2026-12-05_10-17-%1_太阳.fits").arg(50+i,2,10,QChar('0')));
            sms::writeFits(path.toStdWString(),image,sms::referenceObservation({},sms::parseUtc("2026-07-14T05:16:49.1234567Z")+i*40000000ull,"solar test"));
            if(!i)firstImage=path;
        }
    }
    const auto& tool=*findTool("script-solar-timelapse");
    QVariantMap parameters{{"enable-screen","1"},{"enable-colorize","1"},{"enable-geometry","1"},{"north-mode","manual"},{"north-angle",2.},
        {"auto-crop","1"},{"enable-crop","1"},{"crop-x",3},{"crop-y",3},{"enable-resize","1"},{"resize-mode","scale"},
        {"resize-scale",90},{"export-width",realSource.isEmpty()?128:960},{"reference",2},{"screen-threshold",55},{"cloud",.3},
        {"rl-iterations",10},{"rl-deringing","启用"}};
    QStringList order;
    const auto stages=workflowStages({&tool,parameters});
    for(const auto& stage:stages)order<<stage.process.tool->id;
    require(order==QStringList{"solar-screen","solar-photometry","imppg-points","rl","solar-colorize","solar-north","crop","resize","animate"},
        "solar script order or fused photometry changed");
    const auto linear=argumentsFor(*stages[1].process.tool,"input","output",stages[1].process.values);
    require(linear.contains("--linear")&&linear.contains("--flat-output")&&linear.contains("fits")&&!linear.contains("--reference"),
        "linear stage lost its format or the reference remapped by screening");
    const auto encoder=argumentsFor(*stages.back().process.tool,"input","output",stages.back().process.values);
    require(encoder.contains("--passthrough")&&encoder.value(encoder.indexOf("--match")+1)=="0","encoder may process brightness again");
    auto* window=host.openTool(tool,parameters,source);
    auto* list=window->findChild<QListWidget*>("solarWorkflowSteps");
    for(int i=0;i<list->count();++i)require(!list->item(i)->icon().isNull(),"missing solar stage icon");
    auto* summary=window->findChild<QLabel*>("solarWorkflowSummary");
    auto* reference=window->findChild<QSpinBox*>("solarReference");
    auto* run=window->findChild<QPushButton*>("run");
    require(list&&list->count()==8&&summary&&reference&&run,"solar script panel controls missing");
    auto* solarSource=window->findChild<AssetInput*>("input");
    solarSource->setPath(source,true);
    for(int i=0;i<8;++i)require(list->item(i)->checkState()==Qt::Checked,"enabled step not reflected in navigation");
    require(reference->value()==2&&summary->text().contains("去薄云"),"reference or photometry did not reach the panel");
    if(realSource.isEmpty()){
        auto* north=window->findChild<QButtonGroup*>("value_north-mode");
        auto* utc=window->findChild<QLabel*>("value_gong-utc");
        auto* choose=window->findChild<QPushButton*>("chooseGongUtc");
        require(north&&utc&&choose,"solar time controls missing");
        list->setCurrentRow(6);north->button(2)->click();
        const auto local=QDateTime(QDate(2026,12,5),QTime(10,17,51),QTimeZone::systemTimeZone()).toUTC();
        until([&]{return utc->text().contains(local.toString("yyyy-MM-dd HH:mm:ss 'UTC'"));});
        reference->setValue(3);
        until([&]{return utc->toolTip().contains("10-17-52");});
        window->findChild<QButtonGroup*>("value_north-timezone")->button(1)->click();
        until([&]{return utc->text().contains("2026-12-05 10:17:52 UTC");});
        auto northStage=workflowStages({&tool,request(window)->values}).at(5).process;
        require(resolveSolarNorthTime(*northStage.tool,source,northStage.values).isEmpty()&&
                northStage.values["gong-utc"]=="2026-12-05T10:17:52Z","script did not resolve the original reference filename");
        QFile manifest(dir.filePath("ordered-reference.smslist"));
        require(manifest.open(QIODevice::WriteOnly),"could not create ordered solar input");
        manifest.write("solar-frames/2026-12-05_10-17-52_太阳.fits\n");
        manifest.write("solar-frames/2026-12-05_10-17-50_太阳.fits\n");
        manifest.close();
        QVariantMap ordered{{"north-mode","gong"},{"reference",2},{"north-timezone","utc"},{"gong-utc","2026-12-05"}};
        require(resolveSolarNorthTime(*northStage.tool,manifest.fileName(),ordered).isEmpty()&&ordered["gong-utc"]=="2026-12-05T10:17:50Z",
                "ordered manifest did not select the reference filename or legacy date prevented automatic UTC");
        QTimer::singleShot(0,[]{
            auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if(!dialog)return;
            auto* date=dialog->findChild<QDateEdit*>("gongCaptureDate");
            auto* time=dialog->findChild<QTimeEdit*>("gongCaptureTime");
            if(!date||!date->calendarPopup()||!time){dialog->reject();return;}
            date->setDate(QDate(2026,7,14));time->setTime(QTime(5,16,49));dialog->accept();
        });
        choose->click();
        require(request(window)->values["gong-utc"]=="2026-07-14T05:16:49Z","calendar and time did not set a valid UTC override");
        reference->setValue(2);
        require(utc->text().contains("2026-07-14 05:16:49 UTC"),"reference change overwrote the manual time");
        window->findChild<QPushButton*>("useReferenceUtc")->click();
        until([&]{return utc->text().contains("2026-12-05 10:17:51 UTC");});
        north->button(1)->click();
    }
    window->findChild<QPushButton*>("solarPreviewFrame")->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    until([&]{return preview&&preview->property("loaded").toBool()&&preview->property("sequenceFrame").toInt()==1;},
        std::source_location::current(),30000);
    const auto still=static_cast<ImageView*>(preview->findChild<QWidget*>("previewPicture"))->currentFrame();
    require(!still.isNull()&&still.pixelColor(still.rect().center()).red()>still.pixelColor(still.rect().center()).blue(),"representative preview is not colorized");
    auto frame=[preview]{return static_cast<ImageView*>(preview->findChild<QWidget*>("previewPicture"))->currentFrame();};
    list->setCurrentRow(3);
    auto* curve=window->findChild<QWidget*>("toneCurveCanvas");
    auto* erasePoint=window->findChild<QPushButton*>("removeCurvePoint");
    require(curve&&curve->isVisible()&&erasePoint,"the solar curve must be editable inline");
    auto pointCount=[window]{
        return QJsonDocument::fromJson(request(window)->values["curve-points"].toString().toUtf8()).array().size();
    };
    const QRect graph=curve->rect().adjusted(26,12,-12,-24);
    const QPoint start(graph.left()+graph.width()*2/5,graph.top()+graph.height()/2);
    const QPoint moveTo(start.x(),graph.top()+graph.height()/8);
    QTest::mousePress(curve,Qt::LeftButton,{},start);
    require(pointCount()==4&&erasePoint->isEnabled(),"new curve point was not selected");
    QMouseEvent move(QEvent::MouseMove,QPointF(moveTo),QPointF(curve->mapToGlobal(moveTo)),Qt::NoButton,Qt::LeftButton,{});
    QApplication::sendEvent(curve,&move);
    until([&]{return preview->property("loaded").toBool()&&frame()!=still;},std::source_location::current(),30000);
    QTest::mouseRelease(curve,Qt::LeftButton,{},moveTo);
    erasePoint->click();
    require(pointCount()==3,"delete button did not remove the selected middle point");
    until([&]{return preview->property("loaded").toBool()&&frame()==still;},std::source_location::current(),30000);
    QTest::mouseClick(curve,Qt::LeftButton,{},start);
    QTest::keyClick(curve,Qt::Key_Delete);
    require(pointCount()==3,"Delete key did not remove the selected middle point");

    list->setCurrentRow(4);
    auto* details=window->findChild<QListWidget*>("solarDetailSteps");
    for(int i=0;i<details->count();++i)require(!details->item(i)->icon().isNull(),"missing detail icon");
    require(details&&details->count()==1,"legacy sharpening parameters were not migrated");
    auto* filter=host.openTool(*findTool("panel-notch"),{{"fx",.12}},source);
    auto* container=host.openTool(*findTool("process-container"),{{"steps",storeSteps({{findTool("unsharp"),{{"amount",.24}}}})}},source);
    require(dropAt(request(filter).get(),details->viewport()),"Fourier filter drop failed");
    require(dropAt(request(container).get(),details->viewport()),"ordered program container drop failed");
    auto* geometry=host.openTool(*findTool("crop"),{},source);
    require(!dropAt(request(geometry).get(),details->viewport()),"geometry must stay in its own stage");
    details->setCurrentRow(1);
    window->findChild<QPushButton*>("solarDetailUp")->click();
    auto detail=[window]{return restoreSteps(request(window)->values["detail-steps"].toList());};
    auto checkOrder=[&]{
        QStringList ids;
        for(const auto& step:solarPreviewStages({&tool,request(window)->values}))ids<<step.tool->id;
        require(ids.mid(0,5)==QStringList{"imppg-points","panel-notch","rl","unsharp","solar-colorize"},"solar preview detail order changed");
        const auto pipeline=workflowStages({&tool,request(window)->values});
        for(int i=0;i<3;++i){
            const auto& step=pipeline.at(3+i).process;
            require(step.tool->id==ids.at(i+1)&&step.values["sequence-output"]=="浮点 FITS 序列","detail stage lost its preview order or output format");
        }
    };
    checkOrder();
    window->findChild<QPushButton*>("solarDetailEdit")->click();
    auto* editor=host.findChild<QMdiArea*>()->activeSubWindow();
    require(editor&&editor->windowTitle().startsWith("图像细节处理"),"detail parameter editor did not open");
    editor->findChild<QDoubleSpinBox*>("value_fx")->setValue(.19);
    require(std::abs(detail().front().values["fx"].toDouble()-.19)<1e-7,"parameter editor did not update the dropped program");
    auto* stepPresets=window->findChild<QToolButton*>("solarStagePresets_detail")->menu();
    const auto detailFile=dir.filePath("solar-detail.json");
    {FileDialogInput pick(detailFile);stepPresets->findChild<QAction*>("exportToolParameters")->trigger();}
    require(QFileInfo::exists(detailFile),"detail parameter file was not exported");
    QTimer::singleShot(0,[]{if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){
        dialog->setTextValue("太阳网格与锐化");dialog->accept();
    }});
    stepPresets->findChild<QAction*>("saveToolPreset")->trigger();
    window->findChild<QPushButton*>("solarDetailRemove")->click();
    require(detail().size()==2,"detail removal did not update the workflow");
    emit stepPresets->aboutToShow();
    stepPresets->findChild<QMenu*>("loadToolPreset")->actions().front()->trigger();
    checkOrder();
    window->findChild<QPushButton*>("solarDetailRemove")->click();
    {FileDialogInput pick(detailFile);stepPresets->findChild<QAction*>("importToolParameters")->trigger();}
    checkOrder();
    require(std::abs(detail().front().values["fx"].toDouble()-.19)<1e-7,"detail parameter file lost filter settings");
    const auto clipRecipe=solarAnimationStages({&tool,request(window)->values},false);
    require(clipRecipe.front().tool->id=="solar-preview-sample"&&clipRecipe[1].values["manifest-reference"].toBool()&&
        clipRecipe.back().tool->id=="resize","dynamic preview must sample the input and skip encoding");
    list->setCurrentRow(7);
    auto* showAnimation=window->findChild<QPushButton*>("solarPreviewAnimation");
    auto* playbackRange=window->findChild<QComboBox*>("solarAnimationRange");
    require(showAnimation&&showAnimation->isVisible()&&playbackRange,"missing dynamic preview controls");
    const auto savedEncoder=qgetenv("SOLARTIMELAB_FFMPEG");
    qputenv("SOLARTIMELAB_FFMPEG","planetprocessing-preview-missing-ffmpeg.exe");
    showAnimation->click();
    auto* play=preview->findChild<QPushButton*>("previewPlay");
    auto* seek=preview->findChild<QSlider*>("previewSeek");
    until([&]{return preview->property("loaded").toBool()&&play->isVisible()&&play->text()=="暂停"&&seek->maximum()>1;},
        std::source_location::current(),180000);
    bool reachedLast=false;
    until([&]{
        if(seek->value()==seek->maximum())reachedLast=true;
        return reachedLast&&seek->value()==1;
    });
    require(!QFileInfo::exists(host.resultsDir),"dynamic playback published a processing result");
    if(realSource.isEmpty()){
        playbackRange->setCurrentIndex(1);
        require(preview->windowTitle().contains("参数已更改"),"preview range change left the old animation unmarked");
        list->item(7)->setCheckState(Qt::Unchecked);
        showAnimation->click();
        until([&]{return preview->property("loaded").toBool()&&play->text()=="暂停"&&
            preview->property("samplingDescription").toString().contains("完整序列");});
        require(!QFileInfo::exists(host.resultsDir),"full preview published a processing result");
        list->item(7)->setCheckState(Qt::Checked);
    }
    preview->close();
    if(savedEncoder.isNull())qunsetenv("SOLARTIMELAB_FFMPEG");
    else qputenv("SOLARTIMELAB_FFMPEG",savedEncoder);
    run->click();
    until([&]{return run->isEnabled()&&window->property("completed").toBool();},std::source_location::current(),180000);
    const QFileInfo material(source);
    const QDir resultRoot(QDir(material.isDir()?material.absoluteFilePath():material.absolutePath()).filePath("PlanetProcessing"));
    auto checkMovie=[&](const QString& suffix,QString expectedDirectory={}){
        const QDir expected=expectedDirectory.isEmpty()?resultRoot:QDir(expectedDirectory);
        QMdiSubWindow* media=nullptr;
        until([&]{
            for(auto* candidate:host.findChildren<QMdiSubWindow*>("exportedAnimation")){
                const auto path=candidate->property("animationPath").toString();
                if(path.endsWith(suffix)&&candidate->isVisible()){media=candidate;break;}
            }
            return media!=nullptr;
        });
        const auto path=media->property("animationPath").toString();
        const auto actual=QFileInfo(path).canonicalFilePath();
        require(!actual.isEmpty()&&expected.exists()&&!QDir(expected.canonicalPath()).relativeFilePath(actual).startsWith(".."),
                "animation was exported outside the source result folder");
        auto* picture=media->findChild<QWidget*>("exportedAnimationPicture");
        auto* playMovie=media->findChild<QPushButton*>("previewPlay");
        require(picture&&playMovie,"animation result has no player");
        until([&]{return picture->isVisible()&&!static_cast<ImageView*>(picture)->currentFrame().isNull()&&playMovie->isEnabled();});
        playMovie->click();
        until([&]{return picture->property("frameIndex").toInt()>0;});
        media->close();
        return path;
    };
    const auto movie=checkMovie(".mp4");
    require(QFileInfo(movie).size()>1000,"solar MP4 is empty");
    const auto solarCaches=[&]{return QDir(host.resultsDir).entryList({"solar-work-*"},QDir::Dirs|QDir::NoDotAndDotDot);};
    require(solarCaches().isEmpty(),"successful solar export kept its intermediate files");
    require(QFileInfo(QFileInfo(movie).dir().filePath("../../solar-movie.json")).isFile(),"solar MP4 did not use the streaming export recipe");
    std::cout<<"Solar workflow MP4: "<<movie.toStdString()<<'\n';
    checkManualSolarScreen(host,dir,source);
    if(!realSource.isEmpty())return;
    auto* formats=window->findChild<QWidget*>("value_export-format");
    auto boxes=formats->findChildren<QCheckBox*>();
    require(boxes.size()==4&&boxes[0]->isChecked()&&!boxes[1]->isChecked(),"legacy MP4 preset changed");
    boxes[0]->click();boxes[1]->click();boxes[2]->click();boxes[3]->click();
    window->findChild<QDoubleSpinBox*>("value_export-gif-width")->setValue(96);
    window->findChild<QDoubleSpinBox*>("value_export-gif-mb")->setValue(.09);
    require(request(window)->values["export-format"]=="gif,png,tiff","output selection was not preserved");
    run->click();
    until([&]{return run->isEnabled()&&window->property("completed").toBool();},std::source_location::current(),35000);
    const QFileInfo gif(checkMovie(".gif"));
    require(gif.size()>0&&gif.size()<=90000,"GIF size budget not met");
    QFile settingsFile(gif.dir().filePath("gif-settings.json"));
    require(settingsFile.open(QIODevice::ReadOnly),"GIF report missing");
    const auto encoded=QJsonDocument::fromJson(settingsFile.readAll()).object();
    require(encoded["width"].toInt()==96&&encoded["frames"]==encoded["input_frames"],"GIF width/frame lock lost");
    for(const QString folder:{"PNG","TIFF"}){
        const QDir images(gif.dir().filePath(folder));
        require(images.exists("sequence.smslist")&&images.entryList({"frame_*"},QDir::Files).size()==encoded["input_frames"].toInt(),
            "per-frame product count or sequence list incorrect");
    }
    require(solarCaches().isEmpty(),"successful solar GIF export kept its intermediate files");
    const QDir blocked(dir.filePath("blocked-export"));
    require(QDir().mkpath(blocked.path()),"could not create blocked export fixture");
    QFile unavailable(blocked.filePath("PlanetProcessing"));
    require(unavailable.open(QIODevice::WriteOnly),"could not block the export folder");unavailable.close();
    QFile blockedList(blocked.filePath("source.smslist"));
    require(blockedList.open(QIODevice::WriteOnly),"could not create blocked export list");
    for(const auto& path:QDir(source).entryInfoList({"*.fits"},QDir::Files,QDir::Name))
        blockedList.write(path.absoluteFilePath().toUtf8()+'\n');
    blockedList.close();
    solarSource->setPath(blockedList.fileName(),true);
    run->click();require(!run->isEnabled(),"failed-export fixture did not start a processing job");
    until([&]{return run->isEnabled();});
    const auto retained=solarCaches();
    require(!window->property("completed").toBool()&&retained.size()==1,"failed solar export must keep the job's intermediate files");
    QDirIterator retainedFrames(QDir(host.resultsDir).filePath(retained.front()),{"sequence.smslist"},QDir::Files,QDirIterator::Subdirectories);
    require(retainedFrames.hasNext(),"failure lost the completed linear sequence");
    const auto checkpoint=latestSolarCheckpoint(host.resultsDir,blockedList.fileName());
    require(checkpoint&&checkpoint->completed.size()==2,"failure must record both completed preparatory steps");
    const auto savedInput=QDir(checkpoint->folder).filePath(checkpoint->completed.last().toObject()["input"].toString());
    require(unavailable.remove(),"could not restore the export directory fixture");
    auto* retry=host.openTool(tool,{{"enable-export","0"}},blockedList.fileName());
    retry->findChild<AssetInput*>("input")->setPath(blockedList.fileName(),true);
    auto* resume=retry->findChild<QPushButton*>("resumeSolarScript");
    require(resume,"the solar script has no resume action");
    resume->click();
    until([&]{return resume->isEnabled()&&retry->property("completed").toBool();});
    const auto resumed=checkMovie(".gif",blocked.filePath("PlanetProcessing"));
    const auto resumeJob=QFileInfo(resumed).dir().filePath("../../process.json");
    QFile resumedRecord(resumeJob);
    require(resumedRecord.open(QIODevice::ReadOnly),"missing resumed job record");
    require(QJsonDocument::fromJson(resumedRecord.readAll()).object()["input"].toString()==savedInput,
            "resume repeated completed work instead of using the saved sequence");
    require(!QFileInfo::exists(checkpoint->folder)&&solarCaches().isEmpty(),"successful resume must remove its checkpoint cache");
    retry->close();
    solarSource->setPath(source,true);
    checkSolarAdaptivePreview(host,dir);

    for(int i:{0,5,6,7})list->item(i)->setCheckState(Qt::Unchecked);
    until([&]{return !summary->text().contains("上色")&&!summary->text().contains("导出");});
    run->click();
    until([&]{return run->isEnabled()&&window->property("completed").toBool();},std::source_location::current(),35000);
    require(host.selectedAsset().endsWith(".smslist"),"workflow without export did not retain its FITS list");

    auto* color=host.openTool(*findTool("solar-colorize"),{},firstImage);
    auto* gradient=color->findChild<GradientMapControl*>();
    require(gradient,"standalone gradient editor missing");
    gradient->setValue(R"([{"pos":0,"color":"#000000","mid":0.5},{"pos":1,"color":"#ff0000","mid":0.5}])");
    auto* ramp=gradient->findChild<QWidget*>("gradientRamp");
    require(ramp&&ramp->isVisible(),"gradient ramp unavailable");
    QTest::mouseClick(ramp,Qt::LeftButton,{},QPoint(ramp->width()/2,39));
    require(QJsonDocument::fromJson(gradient->value().toUtf8()).array().size()==3,"adding a gradient stop failed");
    QTest::keyClick(ramp,Qt::Key_Delete);
    require(QJsonDocument::fromJson(gradient->value().toUtf8()).array().size()==2,"removing a gradient stop failed");
    const QPoint midpoint(ramp->width()/2,17),moved(ramp->width()*2/3,17);
    QTest::mousePress(ramp,Qt::LeftButton,{},midpoint);
    QMouseEvent drag(QEvent::MouseMove,QPointF(moved),QPointF(ramp->mapToGlobal(moved)),Qt::NoButton,Qt::LeftButton,{});
    QApplication::sendEvent(ramp,&drag);
    QTest::mouseRelease(ramp,Qt::LeftButton,{},moved);
    require(QJsonDocument::fromJson(gradient->value().toUtf8()).array().first().toObject()["mid"].toDouble()>.6,
        "dragging the gradient midpoint did not update its relative position");
}

bool checkStudio(Workspace&,const QDir&,QString);
bool checkWorkbenchLayout(Workspace&,const QDir&,QString);
int main(int argc,char** argv) {
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    std::cout<<std::unitbuf;
    QApplication app(argc,argv);
    if(app.arguments().contains("--timeline")||app.arguments().contains("--review-tools"))
        QStandardPaths::setTestModeEnabled(true);
    app.setApplicationVersion(PP_VERSION_STRING);
    if(qEnvironmentVariableIsSet("PP_SCRIPT_SHOTS"))app.setFont(displayFont(9));
    if(app.arguments().value(1).contains("layer")||app.arguments().value(1).contains("tray")||app.arguments().value(1).contains("layout")||app.arguments().value(1)=="--mixed-desktop"||app.arguments().contains("--appearance")||app.arguments().contains("--custom-icons"))app.setFont(displayFont(9));
    try{
        if(app.arguments().contains("--dark")){
            QPalette dark;
            for(auto role:{QPalette::Window,QPalette::Base,QPalette::Button})dark.setColor(role,QColor("#262626"));
            for(auto role:{QPalette::WindowText,QPalette::Text,QPalette::ButtonText})dark.setColor(role,QColor("#ffffff"));
            app.setPalette(dark);
            applyWorkspaceTheme(app,WorkspaceTheme::Dark);
        }else{
            applyWorkspaceTheme(app,WorkspaceTheme::Light);
        }
        QTemporaryDir tmp;
        require(tmp.isValid(),"temporary directory");
        QDir dir(tmp.path());
        QString a=dir.filePath("A.png"),b=dir.filePath("B.png");
        QImage fixture(56,40,QImage::Format_RGB32);fixture.fill(QColor(90,40,20));require(fixture.save(a),"write image A");
        fixture.fill(QColor(45,112,96));require(fixture.save(b),"write image B");
        Workspace host(dir.filePath("settings.ini"));host.resultsDir=dir.filePath("results");
        if(app.arguments().value(1)=="--linked-handoffs"){checkLinkedHandoffs(host,dir,app.arguments().value(2));return 0;}
        if(app.arguments().value(1)=="--linked-image"){checkLinkedWorkbench(host,dir,app.arguments().value(2),app.arguments().value(3));return 0;}
        if(app.arguments().value(1)=="--session-storage"){checkSessionStorage(dir);return 0;}
        if(app.arguments().value(1)=="--image-export"){checkImageExport(dir);return 0;}
        if(app.arguments().value(1)=="--image-finishing"){checkImageFinishing(host,dir,a);return 0;}
        if(app.arguments().value(1)=="--theme-switch"){checkThemeSwitch(host);return 0;}
        if(app.arguments().value(1)=="--stack-bayer-preview"){checkStackBayerPreview(host,dir);return 0;}
        if(app.arguments().value(1)=="--stack-frame-review"){checkInlineStackReview(host,dir);return 0;}
        if(checkStudio(host,dir,app.arguments().value(1)))return 0;
        if(checkWorkbenchLayout(host,dir,app.arguments().value(1)))return 0;
        if(app.arguments().value(1)=="--appearance"){checkAppearance(host,dir);return 0;}
        if(app.arguments().value(1)=="--custom-icons"){checkCustomIcons(host,dir);return 0;}
        if(app.arguments().value(1)=="--script-studio"){checkScriptStudio(host,dir,QDir::fromNativeSeparators(app.arguments().value(2,a)));return 0;}
        if(app.arguments().value(1)=="--ha4"){checkSolarGradient(host,dir,app.arguments().value(2),app.arguments().value(3));return 0;}
        if(app.arguments().value(1)=="--solar-script"){checkSolarScript(host,dir,app.arguments().value(2),app.arguments().value(3));return 0;}
        if(app.arguments().value(1)=="--library"){checkReleaseHelp(host,dir);checkLibrary(host);checkWorkspaceComfort(dir);return 0;}
        if(app.arguments().value(1)=="--p1-ui"){
            host.show();
            const auto fitsPath=dir.filePath("p1_test.fits");
            sms::Image im(80,60,3);
            for(int y=0;y<60;++y)for(int x=0;x<80;++x){
                im.at(x,y,0)=.12f;im.at(x,y,1)=.08f;im.at(x,y,2)=.05f;
            }
            sms::Observation obs;obs.object="Jupiter";obs.basis="P1Test";
            sms::writeFits(fitsPath.toStdWString(),im,obs);
            host.openAsset(fitsPath);host.openAsset(a);
            auto* docFits=asset(host,fitsPath);auto* docA=asset(host,a);
            until([&]{return docFits->property("loaded").toBool()&&docA->property("loaded").toBool();});
            // 1. Display STF on AssetWindow (brightens dark linear image without modifying file).
            auto* viewFits=static_cast<ImageView*>(docFits->findChild<QWidget*>("picture"));
            const int beforeRed=viewFits->currentFrame().pixelColor(40,30).red();
            docFits->findChild<QToolButton*>("assetStf")->click();
            until([&]{return docFits->property("stfApplied").toBool();});
            require(viewFits->currentFrame().pixelColor(40,30).red()>beforeRed+25,"asset STF did not brighten dark linear image");
            auto* assetMid=docFits->findChild<QSlider*>("assetStfMidtones");
            const int automaticMid=assetMid->value();
            require(automaticMid!=500,"enabling asset STF did not set an image-dependent midtone");
            assetMid->setValue(500);docFits->findChild<QPushButton*>("assetStfAuto")->click();
            until([&]{return assetMid->value()==automaticMid&&docFits->property("stfApplied").toBool();});
            // 2. Live hover readout via PreviewClient.
            const auto pt=viewFits->imageRect().center();
            QMouseEvent hover(QEvent::MouseMove,pt,viewFits->mapToGlobal(pt),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(viewFits,&hover);
            until([&]{return !docFits->property("lastReadout").toString().isEmpty();});
            require(docFits->property("lastReadout").toString().contains("R 0.1200"),"live pixel readout mismatch");
            // 3. FITS header viewer.
            auto* hdrAction=docFits->systemMenu()->findChild<QAction*>("inspectFitsHeader");
            require(hdrAction,"missing FITS header menu action");
            hdrAction->trigger();
            auto* hdrWin=host.findChild<QMdiArea*>()->activeSubWindow();
            until([&]{return hdrWin&&hdrWin->property("loaded").toBool();});
            auto* hdrTable=hdrWin->findChild<QTableWidget*>("fitsHeaderTable");
            require(hdrTable&&hdrTable->rowCount()>=5,"FITS header table empty");
            hdrWin->close();
            // 4. Multi-window linked views.
            docFits->findChild<QToolButton*>("linkView")->click();
            docA->findChild<QToolButton*>("linkView")->click();
            viewFits->zoomBy(2.5,viewFits->rect().toRectF().center());
            auto* viewA=static_cast<ImageView*>(docA->findChild<QWidget*>("picture"));
            require(std::abs(viewA->zoom()-viewFits->zoom())<1e-3,"linked views did not synchronize zoom");
            // 5. Daemon preview + STF + ROI local preview.
            auto* w=host.openTool(*findTool("wavelet"),{{"hfGain",120}},fitsPath);
            w->findChild<QPushButton*>("previewButton")->click();
            auto* pv=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return pv&&pv->property("loaded").toBool();});
            auto* pvView=static_cast<ImageView*>(pv->findChild<QWidget*>("previewPicture"));
            const QImage previewLinear=pvView->currentFrame();
            const int pvBefore=previewLinear.pixelColor(40,30).red();
            auto* previewStf=pv->findChild<QCheckBox*>("previewStf");
            auto* previewMid=pv->findChild<QSlider*>("previewStfMidtones");
            const int manualMid=previewMid->value();
            host.activateWindow();
            host.findChild<QMdiArea*>()->setActiveSubWindow(pv);
            pvView->setFocus();
            QApplication::processEvents();
            QTest::keyClick(pvView,Qt::Key_A,Qt::ControlModifier);
            require(previewStf->isChecked(),"Ctrl+A did not enable preview STF");
            until([&]{return pv->property("loaded").toBool()&&previewMid->value()!=manualMid&&
                pvView->currentFrame().pixelColor(40,30).red()>pvBefore+20;});
            QTest::keyClick(pvView,Qt::Key_A,Qt::ControlModifier);
            require(!previewStf->isChecked()&&docFits->findChild<QToolButton*>("assetStf")->isChecked(),
                "second Ctrl+A did not switch only the preview back to linear display");
            until([&]{return pv->property("loaded").toBool()&&pvView->currentFrame()==previewLinear;});
            previewStf->click();
            pv->findChild<QPushButton*>("previewStfReset")->click();
            previewMid->setValue(manualMid);
            until([&]{return pv->property("loaded").toBool()&&pvView->currentFrame().pixelColor(40,30).red()>pvBefore+20;});
            pv->findChild<QPushButton*>("previewStfAuto")->click();
            until([&]{return pv->property("loaded").toBool()&&previewMid->value()!=manualMid;});
            // Select an ROI via Shift-drag and enable ROI-only preview.
            const auto r=pvView->imageRect();
            const QPointF p1(r.left()+r.width()*.25,r.top()+r.height()*.25),p2(r.left()+r.width()*.75,r.top()+r.height()*.75);
            QMouseEvent sp(QEvent::MouseButtonPress,p1,pvView->mapToGlobal(p1),Qt::LeftButton,Qt::LeftButton,Qt::ShiftModifier);
            QMouseEvent sr(QEvent::MouseButtonRelease,p2,pvView->mapToGlobal(p2),Qt::LeftButton,Qt::NoButton,Qt::ShiftModifier);
            QApplication::sendEvent(pvView,&sp);QApplication::sendEvent(pvView,&sr);
            auto* roiBox=pv->findChild<QCheckBox*>("previewRoi");
            require(roiBox&&roiBox->isEnabled(),"ROI checkbox did not enable after Shift-drag");
            roiBox->click();
            until([&]{return pv->property("loaded").toBool()&&pv->property("rasterSize").toSize().width()<80;});
            // 6. 5x5 kernel grid + RGB overlaid histogram checkbox.
            auto* kwin=host.openTool(*findTool("panel-kernel"),{},fitsPath);
            require(kwin->findChild<QWidget*>("kernelMatrix"),"missing 5x5 kernel matrix grid");
            kwin->close();
            pv->findChild<QCheckBox*>("showStatistics")->click();
            until([&]{return pv->property("loaded").toBool();});
            auto* rgbOverlay=pv->findChild<QCheckBox*>("statisticsRgbOverlay");
            require(rgbOverlay&&rgbOverlay->isVisible(),"RGB overlaid histogram toggle missing for RGB image");
            rgbOverlay->click();
            std::cout<<"P1 daemon preview, STF, ROI, live readout, FITS header, linked views, kernel grid and RGB histogram passed.\n";
            return 0;
        }
        if(app.arguments().value(1)=="--compressed-stack")return checkCompressedStack(host,dir,app.arguments().value(2));
        if(app.arguments().value(1)=="--observing"){
            host.show();
            auto* library=host.findChild<QTreeWidget*>("processLibrary");
            const auto entries=library->findItems("盘面测量与经纬网",Qt::MatchExactly|Qt::MatchRecursive);
            require(entries.size()==1&&entries.first()->parent()&&entries.first()->parent()->text(0)=="行星测量与自转",
                    "disk calibration library group");
            emit library->itemDoubleClicked(entries.first(),0);
            auto* calibration=host.findChild<QMdiArea*>()->activeSubWindow();
            require(calibration&&request(calibration)->tool.id=="disk-calibration","open disk calibration from the library");
            require(calibration->findChild<QPushButton*>("measureDisk")&&calibration->findChild<QDoubleSpinBox*>("value_grid")&&
                calibration->findChildren<QToolButton*>("processDrag").size()==1,"merged disk geometry, grid and single apply handle");
            QVariantMap legacyGrid{{"grid",15},{"pa",18}};
            require(restoreTool("diskgrid",legacyGrid)->id=="disk-calibration"&&legacyGrid["geometry-mode"]=="manual"&&legacyGrid["grid"]==15,
                    "restore legacy grid with its measurement settings");
            calibration->findChild<QDoubleSpinBox*>("value_radius")->setValue(42);
            auto* atlas=host.openTool(*findTool("surface-atlas"),{{"body","Moon"},{"utc","2024-04-08T18:42:00Z"}});
            auto* catalog=atlas->findChild<QTableWidget*>("observingFeatures");
            atlas->findChild<QLineEdit*>("observingFeatureSearch")->setText("Tycho");
            until([&]{return catalog->rowCount()>0;});
            require(catalog->item(0,0)->text().contains("Tycho"),"surface atlas search");
            auto* planner=host.openTool(*findTool("observation-planner"),{{"mode",3},{"utc","2019-11-11T00:00:00Z"},{"end","2019-11-12T00:00:00Z"}});
            auto* run=planner->findChild<QPushButton*>("observingRun");run->click();
            until([&]{return run->isEnabled();});
            auto* events=planner->findChild<QTableWidget*>("observingEvents");
            require(events->rowCount()==1&&events->item(0,4)->text()=="行星凌日","planner form and search");
            auto* moons=host.openTool(*findTool("satellite-view"),{{"body","Saturn"},{"utc","2024-04-08T18:42:00Z"}});
            until([&]{return moons->findChild<QTableWidget*>("observingMoons")->rowCount()==8;});
            auto* detector=host.openTool(*findTool("solar-transit-search"));
            require(detector->findChild<QPushButton*>("previewButton"),"transit preview control");
            require(request(detector)->tool.id=="solar-transit-search","native transit drag");
            QString error;
            const auto workspacePath=dir.filePath("observing.ppworkspace");
            require(host.saveWorkspace(workspacePath,error),"observing workspace save");
            Workspace restored(dir.filePath("restored.ini"));restored.show();
            require(restored.loadWorkspace(workspacePath,error),"observing workspace load");
            const auto* restoredRadius=restored.findChild<QDoubleSpinBox*>("value_radius");
            require(restoredRadius&&restoredRadius->value()==42,"restore calibration by its existing tool ID");
            const auto record=dir.filePath("example.pptransits");
            QFile file(record);require(file.open(QIODevice::WriteOnly),"write transit record fixture");
            QJsonObject data{{"format","planetprocessing.solar-transits/1"},{"source",dir.filePath("online.ser")},
                {"source_stamp","42"},{"frames",120},{"first",0},{"last",119},{"events",QJsonArray{QJsonObject{
                    {"clip_first",7},{"first",12},{"peak",16},{"last",19},{"clip_last",24},{"detections",7},{"contrast",.44}}}}};
            file.write(QJsonDocument(data).toJson());file.close();
            host.openAsset(record);
            auto* review=host.findChild<QTableWidget*>("solarTransitEvents");
            require(review&&review->rowCount()==1&&review->item(0,1)->text()=="17","review record frame indexing");
            return 0;
        }
        if(app.arguments().value(1)=="--preview-playback"){checkPreviewPlayback(host,dir,app.arguments().value(2));return 0;}
        if(app.arguments().value(1)=="--framewise-video"){checkFramewiseSequence(host,dir);return 0;}
        if(app.arguments().value(1)=="--channel-outputs"){checkChannelOutputs(host,dir,a);return 0;}
        if(app.arguments().value(1)=="--observed-lrgb"){observedLrgb(host,app.arguments().value(2),app.arguments().value(3));return 0;}
        if(app.arguments().value(1)=="--stack-script"){checkStackScript(host,dir,app.arguments());return 0;}
        if(app.arguments().value(1)=="--drizzle-workflow"){checkDrizzleWorkflow(host,dir,app.arguments());return 0;}
        if(app.arguments().value(1)=="--observed-script"){runObservedScript(host,app.arguments().value(2));return 0;}
        if(app.arguments().value(1)=="--observed-workflow"){checkObservedWorkflow(host,dir,app.arguments());return 0;}
        if(app.arguments().value(1)=="--job-progress"){checkProgressPanel(host);checkResultCache(host,dir);checkQueueExitProtection(host);return 0;}
        if(app.arguments().value(1)=="--channel-handoff"){checkChannelHandoff(host,dir,app.arguments());return 0;}
        if(app.arguments().value(1)=="--joint-preview"){
            if(app.arguments().size()==4){a=QFileInfo(app.arguments()[2]).absoluteFilePath();b=QFileInfo(app.arguments()[3]).absoluteFilePath();}
            host.show();host.openAsset(a);
            auto* crop=host.openTool(*findTool("crop"),{{"crop-width",24},{"crop-height",20}});
            auto* bin=host.openTool(*findTool("menu-bin"),{{"factor",2}});
            auto* cropToggle=crop->findChild<QPushButton*>("previewButton");auto* binToggle=bin->findChild<QPushButton*>("previewButton");
            cropToggle->click();binToggle->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");auto* steps=preview->findChild<QComboBox*>("jointSteps");
            auto size=[&](QSize expected,const std::source_location at=std::source_location::current()){
                until([&]{return preview->property("loaded").toBool()&&preview->property("rasterSize").toSize()==expected;},at);
            };
            require(steps->count()==2&&host.findChildren<QMdiSubWindow*>("sharedPreview").size()==1,"joint preview window or member count");
            size({12,10});crop->findChild<QDoubleSpinBox*>("value_crop-width")->setValue(16);size({8,10});
            host.openAsset(b);size({8,10});require(preview->property("source")==b,"joint preview did not follow document B");
            steps->setCurrentIndex(1);preview->findChild<QPushButton*>("jointEarlier")->click();size({16,20});
            preview->findChild<QPushButton*>("jointRemove")->click();size({16,20});
            require(!binToggle->isChecked()&&cropToggle->isChecked()&&steps->count()==1,"wrong step removed");
            binToggle->click();size({8,10});cropToggle->click();
            require(!cropToggle->isChecked()&&crop->isVisible()&&binToggle->isChecked()&&bin->isVisible()&&steps->count()==1,"releasing one preview closed or disabled another");
            cropToggle->click();size({16,20});binToggle->click();size({16,20});
            require(steps->count()==1&&host.assets().size()==2,"closing a form left a step or generated a file");
            cropToggle->click();until([&]{return preview->property("loaded").toBool()&&steps->count()==0;});
            require(crop->isVisible()&&bin->isVisible()&&!binToggle->isChecked()&&!cropToggle->isChecked(),"released previews closed process forms");
            cropToggle->click();size({16,20});
            preview->close();require(!cropToggle->isChecked(),"closed preview retained membership");
            cropToggle->click();size({16,20});
            const auto chainValues=storeSteps({{findTool("menu-bin"),{{"factor",2}}}});
            auto* chain=host.openTool(*findTool("process-container"),{{"steps",chainValues}});
            auto* chainToggle=chain->findChild<QPushButton*>("previewChain");
            chainToggle->click();size({8,10});
            auto* enabled=preview->findChild<QCheckBox*>("jointEffectVisible");
            enabled->click();size({16,20});
            require(steps->count()==2&&chainToggle->isChecked()&&!enabled->isChecked(),"hidden step was removed");
            enabled->click();size({8,10});
            auto* effect=chain->findChild<QListWidget*>("containerList")->item(0);
            effect->setCheckState(Qt::Unchecked);size({16,20});
            effect->setCheckState(Qt::Checked);size({8,10});
            auto* bypass=chain->findChild<QCheckBox*>("bypassEffects");
            bypass->click();size({16,20});bypass->click();size({8,10});
            require(cropToggle->isChecked()&&chainToggle->isChecked(),"chain did not join live process");
            chainToggle->click();size({16,20});
            require(chain->isVisible()&&crop->isVisible(),"turning off the chain closed a window");
            cropToggle->click();
            auto* resize=host.openTool(*findTool("menu-resize"),{{"scale",75},{"createCopy",false}});
            auto* desk=host.findChild<QMdiArea*>();
            auto switchMode=[&](QMdiSubWindow* from,const QString& id){
                auto* modes=from->findChild<QComboBox*>("processMode");
                const int row=modes->findData(id);require(row>=0,"mode missing");
                modes->setCurrentIndex(row);modes->activated(row);
                for(auto* w:desk->subWindowList())if(w->isVisible()){
                    auto* input=w->findChild<AssetInput*>("input");
                    if(input&&input->property("tool")==id)return w;
                }
                throw std::runtime_error("mode editor not found");
            };
            auto* dimensions=switchMode(resize,"panel-dimensions");auto restored=switchMode(dimensions,"menu-resize");
            auto snapshot=request(restored);require(snapshot->values["scale"].toDouble()==75&&!snapshot->copy,"switching modes lost parameters");
            require(dropAt(snapshot.get(),chain->findChild<QListWidget*>()->viewport()),"saved mode could not enter container");
            auto* orient=host.openTool(*findTool("menu-orient"),{},b);
            auto* orientation=orient->findChild<QComboBox*>("value_orientation");
            orient->findChild<QPushButton*>("previewButton")->click();
            until([&]{return preview->property("loaded").toBool()&&steps->count()==1;});
            const auto originalSize=preview->property("rasterSize").toSize();
            orientation->setCurrentIndex(orientation->findData("右转 90°"));
            size(originalSize.transposed());
            require(request(orient)->values["orientation"]=="右转 90°","preview dropdown lost its selected value");
            orient->findChild<QPushButton*>("previewButton")->click();

            auto mono = [&](const QString& name, int level) {
                QImage image(56, 40, QImage::Format_Grayscale8);
                image.fill(level);
                const auto path = dir.filePath(name + ".png");
                require(image.save(path), "write joint RGB fixture");
                return path;
            };
            const auto red = mono("planet_R", 65);
            const auto green = mono("planet_G", 145);
            const auto blue = mono("planet_B", 95);
            const auto luma = mono("planet_L", 130);
            const auto otherRed = mono("brighter_R", 180);
            host.openAsset(red);
            host.openAsset(green);
            auto* sharpen = host.openTool(*findTool("unsharp"), {{"amount", 0}});
            auto* assembly = host.openTool(*findTool("rgb-combine"), {{"green", green}, {"blue", blue}, {"luma", luma}});
            auto* redInput = assembly->findChild<AssetInput*>("input");
            redInput->setPath(red, true);
            sharpen->findChild<QPushButton*>("previewButton")->click();
            assembly->findChild<QPushButton*>("previewButton")->click();
            auto previewColor = [&] {
                const auto raster = preview->findChild<QWidget*>("previewPicture")->grab().toImage();
                return raster.pixelColor(raster.rect().center());
            };
            size({56, 40});
            require(host.selectedAsset() == green && preview->property("source") == red &&
                previewColor().red() < previewColor().green(), "joint LRGB preview substituted the active green image for R");
            redInput->setPath(otherRed, true);
            size({56, 40});
            require(preview->property("source") == otherRed && previewColor().red() > previewColor().green(),
                "changing the explicitly selected R did not update the joint LRGB preview");

            auto restoreFromMenu = [&] {
                QMenu* switcher = nullptr;
                for (auto* menu : host.findChildren<QMenu*>()) {
                    if (menu->title() == "切换到已打开窗口") switcher = menu;
                }
                require(switcher && QMetaObject::invokeMethod(switcher, "aboutToShow"), "could not open window switcher");
                for (auto* entry : switcher->actions()) {
                    if (entry->text() == preview->windowTitle()) {
                        entry->trigger();
                        return;
                    }
                }
                throw std::runtime_error("preview is missing from window switcher");
            };
            preview->showMinimized();
            require(preview->isMinimized() && !preview->widget()->isVisible(), "preview did not minimize");
            restoreFromMenu();
            QApplication::processEvents();
            if (preview->isMinimized() || !preview->widget()->isVisible() || previewColor().red() <= previewColor().green()) {
                const auto sample = previewColor();
                throw std::runtime_error(QString("Window switcher did not restore the rendered image (minimized=%1, body visible=%2, loaded=%3, RGB=%4/%5/%6)")
                    .arg(preview->isMinimized()).arg(preview->widget()->isVisible()).arg(preview->property("loaded").toBool())
                    .arg(sample.red()).arg(sample.green()).arg(sample.blue()).toStdString());
            }

            redInput->setPath(red, true);
            require(!preview->property("loaded").toBool(), "expected a pending preview update");
            host.hide();
            require(!preview->isVisible(), "preview should be hidden with the workbench");
            size({56, 40});
            host.show();
            restoreFromMenu();
            require(preview->widget()->isVisible() && previewColor().red() < previewColor().green(),
                "restored window lost the frame rendered while hidden");
            checkInPlaceCollapse(preview);
            checkInPlaceCollapse(assembly);
            checkInPlaceCollapse(asset(host,red));
            return 0;
        }
        if(app.arguments().value(1)=="--follow-image"){
            if(app.arguments().size()==4){a=QFileInfo(app.arguments()[2]).absoluteFilePath();b=QFileInfo(app.arguments()[3]).absoluteFilePath();}
            host.show();
            auto* desk=host.findChild<QMdiArea*>();
            auto* form=host.openTool(*findTool("panel-swap"));
            auto* other=host.openTool(*findTool("crop"));
            auto* input=form->findChild<AssetInput*>("input");
            auto* second=other->findChild<AssetInput*>("input");
            require(input->count()==0,"unexpected initial document");
            host.openAsset(a);auto* firstDoc=asset(host,a);
            require(input->path()==a&&second->path()==a,"first document did not reach open forms");
            form->findChild<QPushButton*>("previewButton")->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return preview->property("loaded").toBool();});
            host.openAsset(b);auto* secondDoc=asset(host,b);
            require(input->findData(a)>=0&&input->findData(b)>=0&&input->path()==b&&second->path()==b,"new document not selected");
            until([&]{return preview->property("source")==b&&preview->property("loaded").toBool();});
            desk->setActiveSubWindow(firstDoc);desk->setActiveSubWindow(secondDoc);desk->setActiveSubWindow(firstDoc);
            desk->setActiveSubWindow(form);
            until([&]{return preview->property("source")==a&&preview->property("loaded").toBool();});
            require(input->path()==a&&second->path()==a,"active form lost selected document");
            form->findChild<QPushButton*>("run")->click();
            until([&]{return form->property("completed").toBool();});
            const auto result=host.selectedAsset();
            require(recipe(result)["input"]==a&&input->path()==result,"run used stale input or missed output");
            desk->setActiveSubWindow(secondDoc);secondDoc->close();
            until([&]{return input->findData(b)<0&&!host.assets().contains(b);});
            require(input->path()==host.selectedAsset()&&input->count()==2,"closed source retained");
            return 0;
        }
        if(app.arguments().value(1)=="--pipp-images"){
            auto* collection=host.openTool(*findTool("image-container"));
            auto* list=collection->findChild<QListWidget*>("containerList");
            auto* results=collection->findChild<QListWidget*>("containerResults");QMimeData mime;
            const auto sources=app.arguments().mid(2);require(sources.size()==2,"expected two real images");
            mime.setUrls({QUrl::fromLocalFile(sources[0]),QUrl::fromLocalFile(sources[1])});
            require(dropAt(&mime,list->viewport())&&list->count()==2,"real source image drop failed");
            auto* tool=host.openTool(*findTool("pipp-resize"),{{"width",80},{"height",64},{"aspect","指定宽高"},{"createCopy",true}},sources[0]);
            require(dropAt(request(tool).get(),list->viewport()),"PIPP image container drop rejected");
            until([&]{return collection->widget()->property("completed").toBool()&&results->count()==2;});
            require(list->count()==2,"PIPP copies entered the input list");
            for(int i=0;i<2;++i){
                const auto path=results->item(i)->data(Qt::UserRole).toString();
                require(path.endsWith(".fits")&&recipe(path)["input"]==sources[i],"PIPP result did not preserve input association");
                QFile file(path);require(file.open(QIODevice::ReadOnly),"missing PIPP result");
                const auto header=QString::fromLatin1(file.read(2880));
                require(header.contains(QRegularExpression("NAXIS1\\s*=\\s*80\\b"))&&header.contains(QRegularExpression("NAXIS2\\s*=\\s*64\\b")),"PIPP batch size mismatch");
            }
            return 0;
        }
        if(app.arguments().value(1)=="--panel-chain"){
            const auto source=QFileInfo(app.arguments().value(2)).absoluteFilePath();
            host.show();host.openAsset(source);auto* target=asset(host,source);
            until([&]{return target&&target->property("loaded").toBool();});
            auto* notch=host.openTool(*findTool("panel-notch"),{},source);
            notch->findChild<QPushButton*>("selectNoisePeak")->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");until([&]{return preview&&preview->property("loaded").toBool();});
            auto* view=static_cast<ImageView*>(preview->findChild<QWidget*>("previewPicture"));
            require(view&&view->pointPicked,"spectrum peak picker missing");
            auto size=preview->property("rasterSize").toSize();view->pointPicked(QPoint(size.width()*3/4,size.height()/2),Qt::LeftButton);
            require(std::abs(request(notch)->values["fx"].toDouble()-.25)<1e-6,"spectrum coordinate mismatch");
            auto* editor=host.openTool(*findTool("imppg-points"),{},source);
            auto* stored=editor->findChild<QLineEdit*>("value_curve-points");
            auto* button=stored->parentWidget()->findChild<QPushButton*>();
            QTimer::singleShot(0,[&]{
                auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if(!dialog)return;
                for(auto* b:dialog->findChildren<QPushButton*>())if(b->text()=="添加点"){b->click();break;}
                dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            });button->click();
            require(QJsonDocument::fromJson(request(editor)->values["curve-points"].toString().toUtf8()).array().size()==4,"curve point editor lost added point");
            QVariantList steps{QVariantMap{{"id","panel-notch"},{"values",request(notch)->values}},
                QVariantMap{{"id","panel-resample"},{"values",QVariantMap{{"kernel","Lanczos 3"},{"scale",50}}}},
                QVariantMap{{"id","panel-levels"},{"values",QVariantMap{{"black",.04},{"white",.95},{"gamma",1.25}}}},
                QVariantMap{{"id","panel-dimensions"},{"values",QVariantMap{{"width",24},{"aspect","指定宽高"},{"height",16}}}}};
            auto* chain=host.openTool(*findTool("process-container"),{{"steps",steps},{"createCopy",false}},source);
            require(drop(request(chain).get(),target),"panel chain drop failed");
            until([&]{return chain->widget()->property("completed").toBool()&&target->property("asset").toString().endsWith("panel-dimensions.fits");});
            QFile result(target->property("asset").toString());
            require(result.open(QIODevice::ReadOnly),"cannot read dropped result");
            const QString header=QString::fromLatin1(result.read(2880));
            require(header.contains(QRegularExpression("NAXIS1\\s*=\\s*24\\b"))&&header.contains(QRegularExpression("NAXIS2\\s*=\\s*16\\b")),"wrong size from dropped process container");
            result.close();
            for(const auto& id:{QString("panel-clone"),QString("intensity-profile")}){
                auto* w=host.openTool(*findTool(id),{{"createCopy",false}},target->property("asset").toString());
                w->findChild<QPushButton*>("pickTwoPoints")->click();
                until([&]{return preview->property("loaded").toBool()&&preview->property("source")==target->property("asset");});
                view->pointPicked({3,3},Qt::LeftButton);view->pointPicked({10,3},Qt::LeftButton);
                require(request(w)->values["x2"].toInt()==10,"second picked coordinate missing");
                require(drop(request(w).get(),target),"two-point operation drop rejected");
                until([&]{return target->property("loaded").toBool()&&target->property("asset").toString().endsWith(id+".fits");});
            }
            auto* measurements=target->findChild<QPushButton*>("openMeasurements");
            until([&]{return !measurements->property("path").toString().isEmpty();});measurements->click();
            auto* table=host.findChild<QTableWidget*>("measurementTable");
            require(table&&table->rowCount()==8&&table->item(7,0)->text()=="7"&&host.findChild<QWidget*>("profileChart"),"profile chart or sampled measurements missing");
            return 0;
        }
        if(app.arguments().value(1)=="--timeline-rollover"){
            host.setAttribute(Qt::WA_DontShowOnScreen);host.show();
            const auto first=QDateTime(QDate(2026,11,30),QTime(23,40,49),QTimeZone::utc());
            auto* eph=host.openTool(ephemerisTableTool(),{{"utc",first.toString(Qt::ISODate)},{"body","Jupiter"},
                {"rows",41},{"cadence",60},{"longitude",121},{"latitude",31}});
            auto* start=eph->findChild<QPushButton*>("wjRun");auto* table=eph->findChild<QTableWidget*>("wjTable");
            start->click();QElapsedTimer timer;timer.start();
            while(!start->isEnabled()&&timer.elapsed()<90000){QApplication::processEvents(QEventLoop::AllEvents,30);QThread::msleep(5);}
            require(eph->property("completed").toBool()&&table->rowCount()==41,"incomplete 41-row original ephemeris");
            for(int i=0;i<41;++i){
                const auto at=first.addSecs(60*i);require(table->item(i,0)->text()==at.toString("yyyy-MM-dd HH:mm:ss"),"UTC calendar rollover");
                if(i>0){double delta=std::remainder(table->item(i,3)->text().toDouble()-table->item(i-1,3)->text().toDouble(),360.);
                    require(delta>.59&&delta<.62,"Jupiter system II rotation across UTC midnight");}
            }
            return 0;
        }
        if(app.arguments().value(1)=="--packaged-assets"){
            host.setAttribute(Qt::WA_DontShowOnScreen);host.show();
            QAction* demo=nullptr;for(auto* action:host.findChildren<QAction*>())if(action->text()=="打开木星实拍示例")demo=action;
            require(demo,"missing packaged observing example action");demo->trigger();
            const auto inputs=host.assets();require(inputs.size()==2,"packaged example input count");
            for(const auto& path:inputs){auto* document=asset(host,path);until([&]{return document->property("loaded").toBool();});}
            QMdiSubWindow *chain=nullptr,*collection=nullptr;
            for(auto* w:host.findChild<QMdiArea*>()->subWindowList()){
                if(w->widget()->objectName()=="process-container")chain=w;
                if(w->widget()->objectName()=="image-container")collection=w;
            }
            require(chain&&collection,"packaged containers");auto* list=collection->findChild<QListWidget*>("containerList");
            auto* results=collection->findChild<QListWidget*>("containerResults");
            require(dropAt(request(chain).get(),list->viewport()),"packaged batch drop rejected");
            until([&]{return results->count()==2&&collection->widget()->property("completed").toBool();});
            auto* ephem=host.openTool(ephemerisTool(),{{"body","Jupiter"},{"utc","2011-02-24T18:12:42Z"}});
            auto* calculation=ephem->findChild<QPushButton*>("wjRun");require(calculation->isEnabled(),"system WinJUPOS discovery");
            calculation->click();until([&]{return ephem->property("completed").toBool();});
            require(ephem->findChild<QPlainTextEdit*>("wjResult")->toPlainText().contains("CM II = 311."),"packaged internal ephemeris reference");
            std::cout<<"Packaged menu opened both observed images, processed both copies, and calculated the internal ephemeris.\n";return 0;
        }
        if(app.arguments().value(1)=="--observing-workspace"){
            const auto args=app.arguments();require(args.size()==5,"two stacked images and a workspace file are required");
            const QString first=QFileInfo(args[2]).absoluteFilePath(),second=QFileInfo(args[3]).absoluteFilePath(),saved=args[4];
            host.resize(1460,900);host.setAttribute(Qt::WA_DontShowOnScreen);host.show();host.openAsset(first);host.openAsset(second);
            auto* a=asset(host,first);auto* b=asset(host,second);
            until([&]{return a->property("loaded").toBool()&&b->property("loaded").toBool();});
            a->setGeometry(12,12,470,390);b->setGeometry(490,12,470,390);
            QVariantList images{QVariantMap{{"path",first},{"label","木星 · 170 帧叠加"}},QVariantMap{{"path",second},{"label","木星 · 681 帧叠加"}}};
            const QVariantMap parameters{{"steps",storeSteps({{findTool("wavelet-layers"),{{"layer-1",65},{"layer-2",35},{"layer-3",15}}},
                {findTool("unsharp"),{{"amount",.30}}}})},{"createCopy",true}};
            auto* collection=host.openTool(*findTool("image-container"),{{"images",images}});collection->setGeometry(12,414,470,330);
            auto* chain=host.openTool(*findTool("process-container"),parameters);chain->setGeometry(490,414,470,330);
            host.pin(*findTool("process-container"),parameters,"木星 · 六层小波与 USM",{980,20});
            QString message;require(host.saveWorkspace(saved,message),"could not save observing workspace");
            Workspace restored(dir.filePath("restored.ini"));restored.resultsDir=dir.filePath("restored-products");
            restored.resize(1460,900);restored.setAttribute(Qt::WA_DontShowOnScreen);restored.show();
            require(restored.loadWorkspace(saved,message),"could not restore observing workspace");
            QMdiSubWindow *restoredChain=nullptr,*restoredList=nullptr;
            for(auto* w:restored.findChild<QMdiArea*>()->subWindowList()){
                if(w->widget()->objectName()=="process-container")restoredChain=w;
                if(w->widget()->objectName()=="image-container")restoredList=w;
            }
            require(restoredChain&&restoredList,"missing restored containers");auto* list=restoredList->findChild<QListWidget*>("containerList");
            auto* results=restoredList->findChild<QListWidget*>("containerResults");
            require(list->count()==2&&dropAt(request(restoredChain).get(),list->viewport()),"observing batch rejected");
            until([&]{return results->count()==2&&restoredList->widget()->property("completed").toBool();});
            auto* previewButton=restoredChain->findChild<QPushButton*>("previewChain");restored.findChild<QMdiArea*>()->setActiveSubWindow(asset(restored,second));
            previewButton->click();auto* preview=restored.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return preview&&preview->property("loaded").toBool();});
            for(int i=0;i<2;++i)require(QFileInfo(results->item(i)->data(Qt::UserRole).toString()).size()>2880,"missing observing batch product");
            std::cout<<"Restored two real images and two ordered steps; drag-to-collection generated both FITS copies and shared preview loaded.\n";return 0;
        }
        if(app.arguments().contains("--capture-workflow")||app.arguments().contains("--capture-atlas")){
            const auto options=app.arguments();const bool atlas=options[1]=="--capture-atlas";
            require(options.size()==(atlas?6:4),"capture arguments: source [map utc] output");
            QDir fonts(qEnvironmentVariable("WINDIR")+"/Fonts");
            for(auto f:{"msyh.ttc","msyhbd.ttc","seguisym.ttf"})QFontDatabase::addApplicationFont(fonts.filePath(f));
            app.setFont(QFont("Microsoft YaHei UI",9));
            host.resize(1670,1000);host.setAttribute(Qt::WA_DontShowOnScreen);host.show();host.openAsset(options[2]);
            auto* source=asset(host,options[2]);require(source,"capture source");auto* desk=host.findChild<QMdiArea*>();
            until([&]{return source->property("loaded").toBool();});source->setGeometry(16,12,550,380);
            if(atlas){
                host.openAsset(options[3]);auto* map=asset(host,options[3]);until([&]{return map->property("loaded").toBool();});
                map->setGeometry(590,14,770,405);
                map->findChild<QPushButton*>("openCoverage")->click();auto* coverage=desk->activeSubWindow();coverage->setGeometry(638,453,720,395);
                auto* ephem=host.openTool(ephemerisTableTool(),{{"body","Jupiter"},{"utc",options[4]},{"rows",4},{"cadence",60}});
                ephem->setGeometry(12,402,610,515);ephem->findChild<QPushButton*>("wjRun")->click();
                until([&]{return ephem->property("completed").toBool()&&coverage->property("loaded").toBool();});
            }else{
                auto steps=storeSteps({{findTool("wavelet-layers"),{{"layer-1",70},{"layer-2",55},{"layer-3",25}}},{findTool("unsharp"),{{"amount",.4}}}});
                auto* chain=host.openTool(*findTool("process-container"),{{"steps",steps}});
                chain->setGeometry(15,415,530,340);auto* list=chain->findChild<QListWidget*>();list->setCurrentRow(0);list->itemClicked(list->item(0));
                auto* editor=desk->activeSubWindow();editor->setGeometry(595,15,540,445);
                auto* button=chain->findChild<QPushButton*>("previewChain");button->click();auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
                until([&]{return preview->property("loaded").toBool();});preview->setGeometry(655,480,650,434);
                preview->findChild<QCheckBox*>("compareOriginal")->setChecked(true);
                until([&]{return preview->property("loaded").toBool();});
            }
            QApplication::processEvents();require(host.grab().save(options.back()),"write actual desktop capture");return 0;
        }
        if(app.arguments().contains("--ephemeris")){
            host.setAttribute(Qt::WA_DontShowOnScreen);host.show();
            auto* w=host.openTool(ephemerisTool());
            auto* body=w->findChild<QComboBox*>("wjBody");auto* time=w->findChild<QDateTimeEdit*>("wjUtc");
            time->setDateTime(QDateTime(QDate(2011,2,24),QTime(18,12,42),QTimeZone::utc()));
            for(int i=0;i<body->count();++i){
                body->setCurrentIndex(i);auto* run=w->findChild<QPushButton*>("wjRun");run->click();until([&]{return run->isEnabled();});
                auto text=w->findChild<QPlainTextEdit*>("wjResult")->toPlainText();
                if(!w->property("completed").toBool())throw std::runtime_error(text.toStdString());
                
                std::cout<<"PASS "<<body->currentData().toString().toStdString()<<" "<<text.section('\n',1).toStdString()<<"\n";
            }
            body->setCurrentIndex(body->findData("Moon"));
            time->setDateTime(QDateTime(QDate(1987,10,18),QTime(12,0),QTimeZone::utc()));
            w->findChild<QDoubleSpinBox*>("value_longitude")->setValue(15);
            w->findChild<QDoubleSpinBox*>("value_latitude")->setValue(50);
            auto* run=w->findChild<QPushButton*>("wjRun");run->click();until([&]{return run->isEnabled();});
            const auto moon=w->findChild<QPlainTextEdit*>("wjResult")->toPlainText();
            require(w->property("completed").toBool() && std::abs(QRegularExpression(R"(Alt\. = ([-.0-9]+))").match(moon).captured(1).toDouble()-25.)<1,"documented Moon observer position");
            auto* eph=host.openTool(ephemerisTool(),{{"body","Jupiter"},{"utc","2011-02-24T18:12:42Z"},{"rows",3},{"cadence",90}});
            eph->findChild<QComboBox*>("processMode")->setCurrentIndex(1);
            auto* calculate=eph->findChild<QPushButton*>("wjRun");calculate->click();until([&]{return calculate->isEnabled();});
            auto* table=eph->findChild<QTableWidget*>("wjTable");auto* cm=eph->findChild<QComboBox*>("wjSystem");
            require(eph->property("completed").toBool()&&table->rowCount()==3&&std::abs(table->item(0,4)->text().toDouble()-196.)<1.&&table->item(2,0)->text().endsWith("18:15:42"),"official ephemeris timeline");
            table->selectRow(1);cm->setCurrentText("CM II");eph->findChild<QPushButton*>("wjMap")->click();
            auto* projection=host.findChild<QMdiArea*>()->activeSubWindow();auto projectionParams=request(projection);
            require(projectionParams->tool.id=="diskmap"&&std::abs(projectionParams->values["meridian"].toDouble()-table->item(1,3)->text().toDouble())<.006&&projectionParams->values["cm-system"]=="CM II","CM transfer");
            auto path=dir.filePath("official.csv");FileDialogInput select(path);
            eph->findChild<QPushButton*>("wjCsv")->click();
            QFile csv(path);require(csv.open(QIODevice::ReadOnly),"official CSV missing");const auto lines=csv.readAll().trimmed().split('\n');
            require(lines.size()==4&&lines[1].startsWith("2011-02-24T18:12:42Z,Jupiter,0,0,,")&&std::abs(lines[1].split(',')[5].toDouble()-86.)<.6&&std::abs(lines[1].split(',')[6].toDouble()-311.1)<.6,"CSV time/units/CM systems");
            eph->findChild<QDoubleSpinBox*>("value_rows")->setValue(120);calculate->click();eph->findChild<QPushButton*>("wjStop")->click();
            until([&]{return calculate->isEnabled();});require(!eph->property("completed").toBool()&&table->rowCount()<120,"official ephemeris cancellation");
            return 0;
        }
        host.setAttribute(Qt::WA_DontShowOnScreen);host.show();host.openAsset(a);host.openAsset(b);
        auto* originalA=asset(host,a);auto* originalB=asset(host,b);
        until([&]{return originalA->property("loaded").toBool()&&originalB->property("loaded").toBool();});
        if(app.arguments().contains("--workspace")){
            const auto* stretch=findTool("stretch");auto* editor=host.openTool(*stretch,{{"mid",.29},{"createCopy",false}},a);
            require(drop(request(editor).get(),originalA),"workspace fixture edit");
            until([&]{return originalA->property("asset")!=a&&originalA->property("loaded").toBool();});
            const auto processed=originalA->property("asset").toString();
            auto* view=static_cast<ImageView*>(originalA->findChild<QWidget*>("picture"));view->actualSize();view->zoomBy(3.,view->rect().center());
            const auto before=view->viewState();
            originalA->setGeometry(32,27,420,315);
            QVariantList steps{QVariantMap{{"id","register"},{"values",QVariantMap{{"reference",a}}},{"copy",true}},
                               QVariantMap{{"id","stretch"},{"values",QVariantMap{{"mid",.32}}},{"copy",false}}};
            host.openTool(*findTool("process-container"),{{"steps",steps},{"createCopy",false}});
            host.openTool(*findTool("image-container"),{{"images",QVariantList{QVariantMap{{"path",b},{"label","比较图"}}}},
                {"results",QVariantList{QVariantMap{{"path",processed},{"label","已有结果"}}}},{"showResults",true}});
            host.pin(*findTool("process-container"),{{"steps",steps}},"月面流程",{30,115});
            const QRect originalBGeometry(80,85,560,330);
            originalB->setGeometry(originalBGeometry);
            originalB->showShaded();
            host.findChild<QMdiArea*>()->setActiveSubWindow(originalA);
            const auto path=dir.filePath("观测.ppworkspace");QString msg;require(host.saveWorkspace(path,msg),"save workspace");
            QFile saved(path);require(saved.open(QIODevice::ReadOnly),"read stored workspace");
            auto bytes=saved.readAll();require(!bytes.contains(a.toUtf8())&&bytes.contains("A.png"),"project-local path was not relative");
            Workspace restored(dir.filePath("second.ini"));restored.resultsDir=dir.filePath("restored-jobs");restored.setAttribute(Qt::WA_DontShowOnScreen);restored.show();
            require(restored.loadWorkspace(path,msg),"could not load workspace");auto* restoredImage=asset(restored,processed);
            require(restoredImage&&restored.assets().size()==2,"missing documents");
            auto* foldedImage=asset(restored,b);
            require(foldedImage&&foldedImage->isShaded()&&foldedImage->pos()==originalBGeometry.topLeft(),"folded image position did not round-trip");
            until([&]{return restoredImage->property("loaded").toBool();});
            auto* restoredView=static_cast<ImageView*>(restoredImage->findChild<QWidget*>("picture"));
            require(restoredView->viewState()["zoom"]==before["zoom"]&&restoredImage->geometry().size()==QSize(420,315),"view geometry/zoom");
            auto* desk=restored.findChild<QMdiArea*>();QMdiSubWindow *chain=nullptr,*collection=nullptr,*form=nullptr;
            for(auto* w:desk->subWindowList()){
                if(w->widget()->objectName()=="process-container")chain=w;
                if(w->widget()->objectName()=="image-container")collection=w;
                if(w->findChild<QDoubleSpinBox*>("value_mid"))form=w;
            }
            require(chain&&collection&&form&&collection->findChild<QListWidget*>("containerList")->item(0)->text()=="比较图","container restoration");
            auto* previous=collection->findChild<QListWidget*>("containerResults");
            require(previous->count()==1&&previous->item(0)->data(Qt::UserRole).toString()==processed&&previous->item(0)->text()=="已有结果"&&
                collection->findChild<QTabWidget*>("imageContainerTabs")->currentIndex()==1,"workspace did not restore the result list separately");
            auto payload=request(chain);require(payload->steps.size()==2&&payload->steps[0].tool->id=="register"&&payload->steps[0].values["reference"]==a&&payload->steps[1].values["mid"]==.32&&!payload->copy,"process chain or linked path changed");
            require(form->findChild<AssetInput*>("input")->path()==processed&&!request(form)->copy&&request(form)->values["mid"]==.29,"process input/parameters");
            desk->setActiveSubWindow(restoredImage);auto* undo=restored.findChild<QAction*>("undoImage");
            require(undo->isEnabled(),"history lost");undo->trigger();until([&]{return restoredImage->property("asset")==a&&restoredImage->property("loaded").toBool();});
            require(!QDir(restored.resultsDir).exists(),"workspace restore executed a job");
            const auto buttons=restored.findChildren<QToolButton*>();
            require(std::count_if(buttons.cbegin(),buttons.cend(),[](auto* b){return b->text()=="月面流程";})==1,"custom desktop icon not restored");
            QFile invalid(dir.filePath("bad.ppworkspace"));require(invalid.open(QIODevice::WriteOnly),"invalid fixture");invalid.write("{}");invalid.close();
            const auto n=desk->subWindowList().size();require(!restored.loadWorkspace(invalid.fileName(),msg)&&desk->subWindowList().size()==n,"invalid workspace modified desktop");
            restored.openAsset(b);
            require(!foldedImage->isShaded()&&foldedImage->geometry()==originalBGeometry&&foldedImage->widget()->isVisible(),
                "reopening a folded image lost its saved expanded size or content");
            return 0;
        }
        if(app.arguments().contains("--ordered-list")){
            auto* search=host.findChild<QLineEdit*>("processSearch");require(search,"library search is missing");
            search->setText("行星 地图拼接");QMetaObject::invokeMethod(search,"returnPressed");
            auto* atlas=host.findChild<QMdiArea*>()->activeSubWindow();require(request(atlas)->tool.id=="disk-atlas","search did not open selected process");search->clear();
            auto* collection=host.openTool(*findTool("image-container"));auto* list=collection->findChild<QListWidget*>("containerList");
            const auto manifest=dir.filePath("拍摄顺序.smslist");QFile source(manifest);require(source.open(QIODevice::WriteOnly),"write manifest");
            source.write("\xEF\xBB\xBF# custom sequence\r\nB.png\r\nA.png\r\nB.png\r\n");source.close();
            QMimeData dropList;dropList.setUrls({QUrl::fromLocalFile(manifest)});require(dropAt(&dropList,list->viewport())&&list->count()==2,"manifest import/deduplication");
            collection->findChild<QPushButton*>("openSequence")->click();const auto ordered=host.selectedAsset();
            require(ordered.endsWith(".smslist")&&ordered!=manifest,"container did not publish ordered sequence");
            QFile stored(ordered);require(stored.open(QIODevice::ReadOnly)&&stored.readAll()==b.toUtf8()+'\n'+a.toUtf8()+'\n',"container output order");
            auto* doc=asset(host,ordered);until([&]{return doc->property("loaded").toBool();});
            require(doc->findChild<QSpinBox*>("frameNumber")->maximum()==2,"manifest frame count");
            const auto w=pp::workerPath("pp_image");
            auto render=[&](const QString& path,int frame,const QString& file){
                QProcess p;p.start(w,{"preview",path,file,"frame",QString::number(frame)});require(p.waitForFinished(20000)&&p.exitCode()==0,"sequence preview");return QImage(file);
            };
            require(render(manifest,0,dir.filePath("first.bmp"))==render(b,0,dir.filePath("comparison.bmp")),"BOM relative manifest or sequence rendering differs");
            QFile bad(dir.filePath("missing.smslist"));require(bad.open(QIODevice::WriteOnly),"missing manifest fixture");bad.write("A.png\nmissing.png\n");bad.close();
            QMimeData missing;missing.setUrls({QUrl::fromLocalFile(bad.fileName())});dropAt(&missing,list->viewport());
            require(list->count()==2,"partial list import after missing image");
            const auto covered=dir.filePath("combined.png");require(QFile::copy(a,covered),"covered image fixture");
            QProcess converter;converter.start(w,{"convert",b,dir.filePath("combined_coverage.tif")});require(converter.waitForFinished(20000)&&converter.exitCode()==0,"coverage fixture");
            host.openAsset(covered);auto* back=asset(host,covered);
            until([&]{return back->property("loaded").toBool();});auto* coverage=back->findChild<QPushButton*>("openCoverage");require(coverage->isVisibleTo(back),"coverage link missing");
            coverage->click();require(host.selectedAsset().endsWith("combined_coverage.tif"),"coverage image did not open");
            checkContainerHandoff(host,a,b,manifest);
            return 0;
        }
        if(app.arguments().contains("--segments")){
            host.setAttribute(Qt::WA_DontShowOnScreen);host.show();
            const quint64 epoch=638886534561234567ULL,zone=8ULL*3600*10000000;
            QVector<quint64> delta{0,5000000,10000000,33000000,36000000,41000000,49900000};
            const QString src=dir.filePath("土星长录像.ser");QFile source(src);require(source.open(QIODevice::WriteOnly),"SER fixture");
            QByteArray header(178,'\0');header.replace(0,14,"LUCAM-RECORDER");
            header[26]=12;header[30]=8;header[34]=8;header[38]=char(delta.size());
            for(int i=0;i<8;++i){header[162+i]=char((epoch+zone)>>(8*i));header[170+i]=char(epoch>>(8*i));}
            source.write(header);for(int i=0;i<delta.size();++i)source.write(QByteArray(96,char(30+i*11)));
            QDataStream times(&source);times.setByteOrder(QDataStream::LittleEndian);for(auto d:delta)times<<quint64(epoch+d);source.close();
            host.openAsset(src);auto* recording=asset(host,src);until([&]{return recording->property("loaded").toBool();});
            auto* locate=recording->findChild<QPushButton*>("locateUtc");require(locate->isVisible(),"UTC navigation missing");locate->click();
            auto* lookup=host.findChild<QMdiArea*>()->activeSubWindow();
            const auto wanted=epoch+delta[4];
            const auto whole=QDateTime::fromSecsSinceEpoch(qint64(wanted/10000000)-62135596800LL,QTimeZone::utc()).toString("yyyy-MM-ddTHH:mm:ss");
            lookup->findChild<QLineEdit*>("lookupUtc")->setText(whole+"."+QString::number(wanted%10000000).rightJustified(7,'0')+"Z");
            lookup->findChild<QPushButton*>("lookupRun")->click();
            until([&]{return lookup->property("matchedFrame").toInt()==5&&recording->property("loaded").toBool();});
            require(recording->findChild<QSpinBox*>("frameNumber")->value()==5,"UTC navigation wrong frame");
            // Channel extraction writes UTC into FITS headers. Verify the actual GUI also
            // exposes navigation on that sequence and retains the original frame numbering.
            const auto timed=dir.filePath("拆分通道_R");require(QDir().mkpath(timed),"timed sequence folder");
            for(int i=0;i<3;++i){
                const auto file=QDir(timed).filePath(QString("R_%1.fits").arg(i+1));
                sms::writeFits(file.toStdWString(),sms::Image(32,32,1,.2f),
                    i==1?sms::Observation{}:sms::referenceObservation({},epoch+delta[i*2],"UTC test"));
            }
            host.openAsset(timed);auto* channel=asset(host,timed);
            until([&]{return channel->property("loaded").toBool();});
            auto* jump=channel->findChild<QPushButton*>("locateUtc");
            require(jump&&jump->isVisible(),"FITS UTC navigation missing");
            jump->click();auto* channelLookup=host.findChild<QMdiArea*>()->activeSubWindow();
            channelLookup->findChild<QLineEdit*>("lookupUtc")->setText(lookup->findChild<QLineEdit*>("lookupUtc")->text());
            channelLookup->findChild<QPushButton*>("lookupRun")->click();
            until([&]{return channelLookup->property("matchedFrame").toInt()==3&&channel->property("loaded").toBool();});
            require(channel->findChild<QSpinBox*>("frameNumber")->value()==3,"FITS UTC navigation skipped the untimed row");
            channelLookup->close();channel->close();
            QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
            host.findChild<QMdiArea*>()->setActiveSubWindow(recording);
            require(host.selectedAsset()==src,"original recording did not regain focus for segment planning");
            const auto path=dir.filePath("capture.ppsegments");
            QProcess job;const auto exe=pp::workerPath("pp_image");
            auto run=[&](const QStringList& args){job.start(exe,args);require(job.waitForFinished(20000),"segment worker timeout");return job.exitCode();};
            require(run({"segment-plan",src,path,"seconds","1"})==0,"segment plan failed");
            const auto plan=readSegmentPlan(path);
            require(plan.error.isEmpty()&&plan.rows.size()==4&&plan.utc&&plan.rows[2].first==3&&plan.rows[2].last==5&&plan.rows[2].middle==epoch+delta[4],"UTC boundaries or gaps");
            auto* planning=host.openTool(*findTool("segment-plan"),{{"seconds",1}},src);
            planning->findChild<QPushButton*>("previewButton")->click();
            auto* planPreview=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return planPreview->property("loaded").toBool();});
            require(planPreview->findChild<QLabel*>("previewMessage")->text().contains("共 4 段")&&!QFileInfo::exists(host.resultsDir),
                    "segment planning did not preview a temporary report");
            host.openAsset(path);auto* window=host.findChild<QMdiArea*>()->activeSubWindow();until([&]{return window->property("loaded").toBool();});
            auto* table=window->findChild<QTableView*>("segmentTable");require(table&&table->model()->rowCount()==4,"segment table absent");
            table->selectRow(2);window->findChild<QPushButton*>("segmentPreview")->click();auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return preview&&preview->property("loaded").toBool();});
            require(preview->property("sequenceFrame").toInt()==4,"wrong segment midpoint");
            window->findChild<QPushButton*>("segmentRotation")->click();
            auto* rotate=host.findChild<QMdiArea*>()->activeSubWindow();const auto rp=request(rotate)->values;
            require(rp["first"].toInt()==3&&rp["last"].toInt()==5&&rp["body"]=="土星近似","segment derotation handoff");
            window->findChild<QPushButton*>("segmentEphemeris")->click();
            auto* eph=host.findChild<QMdiArea*>()->activeSubWindow();const auto dt=eph->findChild<QDateTimeEdit*>("wjUtc")->dateTime();
            const auto expectedUtc=qint64((epoch+(delta[3]+delta[5])/2)/10000000)-62135596800LL;
            require(dt.toSecsSinceEpoch()==expectedUtc&&eph->findChild<QComboBox*>("wjBody")->currentData()=="Saturn","segment UTC/planet ephemeris");
            auto* existing=host.openTool(*findTool("segment-export"));
            require(dropAt(dragPayload(window).get(),existing->widget()),"segment result drag");
            require(request(existing)->values["segment-first"].toInt()==3&&request(existing)->values["segment-last"].toInt()==3,"segment selection lost");
            window->findChild<QPushButton*>("segmentExport")->click();until([&]{return window->property("completed").toBool();});
            const auto output=host.selectedAsset();QFile piece(output);require(piece.open(QIODevice::ReadOnly),"missing exported segment");
            const auto bytes=piece.readAll();auto u64=[&](int pos){quint64 v=0;for(int i=7;i>=0;--i)v=(v<<8)|uchar(bytes[pos+i]);return v;};
            require(bytes.size()==178+3*(96+8)&&bytes[38]==3&&u64(170)==epoch+delta[3]&&u64(162)==epoch+delta[3]+zone,"segment header times");
            for(int i=0;i<3;++i)require(bytes.mid(178+96*i,96)==QByteArray(96,char(30+(i+3)*11))&&u64(178+3*96+i*8)==epoch+delta[i+3],"segment pixels or UTC trailer");
            table->selectionModel()->setCurrentIndex(table->model()->index(0,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
            table->selectionModel()->select(table->model()->index(1,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
            window->findChild<QPushButton*>("segmentExport")->click();until([&]{return window->property("completed").toBool();});
            auto* handoff=window->findChild<QPushButton*>("segmentTableToContainer");
            require(handoff&&handoff->isVisible(),"segment table has no handoff to an image container");handoff->click();
            auto* container=host.findChild<QMdiArea*>()->activeSubWindow();
            auto* clips=container->findChild<QListWidget*>("containerList");
            require(clips&&clips->count()==2&&clips->item(0)->text().startsWith("0001")&&clips->item(1)->text().startsWith("0002"),
                    "segment handoff did not import exactly the exported recordings in order");
            require(source.open(QIODevice::ReadWrite)&&source.seek(178+7*96+5*8),"modify fixture clock");
            QDataStream adjusted(&source);adjusted.setByteOrder(QDataStream::LittleEndian);adjusted<<quint64(epoch+35000000);source.close();
            const auto strict=dir.filePath("strict.ppsegments"),recovered=dir.filePath("recovered.ppsegments");
            require(run({"segment-plan",src,strict,"seconds","1","clock-reset","回退时报错"})!=0&&!QFileInfo::exists(strict),"strict segmentation accepted a clock reversal");
            require(run({"segment-plan",src,recovered,"seconds","1"})==0,"split on reversal failed");
            const auto corrected=readSegmentPlan(recovered);
            require(corrected.error.isEmpty()&&corrected.clockResets==1&&corrected.rows.size()==5&&corrected.rows[3].first==5,"clock discontinuity was not preserved");
            const auto bad=dir.filePath("bad-segments");require(run({"segment-export",src,bad,"plan",path})!=0&&!QFileInfo::exists(bad),"stale plan accepted");
            return 0;
        }
        if(app.arguments().value(1)=="--original-chain"||app.arguments().value(1)=="--astro-chain"){
            auto source=QFileInfo(app.arguments().value(3)).absoluteFilePath();
            QFile script(dir.filePath("往返.lua"));require(script.open(QIODevice::WriteOnly),"create original script");
            script.write("return imppg.load_image(PP_INPUT)\n");script.close();
            host.openAsset(source);auto* target=asset(host,source);until([&]{return target&&target->property("loaded").toBool();});
            const bool astro=app.arguments().value(1)=="--astro-chain";
            QVariantMap settings{{"exe",app.arguments().value(2)}};
            if(astro)settings["strength"]=4;else settings["preset"]=script.fileName();
            QVariantList steps{
                QVariantMap{{"id",astro?"astro-local":"imppg-original"},{"values",settings}},
                QVariantMap{{"id","crop"},{"values",QVariantMap{{"crop-width",24},{"crop-height",16}}}}};
            auto* chain=host.openTool(*findTool("process-container"),{{"steps",steps},{"createCopy",false}},source);
            require(drop(request(chain).get(),target),"cannot drop original pipeline");
            until([&]{return chain->widget()->property("completed").toBool();});
            until([&]{return target->property("loaded").toBool()&&target->property("asset").toString().endsWith("crop.fits");});
            QFile cropped(target->property("asset").toString());require(cropped.open(QIODevice::ReadOnly),"read cropped result");
            const auto header=cropped.read(2880);
            require(header.mid(header.indexOf("NAXIS1")+10,20).trimmed()=="24"&&header.mid(header.indexOf("NAXIS2")+10,20).trimmed()=="16","incorrect chained dimensions");
            return 0;
        }
        if(app.arguments().contains("--branches")){
            auto seq=dir.filePath("月面序列");require(QDir().mkpath(seq),"create branch fixture");
            QImage disk(80,80,QImage::Format_RGB32);
            for(int i=0;i<12;++i){
                for(int y=0;y<80;++y)for(int x=0;x<80;++x){
                    int v=std::hypot(x-40-(i%3),y-38)<26?int(115+32*std::cos(x*.2)+22*std::sin(y*.4)+i):9;
                    disk.setPixelColor(x,y,QColor(v,int(v*.8),int(v*.6)));
                }
                require(disk.save(QDir(seq).filePath(QString::number(i)+".png")),"save branch source");
            }
            host.openAsset(seq);auto* target=asset(host,seq);until([&]{return target->property("loaded").toBool();});
            QVariantList steps{QVariantMap{{"id","multi-stack"},{"values",QVariantMap{{"percent",25},{"percent-2",50},{"percent-3",0}}}},
                QVariantMap{{"id","stretch"},{"values",QVariantMap{{"mid",.28}}}}};
            auto* chain=host.openTool(*findTool("process-container"),{{"steps",steps},{"createCopy",false}},seq);
            require(drop(request(chain).get(),target),"sequence rejected recipe");
            until([&]{return chain->widget()->property("completed").toBool();});
            until([&]{return target->property("loaded").toBool();});
            require(host.assets().size()==4&&target->property("asset").toString().endsWith("stretch.fits"),"variant results not published");
            auto children=QDir(host.resultsDir).entryList({"*stretch*"},QDir::Dirs|QDir::NoDotAndDotDot);require(children.size()==2,"one branch did not run");
            QSet<QString> parents;
            for(const auto& child:children){
                QFile work(QDir(host.resultsDir).filePath(child+"/process.json"));require(work.open(QIODevice::ReadOnly),"branch job record");
                parents.insert(QFileInfo(QJsonDocument::fromJson(work.readAll()).object()["input"].toString()).fileName());
            }
            require(parents.contains("lucky_n3_d100.tif")&&parents.contains("lucky_n6_d100.tif"),"wrong percentage images passed to downstream step");
            host.findChild<QMdiArea*>()->setActiveSubWindow(target);host.findChild<QAction*>("undoImage")->trigger();
            until([&]{return target->property("asset")==seq&&target->property("loaded").toBool();});
            return 0;
        }
        if(app.arguments().contains("--measure")){
            auto* grid=host.openTool(*findTool("diskgrid"),{},a);grid->findChild<QPushButton*>("measureDisk")->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");until([&]{return preview&&preview->property("loaded").toBool();});
            auto* view=static_cast<ImageView*>(preview->findChild<QWidget*>("previewPicture"));
            auto click=[view](int x,int y,Qt::MouseButton button=Qt::LeftButton){
                const auto bounds=view->imageRect();const auto pos=bounds.topLeft()+QPointF((x+.5)*bounds.width()/56.,(y+.5)*bounds.height()/40.);
                QMouseEvent press(QEvent::MouseButtonPress,pos,view->mapToGlobal(pos),button,button,Qt::NoModifier);
                QMouseEvent release(QEvent::MouseButtonRelease,pos,view->mapToGlobal(pos),button,Qt::NoButton,Qt::NoModifier);
                QApplication::sendEvent(view,&press);QApplication::sendEvent(view,&release);
            };
            click(10,20);click(42,20);click(26,8);
            auto measured=request(grid);require(measured->values["cx"]==26.&&measured->values["cy"]==20.&&measured->values["radius"]==16.
                &&measured->values["ratio"]==.75&&measured->values["pa"]==0.,"three-point disk geometry");
            click(26,8,Qt::RightButton);click(26,32);require(std::abs(request(grid)->values["pa"].toDouble())==180.,"south-up disk orientation");
            auto seq=dir.filePath("series");require(QDir().mkpath(seq)&&QFile::copy(a,seq+"/a.png")&&QFile::copy(b,seq+"/b.png"),"measurement fixture");
            auto* stack=host.openTool(*findTool("stack"),{{"ap-size",16},{"percent",100},{"edge-aps","关闭"}},seq);
            stack->findChild<QPushButton*>("editAlignmentPoints")->click();
            auto* points=host.findChild<QWidget*>("pointEditor");require(points,"AP editor missing");
            until([&]{return preview->property("loaded").toBool()&&preview->property("source")==seq;});
            auto* list=points->findChild<QListWidget*>("alignmentList");click(1,1);require(!list->count(),"cross-edge AP accepted");
            stack->findChild<QButtonGroup*>("value_edge-aps")->button(1)->click();
            click(4,17);require(list->count()==1,"edge AP rejected while enabled");
            click(15,17);click(38,20);click(38,20,Qt::RightButton);require(list->count()==2,"AP removal");
            click(36,20);points->findChild<QPushButton*>("applyPoints")->click();
            QFile csv(request(stack)->values["aps"].toString());require(csv.open(QIODevice::ReadOnly),"AP file missing");
            auto data=csv.readAll();require(data.contains("4,17,16")&&data.contains("15,17,16")&&data.contains("36,20,16"),"AP coordinates/size");
            stack->findChild<QButtonGroup*>("value_expand")->button(1)->click();
            const auto flags=argumentsFor(*findTool("stack"),seq,"out",request(stack)->values);
            require(flags.contains("--edge-aps")&&flags.contains("--expand"),"Edge AP or expanded canvas did not reach the stack engine");
            grid->findChild<QPushButton*>("measureDisk")->click();until([&]{return preview->property("loaded").toBool()&&preview->property("source")==a;});
            click(12,20);require(list->count()==3&&host.findChildren<QMdiSubWindow*>("sharedPreview").size()==1,"preview annotation leaked to previous tool");
            auto* bg=host.openTool(*findTool("background-plane"),{},a);
            bg->findChild<QPushButton*>("editBackgroundSamples")->click();
            until([&]{return preview->property("loaded").toBool()&&preview->property("source")==a;});
            auto* picker=host.findChild<QWidget*>("backgroundSampleEditor");require(picker,"background sample window");
            click(10,10);click(40,10);click(24,29);picker->findChild<QPushButton*>("applyPoints")->click();
            QFile sky(request(bg)->values["samples"].toString());require(sky.open(QIODevice::ReadOnly)&&sky.readAll().contains("24,29,16"),"background editor export");
            bg->findChild<QPushButton*>("run")->click();until([&]{return bg->property("completed").toBool();});
            auto* result=asset(host,host.selectedAsset());until([&]{return result&&result->property("loaded").toBool();});
            result->findChild<QPushButton*>("openMeasurements")->click();
            auto* values=host.findChild<QTableWidget*>("measurementTable");
            require(values&&values->rowCount()==3&&values->columnCount()==6&&values->item(0,2)->text().toDouble()==0,"background measurement table");
            return 0;
        }
        if(app.arguments().contains("--history")){
            auto* referenceTool=host.openTool(*findTool("register"),{},b);
            QMimeData refDrag;refDrag.setUrls({QUrl::fromLocalFile(a)});
            auto* ref=referenceTool->findChild<QLineEdit*>("file_reference");
            require(ref&&dropAt(&refDrag,ref)&&request(referenceTool)->values["reference"]==a,"reference image drop failed");
            const auto* stretch=findTool("stretch");auto* edit=host.openTool(*stretch,{{"mid",.37},{"createCopy",false}},a);
            auto* undo=host.findChild<QAction*>("undoImage");auto* redo=host.findChild<QAction*>("redoImage");
            auto* input=edit->findChild<AssetInput*>("input");require(undo&&redo&&!redo->isEnabled(),"history actions missing");
            require(drop(request(edit).get(),originalA),"first in-place process rejected");
            until([&]{return originalA->property("asset")!=a && originalA->property("loaded").toBool();});
            const QString first=originalA->property("asset").toString();require(undo->isEnabled(),"missing first undo");
            edit->findChild<QDoubleSpinBox*>("value_mid")->setValue(.62);require(drop(request(edit).get(),originalA),"second process rejected");
            until([&]{return originalA->property("asset")!=first && originalA->property("loaded").toBool();});
            const auto second=host.selectedAsset();
            undo->trigger();until([&]{return originalA->property("asset")==first&&originalA->property("loaded").toBool();});
            require(input->path()==first&&redo->isEnabled(),"undo did not restore process input");
            redo->trigger();until([&]{return originalA->property("asset")==second&&originalA->property("loaded").toBool();});
            undo->trigger();undo->trigger();
            until([&]{return originalA->property("asset")==a&&originalA->property("loaded").toBool();});
            require(!undo->isEnabled()&&input->path()==a,"undo did not restore original");
            require(drop(request(edit).get(),originalA),"new history branch rejected");
            until([&]{return originalA->property("asset")!=a&&originalA->property("loaded").toBool();});
            require(!redo->isEnabled()&&QFileInfo::exists(second)&&host.assets().size()==2,"branch retained stale redo or deleted disk results");
            auto* desk=host.findChild<QMdiArea*>();desk->setActiveSubWindow(originalB);
            require(!undo->isEnabled()&&!redo->isEnabled(),"independent document inherited history");
            return 0;
        }
        if(app.arguments().contains("--statistics")){
            originalA->findChild<QToolButton*>("inspectStatistics")->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return preview && preview->property("loaded").toBool();});
            auto* band=preview->findChild<QComboBox*>("statisticsChannel");auto* summary=preview->findChild<QLabel*>("statisticsSummary");
            require(band && band->count()==4 && summary->text().contains("2240 像素"),"full-image statistics absent");
            band->setCurrentIndex(1);require(summary->text().contains("0.352941"),"statistics were not computed on the red channel");
            auto* view=static_cast<ImageView*>(preview->findChild<QWidget*>("previewPicture"));
            const auto bounds=view->imageRect();
            auto point=[&](int x,int y){return QPointF(bounds.left()+(x+.5)*bounds.width()/56,bounds.top()+(y+.5)*bounds.height()/40);};
            auto send=[&](QEvent::Type type,QPointF pt,Qt::MouseButton button,Qt::MouseButtons buttons){
                QMouseEvent event(type,pt,view->mapToGlobal(pt),button,buttons,Qt::ShiftModifier);
                QApplication::sendEvent(view,&event);
            };
            send(QEvent::MouseButtonPress,point(12,10),Qt::LeftButton,Qt::LeftButton);
            send(QEvent::MouseMove,point(3,2),Qt::NoButton,Qt::LeftButton);
            send(QEvent::MouseButtonRelease,point(3,2),Qt::LeftButton,Qt::NoButton);
            until([&]{return preview->property("loaded").toBool() && summary->text().contains("90 像素");});
            require(summary->text().contains("(3, 2)") && band->currentIndex()==1,"ROI coordinates or channel selection changed");
            preview->findChild<QPushButton*>("cropSelection")->click();
            auto* crop=host.findChild<QMdiArea*>()->activeSubWindow();auto cropArgs=request(crop);
            require(cropArgs&&cropArgs->tool.id=="crop"&&cropArgs->values["crop-x"]==3&&cropArgs->values["crop-y"]==2&&cropArgs->values["crop-width"]==10&&cropArgs->values["crop-height"]==9,"reverse ROI selection handed wrong crop coordinates");
            preview->findChild<QPushButton*>("statisticsReset")->click();
            until([&]{return preview->property("loaded").toBool()&&summary->text().contains("2240 像素");});
            auto* stretch=host.openTool(*findTool("stretch"),{{"mid",.2}},b);stretch->findChild<QPushButton*>("previewButton")->click();
            until([&]{return preview->property("loaded").toBool()&&preview->property("source")==b;});
            require(summary->text().contains("2240 像素")&&!summary->text().contains("0.352941"),"stale statistics after changing preview owner");
            return 0;
        }
        if(app.arguments().contains("--chain-preview")){
            const auto* stretch=findTool("stretch");
            const QVariantMap early{{"black",.04},{"mid",.24},{"white",1.}},late{{"black",.18},{"mid",.42},{"white",.87}};
            auto* chain=host.openTool(*findTool("process-container"),{{"steps",storeSteps({{stretch,early},{stretch,late}})}},a);
            auto* previewAction=chain->findChild<QPushButton*>("previewChain");
            require(previewAction&&previewAction->isEnabled(),"chain preview unavailable");previewAction->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
            auto actual=[&]{auto frame=preview->findChild<QWidget*>("previewPicture")->grab().toImage();return frame.pixelColor(frame.rect().center());};
            int serial=0;
            auto expected=[&](QVariantMap first,QVariantMap last){
                auto apply=[&](const QString& input,const QString& output,const QVariantMap& params){
                    QProcess p;p.start(pp::workerPath("pp_image"),argumentsFor(*stretch,input,output,params));
                    require(p.waitForFinished(30000)&&p.exitCode()==0,"reference process failed");
                };
                const QString prefix=dir.filePath(QString::number(++serial));apply(a,prefix+".fits",first);
                // BMP preview uses the linear intensity quantized directly to 8 bits.
                const QString bmp=prefix+".bmp";QProcess p;
                const QString full=prefix+"-end.fits";apply(prefix+".fits",full,last);
                p.start(pp::workerPath("pp_image"),{"preview",full,bmp});
                require(p.waitForFinished(30000)&&p.exitCode()==0,"reference preview failed");return QImage(bmp).pixelColor(0,0);
            };
            const auto first=expected(early,late);until([&]{return preview&&preview->property("loaded").toBool()&&actual()==first;});
            auto* list=chain->findChild<QListWidget*>();clickRow(list,1);
            auto* editor=host.findChild<QMdiArea*>()->activeSubWindow();auto revised=late;revised["mid"]=.66;
            editor->findChild<QDoubleSpinBox*>("value_mid")->setValue(.66);
            const auto second=expected(early,revised);require(second!=first,"uninformative fixture");
            until([&]{return preview->property("loaded").toBool()&&actual()==second;});
            chain->findChild<QPushButton*>("up")->click();const auto reordered=expected(revised,early);
            require(second!=reordered,"reorder fixture commutes");
            until([&]{return preview->property("loaded").toBool()&&actual()==reordered;});
            require(!QFileInfo::exists(host.resultsDir)&&host.findChildren<QMdiSubWindow*>("sharedPreview").size()==1,"chain preview published intermediate results");
            return 0;
        }
        if(app.arguments().contains("--quality")){
            const auto path=dir.filePath("analysis.json");
            require(dir.mkdir("frames"),"create sequence directory");
            const auto sequence=dir.filePath("frames");
            require(QFile::copy(a,sequence+"/A.png")&&QFile::copy(b,sequence+"/B.png"),"copy quality frames");
            QFile report(path);require(report.open(QIODevice::WriteOnly),"create quality record");
            const QJsonArray frames{QJsonObject{{"index",1},{"quality",.8},{"valid",true}},
                                    QJsonObject{{"index",0},{"quality",.2},{"valid",true}}};
            report.write(QJsonDocument(QJsonObject{{"source",sequence},{"width",56},{"height",40},
                {"source_frames",2},{"frames",frames}}).toJson());report.close();
            QFile interrupted(dir.filePath("analysis.pprank"));require(interrupted.open(QIODevice::WriteOnly),"create incomplete sidecar");
            interrupted.write("PP-RANK-1\n");interrupted.close();
            host.openAsset(path);auto* desk=host.findChild<QMdiArea*>();auto* review=desk->activeSubWindow();
            until([&]{return review->property("loaded").toBool();});
            auto* slider=review->findChild<QSlider*>("qualityPosition");auto* mode=review->findChild<QComboBox*>("qualityOrder");
            require(slider&&mode&&slider->maximum()==2,"rank controls missing");
            review->findChild<QPushButton*>("qualityPreview")->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return preview&&preview->property("loaded").toBool();});
            auto pixel=[&]{auto raster=preview->findChild<QWidget*>("previewPicture")->grab().toImage();return raster.pixelColor(raster.rect().center());};
            require(preview->property("sequenceFrame").toInt()==1&&pixel()==QColor(45,112,96),"wrong best-ranked frame");
            mode->setCurrentIndex(1);require(slider->value()==2,"time-order switch lost active source frame");
            slider->setValue(1);
            until([&]{return preview->property("loaded").toBool()&&preview->property("sequenceFrame").toInt()==0;});
            require(pixel()==QColor(90,40,20),"chronological preview mismatch");
            auto* fraction=review->findChild<QDoubleSpinBox*>("value_percent");fraction->setValue(50.);
            require(!review->findChild<QTabWidget*>()&&review->findChildren<QToolButton*>("processDrag").size()==1&&
                    review->findChild<AssetInput*>("input")->path()==sequence&&
                    !review->findChild<QToolButton*>("qualityAnalysisParameters")->isChecked(),
                    "saved ranking did not open in the single-page workflow");
            auto* other=host.openTool(*findTool("ranked-export"),{{"top",2}});
            auto payload=dragPayload(review);fraction->setValue(100);
            auto* container=host.openTool(*findTool("process-container"));
            require(dropAt(payload.get(),container->findChild<QListWidget*>()->viewport())&&
                    request(container)->steps.front().tool->id=="ranked-export"&&
                    request(container)->steps.front().values["percent"]==50.,"ranking drag could not store an export step");
            require(!drop(payload.get(),originalA),"image accepted a ranking as a process");
            auto* wrong=host.openTool(*findTool("segment-export"));
            require(!dropAt(payload.get(),wrong->widget()),"unrelated export accepted a ranking");
            require(dropAt(payload.get(),other->findChild<QLineEdit*>("file_ranking")),"record field missed ranking drop");
            auto bound=request(other);
            require(bound->values["ranking"]==path&&bound->values["percent"]==50.&&bound->values["top"]==0&&
                    other->findChild<AssetInput*>("input")->path()==sequence,"ranking drag lost snapshot or source");
            require(dropAt(payload.get(),other->widget()),"export form body missed ranking drop");
            // Windows OLE waits for a physical button release inside its native
            // drag loop. Exercise the synthetic gesture on the headless backend.
            if(app.platformName()=="offscreen")dragFromHandle(review,other->widget());
            review->findChild<QDoubleSpinBox*>("value_top")->setValue(1);
            host.openAsset(a);
            const int windows=desk->subWindowList().size();
            review->findChild<QPushButton*>("qualityExport")->click();until([&]{return review->property("completed").toBool();});
            require(desk->subWindowList().size()==windows+1,"quality export opened another parameter window");
            require(recipe(host.selectedAsset())["input"].toString()==sequence,"quality export used the active image instead of the ranked source");
            QFile ser(host.selectedAsset());require(ser.open(QIODevice::ReadOnly)&&ser.read(42).at(38)==1,"expected one exported frame");
            const auto exported=host.selectedAsset();
            require(!drop(dragPayload(review).get(),asset(host,exported)),"ranking could run on a different recording");
            host.openAsset(sequence);auto* originalSequence=asset(host,sequence);
            require(drop(dragPayload(review).get(),originalSequence),"the single quality button did not apply to its source");
            until([&]{return review->property("completed").toBool()&&host.selectedAsset()!=exported;});
            require(recipe(host.selectedAsset())["input"].toString()==sequence,"dropped ranking used another source");

            auto* library=host.findChild<QTreeWidget*>("processLibrary");
            QRegularExpression brands("AutoStakkert|AS!?4|AstroSurface|PIPP|ImPPG|RegiStax|WinJUPOS",QRegularExpression::CaseInsensitiveOption);
            for(QTreeWidgetItemIterator i(library);*i;++i)require(!brands.match((*i)->text(0)).hasMatch(),"branded library label");
            auto* search=host.findChild<QLineEdit*>("processSearch");
            search->setText("按已有质量排名导出");
            require(library->currentItem()&&library->currentItem()->data(0,Qt::UserRole)=="analyze","quality export search missed combined tool");
            search->setText("Sigma 异常值剔除叠加");
            require(library->currentItem()&&library->currentItem()->text(0)=="序列叠加"&&
                    library->currentItem()->data(0,Qt::UserRole)=="sigma-stack","hidden stack mode could not be searched");
            const auto fresh=dir.filePath("new-frames");require(QDir().mkpath(fresh),"fresh analysis sequence");
            for(int index=0;index<6;++index){
                QImage frame(72,72,QImage::Format_RGB32);
                for(int y=0;y<72;++y)for(int x=0;x<72;++x){
                    const int v=std::hypot(x-36-index%2,y-36)<24?int(110+45*std::cos(.4*x)+32*std::sin(.7*y)):5;
                    frame.setPixel(x,y,qRgb(v,v,v));
                }
                require(frame.save(QDir(fresh).filePath(QString::number(index)+".png")),"fresh analysis frame");
            }
            auto* analyze=host.openTool(*findTool("analyze"),{},fresh);
            require(request(analyze)->tool.id=="analyze"&&!analyze->findChild<QWidget*>("qualityReview")->isVisible(),
                    "new analysis is not ready for a recording drop");
            analyze->findChild<QPushButton*>("run")->click();until([&]{return analyze->property("loaded").toBool();});
            require(analyze->findChild<QWidget*>("qualityReview")->isVisible()&&
                    analyze->findChild<QPushButton*>("qualityExport")->isEnabled()&&
                    dynamic_cast<ParameterDrop*>(dragPayload(analyze).get()),"fresh analysis did not reuse the same drag handle for ranked results");
            auto* selector=analyze->findChild<AssetInput*>("input");
            selector->setPath(sequence);
            require(!analyze->findChild<QPushButton*>("qualityExport")->isEnabled()&&request(analyze)->tool.id=="analyze",
                    "previous ranking could export with a different selected sequence");
            selector->setPath(fresh);
            require(analyze->findChild<QPushButton*>("qualityExport")->isEnabled(),"changing back did not recover the ranking");
            return 0;
        }
        if(app.arguments().contains("--containers")){checkContainers(host,a,b);std::cout<<"Preview and container workflows passed.\n";return 0;}
        if(app.arguments().contains("--planet-ui")){
            auto* grid=host.openTool(*findTool("diskgrid"),{{"cx",28},{"cy",20},{"radius",12},{"ratio",.86},{"pa",-7}},a);
            auto* toggle=grid->findChild<QPushButton*>("previewButton");toggle->click();
            auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
            until([&]{return preview&&preview->property("loaded").toBool()&&preview->property("source")==a;});
            toggle->click();
            grid->findChild<QPushButton*>("run")->click();
            until([&]{return grid->property("completed").toBool();});
            const auto measurement=host.selectedAsset()+".geometry.json";require(QFileInfo::exists(measurement),"measurement file");
            auto* rotate=host.openTool(*findTool("derotate"),{},a);
            FileDialogInput select(measurement);
            rotate->findChild<QPushButton*>("loadDiskMeasurement")->click();
            require(rotate->findChild<QDoubleSpinBox*>("value_radius")->value()==12 && rotate->findChild<QDoubleSpinBox*>("value_pa")->value()==-7,"reused geometry");
            rotate->findChild<QPushButton*>("previewButton")->click();
            until([&]{return preview&&preview->property("loaded").toBool();});
            require(drop(request(rotate).get(),originalA),"planetary process drop");
            until([&]{return rotate->property("completed").toBool();});
            require(recipe(host.selectedAsset())["parameters"].toObject()["ratio"].toDouble()==.86,"drag lost measured axis ratio");
            const auto fusion=dir.filePath("jupiter-views");require(QDir().mkpath(fusion),"create timed image folder");
            sms::Image disk(80,70,3,.015f);
            for(int y=0;y<disk.h;++y)for(int x=0;x<disk.w;++x)if(std::hypot(x-40,y-35)<23)
                for(int c=0;c<3;++c)disk.at(x,y,c)=float(.5+.10*std::sin(.5*y)+.05*std::cos(.5*x));
            const auto ticks0=sms::parseUtc("2026-11-30T23:40:49.1234567Z");
            const auto first=QDir(fusion).filePath("jupiter-1.fits");
            for(int i=0;i<2;++i)sms::writeFits(QDir(fusion).filePath(QString("jupiter-%1.fits").arg(i+1)).toStdWString(),
                disk,sms::referenceObservation({},ticks0+i*20000000ull,"test"));
            const auto extraEffects=storeSteps({{findTool("unsharp"),{{"amount",.4}}}});
            auto checkPostPage=[](QMdiSubWindow* window,QListWidget* navigation){
                navigation->setCurrentRow(4);
                auto* effects=window->findChild<QListWidget*>("scriptPostSteps");
                require(effects&&effects->isVisible()&&effects->count()==1&&effects->item(0)->checkState()==Qt::Checked,
                        "sequence script did not restore its additional effect");
                auto plan=[&]{
                    const auto payload=request(window);
                    return workflowStages({findTool(payload->tool.id),payload->values});
                };
                const auto enabled=plan();
                require(!enabled.isEmpty()&&enabled.last().process.tool->id=="unsharp"&&
                        enabled.last().process.values["amount"].toDouble()==.4,"post effect order or parameters changed");
                effects->item(0)->setCheckState(Qt::Unchecked);
                const auto disabled=plan();
                require(disabled.size()+1==enabled.size()&&!disabled.isEmpty()&&disabled.last().process.tool->id!="unsharp",
                        "unchecked post effect leaked into the workflow");
                effects->item(0)->setCheckState(Qt::Checked);
                require(plan().size()==enabled.size(),"post effect could not be re-enabled");
                effects->item(0)->setCheckState(Qt::Unchecked);
            };
            auto* script=host.openTool(*findTool("script-derotation"),{{"target","Jupiter"},{"weights","1,1"},{"post-steps",extraEffects}},fusion);
            auto* rotationSteps=script->findChild<QListWidget*>("sequenceScriptSteps");
            require(rotationSteps&&rotationSteps->count()==5&&rotationSteps->currentRow()==0,"derotation step navigation missing");
            checkPostPage(script,rotationSteps);
            rotationSteps->setCurrentRow(1);
            auto* frames=script->findChild<QTableView*>("derotationFrames");
            auto* weightPlot=script->findChild<QWidget*>("derotationWeightPlot");
            auto* selectedImage=script->findChild<QLabel*>("derotationFrameThumbnail");
            until([&]{return frames&&frames->model()->rowCount()==2&&selectedImage&&!selectedImage->pixmap().isNull();});
            require(weightPlot&&weightPlot->isVisible()&&weightPlot->property("activeCount")==2&&
                    selectedImage->property("currentFile")==first,"derotation chart or first thumbnail missing");
            QTest::mouseClick(weightPlot,Qt::LeftButton,{},QPoint(weightPlot->width()*3/4,45));
            until([&]{return frames->currentIndex().row()==1&&!selectedImage->pixmap().isNull()&&
                             selectedImage->property("currentFile").toString().endsWith("jupiter-2.fits");});
            auto* weights=script->findChild<QLineEdit*>("value_weights");
            auto* model=frames->model();
            auto* enabled=script->findChild<QCheckBox*>("derotationCurrentEnabled");
            auto* weight=script->findChild<QDoubleSpinBox*>("derotationCurrentWeight");
            require(enabled&&enabled->isChecked()&&weight&&weight->value()==1.,"active weight unavailable");
            enabled->click();require(weights->text()=="1,0","active frame toggle");
            enabled->click();weight->setValue(2.);
            require(weights->text()=="1,2","active weight failed to reach script");
            weight->setValue(1.);
            script->findChild<QToolButton*>("derotationPrevious")->click();
            require(frames->currentIndex().row()==0,"previous derotation image");
            script->findChild<QToolButton*>("derotationNext")->click();
            require(frames->currentIndex().row()==1,"next derotation image");
            scriptShot(script,"weights-controls");
            require(model->index(0,1).data()=="jupiter-1.fits"&&model->index(0,2).data().toString().contains(".1234567Z")&&
                model->index(0,3).data()=="-0.017","frame table did not show input order, UTC and weighted offset");
            require(model->setData(model->index(1,0),Qt::Unchecked,Qt::CheckStateRole)&&weights->text()=="1,0",
                "disabled row did not write zero weight");
            require(model->setData(model->index(1,0),Qt::Checked,Qt::CheckStateRole),"frame could not be re-enabled");
            frames->setCurrentIndex(model->index(1,4));frames->edit(model->index(1,4));
            auto* spin=frames->findChild<QDoubleSpinBox*>("derotationWeight");
            require(spin&&spin->value()==1,"weight column is missing the spin editor");
            scriptShot(script,"weights");
            spin->setValue(3);
            emit frames->itemDelegateForColumn(4)->commitData(spin);
            require(weights->text()=="1,3"&&model->index(0,3).data()=="-0.025"&&weightPlot->property("maximumWeight").toDouble()==3.,
                    "weight edit did not update the process, plot and offsets");
            emit frames->itemDelegateForColumn(4)->closeEditor(spin);
            auto* all=script->findChild<QToolButton*>("derotationSelectAll");
            auto* none=script->findChild<QToolButton*>("derotationSelectNone");
            auto* reset=script->findChild<QToolButton*>("derotationResetWeights");
            require(all&&none&&reset,"frame bulk controls are missing");
            none->click();
            require(weights->text()=="0,0"&&model->index(0,3).data()=="—"&&weightPlot->property("activeCount")==0&&
                model->index(1,0).data(Qt::CheckStateRole).toInt()==Qt::Unchecked,"deselect all left frames enabled or an automatic reference");
            all->click();
            require(weights->text()=="1,3"&&model->index(0,3).data()=="-0.025"&&
                model->index(1,0).data(Qt::CheckStateRole).toInt()==Qt::Checked,"select all did not restore saved weights and the reference");
            require(model->setData(model->index(1,0),Qt::Unchecked,Qt::CheckStateRole),"second frame checkbox could not be cleared");
            reset->click();
            require(weights->text()=="1,0"&&model->index(1,0).data(Qt::CheckStateRole).toInt()==Qt::Unchecked,
                "reset weights did not preserve disabled frames");
            all->click();
            require(weights->text()=="1,1"&&model->index(0,3).data()=="-0.017","reset weights were not applied to the timings");
            require(model->setData(model->index(1,4),3.,Qt::EditRole),"failed to restore the weighted fusion fixture");
            emit frames->clicked(model->index(0,1));
            until([&]{return preview->property("loaded").toBool()&&preview->property("source")==first;});
            script->findChild<QPushButton*>("run")->click();
            until([&]{return script->property("completed").toBool();});
            const auto product=host.selectedAsset();
            const auto record=recipe(product);
            require(record["tool"]=="derotate-combine"&&QFileInfo::exists(record["parameters"].toObject()["calibrations"].toString())&&
                sms::readObservation(product.toStdWString()).ticks==ticks0+15000000ull,"script did not forward calibration to the main-image fusion");
            const auto list=dir.filePath("ordered-fusion.smslist");
            QFile manifest(list);require(manifest.open(QIODevice::WriteOnly),"create derotation manifest");
            manifest.write("jupiter-views/jupiter-2.fits\njupiter-views/jupiter-1.fits\n");manifest.close();
            auto* atomic=host.openTool(*findTool("derotate-combine"),{},list);
            auto* atomicFrames=atomic->findChild<QTableView*>("derotationFrames");
            until([&]{return atomicFrames->model()->rowCount()==2;});
            require(atomic->findChild<QWidget*>("derotationWeightPlot"),"standalone derotation lost the common plot");
            require(atomicFrames->model()->index(0,1).data()=="jupiter-2.fits","fusion table reordered the manifest");
            atomic->findChild<AssetInput*>("input")->setPath({},true);
            require(atomic->findChild<QWidget*>("derotationFramePanel")->isHidden(),"empty source did not hide its frame table");
            auto* align=host.openTool(*findTool("rgbalign"),{{"registration","平移与微小倍率校正"}},first);
            align->findChild<QPushButton*>("run")->click();
            until([&]{return align->property("completed").toBool();});
            auto* reuse=align->findChild<QPushButton*>("reuseRgbAlignment");
            require(reuse&&!reuse->isHidden(),"RGB alignment did not expose its fine-tune handoff");
            reuse->click();
            auto* tweak=host.findChild<QMdiArea*>()->activeSubWindow();
            require(tweak&&request(tweak)->tool.id=="rgb-shift"&&tweak->findChild<AssetInput*>("input")->path()==first&&
                    request(tweak)->values["red-scale"].toDouble()==1,"RGB fine-tune must point at the original source and carry measurements");
            auto* pipp=host.openTool(*findTool("script-preprocess"),{{"tracking","disk"},{"use-crop","启用"},
                {"crop-x",12},{"crop-y",10},{"crop-width",48},{"crop-height",48},{"flip-x","启用"},{"bin-factor",2},
                {"post-steps",extraEffects}},fusion);
            auto* prepSteps=pipp->findChild<QListWidget*>("sequenceScriptSteps");
            auto* geometry=pipp->findChild<QWidget*>("preprocessGeometry");
            auto* frameSlider=pipp->findChild<QSlider*>("preprocessFrameSlider");
            auto* flip=pipp->findChild<QButtonGroup*>("value_flip-x");
            require(prepSteps&&prepSteps->count()==5&&prepSteps->currentRow()==0&&geometry&&frameSlider&&
                    flip&&!flip->checkedButton()->isVisible(),"unexpected initial preprocessing step");
            until([&]{return geometry->property("frameCount")==2&&geometry->property("frameNumber")==1;});
            require(geometry->property("sourceWidth")==80&&geometry->property("sourceHeight")==70,"wrong preprocessing input geometry");
            scriptShot(pipp,"screening");
            frameSlider->setValue(2);
            until([&]{return geometry->property("frameNumber")==2;});
            prepSteps->setCurrentRow(2);
            auto* canvas=pipp->findChild<QWidget*>("preprocessCanvas");
            require(canvas&&canvas->isVisible(),"crop frame is not visible");
            pipp->findChild<QToolButton*>("preprocessZoomIn")->click();
            require(canvas->property("zoomFactor").toDouble()>1.,"preprocess zoom");
            pipp->findChild<QToolButton*>("preprocessPrevFrame")->click();
            until([&]{return geometry->property("frameNumber")==1;});
            require(canvas->property("zoomFactor").toDouble()>1.,"frame navigation lost zoom");
            pipp->findChild<QToolButton*>("preprocessNextFrame")->click();
            until([&]{return geometry->property("frameNumber")==2;});
            pipp->findChild<QToolButton*>("preprocessFit")->click();
            require(canvas->property("zoomFactor").toDouble()==1.,"preprocess fit");
            scriptShot(pipp,"crop");
            const auto middle=canvas->rect().center();
            QTest::mousePress(canvas,Qt::LeftButton,{},middle-QPoint(18,16));
            QTest::mouseRelease(canvas,Qt::LeftButton,{},middle+QPoint(18,16));
            const auto boxed=request(pipp)->values;
            require(boxed["use-crop"]=="启用"&&boxed["crop-width"].toInt()>0&&boxed["crop-width"].toInt()<48,
                    "dragging on the original frame did not update the crop");
            for(const auto& key:QStringList{"crop-x","crop-y","crop-width","crop-height"}){
                auto* value=pipp->findChild<QDoubleSpinBox*>("value_"+key);
                require(value,"missing crop coordinate");
                value->setValue(key=="crop-x"?12:key=="crop-y"?10:48);
            }
            prepSteps->setCurrentRow(3);
            require(flip->checkedButton()->isVisible()&&request(pipp)->values["flip-x"]=="启用","orientation page lost input values");
            checkPostPage(pipp,prepSteps);
            require(!geometry->isVisible(),"input preview obscures the post-processing page");
            pipp->findChild<QPushButton*>("run")->click();
            until([&]{return pipp->property("completed").toBool();});
            const auto serPath=host.selectedAsset();
            const sms::SerReader preprocessed(serPath.toStdWString());
            require(serPath.endsWith(".ser")&&preprocessed.info.frames==2&&preprocessed.info.w==24&&preprocessed.info.h==24&&
                    preprocessed.info.hasTimestamps&&preprocessed.timestamp(0)==ticks0,
                "preprocessing script lost SER geometry, selected frames, or UTC");
            const auto timedPath=dir.filePath("月球.ser");
            QFile file(timedPath);require(file.open(QIODevice::WriteOnly),"create SER");
            QByteArray header(178,'\0');header.replace(0,14,"LUCAM-RECORDER");header[26]=4;header[30]=4;header[34]=8;header[38]=2;
            file.write(header);file.write(QByteArray(32,char(24)));
            const auto observation=QDateTime(QDate(2026,11,28),QTime(17,42,23),QTimeZone::utc());
            const quint64 ticks=(observation.toMSecsSinceEpoch()+62135596800000LL)*10000ULL;
            QDataStream trailer(&file);trailer.setByteOrder(QDataStream::LittleEndian);trailer<<ticks<<quint64(ticks+10000000ULL);file.close();
            host.openAsset(timedPath);auto* moon=asset(host,timedPath);
            until([&]{return moon->property("loaded").toBool();});
            auto* moonFrame=moon->findChild<QSpinBox*>("frameNumber");
            moonFrame->setValue(2);moonFrame->setValue(1);moonFrame->setValue(2);
            until([&]{return moon->property("loaded").toBool()&&moon->property("displayedFrame")==2;});
            require(moon->property("previewTransport")=="service"&&moon->property("hasFrameUtc").toBool()&&
                    moon->property("sourceChannels")==1,"SER frame lost UTC or channel metadata");
            moon->findChild<QPushButton*>("currentFrameEphemeris")->click();
            auto* time=host.findChild<QDateTimeEdit*>("wjUtc");auto* body=host.findChild<QComboBox*>("wjBody");
            require(time && body && body->currentData()=="Moon" && time->dateTime().toUTC()==observation.addSecs(1),"frame UTC/body handoff");
            return 0;
        }
        auto* tool=host.openTool(*findTool("stretch"),{{"mid",.22}},a);
        auto* copy=tool->findChild<QCheckBox*>("createCopy");
        auto* input=tool->findChild<AssetInput*>("input");
        auto* reset=tool->findChild<QPushButton*>("resetParameters");
        require(copy && copy->isChecked() && reset,"copy must default to enabled and reset button must exist");
        readable(tool->findChild<QLabel*>("processState"),QPalette::WindowText,QPalette::Window);
        readable(copy,QPalette::WindowText,QPalette::Window);
        readable(input,QPalette::ButtonText,QPalette::Button);
        readable(input,QPalette::HighlightedText,QPalette::Highlight);
        readable(tool->findChild<QPushButton*>("run"),QPalette::ButtonText,QPalette::Button,QPalette::Disabled);
        readable(host.menuBar(),QPalette::WindowText,QPalette::Window);
        readable(host.findChild<QTreeWidget*>("processLibrary"),QPalette::Text,QPalette::Base);
        reset->click();
        require(std::abs(request(tool)->values["mid"].toDouble()-.35)<1e-6,"reset did not restore default midtone");
        tool->findChild<QDoubleSpinBox*>("value_mid")->setValue(.22);
        auto* stackForm=host.openTool(*findTool("stack"));
        auto* advToggle=stackForm->findChild<QToolButton*>("advancedToggle");
        require(advToggle&&!advToggle->isChecked(),"stack tool missing collapsed advanced parameters toggle");
        stackForm->close();
        // A handle carries its own parameter snapshot. The target B wins over
        // both the input selector A and later edits to the source tool.
        auto first=request(tool);
        copy->setChecked(false);
        tool->findChild<QSlider*>("slider_mid")->setValue(719);
        require(drop(first.get(),originalB),"compatible drop rejected");
        until([&]{return tool->property("completed").toBool()&&host.assets().size()==3;});
        QString firstOutput=host.selectedAsset();
        auto meta=recipe(firstOutput);
        require(meta["input"].toString()==b && meta["createCopy"].toBool(),"wrong source or copy mode");
        require(meta["parameters"].toObject()["mid"].toDouble()==.22,"drag did not freeze the parameter value");
        require(asset(host,a)==originalA && asset(host,b)==originalB,"copy changed original documents");
        dragFromHandle(tool,originalB->findChild<QWidget*>("picture"));
        until([&]{return originalB->property("asset").toString()!=b&&originalB->property("loaded").toBool();});
        QString inplace=originalB->property("asset").toString();
        require(host.assets().size()==3 && asset(host,a)==originalA,"in-place result created an extra document");
        require(input->path()==inplace,"Run would reuse stale input");
        meta=recipe(inplace);
        require(!meta["createCopy"].toBool()&&meta["parameters"].toObject()["mid"].toDouble()==.72,"wrong in-place parameters");
        require(QImage(b).pixelColor(0,0)==QColor(45,112,96),"original disk pixels changed");
        tool->findChild<QPushButton*>("run")->click();
        until([&]{return originalB->property("asset").toString()!=inplace&&originalB->property("loaded").toBool();});
        require(recipe(originalB->property("asset").toString())["input"].toString()==inplace,"repeated in-place Run missed previous revision");

        auto* sequenceTool=host.openTool(*findTool("stack"),{},tmp.path());
        require(!drop(request(sequenceTool).get(),originalA),"image accepted an incompatible sequence tool");
        auto* invalid=host.openTool(*findTool("stretch"),{{"black",.9},{"white",.2},{"createCopy",false}},a);
        require(drop(request(invalid).get(),originalA),"valid target for intentionally failing process");
        until([&]{return invalid->findChild<QLabel*>("processState")->text().contains("处理失败");});
        require(asset(host,a)==originalA && host.assets().size()==3,"failed process replaced or duplicated an image");

        // Jobs launched by two tools may both start from the same revision.
        // Keep the first result in place and expose the other as a new branch.
        auto* other=host.openTool(*findTool("unsharp"),{{"createCopy",false}},a);
        require(drop(request(tool).get(),originalA)&&drop(request(other).get(),originalA),"concurrent drops rejected");
        until([&]{return tool->property("completed").toBool()&&other->property("completed").toBool()&&host.assets().size()==4;});
        checkParameterControls(host);
        checkImageView(host,dir);
        std::cout<<"Desktop drag, parameter controls, frame navigation, image zoom and contrast passed.\n";
        return 0;
    }catch(const std::exception& ex){std::cerr<<ex.what()<<"\n";return 1;}
}
