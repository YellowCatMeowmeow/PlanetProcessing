#include "solar.hpp"
#include "native_paths.h"
#include <QSaveFile>
#include <QUrl>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#endif
#include <chrono>
#include <fstream>
#include <iomanip>
#include <numbers>
#include <regex>
#include <sstream>

namespace solar {
double signedDegrees(double value){value=std::fmod(value,360.);if(value>180)value-=360;if(value<=-180)value+=360;return value;}
double midtonesTransfer(double m,double x){
    x=std::clamp(x,0.,1.);m=std::clamp(m,.0001,.9999);
    if(x<=0||x>=1)return x;return std::clamp((m-1)*x/((2*m-1)*x-m),0.,1.);
}
double stfTransfer(double value,const Settings& s){
    return midtonesTransfer(s.stfMidtones,std::clamp((value-s.stfShadows)/std::max(.000001,s.stfHighlights-s.stfShadows),0.,1.));
}
void autoSTF(const Image& image,const Profile& p,Settings& s){
    auto small=thumbnail(image,640);std::vector<double> values,whole;
    for(int y=0;y<small.h;++y)for(int x=0;x<small.w;++x){
        double v=(small.at(x,y)-p.low)/std::max(1e-8,p.high-p.low);
        v=std::clamp((v*std::exp2(s.exposure)-.5)*s.contrast+.5,0.,1.);whole.push_back(v);
        if(p.disk.valid&&std::hypot(x*double(image.w)/small.w-p.disk.x,y*double(image.h)/small.h-p.disk.y)>p.disk.r*.92)continue;
        values.push_back(v);
    }
    if(values.empty())return;
    auto median=[](std::vector<double> v){auto it=v.begin()+v.size()/2;std::nth_element(v.begin(),it,v.end());return *it;};
    double med=median(values);for(auto& v:values)v=std::abs(v-med);double sigma=1.4826*median(values);
    // A zero-MAD flat disk must retain distance between the median and black
    // point; otherwise the median becomes zero and no MTF can recover it.
    s.stfShadows=std::clamp(std::min(med-2.8*sigma,med-std::max(.0001,(1-med)*.001)),0.,.98);s.stfHighlights=1;
    // Solar disks have little intensity scatter: an unrestricted median/MAD
    // black point can erase the limb and prominences. Cap its clipping to
    // 0.5% of the full frame, while still computing the midtone from the disk.
    auto low=whole.begin()+whole.size()/200;std::nth_element(whole.begin(),low,whole.end());s.stfShadows=std::min(s.stfShadows,*low);
    double normalized=std::clamp((med-s.stfShadows)/(1-s.stfShadows),.0001,.9999);
    s.stfMidtones=midtonesTransfer(.25,normalized);s.stfEnabled=true;
}
Transform northTransform(Disk disk,double angle,bool mirrored){
    // local = R(angle) * M(reference); inverse is M * R(-angle), y points down.
    double a=angle*std::numbers::pi/180,co=std::cos(a),si=std::sin(a),m=mirrored?-1.:1.;
    Transform t{m*co,m*si,-si,co};t.tx=disk.x-t.a*disk.x-t.b*disk.y;t.ty=disk.y-t.c*disk.x-t.d*disk.y;return t;
}
std::optional<int64_t> parseUtc(const std::string& value){
    static const std::regex pattern(R"(^\s*(\d{4})-(\d{2})-(\d{2})[ T](\d{2}):(\d{2}):(\d{2})(?:\.\d+)?(?:Z| UTC)?\s*$)");
    std::smatch match;if(!std::regex_match(value,match,pattern))return {};
    int y=std::stoi(match[1]),mo=std::stoi(match[2]),d=std::stoi(match[3]),h=std::stoi(match[4]),mi=std::stoi(match[5]),s=std::stoi(match[6]);
    std::chrono::year_month_day date{std::chrono::year(y),std::chrono::month(unsigned(mo)),std::chrono::day(unsigned(d))};
    if(!date.ok()||y<1900||y>2200||h>23||mi>59||s>59)return {};
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::sys_days(date).time_since_epoch()).count()+h*3600+mi*60+s;
}
std::string formatUtc(int64_t value){
    auto time=std::chrono::sys_seconds(std::chrono::seconds(value));auto days=std::chrono::floor<std::chrono::days>(time);
    std::chrono::year_month_day date(days);std::chrono::hh_mm_ss clock(time-days);std::ostringstream out;
    out<<std::setfill('0')<<std::setw(4)<<int(date.year())<<'-'<<std::setw(2)<<unsigned(date.month())<<'-'<<std::setw(2)<<unsigned(date.day())<<'T'<<std::setw(2)<<clock.hours().count()<<':'<<std::setw(2)<<clock.minutes().count()<<':'<<std::setw(2)<<clock.seconds().count()<<'Z';return out.str();
}
std::optional<std::string> captureTime(const fs::path& path,int offset){
    std::string name=utf8(path.filename().wstring());std::smatch m;
    static const std::regex modern(R"((\d{4})-(\d{2})-(\d{2})_(\d{2})-(\d{2})-(\d{2}))");
    static const std::regex legacy(R"((\d{4})-(\d{2})-(\d{2})-(\d{2})(\d{2})_(\d))");
    bool isModern=std::regex_search(name,m,modern);if(!isModern&&!std::regex_search(name,m,legacy))return {};
    std::ostringstream text;text<<m[1]<<'-'<<m[2]<<'-'<<m[3]<<'T'<<m[4]<<':'<<m[5]<<':'<<std::setfill('0')<<std::setw(2)<<(isModern?std::stoi(m[6]):std::stoi(m[6])*6)<<'Z';
    auto time=parseUtc(text.str());if(!time)return {};return formatUtc(*time-offset*60);
}
SolarEphemeris solarEphemeris(int64_t utc){
    const double jd=2440587.5+double(utc)/86400,t=(jd-2451545.)/36525.;
    auto rad=[](double d){return d*std::numbers::pi/180;};auto deg=[](double r){return r*180/std::numbers::pi;};
    double mean=280.46646+36000.76983*t+.0003032*t*t,anomaly=357.52911+35999.05029*t-.0001537*t*t;
    double center=(1.914602-.004817*t-.000014*t*t)*std::sin(rad(anomaly))+(.019993-.000101*t)*std::sin(rad(2*anomaly))+.000289*std::sin(rad(3*anomaly));
    double omega=125.04-1934.136*t,longitude=mean+center-.00569-.00478*std::sin(rad(omega));
    double obliquity=23.439291-.0130042*t+.00256*std::cos(rad(omega)),node=73.6667+1.3958333*(jd-2396758.)/36525;
    double fromNode=rad(longitude-node),inclination=rad(7.25);SolarEphemeris result;
    result.b0Degrees=deg(std::asin(std::sin(fromNode)*std::sin(inclination)));
    result.pAngleDegrees=signedDegrees(deg(std::atan(-std::cos(fromNode)*std::tan(inclination))+std::atan(-std::cos(rad(longitude))*std::tan(rad(obliquity)))));
    result.l0Degrees=std::fmod(deg(std::atan2(-std::sin(fromNode)*std::cos(inclination),-std::cos(fromNode)))-(jd-2398220.)*360/25.38,360.);if(result.l0Degrees<0)result.l0Degrees+=360;return result;
}
namespace {
#ifdef _WIN32
struct Internet {HINTERNET h=nullptr;~Internet(){if(h)WinHttpCloseHandle(h);}operator HINTERNET()const{return h;}};
std::string get(const std::wstring& path,size_t limit,const std::atomic_bool* cancel){
    checkCancel(cancel);Internet session{WinHttpOpen(L"SolarTimeLab/1.2",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0)};
    if(!session.h)throw std::runtime_error("Cannot initialize HTTPS");WinHttpSetTimeouts(session,8000,10000,10000,10000);
    Internet connection{WinHttpConnect(session,L"api.helioviewer.org",INTERNET_DEFAULT_HTTPS_PORT,0)};
    Internet request{WinHttpOpenRequest(connection,L"GET",path.c_str(),nullptr,WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE)};
    if(!request.h||!WinHttpSendRequest(request,WINHTTP_NO_ADDITIONAL_HEADERS,0,WINHTTP_NO_REQUEST_DATA,0,0,0)||!WinHttpReceiveResponse(request,nullptr))
        throw std::runtime_error("GONG HTTPS request failed (Windows error "+std::to_string(GetLastError())+")");
    DWORD status=0,size=sizeof(status);WinHttpQueryHeaders(request,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,WINHTTP_HEADER_NAME_BY_INDEX,&status,&size,WINHTTP_NO_HEADER_INDEX);
    if(status!=200)throw std::runtime_error("GONG server returned HTTP "+std::to_string(status));
    std::string data;for(;;){checkCancel(cancel);char block[32768];DWORD read=0;if(!WinHttpReadData(request,block,sizeof(block),&read))throw std::runtime_error("GONG download interrupted");if(!read)break;if(data.size()+read>limit)throw std::runtime_error("GONG response exceeds size limit");data.append(block,read);}return data;
}
#else
std::string get(const std::wstring& path,size_t limit,const std::atomic_bool* cancel) {
    checkCancel(cancel);
    static const auto curlReady=curl_global_init(CURL_GLOBAL_DEFAULT);
    if(curlReady!=CURLE_OK)throw std::runtime_error("Cannot initialize HTTPS");
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> request(curl_easy_init(),&curl_easy_cleanup);
    if(!request)throw std::runtime_error("Cannot create HTTPS request");

    struct Response {
        std::string body;
        size_t limit;
        bool overflow=false;
        static size_t append(char* bytes,size_t size,size_t count,void* target) noexcept {
            auto& response=*static_cast<Response*>(target);
            if(size&&count>(response.limit-response.body.size())/size){
                response.overflow=true;
                return 0;
            }
            try {
                response.body.append(bytes,size*count);
                return size*count;
            } catch(...) {
                return 0;
            }
        }
        static int progress(void* context,curl_off_t,curl_off_t,curl_off_t,curl_off_t) noexcept {
            const auto* cancelled=static_cast<const std::atomic_bool*>(context);
            return cancelled&&cancelled->load()?1:0;
        }
    } response{{},limit};

    const auto url=QUrl("https://api.helioviewer.org"+QString::fromStdWString(path)).toEncoded();
    auto* handle=request.get();
    curl_easy_setopt(handle,CURLOPT_URL,url.constData());
    curl_easy_setopt(handle,CURLOPT_USERAGENT,"SolarTimeLab/1.2");
    curl_easy_setopt(handle,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(handle,CURLOPT_CONNECTTIMEOUT,8L);
    curl_easy_setopt(handle,CURLOPT_TIMEOUT,30L);
    curl_easy_setopt(handle,CURLOPT_FOLLOWLOCATION,1L);
    curl_easy_setopt(handle,CURLOPT_MAXREDIRS,4L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(handle,CURLOPT_REDIR_PROTOCOLS_STR,"https");
#else
    curl_easy_setopt(handle,CURLOPT_REDIR_PROTOCOLS,long(CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(handle,CURLOPT_WRITEFUNCTION,&Response::append);
    curl_easy_setopt(handle,CURLOPT_WRITEDATA,&response);
    curl_easy_setopt(handle,CURLOPT_NOPROGRESS,0L);
    curl_easy_setopt(handle,CURLOPT_XFERINFOFUNCTION,&Response::progress);
    curl_easy_setopt(handle,CURLOPT_XFERINFODATA,const_cast<std::atomic_bool*>(cancel));
    const auto result=curl_easy_perform(handle);
    checkCancel(cancel);
    if(response.overflow)throw std::runtime_error("GONG response exceeds size limit");
    if(result!=CURLE_OK)throw std::runtime_error(std::string("GONG HTTPS request failed: ")+curl_easy_strerror(result));
    long status=0;
    curl_easy_getinfo(handle,CURLINFO_RESPONSE_CODE,&status);
    if(status!=200)throw std::runtime_error("GONG server returned HTTP "+std::to_string(status));
    return std::move(response.body);
}
#endif
std::string field(const std::string& json,const char* key){
    std::regex expression(std::string("\"")+key+R"json("\s*:\s*(?:"([^"\\]*)"|([-+0-9.eE]+)))json");std::smatch m;
    if(!std::regex_search(json,m,expression))return {};return m[1].matched?m[1].str():m[2].str();
}
double number(const std::string& json,const char* key,double fallback){auto s=field(json,key);if(s.empty())return fallback;double v=std::stod(s);return std::isfinite(v)?v:fallback;}
void commit(const fs::path& path,const std::string& bytes){
    QSaveFile file(pp::fileName(path));
    if(!file.open(QIODevice::WriteOnly)||file.write(bytes.data(),qint64(bytes.size()))!=qint64(bytes.size())||!file.commit())
        throw std::runtime_error("Cannot save GONG cache");
}
}
GongReference fetchGong(const std::string& utc,const fs::path& cache,Progress progress,const std::atomic_bool* cancel){
    auto requested=parseUtc(utc);if(!requested)throw std::runtime_error("Enter capture UTC as YYYY-MM-DD HH:MM:SS");
    if(progress)progress(0,3,L"查询对应时刻的 GONG Hα 历史参考图…");
    auto metadata=get(L"/v2/getClosestImage/?sourceId=94&date="+wide(formatUtc(*requested)),256*1024,cancel);
    GongReference result;result.id=field(metadata,"id");auto actual=parseUtc(field(metadata,"date"));
    if(result.id.empty()||result.id.find_first_not_of("0123456789")!=std::string::npos||!actual)throw std::runtime_error("GONG service did not return valid image metadata");
    if(std::abs(*actual-*requested)>3*3600)throw std::runtime_error("Nearest GONG reference is over 3 hours away; verify capture UTC or choose another date");
    result.utc=formatUtc(*actual);result.rotation=number(metadata,"rotation",0);fs::create_directories(cache);result.path=fs::absolute(cache/(L"GONG_"+wide(result.id)+L".png"));
    if(progress)progress(1,3,L"下载 GONG Hα · "+wide(result.utc));
    if(!fs::exists(result.path)){
        auto data=get(L"/v2/downloadImage/?id="+wide(result.id)+L"&width=1024&type=png",12*1024*1024,cancel);
        if(data.size()<8||data.substr(0,8)!=std::string("\x89PNG\r\n\x1a\n",8))throw std::runtime_error("GONG download is not a PNG image");
        commit(result.path,data);
    }
    checkCancel(cancel);auto metaPath=result.path;metaPath.replace_extension(L".json");commit(metaPath,metadata);
    result.image=readImage(result.path);result.disk=detectDisk(result.image);
    if(!result.disk.valid){double sx=result.image.w/number(metadata,"width",2048),sy=result.image.h/number(metadata,"height",2048);
        result.disk={number(metadata,"refPixelX",1024.5)*sx,number(metadata,"refPixelY",1024.5)*sy,number(metadata,"rsun",900)*(sx+sy)/2,true};}
    if(result.disk.r<16||result.disk.r>std::min(result.image.w,result.image.h)*.51)throw std::runtime_error("GONG disk geometry is invalid");
    if(progress)progress(3,3,L"GONG 参考图已下载 · 时差 "+std::to_wstring(std::abs(*actual-*requested))+L" 秒");return result;
}
OrientationResult calibrateNorth(Settings& settings,const Image& image,const std::string& utc,const fs::path& cache,Progress progress){
    const auto gong=fetchGong(utc,cache,progress);
    const auto orientation=estimateSolarOrientation(image,detectDisk(image),gong.image,gong.disk);
    settings.observationUtc=formatUtc(*parseUtc(utc));settings.gongUtc=gong.utc;settings.gongId=gong.id;settings.gongPath=utf8(gong.path.wstring());
    if(orientation.accepted){
        settings.northAngle=signedDegrees(orientation.angleDegrees+gong.rotation);
        settings.solarMirror=settings.solarMirror||orientation.mirrored;
        settings.northCalibrated=true;settings.showAxis=true;
    }
    return orientation;
}
}
