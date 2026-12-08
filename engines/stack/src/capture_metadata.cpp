#include "capture_metadata.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringDecoder>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace sms {
namespace {
std::wstring trim(std::wstring text){
    const auto first=text.find_first_not_of(L" \t\r\n");
    if(first==text.npos)return {};
    return text.substr(first,text.find_last_not_of(L" \t\r\n")-first+1);
}
std::wstring decode(std::string bytes){
    if(bytes.starts_with("\xef\xbb\xbf"))bytes.erase(0,3);
    if(bytes.starts_with("\xff\xfe")&&bytes.size()%2==0){
        QStringDecoder decoder(QStringDecoder::Utf16LE, QStringDecoder::Flag::Stateless);
        const QString text=decoder(QByteArrayView(bytes.data()+2,qsizetype(bytes.size()-2)));
        return text.toStdWString();
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QByteArrayView input(bytes.data(),qsizetype(bytes.size()));
    const QString text=decoder(input);
    return (decoder.hasError()?QString::fromLocal8Bit(input):text).toStdWString();
}
std::optional<double> leadingNumber(const std::wstring& text){
    wchar_t* end=nullptr;
    double value=std::wcstod(text.c_str(),&end);
    if(end==text.c_str()||!std::isfinite(value))return {};
    return value;
}
int dimension(double value){return value>=1&&value<=100000&&std::floor(value)==value?int(value):0;}
uint32_t frameCount(double value){return value>=1&&value<=UINT32_MAX&&std::floor(value)==value?uint32_t(value):0;}

bool readJson(const std::wstring& text,CaptureMetadata& data){
    const auto document=QJsonDocument::fromJson(QString::fromStdWString(text).toUtf8());
    if(!document.isObject())return false;
    const auto object=document.object();
    auto string=[&](const char* key){return object.value(QLatin1String(key)).toString().toStdWString();};
    auto number=[&](const char* key)->std::optional<double>{
        const auto value=object.value(QLatin1String(key));
        if(value.isDouble()&&std::isfinite(value.toDouble()))return value.toDouble();
        return {};
    };
    data.target=string("target");data.camera=string("camera");data.filter=string("filter");
    data.start=string("startedUtc");data.end=string("endedUtc");
    data.fps=number("requestedFps");data.gain=number("gain");
    data.scale=number("scientificImageScaleArcsecondsPerPixel");
    if(auto exposure=number("exposureMicroseconds"))data.exposureMs=*exposure/1000;
    data.width=dimension(number("width").value_or(0));
    data.height=dimension(number("height").value_or(0));
    data.frames=frameCount(number("recordedFrames").value_or(0));
    return true;
}
void readText(const std::wstring& text,CaptureMetadata& data){
    std::wistringstream input(text);
    std::wstring line,date,time;
    while(std::getline(input,line)){
        auto split=line.find(L'=');
        if(split==line.npos)continue;
        auto key=trim(line.substr(0,split)),value=trim(line.substr(split+1));
        for(auto& ch:key)ch=wchar_t(std::towlower(ch));
        if(key==L"target"||key==L"object"||key==L"planet")data.target=value;
        else if(key==L"camera"||key==L"camera name")data.camera=value;
        else if(key==L"filter")data.filter=value;
        else if(key==L"capture start time"||key==L"capture start")data.start=value;
        else if(key==L"capture end time"||key==L"capture end")data.end=value;
        else if(key==L"date")date=value;
        else if(key==L"start(ut)"||key==L"start(utc)")time=value+L" UTC";
        else if(key==L"start"&&time.empty())time=value;
        else if(key==L"fps (avg.)"||key==L"actual fps"||key==L"average frame rate"||key==L"fps")data.fps=leadingNumber(value);
        else if(key==L"gain")data.gain=leadingNumber(value);
        else if(key==L"frames captured"||key==L"total frames"||key==L"frames")
            data.frames=frameCount(leadingNumber(value).value_or(0));
        else if(key==L"output width"||key==L"width")data.width=dimension(leadingNumber(value).value_or(0));
        else if(key==L"output height"||key==L"height")data.height=dimension(leadingNumber(value).value_or(0));
        else if(key==L"roi"||key==L"resolution"){
            auto separator=value.find_first_of(L"xX×");
            if(separator!=value.npos){
                data.width=dimension(leadingNumber(value.substr(0,separator)).value_or(0));
                data.height=dimension(leadingNumber(value.substr(separator+1)).value_or(0));
            }
        }else if(key==L"shutter"||key==L"exposure"){
            if(auto exposure=leadingNumber(value)){
                if(value.ends_with(L"ms"))data.exposureMs=*exposure;
                else if(value.ends_with(L"us")||value.ends_with(L"µs")||value.ends_with(L"μs"))data.exposureMs=*exposure/1000;
                else if(value.ends_with(L"s"))data.exposureMs=*exposure*1000;
            }
        }
    }
    if(data.start.empty()&&!time.empty())data.start=date.empty()?time:date+L" "+time;
}
bool available(const CaptureMetadata& data){
    return !data.target.empty()||!data.camera.empty()||!data.filter.empty()||!data.start.empty()||
        !data.end.empty()||data.fps||data.exposureMs||data.gain||data.scale||data.width||data.height||data.frames;
}
}
CaptureMetadata readCaptureMetadata(const fs::path& recording){
    auto stem=recording;stem.replace_extension();
    for(const auto& path:{fs::path(recording.wstring()+L".json"),fs::path(stem.wstring()+L".json"),
        fs::path(recording.wstring()+L".CameraSettings.txt"),fs::path(stem.wstring()+L".CameraSettings.txt"),
        fs::path(recording.wstring()+L".txt"),fs::path(stem.wstring()+L".txt")}){
        std::error_code error;
        auto bytes=fs::file_size(path,error);
        if(error||!bytes||bytes>1024*1024)continue;
        std::ifstream file(path,std::ios::binary);
        std::string buffer(size_t(bytes),'\0');
        if(!file.read(buffer.data(),buffer.size()))continue;
        auto text=decode(std::move(buffer));
        CaptureMetadata data;
        if(path.extension()==L".json"){
            if(!readJson(text,data))continue;
        }else readText(text,data);
        if(available(data)){data.sidecar=path;return data;}
    }
    return {};
}
std::string captureMetadataJson(const CaptureMetadata& data){
    if(data.sidecar.empty())return "null";
    std::ostringstream json;
    json.imbue(std::locale::classic());
    json<<std::setprecision(12)<<"{";
    auto string=[&](const char* key,const std::wstring& value){json<<'"'<<key<<"\":\""<<jsonEscape(utf8(value))<<"\",";};
    auto number=[&](const char* key,std::optional<double> value){
        json<<'"'<<key<<"\":";
        if(value)json<<*value;else json<<"null";
        json<<',';
    };
    string("sidecar",data.sidecar.wstring());string("target",data.target);string("camera",data.camera);
    string("filter",data.filter);string("start",data.start);string("end",data.end);
    number("fps",data.fps);number("exposure_ms",data.exposureMs);number("gain",data.gain);number("scale_arcsec_per_pixel",data.scale);
    json<<"\"logged_width\":"<<data.width<<",\"logged_height\":"<<data.height<<",\"logged_frames\":"<<data.frames<<'}';
    return json.str();
}
}
