#include "image_editor.h"
#include "preview_client.h"
#include <QtWidgets>

EditorSplit::EditorSplit(){
    setChildrenCollapsible(false);
}
void EditorSplit::resizeEvent(QResizeEvent* event){
    const auto available=event->size();
    const bool narrow=available.width()<fontMetrics().horizontalAdvance(QStringLiteral("像"))*51;
    const auto direction=narrow?Qt::Vertical:Qt::Horizontal;
    if(orientation()!=direction){
        setOrientation(direction);
        const int extent=narrow?available.height():available.width();
        setSizes({extent*3/5,extent*2/5});
    }
    QSplitter::resizeEvent(event);
}

KernelView::KernelView(PreviewClient* service):service(service){
    setObjectName("kernelPreview");
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(3);
    image=new QLabel;
    image->setObjectName("kernelRaster");
    image->setFixedSize(102,102);
    image->setStyleSheet("background: black; color: white");
    image->setAlignment(Qt::AlignCenter);
    image->setAccessibleName("PSF 核强度分布");
    layout->addWidget(image,0,Qt::AlignCenter);
    caption=new QLabel;
    caption->setObjectName("kernelCaption");
    caption->setAlignment(Qt::AlignCenter);
    layout->addWidget(caption);
    setToolTip("核强度按峰值归一化后对数显示，以便查看衍射环。计算使用线性核权重。");
    delay=new QTimer(this);
    delay->setSingleShot(true);
    connect(delay,&QTimer::timeout,this,&KernelView::render);
    hide();
}
KernelView::~KernelView(){if(service)service->cancel(requestId);}
void KernelView::request(const QString& source,const Tool* tool,const QVariantMap& values,bool bypassed){
    QVariantMap params;
    if(tool&&(tool->id=="rl"||tool->id=="local-enhance"||tool->id=="panel-psf"||tool->id=="panel-psf-apply")){
        auto mode=values.value("psf-source","gaussian").toString();
        if(tool->id=="panel-psf")mode="diffraction";
        if(tool->id=="panel-psf-apply")mode=values.value("psf-source","file").toString();
        params["psf-source"]=mode;
        if(mode=="diffraction")for(const auto& field:findTool("panel-psf")->fields)
            params[field.key]=values.value(field.key,field.initial);
        if(mode=="gaussian")params["psf"]=values.value("psf",2.5);
        if(mode=="file")params["psf-file"]=values.value("psf-file");
    }
    const QString stateText=bypassed?" · 已旁路":(tool&&tool->id=="local-enhance"&&values.value("iterations",5).toInt()==0)?" · RL 关闭":QString{};
    if(params==parameters&&source==path&&stateText==state)return;
    state=stateText;
    delay->stop();service->cancel(requestId);requestId.clear();
    const bool newSource=path!=source;
    path=source;parameters=params;
    setVisible(!params.isEmpty());
    if(params.isEmpty())return;
    if(newSource||path.isEmpty())image->clear();
    caption->setText(path.isEmpty()?"PSF · 选择素材":"PSF · 更新中");
    if(!path.isEmpty())delay->start(35);
}
void KernelView::render(){
    const QJsonObject step{{"id","preview-psf-kernel"},{"name","PSF"},{"values",QJsonObject::fromVariantMap(parameters)}};
    requestId=service->send({{"op","preview"},{"path",path},{"native",true},{"steps",QJsonArray{step}}},
        [this](const QJsonObject& reply){
            requestId.clear();
            const auto raster=PreviewClient::decodeImage(reply);
            if(raster.isNull()){
                image->setText("核不可用");setProperty("rasterSize",{});caption->setText("PSF · 无效"+state);
                image->setToolTip(reply["error"].toString());return;
            }
            setProperty("rasterSize",raster.size());
            image->setPixmap(QPixmap::fromImage(raster).scaled(image->size(),Qt::KeepAspectRatio,Qt::FastTransformation));
            image->setToolTip(toolTip());
            caption->setText(QString("PSF · %1 × %2").arg(raster.width()).arg(raster.height())+state);
        });
}
