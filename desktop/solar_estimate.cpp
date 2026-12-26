#include "solar_estimate.h"
#include "solar.hpp"
#include "solar_sequence_list.h"
#include "solar_frame_selection.h"
#include "process_job.h"
#include "preview_client.h"
#include <QtWidgets>
#include <QtConcurrentRun>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/mount.h>
#endif
#include <random>

namespace {
struct Budget {
    QString message,path;
    bool valid=false,reuse=false;
    int count=0,frame=0;
    double overhead=0;
    double cacheBytes=0,outputBytes=0;
    QByteArray outputDevice;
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
        const double fullArea=double(w)*h;
        if(int width=p.value("width").toInt();width>0&&width<w){h=qMax(1,qRound(double(h)*width/w));w=width;}
        const double area=double(w)*h;
        const bool gif=format.contains("gif"),mp4=format.contains("mp4"),movie=gif||mp4;
        const int gw=p.value("gif-width").toInt()>0?p.value("gif-width").toInt():w;
        const int gh=qMax(1,qRound(double(gw)*h/w));
        const double gifPixels=gif?double(gw)*gh*b.count:0.;
        const double cap=p.value("gif-mb").toDouble()*1.e6;
        const double gifMax=cap>0?qMin(cap,gifPixels*1.5):gifPixels*1.5;
        const double png=format.contains("png")?(format=="png"?area:fullArea)*b.count:0.;
        const double tif=format.contains("tiff")?(movie?fullArea:area)*b.count*6.:0.;
        const double lower=area*b.count*(mp4?.012:0.)+gifMax*.2+png*.5+tif;
        const double upper=area*b.count*(mp4?.35:0.)+gifMax+png*3.1+tif+b.count*8192.;
        const double scratch=gifPixels*3.+gifMax+gifPixels*1.5;
        text<<QString("%1  ·  %2 × %3  ·  %4").arg(format.toUpper()).arg(w).arg(h)
            .arg(movie?QString("约 %1 秒，%2").arg(b.count/qMax(.01,p.value("fps").toDouble()),0,'f',1)
                .arg(stream?"逐帧直通，动画从首帧编码":"动画从首帧编码"):"图像序列");
        if(gif)text<<QString("GIF %1 × %2 · %3 · 编码临时空间约 %4").arg(gw).arg(gh)
            .arg(cap>0?"上限 "+bytes(cap):QString("大小不限"),bytes(scratch));
        QString dest=processingResultRoot(tool,source,cache);
        const auto left=drive(cache),right=drive(dest);
        b.cacheBytes=temp;b.outputBytes=upper+scratch;
        if(right.isReady())b.outputDevice=right.device();
        const bool same=left.isReady()&&right.isReady()&&left.device()==right.device();
        auto available=[](const QStorageInfo& d){return d.isReady()?d.bytesAvailable():qint64(-1);};
        text<<QString("\n缓存新增约 %1  ·  可用 %2\n%3").arg(bytes(temp),bytes(available(left)),QDir::toNativeSeparators(cache));
        text<<QString("输出约 %1 – %2  ·  可用 %3\n%4").arg(bytes(lower),bytes(upper),bytes(available(right)),QDir::toNativeSeparators(dest));
        if(same)text<<"缓存与输出在同一磁盘，合计建议预留 "+bytes((temp+upper+scratch)*1.2);
        if((available(left)>=0&&available(left)<(temp+(same?upper+scratch:0))*1.2)||(available(right)>=0&&available(right)<(upper+scratch)*1.2))
            text<<"磁盘空间可能不足，建议清理缓存、转移断点或降低输出宽度。";
        text<<"\n空间按画布和常见压缩率估算，公共黑边与压缩效果会影响实际大小。";
        b.overhead=(pixels*linear*35+area*(gif?85:18))*1e-6;
        b.message=text.join('\n');b.valid=true;
    }catch(const std::exception&){b.message="无法读取参考帧或筛帧记录，请重新选择参考帧并检查清单。";}
    return b;
}
}



namespace {
struct CacheSpeed {
    QString problem;
    double writing=0,reading=0;
    double rate()const{return writing>0&&reading>0?2/(1/writing+1/reading):0;}
};

// A short, user-initiated check on a regular temporary file. Unbuffered I/O
// prevents the immediately following read from measuring the Windows RAM cache.
CacheSpeed measureVolume(const QString& location){
    QDir dir(location);
    while(!dir.exists()){
        const auto up=QFileInfo(dir.absolutePath()).absolutePath();
        if(up==dir.absolutePath())return {"目录不可用"};
        dir.setPath(up);
    }
    const QStorageInfo disk(dir);
    if(!disk.isReady()||disk.isReadOnly()||disk.bytesAvailable()<128ll*1024*1024)return {"不可写或空间不足"};
#ifdef Q_OS_WIN
    const auto root=QDir::toNativeSeparators(disk.rootPath()).toStdWString();
    if(GetDriveTypeW(root.c_str())!=DRIVE_FIXED)return {"仅测速本地固定盘"};
    QTemporaryDir temp(dir.filePath("pp-cache-check-XXXXXX"));
    if(!temp.isValid())return {"目录不可写"};
    const auto path=QDir::toNativeSeparators(temp.filePath("sample.bin")).toStdWString();
    constexpr DWORD block=1024*1024,blocks=32;
    struct Buffer {
        HANDLE file=INVALID_HANDLE_VALUE;
        DWORD* data=nullptr;
        ~Buffer(){
            if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);
            if(data)VirtualFree(data,0,MEM_RELEASE);
        }
    } io;
    io.data=static_cast<DWORD*>(VirtualAlloc(nullptr,block,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    if(!io.data)return {"内存不足"};
    std::mt19937 rng(3712);
    for(size_t i=0;i<block/sizeof(DWORD);++i)io.data[i]=rng();
    io.file=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,CREATE_NEW,
        FILE_FLAG_NO_BUFFERING|FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if(io.file==INVALID_HANDLE_VALUE)return {"不支持直接读写"};
    QElapsedTimer timer;timer.start();
    DWORD done=0;
    for(DWORD i=0;i<blocks;++i){
        io.data[0]=i;
        if(!WriteFile(io.file,io.data,block,&done,nullptr)||done!=block||timer.elapsed()>12000)return {"写入失败或超时"};
    }
    if(!FlushFileBuffers(io.file)||!SetFilePointerEx(io.file,{},nullptr,FILE_BEGIN))return {"同步失败"};
    const double writeMs=timer.nsecsElapsed()/1.e6;timer.restart();
    for(DWORD i=0;i<blocks;++i){
        if(!ReadFile(io.file,io.data,block,&done,nullptr)||done!=block||io.data[0]!=i||timer.elapsed()>12000)
            return {"读取失败或超时"};
    }
#else
    struct statfs info{};
    if(statfs(QFile::encodeName(dir.absolutePath()).constData(),&info)!=0||!(info.f_flags&MNT_LOCAL))
        return {"仅测速本地固定盘"};
    QTemporaryFile sample(dir.filePath("pp-cache-check-XXXXXX"));
    if(!sample.open())return {"目录不可写"};
    if(fcntl(sample.handle(),F_NOCACHE,1)<0)return {"不支持直接读写"};
    constexpr int block=1024*1024,blocks=32;
    std::vector<quint32> data(block/sizeof(quint32));
    std::mt19937 rng(3712);
    for(auto& value:data)value=rng();
    auto* bytes=reinterpret_cast<char*>(data.data());
    QElapsedTimer timer;timer.start();
    for(int i=0;i<blocks;++i){
        data.front()=i;
        if(sample.write(bytes,block)!=block||timer.elapsed()>12000)return {"写入失败或超时"};
    }
    if(!sample.flush()||fsync(sample.handle())||!sample.seek(0))return {"同步失败"};
    const double writeMs=timer.nsecsElapsed()/1.e6;timer.restart();
    for(int i=0;i<blocks;++i)
        if(sample.read(bytes,block)!=block||data.front()!=quint32(i)||timer.elapsed()>12000)
            return {"读取失败或超时"};
#endif
    return {{},blocks*1000./qMax(.01,writeMs),blocks*1.e9/qMax<qint64>(1,timer.nsecsElapsed())};
}
}

void chooseSolarCache(QWidget* parent,QString source,QVariantMap params,QString current,QString defaults,
                      std::function<void(QString)> save){
    auto* dlg=new QDialog(parent);dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowModality(Qt::WindowModal);dlg->setObjectName("solarCacheChoice");
    dlg->setWindowTitle("太阳序列 · 新任务缓存选盘");dlg->resize(785,360);
    auto* layout=new QVBoxLayout(dlg);
    auto* status=new QLabel("正在估算本次新任务的中间文件大小…");
    status->setWordWrap(true);status->setTextFormat(Qt::PlainText);layout->addWidget(status);
    auto* table=new QTableWidget(0,5);layout->addWidget(table);
    table->setObjectName("solarCacheTable");
    table->setHorizontalHeaderLabels({"位置","可用空间","写入 MiB/s","读回 MiB/s","建议"});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(86);
    table->setAlternatingRowColors(true);
    table->setTextElideMode(Qt::ElideMiddle);
    auto* pathLabel=new QLabel;layout->addWidget(pathLabel);
    pathLabel->setTextFormat(Qt::PlainText);pathLabel->setWordWrap(true);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QObject::connect(table,&QTableWidget::currentCellChanged,dlg,[=](int row){
        if(row>=0)pathLabel->setText("所选目录  "+QDir::toNativeSeparators(table->item(row,0)->data(Qt::UserRole).toString()));
    });
    auto add=[=](QString name,QString path){
        path=QDir::cleanPath(path);
        if(path.isEmpty()||!QDir::isAbsolutePath(path))return;
        for(int i=0;i<table->rowCount();++i)
            if(table->item(i,0)->data(Qt::UserRole).toString().compare(path,Qt::CaseInsensitive)==0){table->selectRow(i);return;}
        const auto n=table->rowCount();
        table->insertRow(n);
        for(int j=0;j<table->columnCount();++j){
            auto* item=new QTableWidgetItem("—");table->setItem(n,j,item);
            if(j)item->setTextAlignment(Qt::AlignCenter);
        }
        auto* entry=table->item(n,0);
        entry->setText(name+"  "+QDir::toNativeSeparators(path));entry->setToolTip(entry->text());
        entry->setData(Qt::UserRole,path);table->selectRow(n);
    };
    add("当前",current);add("结果目录",defaults);
    const auto local=QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if(!local.isEmpty())add("本机",QDir(local).filePath("solar-work"));
    if(table->rowCount())table->selectRow(0);
    auto* info=new QLabel("测速会在每个候选本地固定盘写入、读回并清除 32 MiB 临时数据。建议综合可用空间和读写速度，短测结果会受后台负载影响。仅在采用后改变新任务缓存位置，已有断点和成片不移动。");
    info->setWordWrap(true);layout->addWidget(info);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);layout->addWidget(buttons);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    auto* browse=buttons->addButton("添加目录…",QDialogButtonBox::ActionRole);
    auto* test=buttons->addButton("测速并推荐",QDialogButtonBox::ActionRole);test->setObjectName("probeSolarCache");
    auto* apply=buttons->addButton("采用所选位置",QDialogButtonBox::AcceptRole);apply->setObjectName("useSolarCache");
    QObject::connect(buttons,&QDialogButtonBox::rejected,dlg,&QDialog::reject);
    auto budget=std::make_shared<Budget>();
    auto refresh=[=](bool benchmark){
        test->setEnabled(false);apply->setEnabled(false);browse->setEnabled(false);
        if(benchmark)status->setText("正在读写临时文件并比较缓存盘…");
        QStringList paths;
        for(int i=0;i<table->rowCount();++i)paths<<table->item(i,0)->data(Qt::UserRole).toString();
        struct Item {qint64 free;bool enough;CacheSpeed speed;};
        using Result=std::pair<Budget,QList<Item>>;
        auto* job=new QFutureWatcher<Result>(dlg);
        QObject::connect(job,&QFutureWatcher<Result>::finished,dlg,[=]{
            auto [estimate,items]=job->result();job->deleteLater();*budget=estimate;
            int pick=-1;double best=0;
            for(int i=0;i<items.size();++i){
                const auto& row=items[i];
                table->item(i,1)->setText(bytes(row.free));
                auto rate=[](double v){return v>0?QString::number(v,'f',1):QString("—");};
                table->item(i,2)->setText(rate(row.speed.writing));
                table->item(i,3)->setText(rate(row.speed.reading));
                table->item(i,4)->setText(!row.enough?QString("余量不足"):row.speed.problem.isEmpty()?QString("—"):row.speed.problem);
                if(row.enough&&row.speed.rate()>best*1.1){pick=i;best=row.speed.rate();}
            }
            if(pick>=0){table->selectRow(pick);table->item(pick,4)->setText("推荐");}
            QString message=estimate.valid?QString("新任务缓存约 %1，输出估算上限 %2。推荐时按估算量多留 20%，另留 5 GB 余量。")
                .arg(bytes(estimate.cacheBytes),bytes(estimate.outputBytes)):QString("当前无法估算素材空间，仅比较磁盘速度。");
            if(benchmark&&pick<0)message+=" 暂无可推荐位置，请检查可用空间或添加其他目录。";
            status->setText(message);test->setEnabled(true);browse->setEnabled(true);
            apply->setEnabled(!items.isEmpty());dlg->setProperty("tested",benchmark);
        });
        const auto cached=*budget;
        job->setFuture(QtConcurrent::run([=]{
            auto estimate=cached.valid?cached:calculate(source,params,current,{});
            QList<Item> rows;
            QMap<QByteArray,CacheSpeed> results;
            for(const auto& path:paths){
                const auto volume=drive(path);
                const auto id=volume.device();
                const qint64 free=volume.isReady()?volume.bytesAvailable():-1;
                const auto need=estimate.cacheBytes+(id==estimate.outputDevice?estimate.outputBytes:0.);
                const bool enough=volume.isReady()&&!volume.isReadOnly()&&free>=need*1.2+5.*1073741824;
                if(benchmark&&enough&&!results.contains(id))results.insert(id,measureVolume(path));
                rows.append({free,enough,results.value(id)});
            }
            return Result{estimate,rows};
        }));
    };
    QObject::connect(browse,&QPushButton::clicked,dlg,[=]{
        const auto path=QFileDialog::getExistingDirectory(dlg,"添加太阳缓存候选目录",current);
        if(!path.isEmpty()){add("自选",path);refresh(false);}
    });
    QObject::connect(test,&QPushButton::clicked,dlg,[=]{refresh(true);});
    QObject::connect(apply,&QPushButton::clicked,dlg,[=]{
        const int row=table->currentRow();if(row<0)return;
        const auto path=table->item(row,0)->data(Qt::UserRole).toString();
        if(!QDir().mkpath(path)){status->setText("无法创建缓存目录，请更换位置。");return;}
        QTemporaryFile file(QDir(path).filePath("pp-write-check-XXXXXX"));
        if(!file.open()){status->setText("无法写入缓存目录，请更换位置。");return;}
        save(path);dlg->accept();
    });
    refresh(false);dlg->open();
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
