#include "preview_service.h"
#include "preview_pixels.h"
#include "sequence.h"
#include "image_statistics.h"
#include "solar.hpp"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QSet>
#include <QStringList>
#include <QVariant>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <iostream>
#include <limits>
#include <list>
#include <mutex>
#include <thread>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

std::vector<PreviewStep> parsePreviewSteps(const QJsonArray& array) {
    std::vector<PreviewStep> steps;
    steps.reserve(array.size());
    for(const auto& item:array){
        const auto object=item.toObject();
        const auto id=object["id"].toString(),name=object["name"].toString(id);
        if(id.isEmpty())throw std::runtime_error("A preview step must specify an id");
        const auto values=object["values"].toObject();
        PreviewStep step{id,name,{}};
        for(auto it=values.begin();it!=values.end();++it)step.values[it.key()]=it.value().toVariant().toString();
        steps.push_back(std::move(step));
    }
    return steps;
}

PreviewStf automaticPreviewStf(const sms::Image& image){
    const auto size=sms::RasterSize{image.w,image.h}.fit({640,640});
    solar::Image sample(size.w,size.h);
    for(int y=0;y<size.h;++y){
        checkPreviewCancellation();
        const int sy=int((2LL*y+1)*image.h/(2LL*size.h));
        for(int x=0;x<size.w;++x){
            const int sx=int((2LL*x+1)*image.w/(2LL*size.w));
            const auto* pixel=image.p.data()+(size_t(sy)*image.w+sx)*image.c;
            sample.at(x,y)=image.c==1?pixel[0]:.2126f*pixel[0]+.7152f*pixel[1]+.0722f*pixel[2];
        }
    }
    auto profile=solar::profile(sample,.25,99.75);
    const auto low=std::clamp(profile.low,0.,1.),high=std::clamp(profile.high,0.,1.);
    // A flat field still needs a usable display range.
    profile.low=high-low>.001?low:0;
    profile.high=high-low>.001?high:1;
    solar::Settings transfer;
    transfer.stfMidtones=.5;
    solar::autoSTF(sample,profile,transfer);
    const int shadows=std::clamp(int(std::lround(1000*std::lerp(profile.low,profile.high,transfer.stfShadows))),0,999);
    const int highlights=std::clamp(int(std::lround(1000*std::lerp(profile.low,profile.high,transfer.stfHighlights))),shadows+1,1000);
    const int midtones=std::clamp(int(std::lround(1000*transfer.stfMidtones)),1,999);
    return {shadows*.001,midtones*.001,highlights*.001};
}

void putPreviewStf(QJsonObject& object,const PreviewStf& stf){
    object["stf_shadows"]=stf.shadows;object["stf_midtones"]=stf.midtones;object["stf_highlights"]=stf.highlights;
}

namespace {
constexpr qsizetype maxRequestBytes=16*1024*1024;
constexpr size_t mib=1024*1024;

QByteArray json(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray hash(const QByteArray& previous,const QByteArray& payload) {
    QCryptographicHash digest(QCryptographicHash::Sha256);
    digest.addData(previous);
    digest.addData(payload);
    return digest.result();
}

qint64 integer(const QJsonValue& value,const char* name,qint64 minimum,qint64 maximum) {
    const auto parsed=value.toInteger(-1);
    if(parsed<minimum||parsed>maximum)throw std::runtime_error(std::string("Invalid integer: ")+name);
    return parsed;
}

QString pathField(const QJsonObject& request) {
    const auto path=request["path"].toString();
    if(path.isEmpty()||path.contains(QChar::Null))throw std::runtime_error("A source path is required");
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QJsonArray fileStamp(const QString& path) {
    const QFileInfo file(path);
    std::error_code error;
    const auto mtime=sms::fs::last_write_time(path.toStdWString(),error);
    return {file.absoluteFilePath(),file.exists(),file.size(),
            error?QString():QString::number(qlonglong(mtime.time_since_epoch().count()))};
}

QJsonArray coordinates(const sms::Rect& rect) {
    return {rect.x,rect.y,rect.w,rect.h};
}

sms::Rect readRegion(const QJsonValue& value) {
    const auto items=value.toArray();
    if(items.size()!=4)throw std::runtime_error("ROI must be [x, y, width, height]");
    constexpr int largest=std::numeric_limits<int>::max();
    return {int(integer(items[0],"roi x",0,largest)),int(integer(items[1],"roi y",0,largest)),
            int(integer(items[2],"roi width",1,largest)),int(integer(items[3],"roi height",1,largest))};
}

sms::Rect paddedRegion(const sms::Rect& rect,const sms::Image& image,int padding) {
    const qint64 right=qint64(rect.x)+rect.w,bottom=qint64(rect.y)+rect.h;
    if(right>image.w||bottom>image.h)throw std::runtime_error("ROI outside image");
    const int x=std::max(0,rect.x-padding),y=std::max(0,rect.y-padding);
    return {x,y,int(std::min<qint64>(image.w,right+padding))-x,
                int(std::min<qint64>(image.h,bottom+padding))-y};
}

bool containsFullImage(const sms::Rect& area,const sms::Image& image) {
    return area.x==0&&area.y==0&&area.w==image.w&&area.h==image.h;
}

struct SourceReference {
    QString path,imagePath;
    uint32_t frame;
    QByteArray key,recordingKey;
    std::shared_ptr<sms::SerReader> reader;
    bool rawImageSequence=false;
};

struct SourceFrame {
    PreviewState state;
    qint64 frames=1;
    int sourceChannels=0;
    int sourceColor=-1;
    int sourceBits=0;
    bool hasFrameUtc=false;
};

SourceFrame decode(SourceReference& source) {
    SourceFrame result;
    if(!source.reader&&!source.imagePath.isEmpty()){
        result.state.image=sms::readImage(source.imagePath.toStdWString(),&result.state.observation);
    }else{
        auto& reader=*source.reader;
        result.frames=reader.info.frames;
        result.sourceChannels=reader.info.channels();
        result.sourceColor=reader.info.color;
        result.sourceBits=reader.info.bits;
        result.hasFrameUtc=reader.info.hasTimestamps;
        if(!source.imagePath.isEmpty()){
            auto& image=result.state.image;
            if(source.rawImageSequence){
                image=sms::readImage(source.imagePath.toStdWString(),&result.state.observation);
                if(image.w!=reader.info.w||image.h!=reader.info.h||image.c!=reader.info.channels())
                    throw std::runtime_error("序列中此帧的尺寸或通道数与首帧不一致");
            }else{
                image=reader.frame(source.frame);
                result.state.observation=sms::readObservation(source.imagePath.toStdWString());
            }
        }else{
            result.state.image=reader.frame(source.frame);
            if(result.hasFrameUtc)
                result.state.observation=sms::referenceObservation({},reader.timestamp(source.frame),"SER UTC");
        }
    }
    if(!result.sourceChannels)result.sourceChannels=result.state.image.c;
    checkPreviewCancellation();
    return result;
}

template<typename Value>
class ImageCache {
    struct Entry {
        QByteArray key;
        std::shared_ptr<const Value> value;
        size_t bytes;
    };
    std::list<Entry> entries;
    size_t bytes=0;
    const size_t maxCount,maxBytes;
public:
    ImageCache(size_t count,size_t capacity):maxCount(count),maxBytes(capacity){}

    std::shared_ptr<const Value> find(const QByteArray& key) {
        const auto it=std::find_if(entries.begin(),entries.end(),[&](const auto& entry){return entry.key==key;});
        if(it==entries.end())return {};
        entries.splice(entries.begin(),entries,it);
        return entries.front().value;
    }

    void insert(const QByteArray& key,const std::shared_ptr<const Value>& value,const sms::Image& image) {
        const size_t size=image.p.capacity()*sizeof(float);
        if(size>maxBytes)return;
        while(entries.size()>=maxCount||bytes>maxBytes-size){
            bytes-=entries.back().bytes;
            entries.pop_back();
        }
        entries.push_front({key,value,size});
        bytes+=size;
    }
};

QString limbReport(const QString& source) {
    const QFileInfo image(source);
    if(source.isEmpty()||!image.fileName().startsWith("frame-")||!sms::isFitsPath(source.toStdWString()))return {};
    return image.dir().filePath("derotation.json");
}

bool canCropBefore(const PreviewStep& step,const QString& source) {
    static const QSet<QString> local{"convert","unsharp","rl","wiener","wavelet","wavelet-layers","rwv-wavelets"};
    return step.values.value("edge-rind")!="1"&&local.contains(step.id)&&(step.id!="wavelet"||limbReport(source).isEmpty());
}

QByteArray stepKey(const QByteArray& previous,const PreviewStep& step,const QString& source) {
    if(previous.isEmpty())return {};
    // These steps can depend on files named inside reports, scripts or
    // recipes. Do not reuse their output (or any downstream snapshot).
    if(step.id=="wj-macro"||step.id=="registax-original"||step.id.startsWith("drift-")||
       step.id=="wj-measurement-time"||
       (step.id=="imppg-original"&&step.values.value("preset").endsWith(".lua",Qt::CaseInsensitive)))return {};
    static const QSet<QString> fileArguments{"preset","rwv","rsf","reference","red","green","blue","luma",
        "r","g","b","operand-file","psf-file","solar-regions","plane2","plane3","plane4",
        "plane5","plane6","plane7","plane8","plane9"};
    QJsonObject values;
    QJsonArray files;
    for(auto it=step.values.begin();it!=step.values.end();++it){
        values.insert(it.key(),it.value());
        if(it.value().isEmpty()||!fileArguments.contains(it.key()))continue;
        const auto path=it.value();
        files.append(fileStamp(path));
        if(path.endsWith(".ims",Qt::CaseInsensitive))files.append(fileStamp(path+".xml"));
    }
    if(step.id=="wavelet"){
        const auto report=limbReport(source);
        if(!report.isEmpty())files.append(fileStamp(report));
    }
    return hash(previous,json({{"step",step.id},{"values",values},{"files",files}}));
}

PreviewStf displayTransfer(const QJsonObject& request) {
    auto read=[&](const char* key,double fallback){
        if(!request.contains(key))return fallback;
        return request[key].toDouble(std::numeric_limits<double>::quiet_NaN());
    };
    const PreviewStf stf{read("stf_shadows",0),read("stf_midtones",.5),read("stf_highlights",1)};
    if(!stf.valid())throw std::runtime_error("Invalid display STF");
    return stf;
}

QJsonObject readout(const sms::Image& image,const QJsonObject& request) {
    const int x=int(integer(request["x"],"x",0,image.w-1));
    const int y=int(integer(request["y"],"y",0,image.h-1));
    const int radius=request.contains("radius")?
        int(integer(request["radius"],"radius",0,std::numeric_limits<int>::max())):0;
    const int left=std::max(0,x-radius),top=std::max(0,y-radius);
    const int right=int(std::min<qint64>(image.w-1,qint64(x)+radius));
    const int bottom=int(std::min<qint64>(image.h-1,qint64(y)+radius));
    const qint64 count=qint64(right-left+1)*(bottom-top+1);
    std::array<double,3> sums{};
    for(int row=top;row<=bottom;++row){
        checkPreviewCancellation();
        for(int col=left;col<=right;++col)
            for(int channel=0;channel<image.c;++channel)sums[channel]+=image.at(col,row,channel);
    }
    const double r=sums[0]/count,g=image.c==1?r:sums[1]/count,b=image.c==1?r:sums[2]/count;
    const double l=image.c==1?r:.2126*r+.7152*g+.0722*b;
    const auto adu=[](double value){return int(std::lround(std::clamp(value,0.,1.)*65535));};
    return {{"x",x},{"y",y},{"radius",radius},{"samples",count},{"channels",image.c},
            {"region",coordinates({left,top,right-left+1,bottom-top+1})},
            {"linear",QJsonObject{{"r",r},{"g",g},{"b",b},{"l",l}}},
            {"adu16",QJsonObject{{"r",adu(r)},{"g",adu(g)},{"b",adu(b)},{"l",adu(l)}}}};
}

class PreviewSession {
    using State=std::shared_ptr<const PreviewState>;
    struct ReaderEntry {
        QByteArray key;
        QString firstImage;
        QJsonArray firstStamp;
        std::shared_ptr<sms::SerReader> reader;
    };
    ImageCache<SourceFrame> sources{3,1024*mib};
    ImageCache<PreviewState> stages{12,512*mib};
    std::list<ReaderEntry> readers;
    PreviewStepRunner applyStep;

    ReaderEntry readerFor(const SourceReference& source,bool imageSequence){
        const auto it=std::find_if(readers.begin(),readers.end(),[&](const auto& entry){return entry.key==source.recordingKey;});
        if(it!=readers.end()){
            if(!imageSequence||it->firstStamp==fileStamp(it->firstImage)){
                readers.splice(readers.begin(),readers,it);
                return readers.front();
            }
            readers.erase(it);
        }
        auto reader=std::make_shared<sms::SerReader>(source.path.toStdWString(),previewCancelFlag,sms::SequenceMetadata::Preview);
        const auto first=imageSequence?QString::fromStdWString(reader->imagePath(0).wstring()):QString();
        ReaderEntry entry{source.recordingKey,first,first.isEmpty()?QJsonArray{}:fileStamp(first),std::move(reader)};
        // Native readers keep Windows handles on the input. Retain only image indexes
        // and readers for FFmpeg's private decoded files across requests.
        if(!imageSequence&&entry.reader->info.format!="FFmpeg video")return entry;
        if(readers.size()==2)readers.pop_back();
        readers.push_front(entry);
        return entry;
    }

    SourceReference sourceReference(const QJsonObject& request){
        const auto path=pathField(request);
        const QFileInfo file(path);
        if(!file.exists())throw std::runtime_error("Cannot find preview source");
        const auto frame=request.contains("frame")?uint32_t(integer(request["frame"],"frame",0,UINT32_MAX)):0;
        SourceReference result{path,{},frame,{},{},nullptr};
        const auto rootStamp=fileStamp(path);
        QJsonArray stamp{rootStamp,qint64(frame)};
        if(file.isFile()&&sms::isImagePath(path.toStdWString())){
            if(frame!=0)throw std::runtime_error("Still images only have frame 0");
            result.imagePath=path;
        }else{
            result.recordingKey=hash({},QJsonDocument(rootStamp).toJson(QJsonDocument::Compact));
            if(file.isDir()||file.suffix().compare("smslist",Qt::CaseInsensitive)==0){
                const auto entry=readerFor(result,true);
                result.reader=entry.reader;
                result.rawImageSequence=request["raw_sequence"].toBool()&&sms::isMosaicColor(result.reader->info.color);
                result.imagePath=QString::fromStdWString(result.reader->imagePath(frame).wstring());
                stamp.append(entry.firstStamp);
                if(result.imagePath!=entry.firstImage)stamp.append(fileStamp(result.imagePath));
                if(result.rawImageSequence)stamp.append(true);
            }
        }
        result.key=hash({},QJsonDocument(stamp).toJson(QJsonDocument::Compact));
        return result;
    }

    std::shared_ptr<const SourceFrame> load(SourceReference& source,bool& hit) {
        auto value=sources.find(source.key);
        hit=bool(value);
        if(!value){
            if(!source.reader&&!source.recordingKey.isEmpty())source.reader=readerFor(source,false).reader;
            value=std::make_shared<SourceFrame>(decode(source));
            source.reader.reset();
            sources.insert(source.key,value,value->state.image);
        }
        return value;
    }

    State run(State state,const std::vector<PreviewStep>& steps,qsizetype begin,qsizetype end,
              const QString& source,QByteArray& prefix,qsizetype& reused) {
        std::vector<QByteArray> keys;
        keys.reserve(end-begin);
        for(qsizetype i=begin;i<end;++i){
            prefix=stepKey(prefix,steps[i],i==0?source:QString());
            keys.push_back(prefix);
        }
        qsizetype start=begin;
        for(qsizetype i=end;i>begin;--i){
            if(keys[i-begin-1].isEmpty())continue;
            if(auto cached=stages.find(keys[i-begin-1])){
                state=std::move(cached);
                reused+=i-begin;
                start=i;
                break;
            }
        }
        for(qsizetype i=start;i<end;++i){
            checkPreviewCancellation();
            state=std::make_shared<PreviewState>(applyStep(*state,steps[i],i,source));
            checkPreviewCancellation();
            const auto& key=keys[i-begin];
            if(!key.isEmpty())stages.insert(key,state,state->image);
        }
        return state;
    }
public:
    explicit PreviewSession(PreviewStepRunner runner):applyStep(runner){}

    QJsonObject inspect(const QJsonObject& request) {
        auto source=sourceReference(request);
        const auto kind=request["kind"].toString();
        if(kind=="fits-header"){
            if(!sms::isFitsPath(source.imagePath.toStdWString()))throw std::runtime_error("The selected frame is not a FITS image");
            QJsonArray cards;
            for(const auto& card:sms::readFitsHeaderCards(source.imagePath.toStdWString())){
                checkPreviewCancellation();
                cards.append(QString::fromLatin1(card.data(),card.size()));
            }
            return {{"path",source.imagePath},{"frame",qint64(source.frame)},{"cards",cards}};
        }
        if(kind!="pixel")throw std::runtime_error("Inspect kind must be pixel or fits-header");
        bool hit=false;
        const auto input=load(source,hit);
        auto result=readout(input->state.image,request);
        result.insert("frame",qint64(source.frame));
        result.insert("source_cache_hit",hit);
        return result;
    }

    QJsonObject preview(const QJsonObject& request) {
        const auto stepArray=request["steps"];
        if(!stepArray.isUndefined()&&!stepArray.isArray())throw std::runtime_error("Steps must be an array");
        if(stepArray.toArray().size()>256)throw std::runtime_error("Preview supports up to 256 steps");
        const auto steps=parsePreviewSteps(stepArray.toArray());
        const bool regionRequested=request.contains("roi");
        const auto roi=regionRequested?readRegion(request["roi"]):sms::Rect{};
        const int padding=request.contains("padding")?
            int(integer(request["padding"],"padding",0,std::numeric_limits<int>::max())):64;
        const auto autoStf=request["stf_auto"];
        if(!autoStf.isUndefined()&&!autoStf.isBool())throw std::runtime_error("stf_auto must be a boolean");
        const auto native=request["native"];
        if(!native.isUndefined()&&!native.isBool())throw std::runtime_error("Native must be a boolean");
        auto source=sourceReference(request);
        bool hit=false;
        const auto input=load(source,hit);
        State state(input,&input->state);
        const auto context=source.imagePath.isEmpty()?source.path:source.imagePath;
        QByteArray prefix=source.key;
        qsizetype reused=0,fullSteps=qsizetype(steps.size());
        if(regionRequested){
            while(fullSteps>0&&canCropBefore(steps[fullSteps-1],fullSteps==1?context:QString()))--fullSteps;
        }
        state=run(std::move(state),steps,0,fullSteps,context,prefix,reused);
        const QSize fullSize(state->image.w,state->image.h);
        sms::Rect work{0,0,fullSize.width(),fullSize.height()};
        if(regionRequested){
            work=paddedRegion(roi,state->image,padding);
            if(fullSteps<qsizetype(steps.size())&&!containsFullImage(work,state->image)){
                if(!prefix.isEmpty())prefix=hash(prefix,json({{"work",coordinates(work)}}));
                // A cached suffix can be reused without copying the original tile.
                const auto tile=stages.find(prefix);
                if(tile)state=tile;
                else{
                    state=std::make_shared<PreviewState>(PreviewState{sms::crop(state->image,work),state->observation,state->drift});
                    if(!prefix.isEmpty())stages.insert(prefix,state,state->image);
                }
            }else work={0,0,fullSize.width(),fullSize.height()};
            state=run(std::move(state),steps,fullSteps,qsizetype(steps.size()),context,prefix,reused);
        }
        checkPreviewCancellation();
        sms::Image cropped;
        if(regionRequested){
            const sms::Rect local{roi.x-work.x,roi.y-work.y,roi.w,roi.h};
            if(!containsFullImage(local,state->image))cropped=sms::crop(state->image,local);
        }
        const auto& image=cropped.empty()?state->image:cropped;
        const auto stf=autoStf.toBool()?automaticPreviewStf(image):displayTransfer(request);
        const auto size=previewDimensions({image.w,image.h},native.toBool());
        const auto bitmap=previewPixels(image,size,stf,previewCancelFlag);
        QByteArray bmp;
        QBuffer output(&bmp);
        if(!output.open(QIODevice::WriteOnly)||!bitmap.save(&output,"BMP"))throw std::runtime_error("Cannot encode preview");
        const auto& obs=state->observation;
        QJsonObject result{{"width",image.w},{"height",image.h},{"channels",image.c},{"frames",input->frames},
            {"source_channels",input->sourceChannels},{"source_color",input->sourceColor},{"source_bits",input->sourceBits},
            {"has_frame_utc",input->hasFrameUtc},
            {"frame",qint64(source.frame)},{"preview_width",size.width()},{"preview_height",size.height()},
            {"full_width",fullSize.width()},{"full_height",fullSize.height()},
            {"source_cache_hit",hit},{"reused_steps",reused},{"format","bmp"},
            {"utc",QString::fromStdString(sms::utcString(obs.ticks))},{"time_basis",QString::fromStdString(obs.basis)},
            {"object",QString::fromStdString(obs.object)},{"image_base64",QString::fromLatin1(bmp.toBase64())}};
        if(regionRequested)result["roi"]=coordinates(roi);
        putPreviewStf(result,stf);
        if(request["statistics"].toBool())
            result["statistics"]=imageStatistics(image,request.contains("stats_roi")?readRegion(request["stats_roi"]):sms::Rect{});
        return result;
    }
};

QByteArray requestKey(const QJsonValue& id) {
    if(!id.isString()&&!(id.isDouble()&&id==QJsonValue(id.toInteger())))return {};
    if(id.isString()&&(id.toString().isEmpty()||id.toString().size()>256))return {};
    return QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact);
}

// Keep stdout exclusively for the wire protocol, even when a legacy
// operation uses it for diagnostics (for example a Lua script's print).
std::unique_ptr<FILE,decltype(&std::fclose)> protocolOutput() {
    std::cout.flush();
    std::fflush(stdout);
#ifdef _WIN32
    const int pipe=_dup(_fileno(stdout));
    if(pipe<0)throw std::runtime_error("Cannot open preview response pipe");
    auto* stream=_fdopen(pipe,"wb");
    if(!stream){
        _close(pipe);
        throw std::runtime_error("Cannot open preview response pipe");
    }
    std::unique_ptr<FILE,decltype(&std::fclose)> result(stream,std::fclose);
    if(_dup2(_fileno(stderr),_fileno(stdout))!=0||_setmode(_fileno(stdin),_O_BINARY)<0)
        throw std::runtime_error("Cannot configure preview pipes");
#else
    const int pipe=fcntl(STDOUT_FILENO,F_DUPFD_CLOEXEC,3);
    if(pipe<0)throw std::runtime_error("Cannot open preview response pipe");
    auto* stream=fdopen(pipe,"wb");
    if(!stream){
        close(pipe);
        throw std::runtime_error("Cannot open preview response pipe");
    }
    std::unique_ptr<FILE,decltype(&std::fclose)> result(stream,std::fclose);
    if(dup2(STDERR_FILENO,STDOUT_FILENO)<0)
        throw std::runtime_error("Cannot configure preview pipes");
#endif
    return result;
}

class PreviewChannel {
    struct Request {
        QJsonObject object;
        QByteArray key;
        std::atomic<bool> cancelled=false;
    };
    std::unique_ptr<FILE,decltype(&std::fclose)> output=protocolOutput();
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<std::shared_ptr<Request>> queue;
    QHash<QByteArray,std::shared_ptr<Request>> active;
    bool eof=false;

    // Every response, including a cancel acknowledgement, is serialized.
    void send(const QJsonObject& response) {
        const auto bytes=json(response);
        std::fwrite(bytes.constData(),1,bytes.size(),output.get());
        std::fputc('\n',output.get());
        std::fflush(output.get());
    }

    void accept(QByteArrayView line) {
        QJsonParseError error;
        const auto message=QJsonDocument::fromJson(line.toByteArray(),&error);
        const auto object=message.object();
        const auto id=object.value("id");
        const auto key=requestKey(id);
        std::lock_guard lock(mutex);
        if(error.error!=QJsonParseError::NoError||!message.isObject()||key.isEmpty()){
            send({{"id",QJsonValue::Null},{"ok",false},{"error","Expected a JSON object with a string or integer id"}});
            return;
        }
        if(active.contains(key)){
            send({{"id",id},{"ok",false},{"error","Request id is already active"}});
            return;
        }
        if(object["op"]=="cancel"){
            const auto targetKey=requestKey(object.value("target"));
            if(targetKey.isEmpty()){
                send({{"id",id},{"ok",false},{"error","Expected a cancel target id"}});
                return;
            }
            const auto target=active.value(targetKey);
            if(target)target->cancelled.store(true,std::memory_order_relaxed);
            send({{"id",id},{"ok",true},{"cancelled",bool(target)}});
            return;
        }
        if(queue.size()>=16){
            send({{"id",id},{"ok",false},{"error","Preview request queue is full"}});
            return;
        }
        auto request=std::make_shared<Request>();
        request->object=object;
        request->key=key;
        active.insert(key,request);
        queue.push_back(request);
        ready.notify_one();
    }

    void read() {
        std::vector<char> buffer(maxRequestBytes+2);
        for(;;){
            if(std::cin.getline(buffer.data(),buffer.size())){
                accept({buffer.data(),std::cin.gcount()-(std::cin.eof()?0:1)});
            }else if(!std::cin.eof()&&!std::cin.bad()){
                std::cin.clear();
                std::cin.ignore(std::numeric_limits<std::streamsize>::max(),'\n');
                std::lock_guard lock(mutex);
                send({{"id",QJsonValue::Null},{"ok",false},{"error","Preview request exceeds 16 MiB"}});
            }else break;
        }
        {
            std::lock_guard lock(mutex);
            eof=true;
        }
        ready.notify_one();
    }

public:
    void run(PreviewSession& session) {
        std::jthread reader([this]{read();});
        for(;;){
            std::shared_ptr<Request> request;
            {
                std::unique_lock lock(mutex);
                ready.wait(lock,[this]{return eof||!queue.empty();});
                if(queue.empty())return;
                request=std::move(queue.front());
                queue.pop_front();
            }
            previewCancelFlag=&request->cancelled;
            QJsonObject response;
            try{
                checkPreviewCancellation();
                const auto op=request->object.value("op");
                if(op=="preview")response=session.preview(request->object);
                else if(op=="inspect")response=session.inspect(request->object);
                else throw std::runtime_error("Unknown preview service operation");
                response["ok"]=true;
            }catch(const std::exception& error){
                response={{"ok",false},{"error",QString::fromUtf8(error.what())}};
            }
            previewCancelFlag=nullptr;
            std::lock_guard lock(mutex);
            if(request->cancelled.load(std::memory_order_relaxed))
                response={{"ok",false},{"cancelled",true}};
            response["id"]=request->object.value("id");
            send(response);
            active.remove(request->key);
        }
    }
};
}

void servePreviews(PreviewStepRunner runner) {
    PreviewSession session(runner);
    PreviewChannel().run(session);
}

QJsonObject inspectImage(const QStringList& arguments) {
    if(arguments.size()<4||arguments.size()%2!=0)
        throw std::runtime_error("Use: pp_image inspect input pixel|fits-header [key value ...]");
    const auto kind=arguments[3];
    QJsonObject request{{"path",arguments[2]},{"kind",kind}};
    for(qsizetype i=4;i<arguments.size();i+=2){
        const auto key=arguments[i];
        if(key!="frame"&&(kind!="pixel"||(key!="x"&&key!="y"&&key!="radius")))
            throw std::runtime_error(("Unknown inspect parameter: "+key).toStdString());
        bool ok=false;
        const auto value=arguments[i+1].toLongLong(&ok);
        if(!ok)throw std::runtime_error(("Invalid integer: "+key).toStdString());
        request[key]=value;
    }
    return PreviewSession(nullptr).inspect(request);
}
