#include "process_drag.h"
#include <QApplication>
#include <QDrag>
#include <QMouseEvent>
#include <QStyle>
#include <QUuid>

static constexpr auto processFormat="application/x-planetprocessing-live-process";
static QPointer<ApplyDrop> activeDrop;
QVector<ProcessStep> resolveRecipeKernels(QVector<ProcessStep> steps){
    QVariantMap previous;
    bool hasPrevious=false;
    const QStringList keys{"psf-source","psf-file","psf","radius","wave","sampling","obstruction","aperture"};
    for(auto& s:steps){
        if(s.tool->id!="rl"&&s.tool->id!="local-enhance")continue;
        if(s.values.take("link-previous-psf").toBool()){
            if(hasPrevious)s.values.insert(previous);
            else s.values["psf-source"]="missing-upstream";
        }
        previous.clear();
        for(const auto& f:s.tool->fields)if(keys.contains(f.key))previous[f.key]=fieldValue(f,s.values);
        hasPrevious=true;
    }
    return steps;
}
ProcessDrop::ProcessDrop(const Tool& tool,QWidget* handle,const QVariantMap& values,bool copy)
    : ProcessDrop({ProcessStep{&tool,values,copy}},handle,copy) {}
ProcessDrop::ProcessDrop(QVector<ProcessStep> list,QWidget* handle,bool copy)
    : ApplyDrop(handle),tool(*list.front().tool),values(list.front().values),copy(copy),steps(std::move(list)) {}

ApplyDrop::ApplyDrop(QWidget* handle):handle(handle) {
    setData(processFormat,QUuid::createUuid().toRfc4122());
}
bool ApplyDrop::availableIn(const QWidget* workspace) const {
    return handle && handle->isEnabled() && workspace->isAncestorOf(handle);
}
const ApplyDrop* ApplyDrop::from(const QMimeData* mime) {
    if(auto* local=dynamic_cast<const ApplyDrop*>(mime))return local;
    if(activeDrop && mime->data(processFormat)==activeDrop->data(processFormat))return activeDrop;
    return nullptr;
}
const ProcessDrop* ProcessDrop::from(const QMimeData* mime) {
    return dynamic_cast<const ProcessDrop*>(ApplyDrop::from(mime));
}
ParameterDrop::ParameterDrop(QWidget* handle,QStringList tools,QVariantMap values,QString input)
    : ApplyDrop(handle),tools(std::move(tools)),values(std::move(values)),input(std::move(input)) {}

ProcessHandle::ProcessHandle(QWidget* parent) : QToolButton(parent) {
    setObjectName("processDrag");
    setText("拖拽应用");setIcon(style()->standardIcon(QStyle::SP_ArrowRight));
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    setCursor(Qt::OpenHandCursor);
    setToolTip("拖到图像或序列可应用当前参数，拖到图像容器可批量应用，拖到程序容器可添加步骤");
}

void ProcessHandle::mousePressEvent(QMouseEvent* e) {
    press=e->position().toPoint();
    QToolButton::mousePressEvent(e);
}

void ProcessHandle::mouseMoveEvent(QMouseEvent* e) {
    if(!isDown() || !(e->buttons()&Qt::LeftButton) ||
       (e->position().toPoint()-press).manhattanLength()<QApplication::startDragDistance()) return;
    auto* payload=snapshot?snapshot():nullptr;
    if(!payload){setDown(false);return;}
    QPointer<QDrag> drag=new QDrag(this);
    drag->setMimeData(payload);
    drag->setPixmap(icon().pixmap(34,34));
    drag->setHotSpot({12,12});
    setDown(false);
    activeDrop=payload;
    drag->exec(Qt::CopyAction);
    activeDrop.clear();
    if(drag)drag->deleteLater();
}
