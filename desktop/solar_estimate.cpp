#include "solar_estimate.h"
#include "solar.hpp"
#include "solar_sequence_list.h"
#include "solar_frame_selection.h"
#include "process_job.h"
#include "preview_client.h"
#include <QtWidgets>
#include <QtConcurrentRun>

namespace {
struct Budget {
    QString message,path;
    bool valid=false,reuse=false;
    int count=0,frame=0;
    double overhead=0;
    QJsonArray sample;
};

QString bytes(double n){
    if(n<0)return "未知";
    if(n<1024*1024)return QString::number(qCeil(n/1024))+" KB";
    if(n<1073741824)return QString::number(n/1048576.,'f',1)+" MB";
    return QString::number(n/1073741824.,'f',2)+" GB";
}
QStorageInfo drive(QString path){
    QDir dir(path);
    while(!dir.exists()){
        auto up=QFileInfo(dir.absolutePath()).absolutePath();
        if(up==dir.absolutePath())return {};
        dir=QDir(up);
    }
    return QStorageInfo(dir);
}

Budget calculate(QString source,QVariantMap settings,QString cache,std::optional<SolarCheckpoint> checkpoint){
    Budget b;
    try{
        const auto& tool=*findTool("script-solar-timelapse");
        auto stages=workflowStages({&tool,settings});
        if(stages.isEmpty()||stages.last().process.tool->id!="animate"){
            b.message="请启用导出并检查细节处理与图层配方。";return b;
        }
        const auto stamp=solarSequenceStamp(source);
        if(stamp.isEmpty()){b.message="请选择可读取的太阳序列，并确认清单中的文件仍在原位置。";return b;}
        b.path=source;
        if(checkpoint){
            const auto& c=*checkpoint;
            if((!c.sourceStamp.isEmpty()&&c.sourceStamp!=stamp)||
               (!c.seed.isEmpty()&&(!solarCacheChild(c.folder,c.seed)||solarSequenceStamp(c.seed).isEmpty())))
                checkpoint.reset();
            else if(!c.seed.isEmpty())b.path=c.seed;
        }
        b.message=prepareSolarStages(stages,source,true,b.path!=source);
        if(!b.message.isEmpty())return b;
        const int skip=checkpoint?checkpoint->reusablePrefix(solarPlanSignature(stages),b.path):0;
        b.reuse=skip||b.path!=source;
        if(b.reuse)cache=QFileInfo(checkpoint->folder).absolutePath();
        auto seq=solar::loadSequence(b.path.toStdWString(),false);
        b.count=int(seq.frames.size());
        auto reference=settings.value("reference",1).toInt()-1;
        if(b.reuse)reference=int(pp::SolarSequenceHints::read(b.path.toStdWString()).reference.value_or(0));
        if(reference<0||reference>=b.count){b.message="请将参考帧设在当前序列范围内。";return b;}
        bool automatic=false;
        if(!skip&&stages.first().process.tool->id=="solar-screen"){
            auto p=stages.first().process.values;
            automatic=p.value("screen-mode")!="manual";
            if(!solarFrameExclusionRecord(p,b.path).isEmpty()){
                auto record=p["screen-selection"].toMap();
                if(record["count"].toInt()!=b.count){b.message="素材帧数已改变，请重新核对筛帧清单。";return b;}
                QBitArray drop(b.count);
                for(auto [a,z]:pp::parseSolarFrameRanges(record["excluded"].toString().toStdString(),b.count))drop.fill(true,a,z);
                int nearest=-1;
                for(int i=0;i<b.count;++i)if(!drop.testBit(i)&&(nearest<0||qAbs(i-reference)<qAbs(nearest-reference)))nearest=i;
                if(nearest<0){b.message="请至少保留一帧。";return b;}
                reference=nearest;b.count-=drop.count(true);
            }
        }
        b.frame=reference;
        auto image=solar::readFrame(seq,reference);
        int w=image.w,h=image.h,channels=image.color()?3:1;
        const double pixels=double(w)*h;
        QStringList text,names;
        for(int i=0;i<skip;++i)names<<stages[i].process.tool->name;
        text<<QString("待处理 %1 帧%2   ·   参考画布 %3 × %4").arg(b.count).arg(automatic?"（自动筛选前上限）":"").arg(w).arg(h);
        text<<(b.reuse?"可复用  "+(names.isEmpty()?checkpoint->seedLabel:names.join("、")):"没有可直接复用的完整阶段");
        const bool stream=stages.back().process.tool->id=="solar-stream-movie";
        double temp=0;
        int linear=0;
        auto geometry=[&](QString id,QVariantMap p){
            if(id=="crop"){
                int cw=p.value("crop-width").toInt(),ch=p.value("crop-height").toInt();
                w=cw?cw:w-p.value("crop-x").toInt();h=ch?ch:h-p.value("crop-y").toInt();
            }else if(id=="resize"){
                if(p.value("resize-mode")=="scale"){
                    double factor=p.value("scale").toDouble()/100.;
                    w=qRound(w*factor);h=qRound(h*factor);
                }else{w=p.value("width").toInt();h=p.value("height").toInt();}
            }
        };
        for(int i=skip;i+1<stages.size();++i){
            const auto& step=stages[i].process;
            geometry(step.tool->id,step.values);
            if(step.tool->id=="solar-screen"&&!seq.recording)temp+=b.count*1024.;
            else{
                if(step.tool->id=="solar-colorize"||step.tool->id=="layer-recipe")channels=3;
                temp+=b.count*(double(w)*h*4*channels+8640);
                ++linear;
            }
        }
        const auto p=stages.last().process.values;
        const auto format=p["format"].toString();
        const auto recipe=p["movie-recipe"].toMap();
        if(stream){
            for(auto list:{recipe["before"].toList(),recipe["after"].toList()})
                for(auto value:list)b.sample.append(QJsonObject::fromVariantMap(value.toMap()));
            // The encoder inlines image steps. Walk the user-facing stages for their original units.
            for(const auto& stage:workflowStages({&tool,settings}))
                geometry(stage.process.tool->id,stage.process.values);
        }else{
            for(int i=skip;i+1<stages.size();++i){
                const auto& step=stages[i].process;
                if(step.tool->engine!=Engine::Image)continue;
                QJsonObject values;
                for(const auto& field:step.tool->fields)values[field.key]=step.values.value(field.key,field.initial).toString();
                b.sample.append(QJsonObject{{"id",step.tool->command},{"values",values}});
            }
        }
        if(w<=0||h<=0){b.message="请检查裁切区域和输出尺寸。";return b;}
        if(int width=p.value("width").toInt();width>0&&width<w){h=qMax(1,qRound(double(h)*width/w));w=width;}
        const double area=double(w)*h;
        const bool movie=format!="tiff";
        const double lower=area*b.count*(format=="mp4"?.012:movie?.3:6.);
        const double upper=area*b.count*(format=="mp4"?.35:movie?1.5:6.)+b.count*8192.;
        text<<QString("%1  ·  %2 × %3  ·  %4").arg(format.toUpper()).arg(w).arg(h)
            .arg(movie?QString("约 %1 秒，%2").arg(b.count/qMax(.01,p.value("fps").toDouble()),0,'f',1)
                .arg(stream?"逐帧直通，动画从首帧编码":"动画从首帧编码"):"16 位图像序列");
        QString dest=processingResultRoot(tool,source,cache);
        const auto left=drive(cache),right=drive(dest);
        const bool same=left.isReady()&&right.isReady()&&left.device()==right.device();
        auto available=[](const QStorageInfo& d){return d.isReady()?d.bytesAvailable():qint64(-1);};
        text<<QString("\n缓存新增约 %1  ·  可用 %2\n%3").arg(bytes(temp),bytes(available(left)),QDir::toNativeSeparators(cache));
        text<<QString("输出约 %1 – %2  ·  可用 %3\n%4").arg(bytes(lower),bytes(upper),bytes(available(right)),QDir::toNativeSeparators(dest));
        if(same)text<<"缓存与输出在同一磁盘，合计建议预留 "+bytes((temp+upper)*1.2);
        if((available(left)>=0&&available(left)<(temp+(same?upper:0))*1.2)||(available(right)>=0&&available(right)<upper*1.2))
            text<<"磁盘空间可能不足，建议清理缓存、转移断点或降低输出宽度。";
        text<<"\n空间按画布和常见压缩率估算，公共黑边与压缩效果会影响实际大小。";
        b.overhead=(pixels*linear*35+area*(format=="gif"?85:18))*1e-6;
        b.message=text.join('\n');b.valid=true;
    }catch(const std::exception&){b.message="无法读取参考帧或筛帧记录，请重新选择参考帧并检查清单。";}
    return b;
}
}


void showSolarEstimate(QWidget* parent,QString source,QVariantMap params,QString cache,
                       std::optional<SolarCheckpoint> checkpoint,std::function<void()> manage,
                       std::function<void()> transfer,std::function<void(bool)> start){
    auto* dlg=new QDialog(parent);dlg->setObjectName("solarEstimate");dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle("导出预估");dlg->resize(630,410);
    auto* layout=new QVBoxLayout(dlg);
    auto* report=new QLabel("正在核对素材、磁盘和可复用阶段…");report->setWordWrap(true);
    report->setTextFormat(Qt::PlainText);report->setTextInteractionFlags(Qt::TextSelectableByMouse);
    report->setAlignment(Qt::AlignLeft|Qt::AlignTop);
    auto* title=new QLabel("本次导出");auto font=title->font();font.setBold(true);font.setPointSizeF(font.pointSizeF()+2);
    title->setFont(font);layout->setContentsMargins(18,16,18,16);layout->setSpacing(12);
    layout->addWidget(title);layout->addWidget(report,1);
    auto* time=new QLabel;time->setWordWrap(true);layout->addWidget(time);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");layout->addWidget(buttons);
    auto* clean=buttons->addButton("管理缓存…",QDialogButtonBox::ActionRole);
    auto* move=buttons->addButton("复制断点…",QDialogButtonBox::ActionRole);move->setEnabled(checkpoint.has_value());
    auto* go=buttons->addButton("开始导出",QDialogButtonBox::AcceptRole);go->setObjectName("startEstimatedExport");go->setEnabled(false);
    QObject::connect(buttons,&QDialogButtonBox::rejected,dlg,&QDialog::reject);
    QObject::connect(clean,&QPushButton::clicked,dlg,[=]{dlg->reject();manage();});
    QObject::connect(move,&QPushButton::clicked,dlg,[=]{dlg->reject();transfer();});
    auto* task=new QFutureWatcher<Budget>(dlg);
    QObject::connect(task,&QFutureWatcher<Budget>::finished,dlg,[=]{
        auto b=task->result();report->setText(b.message);
        if(!b.valid)return;
        dlg->setProperty("frames",b.count);
        if(b.reuse)go->setText("复用并导出");
        QObject::connect(go,&QPushButton::clicked,dlg,[=]{dlg->accept();start(b.reuse);});
        go->setEnabled(true);
        time->setText("正在用参考帧试算耗时…");
        auto* client=new PreviewClient(dlg);
        QElapsedTimer stopwatch;stopwatch.start();
        client->send({{"op","preview"},{"path",b.path},{"solar_sequence",true},{"frame",b.frame},{"max_size",128},{"steps",b.sample}},
            [=](const QJsonObject& reply){
                if(!reply["ok"].toBool())time->setText("参考帧试算未完成，请先用代表帧预览核对参数。");
                else{
                    const int ms=qMax(1,int(stopwatch.elapsed()));
                    const auto seconds=(ms+b.overhead)*b.count/1000.;
                    auto duration=[](double s){return s<60?QString::number(qCeil(s))+" 秒":QString::number(s/60.,'f',1)+" 分钟";};
                    time->setText(QString("粗估耗时 %1 – %2。单帧试算 %3 ms，另估稳像与编码开销。首次加载、盘速和 GPU 负载都会影响结果。")
                        .arg(duration(seconds*.45),duration(seconds*1.65)).arg(ms));
                }
                dlg->setProperty("ready",true);
            });
    });
    task->setFuture(QtConcurrent::run(calculate,source,params,cache,checkpoint));
    dlg->open();
}