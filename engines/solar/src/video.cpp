#include "solar.hpp"
#include "gif_writer.hpp"
#include <windows.h>
#include <sstream>
#include <iomanip>
#include <QProcess>
#include <QElapsedTimer>

namespace solar {
struct VideoWriter::Impl {
    QString encoder,file;size_t frames=0;
    HANDLE input=nullptr,process=nullptr,log=nullptr;
    int width=0,height=0,sourceWidth=0,sourceHeight=0;
    const std::atomic_bool* cancel=nullptr;
    ~Impl(){if(input)CloseHandle(input);if(process){if(WaitForSingleObject(process,2000)==WAIT_TIMEOUT)TerminateProcess(process,1);CloseHandle(process);}if(log)CloseHandle(log);}
};
VideoWriter::VideoWriter(const fs::path& path,int w,int h,double fps,bool gif,const std::atomic_bool* cancel):impl(std::make_unique<Impl>()){
    if(!std::isfinite(fps)||fps<.01||fps>1000||(gif&&fps>100))throw std::runtime_error("Invalid video frame rate");
    impl->width=gif?w:((w+1)/2)*2;impl->height=gif?h:((h+1)/2)*2;impl->cancel=cancel;
    impl->sourceWidth=w;impl->sourceHeight=h;
    wchar_t executable[32768];DWORD count=GetEnvironmentVariableW(L"SOLARTIMELAB_FFMPEG",executable,32768);
    if(!count||count>=32768){count=SearchPathW(nullptr,L"ffmpeg.exe",nullptr,32768,executable,nullptr);if(!count||count>=32768)throw std::runtime_error("MP4/GIF export requires ffmpeg.exe on PATH or SOLARTIMELAB_FFMPEG. TIFF/PNG export needs no extra software.");}
    impl->encoder=QString::fromWCharArray(executable);impl->file=QString::fromStdWString(path.wstring());
    SECURITY_ATTRIBUTES security{sizeof(security),nullptr,TRUE};HANDLE readEnd=nullptr;
    if(!CreatePipe(&readEnd,&impl->input,&security,1024*1024))throw std::runtime_error("Cannot create FFmpeg pipe");SetHandleInformation(impl->input,HANDLE_FLAG_INHERIT,0);
    impl->log=CreateFileW((path.parent_path()/L"ffmpeg.log").c_str(),GENERIC_WRITE,FILE_SHARE_READ,&security,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(impl->log==INVALID_HANDLE_VALUE){impl->log=nullptr;CloseHandle(readEnd);throw std::runtime_error("Cannot create encoder log");}
    std::wostringstream args;args<<std::setprecision(12)<<L'"'<<executable<<L"\" -hide_banner -loglevel error -nostats -n -f rawvideo -pixel_format bgr24 -video_size "<<impl->width<<L'x'<<impl->height<<L" -framerate "<<fps<<L" -i pipe:0 -an ";
    if(gif)args<<L"-vf format=rgb8 -loop 0 ";else args<<L"-c:v libx264 -preset fast -crf 18 -pix_fmt yuv420p -movflags +faststart ";args<<L'"'<<path.wstring()<<L'"';std::wstring command=args.str();
    STARTUPINFOW startup{};startup.cb=sizeof(startup);startup.dwFlags=STARTF_USESTDHANDLES;startup.hStdInput=readEnd;startup.hStdOutput=impl->log;startup.hStdError=impl->log;PROCESS_INFORMATION process{};
    BOOL ok=CreateProcessW(executable,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process);CloseHandle(readEnd);
    if(!ok)throw std::runtime_error("Cannot launch FFmpeg; check SOLARTIMELAB_FFMPEG");CloseHandle(process.hThread);impl->process=process.hProcess;
}
VideoWriter::~VideoWriter()=default;
void VideoWriter::write(const RGB& rgb){
    if(rgb.w!=impl->sourceWidth||rgb.h!=impl->sourceHeight)
        throw std::runtime_error("Animation frames must have the same dimensions; align or resize the sequence first");
    ++impl->frames;
    std::vector<BYTE> bytes(size_t(impl->width)*impl->height*3);
    for(int y=0;y<impl->height;++y)for(int x=0;x<impl->width;++x){int sx=std::min(x,rgb.w-1),sy=std::min(y,rgb.h-1);size_t source=(size_t(sy)*rgb.w+sx)*3,target=(size_t(y)*impl->width+x)*3;bytes[target]=BYTE(rgb.p[source+2]>>8);bytes[target+1]=BYTE(rgb.p[source+1]>>8);bytes[target+2]=BYTE(rgb.p[source]>>8);}
    size_t written=0;while(written<bytes.size()){checkCancel(impl->cancel);DWORD current=0;DWORD chunk=DWORD(std::min<size_t>(bytes.size()-written,256*1024));if(!WriteFile(impl->input,bytes.data()+written,chunk,&current,nullptr)||current==0)throw std::runtime_error("FFmpeg stopped accepting frames; see ffmpeg.log in the output folder");written+=current;}
}
void VideoWriter::finish(){
    if(impl->input){CloseHandle(impl->input);impl->input=nullptr;}DWORD begin=GetTickCount();while(WaitForSingleObject(impl->process,200)==WAIT_TIMEOUT){checkCancel(impl->cancel);if(GetTickCount()-begin>120000)throw std::runtime_error("FFmpeg finalization timed out; see ffmpeg.log");}
    DWORD exit=1;GetExitCodeProcess(impl->process,&exit);if(exit!=0)throw std::runtime_error("FFmpeg encoding failed; see ffmpeg.log in the output folder");
    verifyMovie(impl->encoder,impl->file,impl->width,impl->height,impl->frames,impl->cancel);
}
void verifyMovie(const QString& encoder,const QString& file,int w,int h,size_t frames,const std::atomic_bool* cancel){
    // Check every decoded frame before the caller publishes the partial file.
    QProcess verify;
    verify.start(encoder,{"-v","error","-xerror","-nostdin","-i",file,"-map","0:v:0","-fps_mode","passthrough","-f","framecrc","-"});
    QElapsedTimer timer;timer.start();
    if(!verify.waitForStarted())throw std::runtime_error("无法启动视频校验");
    while(!verify.waitForFinished(250)){
        if((cancel&&cancel->load())||timer.elapsed()>600000||verify.state()==QProcess::NotRunning){
            verify.kill();verify.waitForFinished(3000);checkCancel(cancel);
            throw std::runtime_error("视频完整性校验中断，保留可继续的缓存");
        }
    }
    size_t count=0;bool sizeMatches=false;
    auto size=QByteArray::number(w)+"x"+QByteArray::number(h);
    for(auto line:verify.readAllStandardOutput().split('\n')){
        line=line.trimmed();
        if(line.startsWith("#dimensions 0:"))sizeMatches=line.mid(line.indexOf(':')+1).trimmed()==size;
        else if(line.startsWith("0,"))++count;
    }
    if(verify.exitStatus()!=QProcess::NormalExit||verify.exitCode()||!sizeMatches||count!=frames)
        throw std::runtime_error("成片解码、尺寸或帧数校验失败，请保留缓存后重试");
}
}
