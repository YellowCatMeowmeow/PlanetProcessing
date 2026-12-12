#include "media.h"
#include <windows.h>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace sms {
namespace {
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

fs::path findTool(const wchar_t* name){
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

fs::path temporaryDirectory(){
    static std::atomic<uint64_t> serial=0;
    auto root=fs::temp_directory_path();
    auto now=std::chrono::steady_clock::now().time_since_epoch().count();
    for(int attempt=0;attempt<10;++attempt){
        auto name=L"SunMoonStack-"+std::to_wstring(GetCurrentProcessId())+L"-"+
            std::to_wstring(now)+L"-"+std::to_wstring(++serial);
        auto folder=root/name;
        if(fs::create_directory(folder))return folder;
    }
    throw std::runtime_error("Cannot allocate video cache directory");
}

void runTool(const fs::path& exe,const std::vector<std::wstring>& arguments,
             const fs::path& stdoutPath,const fs::path& logPath,bool append,std::atomic<bool>* cancel){
    if(cancel&&cancel->load())throw std::runtime_error("Cancelled");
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
    if(!GetExitCodeProcess(child,&code)||code){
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

std::unique_ptr<DecodedVideo> decodeVideo(const fs::path& input,std::atomic<bool>* cancel,bool displayOnly){
    auto ffprobe=findTool(L"ffprobe.exe");
    auto ffmpeg=findTool(L"ffmpeg.exe");
    auto video=std::make_unique<DecodedVideo>();
    video->directory=temporaryDirectory();
    auto probe=video->directory/"probe.txt";
    auto log=video->directory/"decoder.log";
    auto destination=video->directory/"video.ser";
    auto source=fs::absolute(input).wstring();
    runTool(ffprobe,{L"-v",L"error",L"-select_streams",L"v:0",L"-show_entries",
        L"stream=width,height,pix_fmt,avg_frame_rate",L"-of",L"default=noprint_wrappers=1",L"-i",source},probe,log,false,cancel);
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
    auto pixelFormat=fields.at("pix_fmt");
    bool mono=pixelFormat.starts_with("gray")||pixelFormat.starts_with("monow")||pixelFormat.starts_with("monob");
    info.color=mono?0:100;
    info.bits=displayOnly?8:16;
    const auto original=RasterSize{info.w,info.h};
    const auto canvas=displayOnly?original.fit({1400,1000}):original;
    info.w=canvas.w;info.h=canvas.h;
    auto rate=fields["avg_frame_rate"];
    auto slash=rate.find('/');
    if(slash!=rate.npos){
        double denominator=std::stod(rate.substr(slash+1));
        if(denominator>0)video->fps=std::stod(rate.substr(0,slash))/denominator;
    }
    {
        std::ofstream output(destination,std::ios::binary);
        auto header=serHeader(info);
        output.write(reinterpret_cast<const char*>(header.data()),header.size());
        if(!output)throw std::runtime_error("Cannot create decoded SER cache");
    }
    std::vector<std::wstring> decode{L"-hide_banner",L"-nostdin",L"-v",L"error",L"-noautorotate",L"-i",source,
        L"-map",L"0:v:0",L"-an",L"-sn",L"-dn",L"-fps_mode",L"passthrough",L"-c:v",L"rawvideo",L"-threads",L"1"};
    if(canvas.w!=original.w||canvas.h!=original.h)
        decode.insert(decode.end(),{L"-vf",L"scale="+std::to_wstring(canvas.w)+L":"+std::to_wstring(canvas.h)+L":flags=area"});
    decode.insert(decode.end(),{L"-pix_fmt",displayOnly?(mono?L"gray":L"rgb24"):(mono?L"gray16le":L"rgb48le"),L"-f",L"rawvideo",L"pipe:1"});
    runTool(ffmpeg,decode,destination,log,true,cancel);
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
    if(!fs::is_regular_file(executable)||_wcsicmp(executable.extension().c_str(),L".exe"))
        throw std::runtime_error("Choose an installed .exe");
    auto command=commandLine(executable,arguments);
    STARTUPINFOW startup{};
    startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    auto working=directory.empty()?executable.parent_path():directory;
    if(!CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,
                       working.c_str(),&startup,&process))
        throw std::runtime_error("Could not start the selected application (Windows error "+std::to_string(GetLastError())+")");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return process.dwProcessId;
}
void openWithApplication(const fs::path& program,const fs::path& image){
    if(!fs::is_regular_file(image))throw std::runtime_error("Exported image is missing");
    launchApplication(program,{fs::absolute(image).wstring()});
}
uint32_t launchDeTeCt(const fs::path& program,const fs::path& recording){
    auto input=fs::absolute(recording);
    if(!fs::is_regular_file(input))throw std::runtime_error("DeTeCt recording is missing");
    return launchApplication(program,{L"-automatic",L"-noreprocessing",input.wstring()},input.parent_path());
}
}
