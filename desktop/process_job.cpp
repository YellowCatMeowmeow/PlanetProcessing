#include "process_job.h"
#include "process_drag.h"
#include "native_paths.h"
#include "solar_layer_plan.h"
#include "processing_queue.h"
#include "result_cache.h"
#include "channel_names.h"
#include "core.h"
#include "framewise_operations.h"
#include "frame_exclusions.h"
#include "solar_error.h"
#include "solar_time.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QLockFile>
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

QJsonObject imageProducingJob(const QString& path){return producingJob(QFileInfo(path));}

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
    if(params.value("psf-source")=="missing-upstream"&&(tool.id!="local-enhance"||params.value("iterations",3).toInt()>0))
        return "上游反卷积已旁路或移除，请启用上游或为本步单独选择 PSF";
    if(tool.id=="longitude-rate"&&(params.value("direction")=="待确认"||params.value("reference-hours",9.925).toDouble()<=0||
        params.value("equator-km",71492).toDouble()<=0||params.value("polar-ratio",.93512).toDouble()<=0))
        return "请确认经度递增方向，并填写天体半径、轴比和经度系统周期";
    if(hasScriptPostSteps(tool)&&params.contains("post-steps")){
        const auto recipe=params.value("post-steps");
        if(!validSolarDetailRecipe(recipe))return "后处理列表包含不支持的步骤，请检查预设。";
        for(const auto& step:activeSteps(recipe.toList())){
            const auto problem=parameterProblem(*step.tool,step.values);
            if(!problem.isEmpty())return "后处理 · "+step.tool->name+" · "+problem;
        }
    }
    if(tool.id=="script-solar-timelapse"){
        auto plan=SolarLayerPlan::compile(params.value("layer-recipe").toMap());if(!plan.problem.isEmpty())return plan.problem;
        const auto stages=workflowStages({&tool,params});
        if(stages.isEmpty())return "请启用至少一个含处理参数的太阳序列步骤";
        for(const auto& stage:stages){
            const auto problem=parameterProblem(*stage.process.tool,stage.process.values);
            if(!problem.isEmpty())return problem;
        }
    }
    const auto utc=solarManualOverride(params.value("gong-utc").toString());
    if(tool.id=="solar-north"&&params.value("north-mode")=="gong"&&!utc.isEmpty()&&!solarManualTime(utc).isValid())
        return "请重新选择拍摄 UTC，或使用参考帧的时间";
    if(tool.id=="script-derotation"&&(params.value("green").toString().isEmpty()!=params.value("blue").toString().isEmpty()))
        return "可选 RGB 合成需要同时指定 G、B 通道主图";
    const bool local=tool.engine==Engine::Script&&params.value("selection")=="对齐点局部择优";
    const bool reuse=tool.engine==Engine::Script&&!local&&!params.value("ranking").toString().isEmpty();
    if(!reuse&&params.contains("last") && params["last"].toInt()!=-1 && params["last"].toInt()<params["first"].toInt())
        return "末帧必须大于或等于起始帧";
    for(const auto& f:tool.fields)if(f.file){
        if(local&&f.key=="ranking")continue;
        if((tool.id=="rl"||tool.id=="local-enhance"||tool.id=="panel-psf-apply")&&f.key=="psf-file"){
            if(tool.id=="local-enhance"&&params.value("iterations",5).toInt()==0)continue;
            const auto source=params.value("psf-source").toString();
            if(!source.isEmpty()&&source!="file")continue;
            if(source=="file"&&params.value(f.key).toString().isEmpty())return "请选择单色 PSF 文件";
        }
        const auto path=params[f.key].toString();
        if(path.isEmpty()){if(f.required)return "请选择"+f.label;continue;}
        if(!acceptsFile(f,path))return f.label+"的文件不存在或类型不兼容";
    }
    for(const auto& f:tool.fields)if(f.multiple&&params.value(f.key,f.initial).toString().isEmpty()&&
        !(f.key=="export-format"&&params.value("enable-export")=="0"))
        return "请至少选择一个"+f.label;
    return {};
}
QString resolveSolarNorthTime(const Tool& tool,const QString& source,QVariantMap& params){
    if(tool.id!="solar-north"||params.value("north-mode")!="gong")return {};
    auto time=solarManualTime(params.value("gong-utc").toString());
    if(!time.isValid()){
        const auto problem=parameterProblem(tool,params);if(!problem.isEmpty())return problem;
        time=solarReferenceTime(source,params.value("reference",1).toInt(),params.value("north-timezone")=="utc").utc;
        if(!time.isValid())return "无法从参考帧读取拍摄时间。请换一个参考帧，或手动选择拍摄 UTC。";
    }
    params["gong-utc"]=solarUtcString(time);
    return {};
}
namespace {
bool savesBesideSource(const Tool& tool){
    return tool.id=="script-solar-timelapse"||tool.id=="animate"||tool.id=="solar-north"||
        tool.id=="solar-screen"||tool.id=="solar-photometry";
}
QString sourceResultRoot(const QString& source){
    const QFileInfo material(source);
    return QDir(material.isDir()?material.absoluteFilePath():material.absolutePath()).filePath("PlanetProcessing");
}
QVariantMap frameRecipeStep(const ProcessStep& step){
    if(step.tool->id=="layer-recipe"){
        const auto manifest=QJsonDocument::fromJson(step.values.value("manifest").toString().toUtf8()).toVariant();
        return {{"kind","layers"},{"name",step.tool->name},{"manifest",manifest}};
    }
    const auto args=argumentsFor(*step.tool,"input","output",step.values);
    QVariantMap values;
    for(qsizetype i=3;i+1<args.size();i+=2)values[args[i]]=args[i+1];
    return {{"id",step.tool->command},{"name",step.tool->name},{"values",values}};
}
void streamSolarMovie(QVector<WorkflowStage>& stages){
    if(stages.isEmpty())return;
    const auto& encoder=stages.back().process;
    const auto format=encoder.values.value("format").toString();
    if(encoder.tool->id!="animate"||encoder.values.value("passthrough")!="启用"||(!format.contains("mp4")&&!format.contains("gif")))return;
    auto first=stages.cbegin();
    while(first!=stages.cend()&&(first->process.tool->id=="solar-screen"||first->process.tool->id=="solar-photometry"))++first;
    if(first==stages.cend()-1)return;
    QVariantList before,after;
    QVariantMap north;
    for(auto it=first;it!=stages.cend()-1;++it){
        const auto& step=it->process;
        if(step.tool->id=="solar-north")north=step.values;
        else if(step.tool->engine==Engine::Image)(north.isEmpty()?before:after)<<frameRecipeStep(step);
        else return;
    }
    static const Tool tool{"solar-stream-movie","逐帧处理并导出延时动画","时间序列","",Input::Sequence,Engine::Image,"solar-stream-movie",{}};
    auto params=encoder.values;
    params["movie-recipe"]=QVariantMap{{"before",before},{"after",after},{"north",north},{"format",format},
        {"gif-width",params.value("gif-width")},{"gif-fps",params.value("gif-fps")},
        {"gif-mb",params.value("gif-mb")},{"gif-auto-fps",params.value("gif-auto-fps")},
        {"fps",params.value("fps")},{"width",params.value("width")}};
    stages.resize(first-stages.cbegin());
    stages.push_back({{&tool,params}});
}
}
QString processingResultRoot(const Tool& tool,const QString& source,const QString& fallback){
    return savesBesideSource(tool)?sourceResultRoot(source):fallback;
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
    const auto id=tool.id=="solar-stream-movie"?QString("animate"):tool.id;
    const auto name=QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz")+"-"+id+"-"+QUuid::createUuid().toString(QUuid::Id128).left(8);
    job=QDir(root).absoluteFilePath(name);
    if(!QDir().mkpath(job))return "无法创建结果目录，请检查目录是否可写："+QDir::toNativeSeparators(root);
    output=outputPath(tool,job,input,params,copy);
    // Keep arbitrary stacks of Fourier peaks and other settings out of the
    // Windows command line. Each job owns a fresh, independent directory.
    if(tool.engine==Engine::Image&&hasScriptPostSteps(tool)){
        const auto effects=scriptPostEffects(params.value("post-steps"));
        if(!effects.isEmpty()){
            const auto bytes=QJsonDocument::fromVariant(effects).toJson(QJsonDocument::Compact);
            QSaveFile file(QDir(job).filePath(scriptPostFile));
            if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())
                return "无法保存后处理参数  "+file.errorString();
        }
    }
    if(tool.id=="layer-recipe"){
        QSaveFile file(QDir(job).filePath("layer-recipe.json"));
        auto bytes=params.value("manifest").toString().toUtf8();
        if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())return "无法写入图层配方";
    }
    if(tool.id=="solar-stream-movie"){
        const auto bytes=QJsonDocument(QJsonObject::fromVariantMap(params.value("movie-recipe").toMap())).toJson(QJsonDocument::Compact);
        QSaveFile file(QDir(job).filePath("solar-movie.json"));
        if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())return "无法写入太阳动画处理参数";
    }
    if(tool.id=="solar-screen"){
        const auto selected=solarFrameExclusionRecord(params,input);
        if(!selected.isEmpty()){
            QSaveFile file(QDir(job).filePath(solarFrameExclusionFile));
            if(!file.open(QIODevice::WriteOnly)||file.write(selected)!=selected.size()||!file.commit())
                return "无法写入手动筛帧清单";
        }
    }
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
    if(tool.id=="animate"||tool.id=="solar-stream-movie"){
        const auto folder=data["output"].toString();
        const QDir result(folder.isEmpty()?output:folder);
        QStringList paths;
        for(const auto* name:{"timelapse.mp4","animation.gif","sequence.smslist","PNG/sequence.smslist","TIFF/sequence.smslist"})
            if(QFileInfo(result.filePath(name)).isFile())paths<<result.filePath(name);
        return paths;
    }
    if(tool.engine==Engine::Solar){
        const QDir dir(output);
        if(tool.id=="solar-preview-sample")return {dir.filePath("preview.smslist")};
        if(tool.id=="solar-screen")return {dir.filePath("screened.smslist")};
        if(tool.id=="solar-photometry"||tool.id=="solar-north")return {dir.filePath("sequence.smslist")};
    }
    if(tool.id=="as3")return {};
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
    connect(&process,&QProcess::started,this,[this]{stageTimer.start();if(cancelled)process.kill();});
    connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart){markDiscardedResult(jobDirectory);nextTarget(process.errorString());}
    });
    connect(&process,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        const auto reply=process.readAllStandardOutput();
        readProgress(true);
        const auto error=solarProcessError(progressStream.lastMessage(),process.arguments());
        if(cancelled){markDiscardedResult(jobDirectory);finish(true);return;}
        if(code||status!=QProcess::NormalExit){markDiscardedResult(jobDirectory);nextTarget(error.isEmpty()?QString("处理引擎异常退出"):error);return;}
        const auto& stage=steps[stepIndex];
        const auto& tool=*stage.process.tool;
        if(solarCheckpoint&&stageTimer.isValid()){
            QJsonObject entry{{"id",tool.id},{"elapsed_ms",stageTimer.elapsed()}};
            const auto timing=QJsonDocument::fromJson(reply).object()["sharpening"].toArray();
            if(!timing.isEmpty())entry["sharpening"]=timing;
            stageTimings.append(entry);
        }
        if(!stage.forwardReport.isEmpty()){
            const auto report=stage.forwardReport=="ranking"?QDir(output).filePath("analysis.json"):output;
            if(!QFileInfo(report).isFile()){nextTarget("处理程序未生成所需的中间记录");return;}
            if(stage.forwardReport=="ranking"){
                analysisCache().remember(analysisKey,report);
                if(rankingReady)rankingReady(input,report);
            }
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
        if(solarCheckpoint&&!last){
            const auto next=paths.value(0);
            const auto stamp=solarSequenceStamp(next);
            if(paths.size()!=1||stamp.isEmpty()||!solarCacheChild(solarCheckpoint->folder,next)){
                nextTarget("无法验证已完成步骤的中间序列");return;
            }
            solarCheckpoint->completed.append(QJsonObject{{"input",QDir(solarCheckpoint->folder).relativeFilePath(next)},{"stamp",stamp}});
            if(!solarCheckpoint->save()){nextTarget("无法保存续跑记录，请检查缓存目录的剩余空间和写入权限");return;}
        }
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
    closeSolarCheckpoint(false);
}
QVector<ProcessStep> recipeForImage(QVector<ProcessStep> steps,const QString& path){
    if(isImage(path)&&std::any_of(steps.cbegin(),steps.cend(),[](const auto& s){return s.values.value("skip-on-monochrome").toBool();})){
        try{
            if(sms::inspectRaster(path.toStdWString()).channels==1){
                steps.removeIf([](const auto& s){return s.values.value("skip-on-monochrome").toBool();});
                if(steps.isEmpty())steps.append(ProcessStep{findTool("convert"),{}});
            }
        }catch(const std::exception&){/* The worker reports an unreadable source. */}
    }
    return resolveRecipeKernels(std::move(steps));
}
void ContainerRun::start(QVector<JobTarget> inputs,QVector<ProcessStep> recipe,bool makeCopy,const QString& root,int referenceSampleLimit,bool preview,
                         std::optional<SolarCheckpoint> resume){
    if(busy()||inputs.isEmpty()||recipe.isEmpty())return;
    sourceRecipe=recipe;
    targets=std::move(inputs);
    copy=makeCopy;directory=root;referenceSamples=referenceSampleLimit;
    solarResults=!preview&&std::any_of(recipe.cbegin(),recipe.cend(),[](const ProcessStep& step){return savesBesideSource(*step.tool);});
    solarScript=!preview&&recipe.size()==1&&recipe.front().tool->id=="script-solar-timelapse";
    solarParameters=solarScript?recipe.front().values:QVariantMap{};
    cleanupNotice.clear();
    solarCheckpoint=solarScript?std::move(resume):std::nullopt;
    targetIndex=0;errors=0;cancelled=false;
    if(display)display->start();
    startTarget();
}
QString prepareSolarStages(QVector<WorkflowStage>& steps,const QString& input,bool stream,bool seeded){
    for(int stepIndex=0;stepIndex<steps.size();++stepIndex){
        auto& step=steps[stepIndex].process;
        if(step.tool->id!="solar-north")continue;
        if(seeded)step.values["manifest-reference"]=true;
        if(step.values.value("north-mode")!="gong")continue;
        const auto problem=resolveSolarNorthTime(*step.tool,input,step.values);
        if(!problem.isEmpty())return problem;
    }
    if(stream)streamSolarMovie(steps);
    return {};
}
QJsonArray solarPlanSignature(const QVector<WorkflowStage>& steps){
    QJsonArray plan;
    for(const auto& stage:steps){
        QJsonObject params=QJsonObject::fromVariantMap(stage.process.values);
        QJsonObject entry{{"tool",stage.process.tool->id},{"parameters",params}};
        QJsonObject dependencies;
        std::function<void(QJsonValue)> visit=[&](const QJsonValue& value){
            if(value.isArray()){for(auto item:value.toArray())visit(item);return;}
            if(!value.isObject())return;
            auto map=value.toObject();
            for(auto it=map.begin();it!=map.end();++it){
                if(it.key()=="manifest"&&it->isString()){
                    visit(QJsonDocument::fromJson(it->toString().toUtf8()).object());
                }else if((it.key()=="path"||it.key()=="imagePath")&&it->isString()){
                    QFileInfo file(it->toString());
                    dependencies.insert(file.absoluteFilePath(),QJsonArray{file.size(),file.lastModified().toMSecsSinceEpoch()});
                }else visit(it.value());
            }
        };
        visit(params);
        if(!dependencies.isEmpty())entry.insert("dependencies",dependencies);
        plan.append(entry);
    }
    return plan;
}
void ContainerRun::startTarget(){
    if(cancelled){finish(true);return;}
    input=channelSource=targets[targetIndex].path;
    steps.clear();
    for(const auto& item:recipeForImage(sourceRecipe,input))steps.append(workflowStages(item));
    if(steps.isEmpty()){nextTarget("处理步骤为空");return;}
    auto issue=prepareSolarStages(steps,input,solarScript,solarCheckpoint&&!solarCheckpoint->seed.isEmpty());
    if(!issue.isEmpty()){nextTarget(issue);return;}
    stepIndex=0;
    if(solarScript&&!steps.isEmpty()){
        const auto problem=startSolarCheckpoint();
        if(!problem.isEmpty()){nextTarget(problem);return;}
    }
    nextStep();
}
QString ContainerRun::startSolarCheckpoint(){
    const auto sourceStamp=solarSequenceStamp(input);
    if(sourceStamp.isEmpty())return "无法确认原始序列，请检查素材或清单中的文件";
    const auto plan=solarPlanSignature(steps);
    if(!solarCheckpoint){
        if(!QDir().mkpath(directory))return "无法创建太阳流程缓存目录，请检查结果目录是否可写";
        QTemporaryDir temporary(QDir(directory).filePath("solar-work-XXXXXX"));
        if(!temporary.isValid())return "无法创建太阳流程缓存目录："+temporary.errorString();
        const QDir cache(temporary.path());
        const QJsonObject record{{"tool","script-solar-timelapse"},{"input",input},{"output",cache.filePath("result")}};
        QSaveFile file(cache.filePath("process.json"));
        const auto bytes=QJsonDocument(record).toJson(QJsonDocument::Compact);
        if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())return "无法记录太阳流程缓存";
        auto lock=std::make_unique<QLockFile>(cache.filePath("resume.lock"));
        lock->setStaleLockTime(0);
        if(!lock->tryLock())return "无法锁定太阳流程缓存";
        SolarCheckpoint state{temporary.path(),QFileInfo(input).canonicalFilePath(),sourceStamp,{}, {},solarParameters,copy,false,plan,{}};
        if(!state.save())return "无法保存太阳流程续跑记录";
        temporary.setAutoRemove(false);
        solarCheckpoint=std::move(state);solarLock=std::move(lock);
        return {};
    }
    auto& state=*solarCheckpoint;
    if(!solarCacheChild(directory,state.folder)||state.source.compare(QFileInfo(input).canonicalFilePath(),Qt::CaseInsensitive)!=0)
        return "缓存与当前素材不匹配";
    auto lock=std::make_unique<QLockFile>(QDir(state.folder).filePath("resume.lock"));
    lock->setStaleLockTime(0);
    if(!lock->tryLock())return "这个断点正在使用，请等待原任务结束";
    if(!state.sourceStamp.isEmpty()&&state.sourceStamp!=sourceStamp)return "原始素材已更改，无法使用上次的中间结果";

    if(!state.seed.isEmpty()){
        if(!solarCacheChild(directory,state.seed)||solarSequenceStamp(state.seed).isEmpty())return "上次的中间序列缺少文件，无法继续";
        input=state.seed;
    }
    stepIndex=state.reusablePrefix(plan,input);
    stageTimings={};
    for(int i=0;i<stepIndex;++i)
        stageTimings.append(QJsonObject{{"id",steps[i].process.tool->id},{"reused",true}});
    progress(stepIndex?QString("复用 %1 个完整阶段，从第 %2 步开始。动画将从首帧编码。").arg(stepIndex).arg(stepIndex+1):
        state.seed.isEmpty()?"没有可复用的完整阶段，使用保存的参数重新运行":"从已验证的线性序列开始");
    state.parameters=solarParameters;state.createCopy=copy;
    while(state.completed.size()>stepIndex)state.completed.removeLast();
    state.plan=plan;state.sourceStamp=sourceStamp;
    if(!state.save())return "无法更新续跑记录";
    solarLock=std::move(lock);
    return {};
}
void ContainerRun::closeSolarCheckpoint(bool success){
    if(solarCheckpoint&&solarLock){
        const auto folder=solarCheckpoint->folder;
        if(success){solarCheckpoint->finished=true;solarCheckpoint->save();}
        else markDiscardedResult(folder);
        solarLock.reset();
        if(success&&solarCacheChild(directory,folder)){
            bool linked=false;
            QDirIterator children(folder,QDir::Dirs|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System,QDirIterator::Subdirectories);
            while(!linked&&children.hasNext()){children.next();linked=children.fileInfo().isJunction()||children.fileInfo().isSymLink();}
            const bool keep=linked||(retainCache&&retainCache(folder));
            if(keep||!QDir(folder).removeRecursively())
                cleanupNotice=(keep?"已保护仍被引用或包含链接的中间结果。":"暂时无法清理，请稍后在结果缓存管理中重试。")+QDir::toNativeSeparators(folder);
        }
    }
    solarCheckpoint.reset();
}
void ContainerRun::nextStep(const QVariantMap& forwarded){
    if(cancelled){finish(true);return;}
    auto step=steps[stepIndex].process;jobDirectory.clear();
    for(auto it=forwarded.begin();it!=forwarded.end();++it)step.values[it.key()]=it.value();
    if(step.tool->command=="stack")step.values["channel-source"]=channelSource;
    progressStream.clear();
    if(display)display->nextStep(QString("%1/%2 · %3").arg(stepIndex+1).arg(steps.size()).arg(step.tool->name));
    const auto reused=solarCheckpoint&&stepIndex==0&&!solarCheckpoint->seedLabel.isEmpty()?"已接续 "+solarCheckpoint->seedLabel+" · ":QString();
    progress(reused+QString("%1 / %2  ·  %3  ·  第 %4 / %5 步  %6").arg(targetIndex+1).arg(targets.size())
        .arg(QFileInfo(input).fileName()).arg(stepIndex+1).arg(steps.size()).arg(step.tool->name));
    const auto& source=targets[targetIndex].path;
    if(solarScript&&stepIndex+1==steps.size())step.values["original-material"]=source;
    const auto root=solarResults&&stepIndex+1==steps.size()?sourceResultRoot(source):solarCheckpoint?solarCheckpoint->folder:directory;
    const auto error=prepareJob(*step.tool,input,step.values,copy,root,jobDirectory,output);
    if(!error.isEmpty()){nextTarget(error);return;}
    analysisKey.clear();
    if(steps[stepIndex].forwardReport=="ranking"){
        analysisKey=analysisCache().key(input,step);
        const auto cached=analysisCache().paths.value(analysisKey);
        if(!cached.isEmpty()){
            const auto materialized=AnalysisCache::copyAnalysis(QFileInfo(cached).dir(),QDir(output));
            if(!materialized.isEmpty()){
                if(rankingReady)rankingReady(input,materialized);
                progress("复用同一素材、帧范围和分析参数的质量排名");
                if(display)display->updateProgress({"复用帧质量排名",1,1});
                pending.push_back({input,stepIndex+1,{{"ranking",materialized}},channelSource});continueBranches();return;
            }
        }
    }
    process.setWorkingDirectory(jobDirectory);
    auto args=argumentsFor(*step.tool,input,output,step.values);
    if(step.tool->id=="layer-recipe"){
        int pos=args.indexOf("manifest",3);
        if(pos>=3&&pos+1<args.size()){
            args[pos]="manifest-file";args[pos+1]=QDir(jobDirectory).filePath("layer-recipe.json");
        }
    }
    if(step.tool->id=="solar-stream-movie")args<<"recipe"<<QDir(jobDirectory).filePath("solar-movie.json");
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
    if(solarCheckpoint&&products.size()==1){
        const auto& job=products.front();
        const auto path=productPaths(*steps.back().process.tool,job.output,job.reply).value(0);
        if(!path.isEmpty()){
            auto& checkpoint=*solarCheckpoint;
            const QDir result=QFileInfo(path).absoluteDir();
            QJsonObject record{{"format","PlanetProcessing solar result"},{"version",1},{"application",PP_VERSION_STRING},
                {"source",result.relativeFilePath(checkpoint.source)},{"stamp",checkpoint.sourceStamp},
                {"parameters",QJsonObject::fromVariantMap(checkpoint.parameters)},{"plan",checkpoint.plan}};
            QJsonArray review,transitions;
            for(int i=0;i<checkpoint.completed.size()&&i<steps.size();++i){
                const auto source=QDir(checkpoint.folder).filePath(checkpoint.completed[i].toObject()["input"].toString());
                if(steps[i].process.tool->id=="solar-screen"){
                    // Keep the decisions beside the movie after the checkpoint is cleaned.
                    const auto quality=QFileInfo(source).dir().filePath("quality.csv");
                    const auto name=QFileInfo(path).completeBaseName()+".quality.csv";
                    if(QFileInfo::exists(quality)){
                        if(QFile::copy(quality,result.filePath(name)))record["quality"]=name;
                        else cleanupNotice="成片已生成，但未能保存筛帧报告。";
                    }
                    continue;
                }
                if(steps[i].process.tool->id!="solar-photometry")continue;
                QFile manifest(QFileInfo(source).dir().filePath("manifest.json"));
                if(!manifest.open(QIODevice::ReadOnly))continue;
                auto frames=QJsonDocument::fromJson(manifest.readAll()).object()["frames"].toArray();
                for(int j=0;j<frames.size();++j){
                    auto frame=frames[j].toObject();
                    if(frame["meridian_transition"].toBool()){
                        transitions.append(QJsonObject{{"original",frame.value("original").toInt(j+1)},{"output",j+1},
                            {"file",QFileInfo(frame.value("source").toString()).fileName()},
                            {"step_deg",frame.value("meridian_step_deg")},{"pairs",frame.value("meridian_pairs")},
                            {"same",frame.value("meridian_same")},{"opposite",frame.value("meridian_opposite")}});
                    }
                    frame.remove("source");frame.remove("file");
                    if(frame["flat_review"].toBool())review.append(frame.value("original").toInt(j+1));
                    frames[j]=frame;
                }
                record["linear"]=frames;
            }
            record["review"]=review;
            record["meridian_transitions"]=transitions;
            record["timings"]=stageTimings;
            QSaveFile journal(result.filePath(QFileInfo(path).completeBaseName()+".solar.json"));
            auto bytes=QJsonDocument(record).toJson(QJsonDocument::Compact);
            if(!journal.open(QIODevice::WriteOnly)||journal.write(bytes)!=bytes.size()||!journal.commit())
                cleanupNotice="成片已生成，但未能保存太阳流程记录。";
            else{
                if(solarReportSaved)solarReportSaved(checkpoint.source,journal.fileName(),int(review.size()));
                if(!review.isEmpty())cleanupNotice=QString("局部平场有 %1 帧建议复核，详见成片旁的 .solar.json。").arg(review.size());
            }
        }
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
    const auto cache=solarCheckpoint?solarCheckpoint->folder:QString();
    closeSolarCheckpoint(failure.isEmpty());
    if(!failure.isEmpty()){
        if(display)display->failStep();
        ++errors;progress(QString("%1 · 第 %2 步 %3 失败：%4").arg(QFileInfo(targets[targetIndex].path).fileName())
            .arg(stepIndex+1).arg(steps[stepIndex].process.tool->name,failure)+(cache.isEmpty()?QString():"\n中间缓存已保留在 "+QDir::toNativeSeparators(cache)));
    }
    if(++targetIndex==targets.size()){finish(false);return;}
    QTimer::singleShot(0,this,[this]{startTarget();});
}
void ContainerRun::finish(bool stopped){
    if(display)display->finish(!stopped&&!errors,stopped);
    closeSolarCheckpoint(false);
    pending.clear();products.clear();targets.clear();steps.clear();sourceRecipe.clear();finished(targetIndex-errors,errors,stopped);
}
void ContainerRun::cancel(){
    if(!busy())return;
    cancelled=true;
    if(cancelQueuedProcessing(process)){markDiscardedResult(jobDirectory);finish(true);return;}
    if(process.state()!=QProcess::NotRunning)process.kill();
}
