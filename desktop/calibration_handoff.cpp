#include "workspace.h"
#include "asset_input.h"
#include "core.h"
#include "capture_metadata.h"
#include "disk_context.h"
#include "process_job.h"
#include "workspace_state.h"
#include <QtWidgets>
#include <cmath>

QJsonObject Workspace::calibrationFor(const QString& path) const{
    if(!isImage(path))return {};
    QStringList records;
    for(auto* w:workspaceWindows()){
        const auto name=w->property("measurementPath").toString();
        if(name.endsWith(".geometry.json"))records<<name;
    }
    try{
        const auto info=sms::inspectRaster(path.toStdWString());
        return diskContext(path,{info.w,info.h},records);
    }catch(const std::exception&){return {};}
}

void Workspace::useCalibrationProduct(const QString& product){
    const auto job=imageProducingJob(product);
    const auto tool=job["tool"].toString();
    const QString role=tool=="hotpixels"?"defect-map":tool;
    if(role!="dark"&&role!="flat"&&role!="defect-map")return;
    auto* dialog=new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setWindowTitle("将标定素材用于科学序列");
    auto* box=new QVBoxLayout(dialog);
    box->addWidget(new QLabel(role+" · "+QFileInfo(product).fileName()));
    auto* science=new QComboBox;science->setObjectName("scienceSequence");
    science->addItem("选择目标科学序列…",QString());
    for(const auto& path:assets())if(isSequence(path)&&path!=job["input"].toString())science->addItem(assetName(path),path);
    auto* browse=new QPushButton("打开序列文件…");auto* folder=new QPushButton("图像序列目录…");
    auto* row=new QHBoxLayout;row->addWidget(science,1);row->addWidget(browse);row->addWidget(folder);box->addLayout(row);
    auto pick=[=](const QString& p){if(!p.isEmpty()){int i=science->findData(p);if(i<0){science->addItem(QFileInfo(p).fileName(),p);i=science->count()-1;}science->setCurrentIndex(i);}};
    connect(browse,&QPushButton::clicked,dialog,[=]{pick(QFileDialog::getOpenFileName(dialog,"选择科学序列"));});
    connect(folder,&QPushButton::clicked,dialog,[=]{pick(QFileDialog::getExistingDirectory(dialog,"选择图像序列目录"));});
    auto* dest=new QComboBox;dest->setObjectName("calibrationDestination");
    dest->addItem("标定序列","calibrate");dest->addItem("对齐与叠加","script-as4");box->addWidget(dest);
    auto* status=new QLabel;status->setWordWrap(true);box->addWidget(status);
    auto* use=new QPushButton("带入任务");use->setObjectName("attachCalibration");box->addWidget(use);
    auto verify=[=]{
        use->setEnabled(false);
        const auto path=science->currentData().toString();
        if(path.isEmpty()){status->setText("请选择接收此辅助素材的科学序列。");return;}
        try{
            sms::SerReader reader(path.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
            const auto size=sms::inspectRaster(product.toStdWString());const auto& info=reader.info;
            if(size.w!=info.w||size.h!=info.h)throw std::runtime_error("传感器尺寸不匹配");
            if(role=="defect-map"&&size.channels!=1)throw std::runtime_error("坏点图需要单通道");
            if(size.channels!=1&&info.color==0)throw std::runtime_error("单色科学序列需要单通道标定帧");
            if(size.bayer&&size.bayer!=info.color)throw std::runtime_error("Bayer 采样排列不匹配");
            const auto source=job["input"].toString();
            const auto masterImage=imageProducingJob(source);
            const auto sensorPath=masterImage["tool"]=="dark"?masterImage["input"].toString():source;
            if(isSequence(sensorPath)){
                const sms::SerReader master(sensorPath.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
                const auto pattern=master.info.color;
                if(pattern>=8&&pattern<=11&&info.color>=8&&info.color<=11&&pattern!=info.color)
                    throw std::runtime_error("标定序列与科学序列的 Bayer 采样排列不同");
            }
            const auto a=sms::readCaptureMetadata(sensorPath.toStdWString()),b=sms::readCaptureMetadata(path.toStdWString());
            if(a.scale&&b.scale&&std::abs(*a.scale-*b.scale)>1.e-4*std::max(*a.scale,*b.scale))throw std::runtime_error("已记录的像元尺度不匹配");
            status->setText(QString("%1 × %2 px · %3").arg(info.w).arg(info.h).arg(a.scale&&b.scale?"像元尺度相符":"角尺度未记录，已核对尺寸与通道"));use->setEnabled(true);
        }catch(const std::exception& e){status->setText(QString::fromUtf8(e.what()));}
    };
    connect(science,&QComboBox::currentIndexChanged,dialog,verify);
    connect(use,&QPushButton::clicked,dialog,[=,this]{
        const auto path=science->currentData().toString(),id=dest->currentData().toString();
        for(auto* w:workspaceWindows()){
            auto* in=w->findChild<AssetInput*>("input");auto* aux=w->findChild<FileParameter*>("file_"+role);
            bool matches=false;for(auto* child:w->children())if(auto* form=dynamic_cast<FormState*>(child))matches=form->id==id;
            if(matches&&in&&in->path()==path&&aux){in->setPath(path,true);aux->setPath(product);revealWindow(w);activateDocument(w);dialog->accept();return;}
        }
        auto* w=openTool(*findTool(id),{{role,product}},path);w->findChild<AssetInput*>("input")->setPath(path,true);dialog->accept();
    });
    if(science->count()==2)science->setCurrentIndex(1);else verify();
    dialog->open();
}
