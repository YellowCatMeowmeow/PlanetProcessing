#include "media.h"
#include "native_paths.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <QProcess>
#endif
#include <chrono>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace sms {
namespace {
#ifdef _WIN32
class Handle {
    HANDLE value=INVALID_HANDLE_VALUE;
public:
    explicit Handle(HANDLE handle):value(handle){}
    ~Handle(){if(value&&value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
    Handle(const Handle&)=delete;
    operator HANDLE()const{return value;}
    bool valid()const{return value&&value!=INVALID_HANDLE_VALUE;}
};

std::wstring quote(const std::wstring& arg){
    std::wstring result=L"\"";
    size_t slashes=0;
    for(wchar_t ch:arg){
        if(ch==L'\\'){++slashes;continue;}
        if(ch==L'\"')result.append(slashes+1,L'\\');
        result.append(slashes,L'\\');
        result.push_back(ch);
        slashes=0;
    }
    result.append(2*slashes,L'\\');
    result.push_back(L'\"');
    return result;
}

std::wstring commandLine(const fs::path& exe,const std::vector<std::wstring>& args){
    std::wstring command=quote(exe.wstring());
    for(const auto& arg:args){command.push_back(L' ');command+=quote(arg);}
    return command;
}

fs::path findTool(const wchar_t* tool){
    const std::wstring name=std::wstring(tool)+L".exe";
    wchar_t executable[32768];
    DWORD n=GetModuleFileNameW(nullptr,executable,DWORD(std::size(executable)));
    if(n&&n<std::size(executable)){
        auto adjacent=fs::path(executable).parent_path()/name;
        if(fs::is_regular_file(adjacent))return adjacent;
    }
    DWORD capacity=GetEnvironmentVariableW(L"PATH",nullptr,0);
    if(capacity){
        std::wstring path(capacity,L'\0');
        DWORD size=GetEnvironmentVariableW(L"PATH",path.data(),capacity);
        if(size&&size<capacity){
            path.resize(size);
            std::wistringstream entries(path);
            std::wstring entry;
            while(std::getline(entries,entry,L';')){
                if(entry.size()>1&&entry.front()==L'\"'&&entry.back()==L'\"')entry=entry.substr(1,entry.size()-2);
                if(entry.empty()||!fs::path(entry).is_absolute())continue;
                auto candidate=fs::path(entry)/name;
                std::error_code ec;
                if(fs::is_regular_file(candidate,ec))return candidate;
            }
        }
    }
    throw std::runtime_error(utf8(name)+": install next to SunMoonStack or place it on PATH");
}
#else
fs::path findTool(const wchar_t* name) {
    const auto tool = pp::mediaTool(QString::fromWCharArray(name));
    if (tool.isEmpty())
        throw std::runtime_error(utf8(name) + ": install FFmpeg or place it on PATH");
    return fs::path(QFile::encodeName(tool).constData());
}

QStringList nativeArguments(const std::vector<std::wstring>& arguments) {
    QStringList result;
    result.reserve(qsizetype(arguments.size()));
    for (const auto& argument : arguments)
        result.append(QString::fromStdWString(argument));
    return result;
}
#endif

fs::path temporaryDirectory(){
    static std::atomic<uint64_t> serial=0;
    const auto session=QString::fromUtf8(qgetenv("PP_VIDEO_TEMP"));
    const auto root=session.isEmpty()?fs::temp_directory_path():fs::path(session.toStdWString());
    auto now=std::chrono::steady_clock::now().time_since_epoch().count();
    for(int attempt=0;attempt<10;++attempt){
        auto name=L"SunMoonStack-"+std::to_wstring(QCoreApplication::applicationPid())+L"-"+
            std::to_wstring(now)+L"-"+std::to_wstring(++serial);
        auto folder=root/name;
        if(fs::create_directory(folder))return folder;
    }
    throw std::runtime_error("Cannot allocate video cache directory");
}

void runTool(const fs::path& exe,const std::vector<std::wstring>& arguments,
             const fs::path& stdoutPath,const fs::path& logPath,bool append,std::atomic<bool>* cancel){
    if(cancel&&cancel->load())throw std::runtime_error("Cancelled");
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{sizeof(security),nullptr,TRUE};
    Handle input(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&security,OPEN_EXISTING,0,nullptr));
    Handle output(CreateFileW(stdoutPath.c_str(),GENERIC_WRITE,0,&security,append?OPEN_EXISTING:CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    Handle error(CreateFileW(logPath.c_str(),GENERIC_WRITE,FILE_SHARE_READ,&security,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!input.valid()||!output.valid()||!error.valid())throw std::runtime_error("Cannot open video decoder streams");
    LARGE_INTEGER offset{};
    if(append&&!SetFilePointerEx(output,offset,nullptr,FILE_END))throw std::runtime_error("Cannot append video frames");
    HANDLE inherited[]{input,output,error};
    SIZE_T bytes=0;
    InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
    std::vector<std::max_align_t> storage((bytes+sizeof(std::max_align_t)-1)/sizeof(std::max_align_t));
    auto attributes=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if(!InitializeProcThreadAttributeList(attributes,1,0,&bytes))throw std::runtime_error("Cannot initialize decoder process attributes");
    struct AttributesGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST value;
        ~AttributesGuard(){DeleteProcThreadAttributeList(value);}
    } guard{attributes};
    if(!UpdateProcThreadAttribute(attributes,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,inherited,sizeof(inherited),nullptr,nullptr))
        throw std::runtime_error("Cannot isolate decoder file handles");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb=sizeof(startup);
    startup.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput=input;
    startup.StartupInfo.hStdOutput=output;
    startup.StartupInfo.hStdError=error;
    startup.lpAttributeList=attributes;
    PROCESS_INFORMATION process{};
    auto command=commandLine(exe,arguments);
    if(!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,
                       nullptr,exe.parent_path().c_str(),&startup.StartupInfo,&process))
        throw std::runtime_error("Cannot launch FFmpeg tool ("+std::to_string(GetLastError())+")");
    Handle thread(process.hThread),child(process.hProcess);
    for(;;){
        DWORD state=WaitForSingleObject(child,100);
        if(state==WAIT_OBJECT_0)break;
        if(state!=WAIT_TIMEOUT)throw std::runtime_error("Cannot wait for FFmpeg");
        if(cancel&&cancel->load()){
            TerminateProcess(child,1);
            WaitForSingleObject(child,5000);
            throw std::runtime_error("Cancelled");
        }
    }
    DWORD code=1;
    const bool failed=!GetExitCodeProcess(child,&code)||code;
#else
    QProcess process;
    process.setWorkingDirectory(pp::fileName(exe.parent_path()));
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(pp::fileName(stdoutPath),append?QIODevice::Append:QIODevice::Truncate);
    process.setStandardErrorFile(pp::fileName(logPath));
    process.start(pp::fileName(exe),nativeArguments(arguments),QIODevice::ReadOnly);
    if(!process.waitForStarted(5000))
        throw std::runtime_error("Cannot launch FFmpeg tool: "+process.errorString().toStdString());
    while(process.state()!=QProcess::NotRunning&&!process.waitForFinished(100)){
        if(cancel&&cancel->load()){
            process.kill();
            process.waitForFinished(5000);
            throw std::runtime_error("Cancelled");
        }
    }
    const bool failed=process.exitStatus()!=QProcess::NormalExit||process.exitCode()!=0;
#endif
    if(failed){
        std::ifstream log(logPath,std::ios::binary);
        std::string message(2048,'\0');
        log.read(message.data(),std::streamsize(message.size()));
        message.resize(size_t(log.gcount()));
        throw std::runtime_error(utf8(exe.filename().wstring())+" failed: "+message);
    }
}
}

std::array<uint8_t,178> serHeader(const SerInfo& info){
    std::array<uint8_t,178> header{};
    std::memcpy(header.data(),"LUCAM-RECORDER",14);
    auto put=[&](size_t offset,uint64_t value,int count){
        for(int i=0;i<count;++i)header[offset+i]=uint8_t(value>>(8*i));
    };
    put(18,info.color,4);put(22,info.endian,4);put(26,info.w,4);
    put(30,info.h,4);put(34,info.bits,4);put(38,info.frames,4);put(170,info.utcTicks,8);
    for(auto [offset,value]:{std::pair{42,&info.observer},std::pair{82,&info.instrument},std::pair{122,&info.telescope}})
        std::memcpy(header.data()+offset,value->data(),std::min<size_t>(40,value->size()));
    return header;
}

DecodedVideo::~DecodedVideo(){
    reader.reset();
    if(directory.empty())return;
    std::error_code ec;
    for(auto name:{L"video.ser",L"probe.txt",L"decoder.log"})fs::remove(directory/name,ec);
    fs::remove(directory,ec);
}

static SerInfo probeVideo(const fs::path& input,const fs::path& directory,std::atomic<bool>* cancel,bool grayAviPalette){
    const auto ffprobe=findTool(L"ffprobe");
    const auto probe=directory/"probe.txt",log=directory/"decoder.log";
    runTool(ffprobe,{L"-v",L"error",L"-select_streams",L"v:0",L"-show_entries",
        L"stream=width,height,pix_fmt,avg_frame_rate",L"-of",L"default=noprint_wrappers=1",L"-i",fs::absolute(input).wstring()},
        probe,log,false,cancel);
    std::map<std::string,std::string> fields;
    {
        std::ifstream data(probe);
        std::string line;
        while(std::getline(data,line)){
            size_t eq=line.find('=');
            if(eq!=line.npos)fields[line.substr(0,eq)]=line.substr(eq+1);
        }
    }
    if(!fields.contains("width")||!fields.contains("height")||!fields.contains("pix_fmt"))
        throw std::runtime_error("FFprobe found no decodable video stream");
    SerInfo info;
    info.w=std::stoi(fields.at("width"));
    info.h=std::stoi(fields.at("height"));
    if(info.w<=0||info.h<=0||info.w>65536||info.h>65536)throw std::runtime_error("Unsupported video dimensions");
    const auto& pixelFormat=fields.at("pix_fmt");
    const bool grayIndexed=grayAviPalette&&pixelFormat=="pal8";
    const bool mono=grayIndexed||pixelFormat.starts_with("gray")||pixelFormat.starts_with("monow")||pixelFormat.starts_with("monob");
    info.color=mono?0:100;
    info.bits=grayIndexed?8:16;
    auto rate=fields["avg_frame_rate"];
    auto slash=rate.find('/');
    if(slash!=rate.npos){
        double denominator=std::stod(rate.substr(slash+1));
        if(denominator>0)info.nominalFps=std::stod(rate.substr(0,slash))/denominator;
    }
    return info;
}

SerInfo inspectVideoFormat(const fs::path& input,std::atomic<bool>* cancel,bool grayAviPalette){
    DecodedVideo scratch;scratch.directory=temporaryDirectory();
    return probeVideo(input,scratch.directory,cancel,grayAviPalette);
}

std::unique_ptr<DecodedVideo> decodeVideo(const fs::path& input,std::atomic<bool>* cancel,bool grayAviPalette,bool displayOnly){
    const auto ffmpeg=findTool(L"ffmpeg");
    auto video=std::make_unique<DecodedVideo>();
    video->directory=temporaryDirectory();
    const auto log=video->directory/"decoder.log",destination=video->directory/"video.ser";
    const auto source=fs::absolute(input).wstring();
    auto info=probeVideo(input,video->directory,cancel,grayAviPalette);
    const RasterSize original{info.w,info.h};
    const auto canvas=displayOnly?original.fit({1400,1000}):original;
    info.w=canvas.w;info.h=canvas.h;
    video->fps=info.nominalFps;
    const bool grayIndexed=info.bits==8,mono=info.channels()==1;
    if(displayOnly)info.bits=8;
    {
        std::ofstream output(destination,std::ios::binary);
        auto header=serHeader(info);
        output.write(reinterpret_cast<const char*>(header.data()),header.size());
        if(!output)throw std::runtime_error("Cannot create decoded SER cache");
    }
    std::vector<std::wstring> arguments{L"-hide_banner",L"-nostdin",L"-v",L"error",L"-noautorotate",L"-i",source,
        L"-map",L"0:v:0",L"-an",L"-sn",L"-dn",L"-fps_mode",L"passthrough",L"-c:v",L"rawvideo",L"-threads",L"1"};
    // Palette entries are already gray. Copy one RGB plane to avoid luma rounding.
    std::wstring filter=grayIndexed?L"format=rgb24,extractplanes=r":L"";
    if(canvas.w!=original.w||canvas.h!=original.h){
        if(!filter.empty())filter+=L",";
        filter+=L"scale="+std::to_wstring(canvas.w)+L":"+std::to_wstring(canvas.h)+L":flags=area";
    }
    if(!filter.empty())arguments.insert(arguments.end(),{L"-vf",filter});
    const wchar_t* outputFormat=info.bits==8?(mono?L"gray":L"rgb24"):(mono?L"gray16le":L"rgb48le");
    arguments.insert(arguments.end(),{L"-pix_fmt",outputFormat,L"-f",L"rawvideo",L"pipe:1"});
    runTool(ffmpeg,arguments,destination,log,true,cancel);
    uint64_t frameBytes=uint64_t(info.w)*info.h*info.channels()*(info.bits/8);
    auto bytes=fs::file_size(destination);
    if(bytes<=178||(bytes-178)%frameBytes||((bytes-178)/frameBytes)>INT_MAX)
        throw std::runtime_error("Invalid or incomplete video decode");
    info.frames=uint32_t((bytes-178)/frameBytes);
    {
        std::fstream output(destination,std::ios::in|std::ios::out|std::ios::binary);
        auto header=serHeader(info);
        output.write(reinterpret_cast<const char*>(header.data()),header.size());
        if(!output)throw std::runtime_error("Cannot finalize decoded SER cache");
    }
    video->reader=std::make_unique<SerReader>(destination);
    return video;
}

static uint32_t launchApplication(const fs::path& program,const std::vector<std::wstring>& arguments,const fs::path& directory={}){
    auto executable=fs::absolute(program);
    auto working=directory.empty()?executable.parent_path():directory;
#ifdef _WIN32
    if(!fs::is_regular_file(executable)||_wcsicmp(executable.extension().c_str(),L".exe"))
        throw std::runtime_error("Choose an installed .exe");
    auto command=commandLine(executable,arguments);
    STARTUPINFOW startup{};
    startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    if(!CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,
                       working.c_str(),&startup,&process))
        throw std::runtime_error("Could not start the selected application (Windows error "+std::to_string(GetLastError())+")");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return process.dwProcessId;
#else
    const QFileInfo info(pp::fileName(executable));
    if(!info.isFile()||!info.isExecutable())
        throw std::runtime_error("Choose a native executable");
    qint64 pid=0;
    if(!QProcess::startDetached(info.absoluteFilePath(),nativeArguments(arguments),pp::fileName(working),&pid))
        throw std::runtime_error("Could not start the selected application");
    return uint32_t(pid);
#endif
}
void openWithApplication(const fs::path& program,const fs::path& image){
    if(!fs::is_regular_file(image))throw std::runtime_error("Exported image is missing");
#ifdef __APPLE__
    if(fs::is_directory(program)&&program.extension()==".app"){
        if(!QProcess::startDetached("/usr/bin/open",{"-a",pp::fileName(fs::absolute(program)),pp::fileName(fs::absolute(image))}))
            throw std::runtime_error("Could not open the image with the selected application");
        return;
    }
#endif
    launchApplication(program,{fs::absolute(image).wstring()});
}
uint32_t launchDeTeCt(const fs::path& program,const fs::path& recording){
    auto input=fs::absolute(recording);
    if(!fs::is_regular_file(input))throw std::runtime_error("DeTeCt recording is missing");
    return launchApplication(program,{L"-automatic",L"-noreprocessing",input.wstring()},input.parent_path());
}
}
