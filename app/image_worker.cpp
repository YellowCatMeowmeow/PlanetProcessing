#include "disk_context.h"
#include "psf_source.h"
#include "core.h"
#include "work_progress.h"
#include "sequence.h"
#include "observation.h"
#include "quality_ranking.h"
#include "frame_exclusions.h"
#include "image_statistics.h"
#include "framewise_operations.h"
#include "layer_compose.h"
#include <QImageWriter>
#include "solar_sequence_list.h"
#include "channel_names.h"
#include "preview_pixels.h"
#include "preview_service.h"
#include "segment_recording.h"
#include "solar_transit.h"
#include "observing_overlay.h"
#include "observing_body.h"
#include "frame_registration.h"
#include "background_model.h"
#include "banding.h"
#include "solar.hpp"
#include "compat_processing.h"
#include "native_filters.h"
#include "imppg_recipe.h"
#include "menu_processing.h"
#include "panel_filters.h"
#include "richardson_lucy.h"
#include "planet_disk.h"
#include "rust_post.h"
#ifdef PP_RUST_SHARPEN
#include "rust_sharpen.h"
#endif
#include "planetcapture/processing/calibration.hpp"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QDir>
#include <QDateTime>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QLockFile>
#include <QElapsedTimer>
#include <QProcess>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <iostream>
#include <map>

double number(const Params& p, const QString& name, double initial, double low, double high) {
    bool ok = false;
    const double v = p.value(name, QString::number(initial)).toDouble(&ok);
    if (!ok || !std::isfinite(v) || v < low || v > high)
        throw std::runtime_error(("Invalid parameter: " + name).toStdString());
    return v;
}

QJsonObject renderLunarMosaic(QString recipe,QString output);
static void report(QJsonObject result) {
    std::cout << QJsonDocument(result).toJson(QJsonDocument::Compact).constData() << '\n';
}

static sms::Image process(sms::Image image,const QString& op,const Params& p,sms::Observation& observation,
                          QJsonObject* measurement=nullptr,const ChannelFrames* frames=nullptr);
static QString toneRecord(solar::DiskTones tones){
    return QString::fromUtf8(QJsonDocument(QJsonArray{tones.low,tones.mid,tones.high}).toJson(QJsonDocument::Compact));
}
static solar::DiskTones readTones(const QString& text){
    const auto values=QJsonDocument::fromJson(text.toUtf8()).array();
    if(values.size()!=3)return {};
    return {values[0].toDouble(),values[1].toDouble(),values[2].toDouble()};
}
static solar::GradientLevels gradientLevels(const Params& p,const sms::Image* light=nullptr){
    solar::GradientLevels result{number(p,"map-black",0,0,255)/255.,number(p,"map-white",255,0,255)/255.,
            number(p,"map-gamma",1,.05,10),number(p,"map-out-black",0,0,255)/255.,
            number(p,"map-out-white",255,0,255)/255.};
    if(p.value("map-adapt")=="1"){
        result.target=readTones(p.value("map-reference"));
        if(!result.target.valid())throw std::runtime_error("请先选取完整日面设为配色基准");
        if(p.contains("disk-source"))result.source=readTones(p.value("disk-source"));
        else if(light)result.source=solar::diskTones(light->p,light->w,light->h);
    }
    return result;
}

static sms::Image processPixels(sms::Image image,const QString& op,const Params& p,sms::Observation& observation,
                                QJsonObject* measurement,const ChannelFrames* frames);
static sms::Observation frameObservation(const sms::SerReader& reader,uint32_t index){
    if(reader.info.hasTimestamps)return sms::referenceObservation({},reader.timestamp(index),"SER UTC");
    return sms::readObservation(reader.imagePath(index));
}
static QStringList selectedChannels(const Params& params){
    const auto channels=params.value("channel","亮度").split(',');
    QStringList unique;
    for(const auto& channel:channels){
        if(!QStringList{"红","绿","蓝","亮度"}.contains(channel)||unique.contains(channel))
            throw std::runtime_error("请选择至少一个有效且不重复的输出通道");
        unique<<channel;
    }
    return unique;
}
static sms::Image extractChannel(const sms::Image& image,const QString& channel){
    if(channel=="亮度")return sms::gray(image);
    const auto component=QStringList{"红","绿","蓝"}.indexOf(channel);
    if(component<0||image.c!=3)throw std::runtime_error("提取红、绿、蓝通道需要 RGB 图像");
    sms::Image plane(image.w,image.h);
    for(size_t i=0;i<plane.p.size();++i)plane.p[i]=image.p[3*i+component];
    return plane;
}
static QJsonObject splitChannelProducts(const QString& output,const QStringList& channels,
                                        const std::function<void(const QString&,const QString&)>& write){
    const QFileInfo destination(output);
    const auto stem=destination.completeBaseName();
    const auto folder=destination.dir().absoluteFilePath(stem+"-channels");
    if(QFileInfo::exists(folder))throw std::runtime_error("通道输出目录已存在");
    QTemporaryDir staging(destination.dir().filePath("channels-XXXXXX"));
    if(!staging.isValid())throw std::runtime_error("无法创建通道输出目录");
    QJsonArray outputs;
    for(const auto& channel:channels){
        const auto name=stem+"_"+channelLetter(channel)+"."+destination.suffix();
        write(channel,staging.filePath(name));
        outputs.append(QJsonObject{{"channel",channel},{"file",QDir(folder).filePath(name)}});
    }
    if(!QDir().rename(staging.path(),folder))throw std::runtime_error("无法发布通道输出");
    return {{"outputs",outputs}};
}
void writeRaster(const QString& output,const sms::Image& image,const sms::Observation& observation){
    const auto path=output.toStdWString();
    const auto ext=QFileInfo(output).suffix().toLower();
    if(ext=="fits"||ext=="fit"||ext=="fts")sms::writeFits(path,image,observation);
    else if(ext=="tif"||ext=="tiff")sms::writeTiff(path,image);
    else if(ext=="png")sms::writePng(path,image);
    else if(ext=="jpg"||ext=="jpeg"){
        auto bitmap=previewPixels(image,{image.w,image.h},{});
        QImageWriter writer(output,"jpeg");writer.setQuality(95);
        if(!writer.write(bitmap))throw std::runtime_error(writer.errorString().toStdString());
    }else throw std::runtime_error("请选择 FITS、TIFF、PNG 或 JPEG");
}
static void exportRanking(const QString& input,const QString& output,const Params& p){
    const auto ranking=readQualityRanking(p.value("ranking"));
    if(!ranking.error.isEmpty())throw std::runtime_error(ranking.error.toStdString());
    if(QFileInfo(ranking.source)!=QFileInfo(input))throw std::runtime_error("这份排名来自另一份素材，请选择原录像或序列");
    sms::SerReader reader(input.toStdWString());
    if(reader.info.w!=ranking.width||reader.info.h!=ranking.height||reader.info.frames!=uint32_t(ranking.sourceFrames)||
       (ranking.stamp&&reader.info.sourceStamp!=ranking.stamp))throw std::runtime_error("素材自分析后已发生变化，请重新分析");
    if(!ranking.stamp){
        const auto saved=QFileInfo(ranking.path).lastModified();
        if(QFileInfo(input).lastModified()>saved)throw std::runtime_error("素材比分析记录更新，请重新分析");
        for(uint32_t i=0;i<reader.info.frames;++i){
            const auto file=reader.imagePath(i);if(file.empty())break;
            if(QFileInfo(QString::fromStdWString(file.wstring())).lastModified()>saved)
                throw std::runtime_error("序列中的图像比分析记录更新，请重新分析");
        }
    }
    const auto excluded=p.contains("exclude-file")?pp::readExcludedFrames(p.value("exclude-file").toStdWString()):
        std::vector<uint32_t>{};
    if(!excluded.empty()&&excluded.back()>=uint32_t(ranking.sourceFrames))
        throw std::runtime_error("手工排除帧号超出原素材范围");
    const auto eligible=[&](const QualityPoint& point){
        return !std::binary_search(excluded.begin(),excluded.end(),uint32_t(point.frame));
    };
    const auto valid=excluded.empty()?ranking.ranked.size():
        std::count_if(ranking.ranked.cbegin(),ranking.ranked.cend(),eligible);
    if(!valid)throw std::runtime_error("排除后没有可用帧");
    const double exact=number(p,"top",0,0,1000000000);
    if(exact!=std::floor(exact)||exact>valid)throw std::runtime_error("指定帧数须为不超过有效帧数的整数");
    const auto fraction=number(p,"percent",30,.01,100);
    const int keep=exact?int(exact):std::max(1,int(std::lround(fraction*.01*valid)));
    std::vector<uint32_t> selected;selected.reserve(keep);
    for(const auto& point:ranking.ranked){
        if(eligible(point))selected.push_back(uint32_t(point.frame));
        if(selected.size()==size_t(keep))break;
    }
    std::sort(selected.begin(),selected.end());
    reader.exportSer(output.toStdWString(),selected,nullptr,false,[](size_t done,size_t total){
        pp::workProgress("写入择优帧 SER",done,total);
    });
    report({{"file",output},{"frames",keep},{"valid",int(valid)}});
}
static QSize previewSize(QSize input,const Params& p){
    return previewDimensions(input,p.value("native")=="1");
}
static QJsonObject renderPreview(const sms::Image& im, uint32_t frames, const QString& output, const Params& p,const sms::Observation& observation={},QSize original={}) {
    if(original.isEmpty())original={im.w,im.h};
    const QSize size=previewSize(original,p);
    const auto stf=p.value("stf_auto")=="1"?automaticPreviewStf(im):PreviewStf{
        number(p,"stf_shadows",0,0,1),number(p,"stf_midtones",.5,.001,.999),number(p,"stf_highlights",1,0,1)};
    const auto bitmap=previewPixels(im,size,stf);
    const bool bmp=QFileInfo(output).suffix().compare("bmp",Qt::CaseInsensitive)==0;
    QJsonObject metadata{{"width", original.width()}, {"height", original.height()}, {"channels", im.c}, {"frames", qint64(frames)},
        {"utc",QString::fromStdString(sms::utcString(observation.ticks))},{"time_basis",QString::fromStdString(observation.basis)},{"object",QString::fromStdString(observation.object)}};
    putPreviewStf(metadata,stf);
    if(p.value("stats")=="1"){
        auto coordinate=[&](const char* key){
            const double v=number(p,key,0,0,2000000000);
            if(v!=std::floor(v))throw std::runtime_error("统计区域必须使用整数像素坐标");
            return int(v);
        };
        metadata["statistics"]=imageStatistics(im,{coordinate("stats-x"),coordinate("stats-y"),coordinate("stats-width"),coordinate("stats-height")});
    }
    if (!bitmap.save(output, bmp?"BMP":"PNG")) throw std::runtime_error("Cannot write preview");
    return metadata;
}
static PreviewState runPreviewStep(PreviewState state,const PreviewStep& step,qsizetype index,const QString& source){
    checkPreviewCancellation();
    auto args=step.values;
    args["source-file"]=(index==0||step.id=="layer-recipe")?source:QString{};
    if(index==0&&state.geometry.isEmpty())state.geometry=diskContext(source,{state.image.w,state.image.h});
    if(step.id=="wavelet")args["limb-geometry"]=QString::fromUtf8(QJsonDocument(state.geometry).toJson(QJsonDocument::Compact));
    if(!state.drift.isEmpty())args["preview-drift"]=QString::fromUtf8(QJsonDocument(state.drift).toJson(QJsonDocument::Compact));
    try{
        if(index>0&&step.id=="disk-calibration"&&args.value("target")=="auto"&&
            observationBody(QString::fromStdString(state.observation.object)).isEmpty()){
            const auto body=observationBody(source);
            if(!body.isEmpty())args["target"]=body;
        }
        QJsonObject measurement;
        if(step.id=="preview-local-mask")state.image=localMask(state.image,args);
        else if(step.id=="preview-psf-kernel"){
            auto kernel=selectedPsf(args);
            pp::validatePsf(kernel);
            const double peak=*std::max_element(kernel.p.begin(),kernel.p.end());
            for(auto& value:kernel.p)value=float(std::log1p(999.*value/peak)/std::log(1000.));
            state.image=std::move(kernel);
        }else state.image=process(std::move(state.image),step.id,args,state.observation,&measurement);
        if(!state.geometry.isEmpty()){
            QVariantMap values;for(auto it=args.cbegin();it!=args.cend();++it)values[it.key()]=it.value();
            state.geometry=mapDiskContext(state.geometry,step.id,values,{state.image.w,state.image.h});
        }
        state.drift=step.id.startsWith("drift-")?measurement:QJsonObject{};
    }catch(const std::exception& e){
        checkPreviewCancellation();
        throw std::runtime_error(QString("第 %1 步（%2）失败：%3").arg(index+1).arg(step.name,QString::fromUtf8(e.what())).toStdString());
    }
    return state;
}

static sms::Image previewPipeline(sms::Image image,const QString& path,sms::Observation& observation,const QString& source){
    QFile recipe(path);
    if(!recipe.open(QIODevice::ReadOnly)||recipe.size()>16*1024*1024)throw std::runtime_error("无法读取流程文件");
    QJsonParseError error;const auto doc=QJsonDocument::fromJson(recipe.readAll(),&error);
    if(error.error!=QJsonParseError::NoError||!doc.isArray())throw std::runtime_error("请选择从程序容器导出的 JSON 流程文件");
    if(doc.array().isEmpty())throw std::runtime_error("程序容器中没有可预览的步骤");
    const auto steps=parsePreviewSteps(doc.array());
    PreviewState state{std::move(image),observation,{}};
    for(qsizetype i=0;i<qsizetype(steps.size());++i)state=runPreviewStep(std::move(state),steps[i],i,source);
    observation=std::move(state.observation);
    return std::move(state.image);
}
static void preview(const QString& source, const QString& output, const Params& p) {
    const bool filtered=p.contains("effect")||p.contains("pipeline");
    const bool solarOrder=p.value("solar-sequence")=="1";
    const bool native=filtered||p.value("native")=="1"||p.value("stats")=="1";
    const auto path=source.toStdWString();
    const QFileInfo file(source);
    const bool imageSequence=file.isDir()||file.suffix().compare("smslist",Qt::CaseInsensitive)==0;
    sms::Observation obs;
    sms::Image input;
    QSize original;
    auto framePath=source;
    uint32_t frames=1;
    int sourceChannels=0,sourceColor=-1,sourceBits=0;
    bool hasFrameUtc=false;
    const auto metadata=p.contains("source-stamp")?sms::SequenceMetadata::Full:sms::SequenceMetadata::Preview;
    auto validateStamp=[&](const sms::SerReader& reader){
        if(p.contains("source-stamp")&&p.value("source-stamp").toULongLong()!=reader.info.sourceStamp)
            throw std::runtime_error("原素材自生成记录后已发生变化，请重新分析");
    };
    if(imageSequence){
        if(metadata==sms::SequenceMetadata::Full)validateStamp(sms::SerReader(path,nullptr,metadata));
        const auto paths=solarOrder&&file.isDir()?solar::sequenceImagePaths(path):sms::imageSequencePaths(path);
        if(paths.empty()||paths.size()>UINT32_MAX)throw std::runtime_error("素材没有可预览帧");
        frames=uint32_t(paths.size());
        const auto index=uint32_t(number(p,"frame",0,0,frames-1));
        framePath=QString::fromStdWString(paths[index].wstring());
    }
    if(imageSequence||sms::isImagePath(path)){
        if(!imageSequence)number(p,"frame",0,0,0);
        const auto imagePath=framePath.toStdWString();
        sms::RasterSize size;
        input=sms::readImageSampled(imagePath,&obs,native?sms::RasterSize{}:sms::RasterSize{1400,1000},size);
        hasFrameUtc=imageSequence&&sms::validUtcTicks(obs.ticks);
        original={size.w,size.h};
        sourceChannels=input.c;
        if(filtered&&imageSequence&&!solarOrder&&input.c==1&&sms::isFitsPath(imagePath)){
            const int color=sms::inspectFits(imagePath).bayer;
            if(sms::isMosaicColor(color))input=sms::demosaic(input,color);
        }
    }else{
        sms::SerReader reader(path,nullptr,metadata);
        validateStamp(reader);
        sourceColor=reader.info.color;sourceBits=reader.info.bits;
        frames=reader.info.frames;sourceChannels=reader.info.channels();hasFrameUtc=reader.info.hasTimestamps;
        const auto index=uint32_t(number(p,"frame",0,0,frames-1));
        original={reader.info.w,reader.info.h};
        const auto target=previewSize(original,p);
        input=(!native&&reader.info.format=="SER"&&original!=target)?reader.sampledFrame(index,target.width(),target.height()):reader.frame(index);
        obs=frameObservation(reader,index);
    }
    if(filtered){
        const auto beforePath=p.value("before");
        auto beforeParams=p;
        beforeParams.remove("stats");
        sms::Image before;
        const auto beforeObs=obs;
        if(p.contains("before")){
            if(beforePath.isEmpty()||QFileInfo::exists(beforePath)||
               QFileInfo(beforePath).absoluteFilePath().compare(QFileInfo(output).absoluteFilePath(),Qt::CaseInsensitive)==0)
                throw std::runtime_error("请选择独立的原图预览文件");
            if(p.value("stf_auto")=="1")before=input;
            else renderPreview(input,frames,beforePath,beforeParams,obs);
        }
        auto params=p;
        if(imageSequence)params["source-file"]=framePath;
        if(p.value("effect")=="wavelet")params["limb-geometry"]=QString::fromUtf8(QJsonDocument(diskContext(params.value("source-file",framePath),{input.w,input.h})).toJson(QJsonDocument::Compact));
        input=p.contains("pipeline")?previewPipeline(std::move(input),p.value("pipeline"),obs,params.value("source-file",framePath)):
            process(std::move(input),p.value("effect"),params,obs);
        original={input.w,input.h};
        const auto result=renderPreview(input,frames,output,p,obs,original);
        if(!before.empty()){
            beforeParams.remove("stf_auto");
            for(const char* key:{"stf_shadows","stf_midtones","stf_highlights"})
                beforeParams[key]=QString::number(result[key].toDouble(),'g',12);
            renderPreview(before,frames,beforePath,beforeParams,beforeObs);
        }
        auto view=result;
        view["has_frame_utc"]=hasFrameUtc;view["source_channels"]=sourceChannels;view["source_bits"]=sourceBits;view["source_color"]=sourceColor;report(view);
        return;
    }
    auto view=renderPreview(input,frames,output,p,obs,original);
    view["has_frame_utc"]=hasFrameUtc;view["source_channels"]=sourceChannels;view["source_bits"]=sourceBits;view["source_color"]=sourceColor;report(view);
}

static sms::Image hotPixelMap(const sms::Image& image, double sigma) {
    if (image.c != 1) throw std::runtime_error("Use a single-channel master dark image");
    planetcapture::Frame frame;
    auto& d = frame.descriptor;
    d.width = image.w;
    d.height = image.h;
    d.strideBytes = 2 * d.width;
    d.pixelFormat = planetcapture::PixelFormat::Mono16;
    frame.data = std::make_shared<std::vector<std::byte>>(image.p.size()*2);
    for (size_t i = 0; i < image.p.size(); ++i) {
        const int adu = int(std::lround(65535 * std::clamp(image.p[i], 0.f, 1.f)));
        (*frame.data)[2*i] = std::byte(adu & 255);
        (*frame.data)[2*i+1] = std::byte(adu >> 8);
    }
    sms::Image mask(image.w, image.h);
    for (auto [x, y] : planetcapture::detectHotPixels(frame, sigma, image.p.size()))
        mask.at(x, y) = 1;
    return mask;
}

static void centerSequence(const QString& input,const QString& output,const Params& params) {
    sms::SerReader reader(input.toStdWString());
    const auto& meta=reader.info;
    int w=int(number(params,"width",0,0,meta.w)),h=int(number(params,"height",0,0,meta.h));
    if(!w)w=meta.w;
    if(!h)h=meta.h;
    const float fraction=float(number(params,"threshold",.25,.01,.95));
    if(!QDir().mkdir(output))throw std::runtime_error("Choose a new output folder");
    QDir dir(output);
    QSaveFile index(dir.filePath("frames.jsonl"));
    if(!index.open(QIODevice::WriteOnly))throw std::runtime_error("Cannot create frame index");
    sms::Image origin(2,2);origin.at(0,0)=1;
    int written=0;
    for(uint32_t i=0;i<meta.frames;++i){
        auto frame=reader.frame(i);
        const auto gray=sms::gray(frame);
        const auto [low,high]=std::minmax_element(gray.p.begin(),gray.p.end());
        QJsonObject row{{"source_frame",qint64(i)}};
        if(meta.hasTimestamps)row["utc_ticks"]=QString::number(reader.timestamp(i));
        if(*high>*low){
            const auto center=sms::centroidShift(origin,gray,fraction);
            const int left=int(std::lround(center.x-.5*(w-1))),top=int(std::lround(center.y-.5*(h-1)));
            sms::Image crop(w,h,frame.c);
            const int begin=qMax(0,-left),end=qMin(w,frame.w-left);
            for(int y=qMax(0,-top);y<qMin(h,frame.h-top);++y){
                if(end>begin)std::copy_n(&frame.at(begin+left,y+top),size_t(end-begin)*frame.c,&crop.at(begin,y));
            }
            auto name=QString("frame_%1.tif").arg(i,9,10,QChar('0'));
            sms::writeTiff(dir.filePath(name).toStdWString(),crop);
            row["file"]=name;row["left"]=left;row["top"]=top;++written;
        }else row["skipped"]="constant frame";
        auto line=QJsonDocument(row).toJson(QJsonDocument::Compact)+'\n';
        if(index.write(line)!=line.size())throw std::runtime_error("Cannot write frame index");
        if(pp::progressSample(i+1,meta.frames))pp::workProgress("居中与裁切",i+1,meta.frames);
    }
    if(!written)throw std::runtime_error("No frame contained measurable contrast");
    if(!index.commit())throw std::runtime_error("Cannot finish frame index");
    report({{"output",output},{"frames",written}});
}

static sms::Image luminanceFilter(sms::Image image, const QString& op, const Params& p) {
    const bool automatic=op=="autostf";
    const double mix=automatic?number(p,"blend",1,0,1):1;
    if(automatic && mix==0)return image;
#ifdef PP_RUST_SHARPEN
    if(automatic||op=="stretch"){
        PpStretch settings{};
        if(automatic){
            settings.mode=PP_STRETCH_AUTO;
            settings.blend=mix;
            settings.black_percent=number(p,"black-percent",.25,0,10);
            settings.white_percent=number(p,"white-percent",99.75,90,100);
        }else{
            settings.mode=PP_STRETCH_MIDTONES;
            settings.black=number(p,"black",0,0,1);
            settings.white=number(p,"white",1,0,1);
            settings.midtones=number(p,"mid",.35,.001,.999);
            if(settings.white<=settings.black)throw std::runtime_error("White point must exceed black point");
        }
        return pp::rust::stretch(std::move(image),settings);
    }
#endif
    solar::Image luminance;luminance.w=image.w;luminance.h=image.h;
    if(image.c==1)luminance.p=std::move(image.p);
    else luminance.p=sms::gray(image).p;
    solar::Image filtered;
    if(op=="rwv-wavelets"||(op=="wavelet-layers"&&p.value("wavelet-mode")=="rwv")){
        filtered=presetWavelets(luminance,p);
    }else if(op=="wavelet-layers"){
        std::array<double,6> gains{};
        for(int i=0;i<6;++i)gains[i]=number(p,QString("layer-%1").arg(i+1),i==0?50.:0.,-100,400);
        filtered=solar::waveletLayers(luminance,gains,number(p,"noise",0,0,100));
    } else if (op == "wavelet") {
        filtered = solar::waveletSharpen(luminance, number(p,"hfSize",1,.25,64), number(p,"hfGain",80,0,400),
            number(p,"lfSize",12,.25,64), number(p,"lfGain",0,0,400), number(p,"noise",0,0,100));
        if(p.value("edge-rind")!="1")
            protectDerotatedLimb(QJsonDocument::fromJson(p.value("limb-geometry").toUtf8()).object(),image.w,image.h,number(p,"limb-protection",8,0,64),luminance.p,filtered.p);
    } else if (op == "rl") {
        std::function<void(int,int)> progress;
        const bool reportIterations=p.value("report-iterations")=="1";
        if(reportIterations||previewCancelFlag)
            progress=[reportIterations](int done,int total){
                checkPreviewCancellation();
                if(reportIterations)pp::workProgress("Richardson–Lucy 反卷积迭代",done,total);
            };
        const auto psf=rlPsf(p);
        filtered = pp::richardsonLucy(luminance,number(p,"psf",2.5,.1,10),int(number(p,"iterations",8,1,60)),
            number(p,"blend",.65,0,1),progress,psf,p.value("dark-mask","启用")=="启用",p.value("deringing")=="启用");
    } else if (op == "wiener") {
        filtered = solar::wienerDeconvolve(luminance, number(p,"strength",1,0,6), number(p,"psf",1,.1,6));
    } else if(automatic) {
        solar::Settings s;
        const auto profile=solar::profile(luminance,number(p,"black-percent",.25,0,10),number(p,"white-percent",99.75,90,100));
        const double span=profile.high-profile.low;
        if(profile.high<=profile.low+1e-6){
            if(image.c==1)image.p=std::move(luminance.p);
            return image;
        }
        solar::autoSTF(luminance,profile,s);
        filtered=solar::Image(image.w,image.h);
        for(size_t i=0;i<luminance.p.size();++i){
            const double before=luminance.p[i],after=solar::stfTransfer((before-profile.low)/span,s);
            filtered.p[i]=float(before+mix*(after-before));
        }
    } else {
        solar::Settings s;
        s.stfShadows = number(p,"black",0,0,1);
        s.stfHighlights = number(p,"white",1,0,1);
        s.stfMidtones = number(p,"mid",.35,.001,.999);
        if (s.stfHighlights <= s.stfShadows) throw std::runtime_error("White point must exceed black point");
        filtered = luminance;
        for (auto& v : filtered.p) v = float(solar::stfTransfer(v, s));
    }
    sms::Image result = std::move(image);
    if (result.c == 1) result.p = std::move(filtered.p);
    else {
        for (size_t i = 0; i < luminance.p.size(); ++i) {
            const float before = luminance.p[i], after = filtered.p[i];
            if(before==after)continue;
            for (int c = 0; c < 3; ++c) {
                if (op == "rl") result.p[3*i+c] *= (before>1e-8f ? std::clamp(after/before,.2f,4.f) : 1.f);
                else result.p[3*i+c] = std::abs(before) > 1e-10f ? result.p[3*i+c] * (after / before) : after;
            }
        }
    }
    return result;
}

static sms::Image shiftRgb(sms::Image image,const Params& params){
    if(image.c!=3)throw std::runtime_error("通道微调需要 RGB 图像");
    const auto method=params.value("resampling","限幅双三次");
    if(method!="限幅双三次"&&method!="双线性")throw std::runtime_error("未知的插值方式");
#ifdef PP_RUST_SHARPEN
    PpChannelShift shifts[2]{};
#else
    const auto resampling=method=="双线性"?sms::Resampling::Linear:sms::Resampling::Cubic;
#endif
    for(int c:{0,2}){
        const QString color=c==0?"red":"blue";
        const auto dx=float(number(params,color+"-x",0,-64,64)),dy=float(number(params,color+"-y",0,-64,64));
        const auto scale=float(number(params,color+"-scale",1,.9,1.1));
#ifdef PP_RUST_SHARPEN
        shifts[c/2]={dx,dy,scale};
#else
        if(dx==0&&dy==0&&scale==1)continue;
        sms::Image plane(image.w,image.h);
        for(size_t i=0;i<plane.p.size();++i)plane.p[i]=image.p[i*3+c];
        // The registration engine describes inverse sampling offsets. The
        // controls describe movement of the feature on the displayed image.
        plane=sms::warpChannel(plane,{{-dx,-dy},scale},resampling);
        for(size_t i=0;i<plane.p.size();++i)image.p[i*3+c]=plane.p[i];
#endif
    }
#ifdef PP_RUST_SHARPEN
    const auto io=pp::rust::pixels(image);
    pp::rust::checked(pp_rgb_shift(&io,shifts,method!="双线性"),"RGB 通道微调失败");
#endif
    return image;
}
static sms::Image composeLrgb(sms::Image image,const Params& params,QJsonObject* alignment,const ChannelFrames* frames){
    if(image.c!=3)throw std::runtime_error("请选择 RGB 图像作为主输入");
    const auto path=params.value("luma");
    if(path.isEmpty())throw std::runtime_error("请选择已对齐的单色亮度图");
    auto luma=readChannelFrame(params,"luma",frames).image;
    if(luma.c!=1||luma.w!=image.w||luma.h!=image.h)throw std::runtime_error("亮度图须为与 RGB 图像尺寸相同的单色图像");
    const auto blend=number(params,"blend",1,0,1),gain=number(params,"luma-gain",1,.01,8);
    const auto model=params.value("color-model","保留通道比例");
    if(model!="保留通道比例"&&model!="保留通道差")throw std::runtime_error("未知的颜色保留方式");
    if(blend==0)return image;
    const auto registration=params.value("registration","已对齐");
    if(registration=="平移到 RGB"){
        luma=registerImage(std::move(luma),image,params,alignment);
        if(alignment)(*alignment)["luminance_image"]=path;
    }else if(registration!="已对齐")throw std::runtime_error("未知的亮度图配准方式");
    const bool ratio=model=="保留通道比例";
    for(size_t i=0;i<luma.p.size();++i){
        float* rgb=&image.p[3*i];
        const double y=.2126*rgb[0]+.7152*rgb[1]+.0722*rgb[2];
        const double target=std::lerp(y,luma.p[i]*gain,blend);
        for(int c=0;c<3;++c){
            rgb[c]=float(ratio?(std::abs(y)>1e-10?rgb[c]*(target/y):target):(rgb[c]+target-y));
            if(!std::isfinite(rgb[c]))throw std::runtime_error("合成像素超过浮点范围，请降低亮度倍率");
        }
    }
    return image;
}
static sms::Image colorCalibration(sms::Image image,const Params& p,QJsonObject* report){
    if(image.c!=3)throw std::runtime_error("白平衡与背景中和需要 RGB 图像");
    auto region=[&](const QString& kind){
        auto coordinate=[&](const QString& key,int maximum){
            const auto value=number(p,kind+"-"+key,0,0,maximum);
            if(value!=std::floor(value))throw std::runtime_error("采样坐标须为整数像素");
            return int(value);
        };
        const int x=coordinate("x",image.w-1),y=coordinate("y",image.h-1);
        const int w=coordinate("width",image.w-x),h=coordinate("height",image.h-y);
        if((w==0)!=(h==0))throw std::runtime_error("采样框宽高必须同时大于 0");
        return sms::Rect{x,y,w,h};
    };
    const auto white=region("white"),background=region("background");
    if(!white.w&&!background.w)throw std::runtime_error("请先选择白点或背景采样框");
#ifdef PP_RUST_SHARPEN
    const auto rectangle=[](sms::Rect r){return PpRect{uint32_t(r.x),uint32_t(r.y),uint32_t(r.w),uint32_t(r.h)};};
    const auto w=rectangle(white),b=rectangle(background);
    const auto io=pp::rust::pixels(image);
    PpColorReport color{};
    checkPreviewCancellation();
    pp::rust::checked(pp_color_calibrate(&io,&w,&b,&color),"白点采样在每个通道都应亮于背景，请重新选择");
    const auto& whiteMean=color.white;
    const auto& blackMean=color.background;
    const auto& gain=color.gain;
    const auto& offset=color.offset;
#else
    auto means=[&](sms::Rect area){
        std::array<double,3> values{};
        if(area.w==0)return values;
        const double count=double(area.w)*area.h;
        for(int y=area.y;y<area.y+area.h;++y){
            checkPreviewCancellation();
            for(int x=area.x;x<area.x+area.w;++x)
                for(int c=0;c<3;++c)values[c]+=image.at(x,y,c);
        }
        for(auto& value:values)value/=count;
        return values;
    };
    const auto whiteMean=means(white),blackMean=means(background);
    auto luminance=[](const auto& values){return .2126*values[0]+.7152*values[1]+.0722*values[2];};
    std::array<double,3> gain{1,1,1},offset{};
    const auto commonBackground=luminance(blackMean),whiteSignal=luminance(whiteMean)-commonBackground;
    for(int c=0;c<3;++c){
        if(white.w){
            const double signal=whiteMean[c]-blackMean[c];
            if(signal<=1e-8)throw std::runtime_error("白点采样在每个通道都应亮于背景，请重新选择");
            gain[c]=whiteSignal/signal;
        }
        offset[c]=commonBackground-gain[c]*blackMean[c];
    }
    #pragma omp parallel for if(image.p.size()>200000)
    for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x)
        for(int c=0;c<3;++c)image.at(x,y,c)=float(gain[c]*image.at(x,y,c)+offset[c]);
#endif
    if(report){
        auto box=[](sms::Rect area){return QJsonArray{area.x,area.y,area.w,area.h};};
        auto channels=[](const auto& values){return QJsonArray{values[0],values[1],values[2]};};
        *report={{"format","planetprocessing-color-calibration/1"},{"white_region",box(white)},
                  {"background_region",box(background)},{"white_rgb",channels(whiteMean)},
                  {"background_rgb",channels(blackMean)},{"gain_rgb",channels(gain)},{"offset_rgb",channels(offset)}};
    }
    return image;
}

static sms::Image process(sms::Image image,const QString& op,const Params& p,sms::Observation& observation,
                          QJsonObject* measurement,const ChannelFrames* frames) {
    if((op=="imppg-original"||op=="wj-macro")&&!p.value("post-steps").isEmpty()){
        const auto data=QJsonDocument::fromJson(p.value("post-steps").toUtf8());
        if(!data.isArray())throw std::runtime_error("无法读取脚本后处理列表");
        QJsonArray active;
        for(const auto& entry:data.array()){
            const auto item=entry.toObject();
            if(!supportsSolarDetailProcessing(item["id"].toString())||!item["values"].isObject()||
               item.contains("kind")||item["values"].toObject().contains("post-steps"))
                throw std::runtime_error("脚本后处理列表包含不支持的步骤");
            if(!item.contains("enabled")||item["enabled"].toBool())active.append(item);
        }
        const auto effects=parsePreviewSteps(active);
        auto result=processPixels(std::move(image),op,p,observation,measurement,frames);
        PreviewState state{std::move(result),observation,{}};
        for(qsizetype i=0;i<qsizetype(effects.size());++i)
            state=runPreviewStep(std::move(state),effects[i],i+1,p.value("source-file"));
        observation=std::move(state.observation);
        return std::move(state.image);
    }
    if(op=="layer-recipe"){
        LayerCache cache;
        cache.diagnostic["framePath"]=p.value("source-file");
        cache.diagnostic["originalFrame"]=p.value("original-frame",p.value("layer-frame")).toInt();
        cache.diagnostic["linearGuide"]=QJsonDocument::fromJson(p.value("layer-guide").toUtf8()).object();
        auto manifest=QJsonDocument::fromJson(p.value("manifest").toUtf8()).object();
        auto state=composeLayers(manifest,{std::move(image),observation,{}},runPreviewStep,cache,p.value("layer-frame").toInt());
        observation=state.observation;
        return std::move(state.image);
    }
#ifdef PP_RUST_SHARPEN
    if(usesRustSharpening(op)&&!(op=="rl"&&p.value("psf-source","gaussian")!="gaussian"))return rustSharpen(std::move(image),op,p,observation);
#endif
    static const QStringList protectable{"wavelet","wavelet-layers","rwv-wavelets","rl","wiener","unsharp",
        "imppg-rl","imppg-usm","imppg-fixed-usm"};
    const bool protect=p.value("edge-rind")=="1"&&protectable.contains(op);
    const bool scoped=(op=="wavelet-layers"||op=="menu-median")&&p.value("scope-width").toInt()>0&&p.value("scope-height").toInt()>0;
    if(protect||scoped){
        auto result=processPixels(image,op,p,observation,measurement,frames);
        if(protect)protectPlanetLimb(image,result,p,observation);
        if(scoped){
            Params maskOptions{{"feather",p.value("scope-feather","8")}};
            for(const auto* axis:{"x","y","width","height"})maskOptions[QString("crop-")+axis]=p.value(QString("scope-")+axis,"0");
            const auto mask=localMask(image,maskOptions);
            for(size_t i=0;i<mask.p.size();++i)for(int c=0;c<image.c;++c){
                auto& out=result.p[i*image.c+c];const auto original=image.p[i*image.c+c];
                if(mask.p[i]<=0)out=original;
                else if(mask.p[i]<1)out=original+mask.p[i]*(out-original);
            }
        }
        return result;
    }
    return processPixels(std::move(image),op,p,observation,measurement,frames);
}

static sms::Image processPixels(sms::Image image,const QString& op,const Params& p,sms::Observation& observation,
                                QJsonObject* measurement,const ChannelFrames* frames) {
    if(op.startsWith("pipp-"))return transformSequenceFrame(std::move(image),op,p);
    if(op=="solar-colorize"){
        const auto text=p.value("gradient-stops");
        const auto gradient=text.isEmpty()?solar::paletteGradient(solar::Palette::Halpha):solar::parseGradient(text.toStdString());
        const auto light=sms::gray(std::move(image));
        sms::Image output;
        output.w=light.w;output.h=light.h;output.c=3;
        output.p=solar::colorize(light.p,gradient,p.value("invert")=="启用"||p.value("invert")=="1",number(p,"saturation",1,0,3),gradientLevels(p,&light));
        return output;
    }
    if(op=="disk-calibration"){
        QJsonObject scratch;
        return observingOverlay(image,measurementGeometry(p.value("source-file"),p),observation,measurement?*measurement:scratch);
    }
    if(op=="wj-macro"){
        static thread_local int depth=0;
        if(depth>=8)throw std::runtime_error("流程嵌套超过 8 层，请检查是否循环引用");
        struct Nest {int& value;explicit Nest(int& v):value(v){++value;}~Nest(){--value;}} guard(depth);
        return previewPipeline(std::move(image),p.value("preset"),observation,p.value("source-file"));
    }
    if(op=="registax-original"){
        for(const auto& settings:registaxSettings(p.value("preset")))image=process(std::move(image),"rwv-wavelets",settings,observation);
        return image;
    }
    if(op=="imppg-original"||op=="imppg-channel-settings")return imppgRecipe(std::move(image),op,p);
    if(op=="curve")return nativeFilter(std::move(image),"imppg-points",p);
    if(op.startsWith("astro-")||op.startsWith("imppg-")||op=="registax-filter")return nativeFilter(std::move(image),op,p);
    if(op.startsWith("menu-")||op=="denoise"||op=="bilateral")return menuImage(std::move(image),op,p);
    if(op=="resize")return panelFilter(std::move(image),op,p);
    if(op=="stretch"){
        const auto mode=p.value("stretch-mode","midtones");
        if(mode=="auto")return luminanceFilter(std::move(image),"autostf",p);
        if(mode=="levels")return panelFilter(std::move(image),"panel-levels",p);
        if(mode=="gamma")return menuImage(std::move(image),"menu-gamma",p);
        if(mode=="normalize")return nativeFilter(std::move(image),"imppg-normal",p);
        if(mode!="midtones")throw std::runtime_error("未知直方图拉伸方式");
    }
    if(op.startsWith("drift-")){
        auto result=driftMeasurement(std::move(image),op,p,observation,measurement);
        if(op=="drift-chart"||op=="drift-track")observation={};return result;
    }
    if(op.startsWith("panel-")){
        if(op=="panel-psf"||op=="panel-spectrum")observation={};
        return panelFilter(std::move(image),op,p);
    }
    if(op=="wj-measurement-time"){importMeasurementTime(p.value("source-file"),p.value("measurement"),observation,measurement);return image;}
    if(op=="local-enhance")return localEnhancement(std::move(image),p);
    if(op=="rwv-wavelets")return luminanceFilter(std::move(image),op,p);
    if(op=="background-plane")return correctBackground(std::move(image),p,measurement);
    if(op=="crop"){
        auto coordinate=[&](const char* key,int maximum){
            const auto value=number(p,key,0,0,maximum);
            if(value!=std::floor(value))throw std::runtime_error("裁切坐标与尺寸必须是整数像素");return int(value);
        };
        const int x=coordinate("crop-x",image.w-1),y=coordinate("crop-y",image.h-1);
        const int width=coordinate("crop-width",image.w-x),height=coordinate("crop-height",image.h-y);
        if(!x&&!y&&(!width||width==image.w)&&(!height||height==image.h))return image;
        return sms::crop(image,{x,y,width?width:image.w-x,height?height:image.h-y});
    }
    if(op=="banding"){
        const auto direction=p.value("direction","横向条带"),basis=p.value("baseline","保留原背景");
        const bool rows=direction=="横向条带"||direction=="先横后纵",columns=direction=="纵向条带"||direction=="先横后纵";
        if((!rows&&!columns)||(basis!="保留原背景"&&basis!="固定背景"))throw std::runtime_error("条带校正的方向或背景基准无效");
        const float percentile=float(number(p,"percentile",6,0,100));
        const float target=basis=="固定背景"?float(number(p,"level",0,0,1)):-1.f;
        if(rows)sms::subtractBanding(image,true,percentile,columns?-1.f:target);
        if(columns)sms::subtractBanding(image,false,percentile,target);
        return image;
    }
    if(op=="difference"){
        const auto path=p.value("reference");
        if(!QFileInfo(path).isFile())throw std::runtime_error("请选择比较用的参考图像");
        auto residual=differenceImage(std::move(image),sms::readImage(path.toStdWString()),p.value("difference-mode","中灰表示零差"),number(p,"gain",1,.01,100),measurement);
        if(measurement)measurement->insert("reference",QFileInfo(path).absoluteFilePath());
        return residual;
    }
    if(op=="intensity-profile"){
        const double x1=number(p,"x1",0,0,image.w-1),y1=number(p,"y1",0,0,image.h-1);
        const double x2=number(p,"x2",1,0,image.w-1),y2=number(p,"y2",0,0,image.h-1),length=std::hypot(x2-x1,y2-y1);
        if(length==0)throw std::runtime_error("剖面起点和终点必须不同");
        int count=int(number(p,"samples",0,0,4096));
        if(!count)count=int(std::min(4096.,std::ceil(length)+1));
        if(count<2)throw std::runtime_error("剖面至少需要两个采样点");
        if(measurement){
            QJsonArray rows;
            for(int i=0;i<count;++i){
                const double t=double(i)/(count-1),x=x1+t*(x2-x1),y=y1+t*(y2-y1);
                QJsonObject row{{"distance",t*length},{"x",x},{"y",y}};
                if(image.c==1)row["mono"]=image.sample(float(x),float(y));
                else for(int c=0;c<3;++c)row[QStringList{"r","g","b"}[c]]=image.sample(float(x),float(y),c);
                rows.append(row);
            }
            *measurement={{"format","planetprocessing-profile-1"},{"length_px",length},{"planes",image.c},{"rows",rows}};
        }
        return image;
    }
    if(op=="diskgrid"||op=="diskmap"||op=="derotate"||op=="derotate-rgb"||op=="saturn-rings"||op=="satellite-offset"||op=="surface-distance"||op=="latitude-convert"||op=="longitude-rate")
        return planetImage(std::move(image),op,measurementGeometry(p.value("source-file"),p),observation,measurement);
    if(op=="auto-stretch")return luminanceFilter(std::move(image),"autostf",p);
    if (op == "wavelet" || op=="wavelet-layers" || op == "wiener" || op == "rl" || op == "stretch" || op=="autostf") return luminanceFilter(std::move(image), op, p);
    if(op=="rgb-shift")return shiftRgb(std::move(image),p);
    if(op=="color-calibrate")return colorCalibration(std::move(image),p,measurement);
    if(op=="lrgb")return composeLrgb(std::move(image),p,measurement,frames);
    if(op=="rgb-combine"){
        auto rgb=combineRgb(std::move(image),p,observation,measurement,frames);
        if(p.value("luma").isEmpty())return rgb;
        auto lumaParams=p;lumaParams["registration"]=p.value("luma-registration","已对齐");
        QJsonObject lumaAlignment;
        rgb=composeLrgb(std::move(rgb),lumaParams,measurement?&lumaAlignment:nullptr,frames);
        if(measurement)(*measurement)["luminance_alignment"]=lumaAlignment;
        return rgb;
    }
    if(op=="register"){
        const auto reference=sms::readImage(p.value("reference").toStdWString());
        auto aligned=registerImage(std::move(image),reference,p,measurement);
        if(measurement)(*measurement)["reference"]=p.value("reference");
        return aligned;
    }
    if(op=="extract-channel"){
        const auto channels=selectedChannels(p);
        if(channels.size()!=1)throw std::runtime_error("多通道提取需要分支输出");
        return extractChannel(image,channels.front());
    }
    if (op == "hotpixels") return hotPixelMap(image, number(p,"sigma",8,2,100));
    if (op == "debayer") {
        if (image.c != 1) throw std::runtime_error("Bayer input must have a single plane");
        static const QMap<QString,int> patterns{{"RGGB",8},{"GRBG",9},{"GBRG",10},{"BGGR",11}};
        const auto pattern = p.value("pattern","RGGB");
        if (!patterns.contains(pattern)) throw std::runtime_error("Unknown Bayer pattern");
        return sms::demosaic(image, patterns.value(pattern));
    }
    if (op == "rgbalign" || op == "chroma") {
        if (image.c != 3) throw std::runtime_error("This operation requires an RGB image");
        if(op=="rgbalign"){
            const auto mode=p.value("registration","仅平移");
            if(mode!="平移与微小倍率校正"&&mode!="仅平移")throw std::runtime_error("未知的通道配准方式");
            std::array<std::optional<sms::ChannelAlignment>,2> measured;
            sms::alignRGB(image,sms::Resampling::Cubic,true,mode=="平移与微小倍率校正",measurement?&measured:nullptr);
            if(measurement){
                auto channel=[](const auto& transform)->QJsonObject{
                    if(!transform)return {{"valid",false}};
                    return {{"valid",true},{"dx",-transform->shift.x},{"dy",-transform->shift.y},
                        {"sampling_scale",transform->scale},{"scale_delta_percent",100.*(transform->scale-1)},
                        {"confidence",transform->shift.confidence}};
                };
                *measurement={{"format","planetprocessing-rgb-alignment/1"},{"source",p.value("source-file")},
                              {"mode",mode},{"red",channel(measured[0])},{"blue",channel(measured[1])}};
            }
        }else{
            const auto sigma=float(number(p,"sigma",1,0,3));
#ifdef PP_RUST_SHARPEN
            PpSpatial spatial{};
            spatial.mode=PP_SPATIAL_CHROMA;spatial.sigma=sigma;
            return pp::rust::spatial(std::move(image),spatial);
#else
            sms::prefilterChroma(image,sigma);
#endif
        }
    } else if (op == "unsharp"){
        const auto mode=p.value("usm-mode","classic");
        if(mode=="fixed"||mode=="adaptive"){
            auto params=p;
            if(mode=="fixed")params["amount"]=p.value("fixed-gain","1.5");
            return nativeFilter(std::move(image),mode=="fixed"?"imppg-fixed-usm":"imppg-usm",params);
        }
        if(mode!="classic")throw std::runtime_error("未知反锐化增益方式");
        sms::sharpen(image,float(number(p,"amount",.5,0,5)));
    }
    else if (op != "convert") throw std::runtime_error("Unknown image operation");
    return image;
}

static QJsonObject applyFramesOutput(const sms::SerReader& reader,const QString& input,const QString& output,const QString& operation,Params params){
    ChannelFrames auxiliary;
    const auto sourceHints=pp::SolarSequenceHints::read(input.toStdWString());
    if(operation=="solar-colorize"&&params.value("map-adapt")=="1"){
        const auto ref=sourceHints.reference.value_or(0);
        if(ref>=reader.info.frames)throw std::runtime_error("配色参考帧超出范围");
        const auto image=reader.frame(uint32_t(ref));
        params["disk-source"]=toneRecord(solar::diskTones(image.p,image.w,image.h,image.c));
    }
    std::map<QString,std::unique_ptr<sms::SerReader>> recordings;
    QStringList keys;
    if(operation=="rgb-combine")keys<<"green"<<"blue";
    if(operation=="rgb-combine"||operation=="lrgb")keys<<"luma";
    for(const auto& key:keys){
        const auto path=params.value(key);
        if(path.isEmpty())continue;
        if(sms::isImagePath(path.toStdWString())&&!QFileInfo(path).isDir()){
            auxiliary.insert(key,readChannelFrame(params,key));
        }else{
            auto sequence=std::make_unique<sms::SerReader>(path.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
            if(sequence->info.frames!=reader.info.frames)
                throw std::runtime_error((QFileInfo(path).fileName()+" 与主录像的帧数不一致").toStdString());
            recordings.emplace(key,std::move(sequence));
        }
    }
    const auto phase=operation=="extract-channel"?
        (params.value("channel","亮度")+" · 提取通道并写入").toStdString():std::string("逐帧处理与写入");
    QJsonObject frameDisk;
    auto transform=[&](uint32_t index,sms::Observation& observation){
        try{
            const auto path=reader.imagePath(index);
            params["source-file"]=path.empty()?input:QString::fromStdWString(path.wstring());
            params["layer-frame"]=QString::number(index);
            if(sourceHints.originals.size()==reader.info.frames)params["original-frame"]=QString::number(sourceHints.originals[index]-1);
            const bool rawBayer=operation=="debayer";
            auto image=rawBayer?reader.frame(index,-1,true):reader.frame(index);
            frameDisk=path.empty()?QJsonObject{}:diskContext(params["source-file"],{image.w,image.h});
            if(operation=="wavelet")params["limb-geometry"]=QString::fromUtf8(QJsonDocument(frameDisk).toJson(QJsonDocument::Compact));
            if(operation=="layer-recipe"&&needsLayerGeometry(params.value("manifest"))){
                auto guide=diskGuide(image,int(index),int(reader.info.frames),[&](int i){return reader.frame(i);});
                params["layer-guide"]=QString::fromUtf8(QJsonDocument(guide).toJson(QJsonDocument::Compact));
            }
            for(const auto& [key,sequence]:recordings)auxiliary[key]={sequence->frame(index),frameObservation(*sequence,index)};
            auto result=process(std::move(image),operation,params,observation,nullptr,&auxiliary);
            if(result.empty())throw std::runtime_error("没有生成图像");
            return result;
        }catch(const std::exception& e){
            throw std::runtime_error("第 "+std::to_string(index+1)+" 帧："+e.what());
        }
    };
    const QFileInfo destination(output);
    if(destination.suffix().compare("ser",Qt::CaseInsensitive)==0){
        return writeProcessedSer(reader,output,[&](uint32_t index){
            auto observation=frameObservation(reader,index);
            return transform(index,observation);
        },phase);
    }
    if(destination.suffix().compare("smslist",Qt::CaseInsensitive)!=0)
        throw std::runtime_error("逐帧处理输出须为 SER 或 FITS 序列列表");
    QTemporaryDir frames(destination.dir().filePath("frames-XXXXXX"));
    if(!frames.isValid())throw std::runtime_error("无法创建 FITS 序列目录");
    QSaveFile manifest(output);
    if(!manifest.open(QIODevice::WriteOnly))throw std::runtime_error(manifest.errorString().toStdString());
    auto hints=pp::SolarSequenceHints::read(input.toStdWString());
    if(!supportsSolarDetailProcessing(operation)&&!QStringList{"imppg-points","stretch","solar-colorize"}.contains(operation))
        hints.validArea.reset();
    const auto header=QByteArray::fromStdString(hints.header());
    if(manifest.write(header)!=header.size())throw std::runtime_error(manifest.errorString().toStdString());
    QSize size;int channels=0;
    for(uint32_t index=0;index<reader.info.frames;++index){
        if(pp::progressSample(index,reader.info.frames))pp::workProgress(phase,index,reader.info.frames);
        const auto captured=frameObservation(reader,index);
        auto observation=captured;
        const auto image=transform(index,observation);
        if(!observation.ticks&&captured.ticks)observation=sms::referenceObservation(observation,captured.ticks,captured.basis);
        if(index==0){
            size={image.w,image.h};channels=image.c;
            const auto bytes=qint64(image.p.size())*4;
            const auto cards=qint64(observation.cards.size())*80+7*80;
            const auto frameBytes=((bytes+2879)/2880+(cards+2879)/2880)*2880;
            const auto available=QStorageInfo(destination.absolutePath()).bytesAvailable();
            if(available>=0&&reader.info.frames&&frameBytes>available/reader.info.frames){
                const auto message=QString("磁盘空间不足。FITS 序列约需 %1 GiB，当前可用 %2 GiB。请选择空间充足的结果目录。")
                    .arg(double(frameBytes)*reader.info.frames/1073741824.,0,'f',1).arg(double(available)/1073741824.,0,'f',1);
                throw std::runtime_error(message.toStdString());
            }
        }
        else if(size!=QSize(image.w,image.h)||channels!=image.c)throw std::runtime_error("序列各帧的尺寸或通道不一致");
        const auto frame=frames.filePath(QString("frame-%1.fits").arg(quint64(index)+1,10,10,QChar('0')));
        try{sms::writeFits(frame.toStdWString(),image,observation);}
        catch(const std::exception& e){throw std::runtime_error("写入第 "+std::to_string(index+1)+" 帧失败："+e.what());}
        if(!frameDisk.isEmpty()){
            QVariantMap values;for(auto it=params.cbegin();it!=params.cend();++it)values[it.key()]=it.value();
            saveDiskContext(frame,mapDiskContext(frameDisk,operation,values,size));
        }
        const auto line=destination.dir().relativeFilePath(frame).toUtf8()+'\n';
        if(manifest.write(line)!=line.size())throw std::runtime_error(manifest.errorString().toStdString());
    }
    if(!manifest.commit())throw std::runtime_error(manifest.errorString().toStdString());
    pp::workProgress(phase,reader.info.frames,reader.info.frames);
    frames.setAutoRemove(false);
    return {{"file",output},{"frames",qint64(reader.info.frames)},{"width",size.width()},{"height",size.height()},{"channels",channels}};
}
static QJsonObject applyFrames(const QString& input,const QString& output,Params params){
    const auto operation=params.take("frame-operation");
    if(!supportsFramewiseProcessing(operation))throw std::runtime_error("此处理程序不支持逐帧应用");
    const auto nativeInput=input.toStdWString();
    if(sms::isImagePath(nativeInput)&&!QFileInfo(input).isDir())throw std::runtime_error("请选择录像或图像序列");
    sms::SerReader reader(nativeInput,nullptr,sms::SequenceMetadata::Preview);
#ifdef PP_RUST_SHARPEN
    pp_set_sequence_length(reader.info.frames);
#endif
    if(operation=="extract-channel"){
        const auto channels=selectedChannels(params);
        if(channels.size()>1)return splitChannelProducts(output,channels,[&](const QString& channel,const QString& path){
            params["channel"]=channel;
            applyFramesOutput(reader,input,path,operation,params);
        });
    }
    return applyFramesOutput(reader,input,output,operation,params);
}

static QJsonObject streamSolarMovie(const QString& input,const QString& output,const QString& recipe){
    QFile file(recipe);
    if(!file.open(QIODevice::ReadOnly)||file.size()>16*1024*1024)throw std::runtime_error("无法读取太阳动画处理参数");
    const auto data=QJsonDocument::fromJson(file.readAll()).object();
    const auto format=data.value("format").toString();
    solar::ExportEffects effects;
    const auto primary=effects.outputs.selectFormats(format.toStdString());
    if(primary!=solar::ExportFormat::Mp4&&primary!=solar::ExportFormat::Gif)throw std::runtime_error("直通编码需要选择视频或动图");
    effects.outputs.gifWidth=data["gif-width"].toVariant().toInt();
    effects.outputs.gifFps=data["gif-fps"].toVariant().toDouble();
    effects.outputs.gifMB=data["gif-mb"].toVariant().toDouble();
    effects.outputs.gifAutoFps=data["gif-auto-fps"].toVariant().toString()=="1";
    auto before=parsePreviewSteps(data["before"].toArray()),after=parsePreviewSteps(data["after"].toArray());
    const auto north=data["north"].toObject();
    auto sequence=solar::loadSequence(input.toStdWString(),false);
#ifdef PP_RUST_SHARPEN
    pp_set_sequence_length(sequence.frames.size());
#endif
    if(!north.isEmpty()&&!north["manifest-reference"].toBool()){
        const int frame=north.value("reference").toInt(1);
        if(frame<=0||size_t(frame)>sequence.frames.size())throw std::runtime_error("参考帧号超出素材范围");
        sequence.reference=size_t(frame-1);
    }
    QJsonArray estimatedFrames;
    auto apply=[&](solar::Image image,size_t index,const std::vector<PreviewStep>& steps){
        if(steps.empty())return image;
        const auto& frame=sequence.frames[index];
        auto observation=sequence.recording?frameObservation(*sequence.recording,frame.recordingIndex):sms::readObservation(frame.path);
        sms::Image pixels;
        pixels.w=image.w;pixels.h=image.h;pixels.c=image.color()?3:1;
        pixels.p=image.color()?std::move(image.rgb):std::move(image.p);
        const auto source=QString::fromStdWString(frame.path.wstring());
        QString guide;
        if(std::any_of(steps.begin(),steps.end(),[](const PreviewStep& s){return s.id=="layer-recipe"&&needsLayerGeometry(s.values.value("manifest"));})){
            auto disk=diskGuide(pixels,int(index),int(sequence.frames.size()),[&](int n){
                auto frame=solar::readFrame(sequence,n);
                sms::Image mono;mono.w=frame.w;mono.h=frame.h;mono.c=1;mono.p=std::move(frame.p);return mono;
            });
            if(!disk.isEmpty()&&disk["source"]!="自动盘缘"){
                disk["frame"]=int(index)+1;disk["original_frame"]=qint64(frame.recordingIndex)+1;estimatedFrames.append(disk);
                pp::workProgress(QString("第 %1 帧使用%2").arg(index+1).arg(disk["source"].toString()).toStdString(),index,sequence.frames.size());
            }
            guide=QString::fromUtf8(QJsonDocument(disk).toJson(QJsonDocument::Compact));
        }
        for(const auto& step:steps){
            auto params=step.values;params["source-file"]=source;params["layer-frame"]=QString::number(index);
            if(step.id=="layer-recipe"){params["layer-guide"]=guide;params["original-frame"]=QString::number(frame.recordingIndex);}
            try{pixels=process(std::move(pixels),step.id,params,observation);}
            catch(const std::exception& e){throw std::runtime_error("第 "+std::to_string(index+1)+" 帧 · "+step.name.toStdString()+"："+e.what());}
        }
        if(pixels.empty())throw std::runtime_error("处理后的太阳动画帧为空");
        solar::Image result;
        result.w=pixels.w;result.h=pixels.h;
        if(pixels.c==1)result.p=std::move(pixels.p);
        else{result.rgb=std::move(pixels.p);result.p.resize(size_t(result.w)*result.h);result.updateLuminance();}
        return result;
    };
    solar::Settings settings;
    settings.mode=solar::AlignMode::None;settings.match=0;settings.passthrough=north.isEmpty();settings.linear=!settings.passthrough;
    settings.fps=data.contains("fps")?data["fps"].toVariant().toDouble():15;
    auto progress=[](size_t current,size_t total,const std::wstring& phase){
        if(total<=4||pp::progressSample(current,total))pp::workProgress(QString::fromStdWString(phase).toStdString(),current,total);
    };
    // Freeze the transfer before the first frame, including all detail steps.
    // Measuring each frame independently would make moving highlights pump the palette.
    for(auto it=before.begin();it!=before.end();++it){
        if(it->id!="solar-colorize"||it->values.value("map-adapt")!="1")continue;
        auto ref=apply(solar::readFrame(sequence,sequence.reference),sequence.reference,
                       std::vector<PreviewStep>(before.begin(),it));
        it->values["disk-source"]=toneRecord(solar::diskTones(ref.p,ref.w,ref.h));
    }
    // Only fuse a terminal palette. Geometry and later filters must still
    // see the full floating-point color image, in the original step order.
    if(settings.passthrough){
        auto& tail=after.empty()?before:after;
        if(!tail.empty()&&tail.back().id=="solar-colorize"){
            const auto& p=tail.back().values;
            const auto text=p.value("gradient-stops");
            const auto stops=text.isEmpty()?solar::paletteGradient(solar::Palette::Halpha):solar::parseGradient(text.toStdString());
            effects.outputGradient=solar::gradientCodes(stops,p.value("invert")=="启用"||p.value("invert")=="1",number(p,"saturation",1,0,3),gradientLevels(p));
            tail.pop_back();
        }
    }
    if(!before.empty())effects.beforeGeometry=[&](solar::Image image,size_t index){return apply(std::move(image),index,before);};
    if(!after.empty())effects.afterGeometry=[&](solar::Image image,size_t index){return apply(std::move(image),index,after);};
    solar::Image reference;
    if(!north.isEmpty()){
        reference=apply(solar::readFrame(sequence,sequence.reference),sequence.reference,before);
        effects.reference=&reference;
        const auto mode=north["north-mode"].toString();
        settings.solarMirror=north["mirror"].toString()=="1";
        settings.autoCrop=north["auto-crop"].toString()=="1";
        settings.northUp=settings.solarMirror||mode=="manual"||mode=="gong";
        if(mode=="gong"){
            auto calibrated=solar::OrientationResult{};
            try{calibrated=solar::calibrateNorth(settings,reference,north["gong-utc"].toString().toStdString(),L"data/gong",progress);}
            catch(const std::exception& e){throw std::runtime_error(std::string("无法取得 GONG 定标。请检查拍摄 UTC 和网络，或改用手动北向角。详情：")+e.what());}
            if(!calibrated.accepted)throw std::runtime_error("参考帧和 GONG 图像未能可靠匹配。请换一张参考帧，或改用手动北向角。");
        }else{
            settings.northAngle=mode=="manual"?north["north-angle"].toVariant().toDouble():0;
            settings.northCalibrated=settings.northUp;
        }
        if(settings.northCalibrated)settings.northReference=QString::fromStdWString(sequence.frames[sequence.reference].path.wstring()).toStdString();
        // Detail and color operations retain frame dimensions. The geometry pass
        // can measure the input canvas without repeating those operations on disk.
        solar::analyze(sequence,settings,progress);
        sequence.profile=solar::profile(reference,settings.black,settings.white);
    }
    const auto path=solar::exportSequence(sequence,settings,output.toStdWString(),primary,
        data["width"].toVariant().toInt(),settings.fps,progress,nullptr,effects);
    const auto product=path/(primary==solar::ExportFormat::Gif?L"animation.gif":L"timelapse.mp4");
    if(!estimatedFrames.isEmpty()){
        QFile record(QString::fromStdWString((path/L"estimated-disks.json").wstring()));
        if(record.open(QIODevice::WriteOnly))record.write(QJsonDocument(estimatedFrames).toJson());
    }
    return {{"output",QString::fromStdWString(path.wstring())},{"file",QString::fromStdWString(product.wstring())},{"estimated_disks",estimatedFrames}};
}

#ifdef PP_RUST_SHARPEN
// The adapters and shader pipelines in a calibration worker are already
// initialized. Time fresh short-lived workers as well, including teardown.
static double launchTime(int kind){
    std::array<double,3> times{};
    for(auto& result:times){
        QProcess probe;
        QElapsedTimer timer;timer.start();
        probe.start(QCoreApplication::applicationFilePath(),{"--compute-launch-probe",QString::number(kind)});
        if(!probe.waitForStarted(5000)||!probe.waitForFinished(15000)){
            probe.kill();probe.waitForFinished(1000);return 0;
        }
        if(probe.exitStatus()!=QProcess::NormalExit||probe.exitCode()!=0)return 0;
        result=timer.nsecsElapsed()/1.e6;
    }
    std::sort(times.begin(),times.end());
    return times[1];
}
#endif

int main(int argc, char** argv) {
    const bool previewRequest=argc>1&&QByteArrayView(argv[1])=="preview";
    const bool server=argc>1&&QByteArrayView(argv[1])=="--serve";
    const auto chart=[](QByteArrayView id){return id=="drift-chart"||id=="drift-track"||id=="disk-calibration"||id=="wj-macro";};
    bool needsFonts=server||(argc>1&&chart(argv[1]));
    for(int i=4;i+1<argc;i+=2)if((previewRequest&&QByteArrayView(argv[i])=="pipeline")||
        ((QByteArrayView(argv[i])=="effect"||QByteArrayView(argv[i])=="frame-operation")&&chart(argv[i+1])))needsFonts=true;
    std::unique_ptr<QCoreApplication> app;
    if(needsFonts){qputenv("QT_QPA_PLATFORM","offscreen");app=std::make_unique<QGuiApplication>(argc,argv);}
    else app=std::make_unique<QCoreApplication>(argc,argv);
    try {
        const auto args = app->arguments();
#ifdef PP_RUST_SHARPEN
        if(args.value(1)=="--compute-launch-probe"){
            bool ok=false;auto kind=args.value(2).toUInt(&ok);
            return ok&&kind<=5&&pp_compute_launch_probe(kind)==PP_OK?0:1;
        }
        if(args.value(1)=="--calibrate-compute"){
            const auto base=qEnvironmentVariable("PP_COMPUTE_CACHE",
                QDir(qEnvironmentVariable("LOCALAPPDATA")).filePath("PlanetProcessing/compute"));
            if(base.isEmpty()||!QDir().mkpath(base))return 1;
            QLockFile calibration(QDir(base).filePath("performance.lock"));
            calibration.setStaleLockTime(0);
            if(!calibration.tryLock())return 2;
            const bool update=args.contains("--force")||!pp_compute_profile_current();
            PpLaunchTimes launch{};
            if(update){
                const auto baseTime=launchTime(0);
                for(int i=0;i<5;++i){
                    const auto ms=launchTime(i+1);
                    if(ms>0)launch.ms[i]=std::max(.001,ms-baseTime);
                    std::cout<<"progress\t"<<i+1<<"\t15"<<std::endl;
                }
            }
            return pp_calibrate_compute(update,launch)==PP_OK?0:1;
        }
#endif
        if(server){
            if(args.size()!=2)throw std::runtime_error("Use: pp_image --serve");
            servePreviews(runPreviewStep);
            return 0;
        }
        if(args.value(1)=="inspect"){report(inspectImage(args));return 0;}
        if (args.size() < 4 || args.size()%2 != 0) throw std::runtime_error("Use: pp_image operation input output [key value ...]");
        const auto op = args[1], input = args[2], output = args[3];
        if (QFileInfo::exists(output)) throw std::runtime_error("Output already exists");
        if(op=="lunar-mosaic"){report(renderLunarMosaic(input,output));return 0;}
        Params params;
        for (int i = 4; i < args.size(); i += 2) params.insert(args[i],args[i+1]);
        params["source-file"]=input;
        if((op=="imppg-original"||op=="wj-macro")&&params.contains("post-steps-file")){
            QFile effects(params.take("post-steps-file"));
            if(!effects.open(QIODevice::ReadOnly)||effects.size()<=0||effects.size()>16*1024*1024)
                throw std::runtime_error("无法读取脚本后处理参数文件");
            params["post-steps"]=QString::fromUtf8(effects.readAll());
        }
        if((op=="layer-recipe"||(op=="apply-frames"&&params.value("frame-operation")=="layer-recipe"))&&params.contains("manifest-file")){
            QFile manifest(params.take("manifest-file"));
            if(!manifest.open(QIODevice::ReadOnly)||manifest.size()>16*1024*1024)throw std::runtime_error("无法读取图层配方");
            params["manifest"]=QString::fromUtf8(manifest.readAll());
        }
        if (op == "preview") { preview(input,output,params); return 0; }
        pp::workProgress("Preparing source");
        if(op=="compose-layers"){composeFile(input,output,runPreviewStep);report({{"output",output}});return 0;}
        if(op=="apply-frames"||op=="solar-stream-movie"){
#ifdef PP_RUST_SHARPEN
            beginSharpenTimings();
#endif
            auto result=op=="apply-frames"?applyFrames(input,output,params):
                         streamSolarMovie(input,output,params.value("recipe"));
#ifdef PP_RUST_SHARPEN
            const auto timings=takeSharpenTimings();
            if(!timings.isEmpty())result["sharpening"]=timings;
#endif
            report(result);return 0;
        }
        if (op == "center") { centerSequence(input,output,params); return 0; }
        if(op=="planet-screen"){report(screenPlanetFrames(input,output,params));return 0;}
        if(op.startsWith("pipp-")){report(processSequence(input,output,params,op));return 0;}
        if(op=="limb-stabilize"){report(stabilizeLimb(input,output,params));return 0;}
        if(op=="imppg-limb"||op=="imppg-phase"){report(alignImages(input,output,params,op=="imppg-limb"));return 0;}
        if (op == "ranked-export") {exportRanking(input,output,params);return 0;}
        if(op=="segment-plan"||op=="segment-export"){report(segmentRecording(op,input,output,params));return 0;}
        if(op=="solar-transit-search"){report(searchSolarTransits(input,output,params));return 0;}
        if(op=="solar-transit-clip"){report(exportSolarTransit(input,output,params));return 0;}
        if(op=="disk-atlas"){report(planetAtlas(input,output,params));return 0;}
        if(op=="derotate-windows"){report(derotateWindows(input,output,params));return 0;}
        if(op=="derotation-calibrate"){report(calibrateDerotation(input,output,params));return 0;}
        if(op=="derotate-combine"){report(derotateCombine(input,output,params));return 0;}
        QJsonObject measurement;
        sms::Observation observation;
        sms::Image result;
        QJsonObject disk;
        if(op=="extract-frame"){
            sms::SerReader reader(input.toStdWString());
            const double value=number(params,"number",1,1,reader.info.frames);
            if(value!=std::floor(value))throw std::runtime_error("请输入整数帧号");
            const uint32_t index=uint32_t(value)-1;
            result=reader.frame(index);
            observation=frameObservation(reader,index);
        }else if(op=="derotate-stack"){
            result=derotateStack(input,measurementGeometry(input,params),measurement);
            observation=sms::referenceObservation({},measurement["reference_utc_ticks"].toString().toULongLong(),"stack reference");
        }else{
            auto image=sms::readImage(input.toStdWString(),&observation);
            disk=diskContext(input,{image.w,image.h});
            if(op=="wavelet")params["limb-geometry"]=QString::fromUtf8(QJsonDocument(disk).toJson(QJsonDocument::Compact));
            if(op=="extract-channel"){
                const auto channels=selectedChannels(params);
                if(channels.size()>1){
                    report(splitChannelProducts(output,channels,[&](const QString& channel,const QString& path){
                        writeRaster(path,extractChannel(image,channel),observation);
                    }));
                    return 0;
                }
            }
            pp::workProgress("处理图像");
            params["report-iterations"]="1";
            result=process(std::move(image),op,params,observation,&measurement);
        }
        pp::workProgress("写入图像和处理记录");
        writeRaster(output,result,observation);
        if(!disk.isEmpty()){
            QVariantMap values;for(auto it=params.cbegin();it!=params.cend();++it)values[it.key()]=it.value();
            saveDiskContext(output,mapDiskContext(disk,op,values,{result.w,result.h}));
        }
        QString recordName="geometry";
        if(op.startsWith("drift-"))recordName="drift";
        if(op=="satellite-offset")recordName="astrometry";
        if(op=="surface-distance"||op=="latitude-convert"||op=="longitude-rate")recordName="coordinates";
        if(op=="wj-measurement-time")recordName="measurement";
        if(op=="intensity-profile")recordName="profile";
        if(op=="register"||op=="rgb-combine"||op=="lrgb"||op=="rgbalign")recordName="alignment";
        if(op=="color-calibrate")recordName="color-calibration";
        if(op=="background-plane")recordName="background";
        if(op=="difference")recordName="difference";
        if(!measurement.isEmpty()){
            const QString path=output+"."+recordName+".json";QSaveFile file(path);
            const auto bytes=QJsonDocument(measurement).toJson();
            if(QFileInfo::exists(path)||!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit()){
                QFile::remove(output);throw std::runtime_error("无法保存测量记录");
            }
        }
        report({{"file",output},{"width",result.w},{"height",result.h},{"channels",result.c},{recordName,measurement}});
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
