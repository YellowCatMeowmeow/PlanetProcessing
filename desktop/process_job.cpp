#include "process_job.h"
#include "native_paths.h"
#include "processing_queue.h"
#include "result_cache.h"
#include "channel_names.h"
#include "core.h"
#include "framewise_operations.h"
#include "frame_exclusions.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <QUuid>

namespace {
QString existingPath(const QString& path){
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toCaseFolded();
}
QJsonObject jsonFile(const QString& path){
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)||file.size()>1024*1024)return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
QString digest(const QByteArray& bytes){
    return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
}
QJsonObject producingJob(const QFileInfo& file){
    auto dir=file.absoluteDir();
    for(int level=0;level<2;++level,dir.cdUp()){
        const auto job=jsonFile(dir.filePath("process.json"));
        const QFileInfo output(job["output"].toString());
        if(!output.isAbsolute()||output.absoluteDir()!=dir)continue;
        if(file==output||(output.isDir()&&file.absoluteDir()==QDir(output.absoluteFilePath())))return job;
        if(job["tool"]=="extract-channel"&&file.absoluteDir()==QDir(dir.filePath(output.completeBaseName()+"-channels")))return job;
    }
    return {};
}
bool preservesChannel(const Tool& tool){
    return tool.id=="ranked-export"||tool.id=="derotate-stack"||tool.id=="derotate-combine"||tool.id=="extract-frame"||
        (tool.engine==Engine::Stack&&tool.command=="stack")||
        (tool.engine==Engine::Image&&supportsFramewiseProcessing(tool.command)&&
         tool.id!="extract-channel"&&tool.id!="rgb-combine"&&tool.id!="lrgb");
}
QString markedLetter(const QString& stem){
    const auto mono=channelSuffix(stem);
    if(!mono.isEmpty())return mono;
    if(stem.endsWith("_LRGB",Qt::CaseInsensitive))return "LRGB";
    if(stem.endsWith("_RGB",Qt::CaseInsensitive))return "RGB";
    return {};
}
ChannelIdentity readChannel(const QString& path,int depth){
    if(path.isEmpty()||depth>24)return {};
    const QFileInfo file(path);
    const auto stem=file.completeBaseName(),letter=markedLetter(stem);
    auto result=[&]() -> ChannelIdentity {
        if(letter.isEmpty())return {};
        const auto group=stem.chopped(1+letter.size());
        return {existingPath(file.dir().filePath(group)),{},letter,group};
    };
    auto dir=file.dir();
    for(int i=0;i<2;++i,dir.cdUp()){
        const auto record=jsonFile(dir.filePath("process.json"));
        const auto* tool=findTool(record["tool"].toString());
        const auto input=record["input"].toString(),output=record["output"].toString();
        if(!tool||input.isEmpty()||output.isEmpty())continue;
        const auto here=existingPath(path),written=existingPath(output);
        const bool same=here==written;
        const QFileInfo requested(output);
        const auto splitFolder=requested.dir().filePath(requested.completeBaseName()+"-channels");
        const bool split=tool->id=="extract-channel"&&letter.size()==1&&
            existingPath(file.absolutePath())==existingPath(splitFolder)&&stem==requested.completeBaseName()+"_"+letter;
        const bool stackFile=tool->engine==Engine::Stack&&tool->command=="stack"&&
            here.startsWith(written+"/")&&letter.size()==1;
        if(!(same||split||stackFile)||existingPath(input)==here)continue;
        const auto prior=readChannel(input,depth+1);
        auto settings=record["parameters"].toObject();
        if(tool->id=="extract-channel"&&letter.size()==1){
            return {existingPath(input),{},letter,QFileInfo(input).completeBaseName()};
        }
        if(tool->id=="rgb-combine"&&!prior.group.isEmpty())
            return {prior.group,prior.version,settings["luma"].toString().isEmpty()?"RGB":"LRGB",prior.label};
        if(preservesChannel(*tool)&&!prior.group.isEmpty()){
            // The ranking path changes for each channel; its generating analysis
            // settings matter, not the location of that temporary job.
            const auto rank=settings.take("ranking").toString();
            settings.remove("channel-source");
            settings.remove("excluded-source");
            if(!rank.isEmpty()){
                auto folder=QFileInfo(rank).dir();folder.cdUp();
                const auto analysis=jsonFile(folder.filePath("process.json"));
                settings["rank-settings"]=analysis["tool"]=="analyze"?analysis["parameters"]:QJsonValue("external:"+existingPath(rank));
            }
            auto profile=prior.version.toUtf8()+":"+tool->id.toUtf8()+":"+QJsonDocument(settings).toJson(QJsonDocument::Compact);
            if(stackFile){
                // Separate the results of different percentages from the same job.
                const auto pos=stem.lastIndexOf("_nP", -1, Qt::CaseInsensitive);
                if(pos>=0)profile+=stem.mid(pos).chopped(2).toUtf8();
            }
            return {prior.group,digest(profile),prior.letter,prior.label};
        }
        break;
    }
    return result();
}
}

ChannelIdentity channelIdentity(const QString& path){return readChannel(path,0);}

ImageExportSource imageExportSource(const QString& path){
    const QFileInfo file(path);
    ImageExportSource suggestion{path,file.completeBaseName()};
    const auto job=producingJob(file);
    auto previous=job;
    QSet<QString> visited{existingPath(path)};
    while(!previous.isEmpty()&&visited.size()<24){
        const auto input=previous["input"].toString();
        if(!QDir::isAbsolutePath(input)||visited.contains(existingPath(input)))break;
        suggestion.originalPath=input;
        visited.insert(existingPath(input));
        previous=producingJob(QFileInfo(input));
    }

    const auto* tool=findTool(job["tool"].toString());
    if(!tool||tool->engine!=Engine::Stack||tool->command!="stack"||suggestion.originalPath==path)return suggestion;
    static const QRegularExpression defaultStackName(R"(^(?:lucky|fourier|speckle)_n(\d+)_d(\d+)(?:_(sharpened|coverage))?$)");
    const auto match=defaultStackName.match(suggestion.baseName);
    if(match.hasMatch()){
        const QFileInfo original(QDir::cleanPath(suggestion.originalPath));
        const auto stem=original.isDir()?original.fileName():original.completeBaseName();
        if(stem.isEmpty())return suggestion;
        suggestion.baseName=QString("%1_叠加_%2帧").arg(stem,match.captured(1));
        const auto scale=match.captured(2).toDouble()/100;
        if(scale>1)suggestion.baseName+=QString("_%1x").arg(scale);
        if(match.captured(3)=="sharpened")suggestion.baseName+="_锐化";
        if(match.captured(3)=="coverage")suggestion.baseName+="_覆盖图";
    }
    return suggestion;
}

namespace {
// Only successful global analyses enter this session cache. A sampled range
// carries a different stride, so it can never supply a full-run ranking.
struct AnalysisCache {
    QTemporaryDir dir;
    QHash<QString,QString> paths;
    qint64 bytes=0;
    QString key(const QString& input,const ProcessStep& step) const{
        if(!dir.isValid())return {};
        try{
            const sms::SerReader reader(input.toStdWString());
            if(!reader.info.sourceStamp)return {};
            return digest(existingPath(input).toUtf8()+"\n"+QByteArray::number(qulonglong(reader.info.sourceStamp))+
                          "\n"+QJsonDocument(QJsonObject::fromVariantMap(scriptAnalysisParameters(step.values))).toJson(QJsonDocument::Compact));
        }catch(const std::exception&){return {};}
    }
    static QString copyAnalysis(const QDir& source,const QDir& target){
        const QStringList files{"analysis.pprank","analysis.json","reference.tif"};
        QTemporaryDir staging(target.absolutePath()+".copy-XXXXXX");
        if(!staging.isValid())return {};
        for(const auto& name:files)
            if(!QFile::copy(source.filePath(name),staging.filePath(name)))return {};
        if(!QDir().rename(staging.path(),target.absolutePath()))return {};
        return target.filePath("analysis.json");
    }
    void remember(const QString& key,const QString& report){
        if(key.isEmpty()||paths.contains(key)||paths.size()>=32)return;
        const auto source=QFileInfo(report).dir();
        qint64 size=0;
        for(const auto& name:{"analysis.pprank","analysis.json","reference.tif"}){
            const QFileInfo file(source.filePath(name));
            if(!file.isFile()||file.size()<=0)return;
            size+=file.size();
        }
        if(size>128*1024*1024-bytes)return;
        QDir folder(dir.filePath(key));
        if(!folder.mkpath("."))return;
        const auto target=copyAnalysis(source,QDir(folder.filePath("analysis")));
        if(target.isEmpty())return;
        bytes+=size;paths[key]=target;
    }
};
AnalysisCache& analysisCache(){static AnalysisCache cache;return cache;}
}

QString parameterProblem(const Tool& tool,const QVariantMap& params){
    if(tool.id=="script-derotation"&&(params.value("green").toString().isEmpty()!=params.value("blue").toString().isEmpty()))
        return "可选 RGB 合成需要同时指定 G、B 通道主图";
    const bool local=tool.engine==Engine::Script&&params.value("selection")=="对齐点局部择优";
    const bool reuse=tool.engine==Engine::Script&&!local&&!params.value("ranking").toString().isEmpty();
    if(!reuse&&params.contains("last") && params["last"].toInt()!=-1 && params["last"].toInt()<params["first"].toInt())
        return "末帧必须大于或等于起始帧";
    for(const auto& f:tool.fields)if(f.file){
        if(local&&f.key=="ranking")continue;
        const auto path=params[f.key].toString();
        if(path.isEmpty()){if(f.required)return "请选择"+f.label;continue;}
        if(!acceptsFile(f,path))return f.label+"的文件不存在或类型不兼容";
    }
    for(const auto& f:tool.fields)if(f.multiple&&params.value(f.key,f.initial).toString().isEmpty())
        return "请至少选择一个"+f.label;
    return {};
}
QString prepareJob(const Tool& tool,const QString& input,const QVariantMap& params,bool copy,
                   const QString& root,QString& job,QString& output){
    if(!accepts(tool,input))return tool.name+" 无法处理此类型的素材";
    const auto problem=parameterProblem(tool,params);if(!problem.isEmpty())return problem;
    for(const auto& field:tool.fields)if(field.sequenceFile&&isSequence(params.value(field.key).toString())&&!isSequence(input))
        return field.label+"是录像或序列，请使用同类主素材";
    const auto exclusions=params.value("excluded");
    if(exclusions.isValid()&&exclusions.typeId()!=QMetaType::QVariantList)return "手工排除帧列表无效";
    std::vector<int> excluded;
    for(const auto& value:exclusions.toList()){
        bool ok=false;
        const auto frame=value.toLongLong(&ok);
        if(!ok||value.typeId()==QMetaType::Bool||frame<0||frame>INT_MAX||value.toDouble()!=double(frame))
            return "手工排除帧须为有效的原素材帧号";
        excluded.push_back(int(frame));
    }
    if(!excluded.empty()&&params.contains("excluded-source")&&QFileInfo(params.value("excluded-source").toString())!=QFileInfo(input))
        return "手工排除帧属于另一份素材，请重新选择原素材或清空排除列表";
    std::sort(excluded.begin(),excluded.end());
    excluded.erase(std::unique(excluded.begin(),excluded.end()),excluded.end());
    const auto name=QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz")+"-"+tool.id+"-"+QUuid::createUuid().toString(QUuid::Id128).left(8);
    job=QDir(root).absoluteFilePath(name);
    if(!QDir().mkpath(job))return "无法创建结果目录";
    output=outputPath(tool,job,input,params,copy);
    if(tool.engine==Engine::Image&&preservesChannel(tool)){
        const auto identity=channelIdentity(input);
        if(identity.letter.size()==1){
            const QFileInfo generated(outputPath(tool,job,input,params,false));
            output=QDir(job).filePath(identity.label.left(43)+"_"+generated.completeBaseName()+"_"+identity.letter+"."+generated.suffix());
        }
    }
    auto recordedParams=params;
    if(!excluded.empty()){
        QSaveFile frames(QDir(job).filePath(pp::excludedFramesFileName));
        if(!frames.open(QIODevice::WriteOnly))return "无法写入手工排除帧列表";
        QTextStream stream(&frames);
        QVariantList list;
        list.reserve(qsizetype(excluded.size()));
        for(const int frame:excluded){
            stream<<frame<<'\n';
            list.append(frame);
        }
        stream.flush();
        if(stream.status()!=QTextStream::Ok||!frames.commit())return "无法写入手工排除帧列表";
        recordedParams["excluded"]=list;
    }
    QJsonObject record{{"tool",tool.id},{"input",input},{"parameters",QJsonObject::fromVariantMap(recordedParams)},
                       {"createCopy",copy},{"engine",engineName(tool.engine)},{"output",output}};
    const auto bytes=QJsonDocument(record).toJson();QSaveFile file(QDir(job).filePath("process.json"));
    if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())return "无法写入处理记录";
    return {};
}
QStringList productPaths(const Tool& tool,const QString& output,const QByteArray& reply){
    if(tool.id=="analyze")return {QDir(output).filePath("reference.tif")};
    const auto data=QJsonDocument::fromJson(reply).object();
    if(tool.id=="segment-plan"||tool.id=="solar-transit-search"||tool.id=="derotation-calibrate")return {};
    if(tool.id=="disk-atlas")return {data["file"].toString()};
    if(tool.id=="segment-export")return data["segments"].toInt()==1?QStringList{data["first_file"].toString()}:QStringList{};
    if((tool.engine==Engine::Stack&&tool.command=="stack")||(tool.id=="extract-channel"&&data.contains("outputs"))){
        QStringList paths;for(const auto& item:data["outputs"].toArray())paths<<item.toObject()["file"].toString();
        return paths;
    }
    if(tool.id=="temporal")return {QDir(data["output"].toString()).filePath("stack_linear.fits")};
    if(tool.id=="animate" || tool.id=="as3")return {};
    return {output};
}
QStringList exportedSegments(const QString& output,const QByteArray& reply){
    const auto count=QJsonDocument::fromJson(reply).object()["segments"].toInt();
    QFile manifest(QDir(output).filePath("segments.jsonl"));
    if(count<1||!manifest.open(QIODevice::ReadOnly))return {};
    QStringList paths;
    while(!manifest.atEnd()&&paths.size()<count){
        const auto file=QJsonDocument::fromJson(manifest.readLine()).object()["file"].toString();
        if(file.isEmpty()||QFileInfo(file).fileName()!=file)return {};
        const auto path=QDir(output).filePath(file);
        if(!QFileInfo(path).isFile()||!isSequence(path)||paths.contains(path))return {};
        paths<<path;
    }
    return paths.size()==count&&manifest.atEnd()?paths:QStringList{};
}
ContainerRun::ContainerRun(QWidget* parent):QObject(parent){
    ProgressStream::enable(process);
    connect(&process,&QProcess::readyReadStandardError,this,[this]{readProgress();});
    connect(&process,&QProcess::started,this,[this]{if(cancelled)process.kill();});
    connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart){markDiscardedResult(jobDirectory);nextTarget(process.errorString());}
    });
    connect(&process,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        const auto reply=process.readAllStandardOutput();
        readProgress(true);
        const auto error=progressStream.lastMessage();
        if(cancelled){markDiscardedResult(jobDirectory);finish(true);return;}
        if(code||status!=QProcess::NormalExit){markDiscardedResult(jobDirectory);nextTarget(error.isEmpty()?QString("处理引擎异常退出"):error);return;}
        const auto& stage=steps[stepIndex];
        const auto& tool=*stage.process.tool;
        if(!stage.forwardReport.isEmpty()){
            const auto report=stage.forwardReport=="ranking"?QDir(output).filePath("analysis.json"):output;
            if(!QFileInfo(report).isFile()){nextTarget("处理程序未生成所需的中间记录");return;}
            if(stage.forwardReport=="ranking")analysisCache().remember(analysisKey,report);
            pending.push_back({input,stepIndex+1,{{stage.forwardReport,report}},channelSource});continueBranches();return;
        }
        auto paths=productPaths(tool,output,reply);
        const bool last=stepIndex+1==steps.size();
        if(!last&&tool.id=="segment-export"&&paths.isEmpty()){
            paths=exportedSegments(output,reply);
            if(paths.isEmpty()){nextTarget("分段清单无效或缺少导出文件");return;}
        }
        if(paths.isEmpty() && (!last || !QFileInfo::exists(output))){nextTarget("此步骤没有生成可传给下一步的素材");return;}
        for(const auto& path:paths)if(path.isEmpty()||!QFileInfo::exists(path)){nextTarget("找不到处理结果");return;}
        if(last)products.push_back({output,reply});
        else for(const auto& path:paths)pending.push_back({path,stepIndex+1,{},tool.id=="extract-channel"?path:channelSource});
        continueBranches();
    });
}
void ContainerRun::readProgress(bool end){
    progressStream.append(process.readAllStandardError(),[this](const JobProgress& event){
        if(display&&!cancelled)display->updateProgress(event);
    },end);
}
ContainerRun::~ContainerRun(){
    process.blockSignals(true);
    if(process.state()!=QProcess::NotRunning){process.kill();process.waitForFinished();}
}
void ContainerRun::start(QVector<JobTarget> inputs,QVector<ProcessStep> recipe,bool makeCopy,const QString& root,int referenceSampleLimit){
    if(busy()||inputs.isEmpty()||recipe.isEmpty())return;
    targets=std::move(inputs);steps.clear();
    for(const auto& item:recipe)steps.append(workflowStages(item));
    copy=makeCopy;directory=root;referenceSamples=referenceSampleLimit;
    targetIndex=0;stepIndex=0;errors=0;cancelled=false;input=channelSource=targets.front().path;
    if(display)display->start();
    nextStep();
}
void ContainerRun::nextStep(const QVariantMap& forwarded){
    if(cancelled){finish(true);return;}
    auto step=steps[stepIndex].process;jobDirectory.clear();
    for(auto it=forwarded.begin();it!=forwarded.end();++it)step.values[it.key()]=it.value();
    if(step.tool->command=="stack")step.values["channel-source"]=channelSource;
    progressStream.clear();
    if(display)display->nextStep(QString("%1/%2 · %3").arg(stepIndex+1).arg(steps.size()).arg(step.tool->name));
    progress(QString("%1 / %2  ·  %3  ·  第 %4 / %5 步  %6").arg(targetIndex+1).arg(targets.size())
        .arg(QFileInfo(input).fileName()).arg(stepIndex+1).arg(steps.size()).arg(step.tool->name));
    const auto error=prepareJob(*step.tool,input,step.values,copy,directory,jobDirectory,output);
    if(!error.isEmpty()){nextTarget(error);return;}
    analysisKey.clear();
    if(steps[stepIndex].forwardReport=="ranking"){
        analysisKey=analysisCache().key(input,step);
        const auto cached=analysisCache().paths.value(analysisKey);
        if(!cached.isEmpty()){
            const auto materialized=AnalysisCache::copyAnalysis(QFileInfo(cached).dir(),QDir(output));
            if(!materialized.isEmpty()){
                progress("复用同一素材、帧范围和分析参数的质量排名");
                if(display)display->updateProgress({"复用帧质量排名",1,1});
                pending.push_back({input,stepIndex+1,{{"ranking",materialized}},channelSource});continueBranches();return;
            }
        }
    }
    process.setWorkingDirectory(jobDirectory);
    auto args=argumentsFor(*step.tool,input,output,step.values);
    if(referenceSamples>=0&&stepIndex+1==steps.size()){
        args[0]="reference-preview";
        if(referenceSamples>0)args<<"--reference-samples"<<QString::number(referenceSamples);
    }
    const auto stop=[this]{cancel();};
    if(queueProcessing(process,pp::workerPath(engineName(step.tool->engine)),
                       args,{step.tool->name,input,stop,stop})){
        progress("正在排队 · "+step.tool->name);
        if(display)display->updateProgress({"等待处理任务"});
    }
}
void ContainerRun::continueBranches(){
    if(display)display->finishStep();
    if(!pending.isEmpty()){
        const auto branch=pending.takeFirst();input=branch.path;channelSource=branch.channelSource;
        stepIndex=branch.step;nextStep(branch.forwarded);return;
    }
    // Publish together after every branch succeeds. In-place mode gives the
    // first result to the target document and exposes the others as copies.
    for(int i=0;i<products.size();++i)
        publish(targets[targetIndex],*steps.back().process.tool,products[i].output,products[i].reply,copy||i!=0);
    nextTarget({});
}
void ContainerRun::nextTarget(const QString& failure){
    pending.clear();products.clear();
    if(cancelled){finish(true);return;}
    if(!failure.isEmpty()){
        if(display)display->failStep();
        ++errors;progress(QString("%1 · 第 %2 步 %3 失败：%4").arg(QFileInfo(targets[targetIndex].path).fileName())
            .arg(stepIndex+1).arg(steps[stepIndex].process.tool->name,failure));
    }
    if(++targetIndex==targets.size()){finish(false);return;}
    input=channelSource=targets[targetIndex].path;stepIndex=0;QTimer::singleShot(0,this,[this]{nextStep();});
}
void ContainerRun::finish(bool stopped){
    if(display)display->finish(!stopped&&!errors,stopped);
    pending.clear();products.clear();targets.clear();steps.clear();finished(targetIndex-errors,errors,stopped);
}
void ContainerRun::cancel(){
    if(!busy())return;
    cancelled=true;
    if(cancelQueuedProcessing(process)){markDiscardedResult(jobDirectory);finish(true);return;}
    if(process.state()!=QProcess::NotRunning)process.kill();
}
