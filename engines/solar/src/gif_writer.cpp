#include "gif_writer.hpp"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include "native_paths.h"
#include <QTemporaryDir>
#include <QSaveFile>

namespace solar {
ExportFormat ExportOptions::selectFormats(std::string_view csv){
    png=tiff=gif=false;
    bool mp4=false;
    if(csv=="fits")return ExportFormat::Fits;
    for(;;){
        const auto comma=csv.find(',');
        const auto key=csv.substr(0,comma);
        if(key=="mp4")mp4=true;
        else if(key=="gif")gif=true;
        else if(key=="png")png=true;
        else if(key=="tiff")tiff=true;
        else throw std::runtime_error("请选择 MP4、GIF、PNG、TIFF 中的一种或多种格式");
        if(comma==csv.npos)break;
        csv.remove_prefix(comma+1);
    }
    if(mp4)return ExportFormat::Mp4;
    if(gif){gif=false;return ExportFormat::Gif;}
    if(tiff){tiff=false;return ExportFormat::Tiff16;}
    png=false;return ExportFormat::Png;
}

struct GifWriter::Impl {
    QDir result;
    QTemporaryDir scratch;
    QFile raw;
    ExportOptions opt;
    int limitWidth,w=0,h=0,count=0;
    double fps;
    qint64 cap;
    const std::atomic_bool* cancel;
    QString encoder;
    Impl(const fs::path& run,const ExportOptions& options,int width,double rate,const std::atomic_bool* stop):
        result(QString::fromStdWString(run.wstring())),scratch(result.filePath(".gif-XXXXXX")),
        raw(scratch.filePath("frames.rgb")),opt(options),limitWidth(width),fps(options.gifFps?options.gifFps:rate),cancel(stop){
        if(!std::isfinite(fps)||fps<.01||fps>100||opt.gifWidth<0||opt.gifWidth>8192||
           !std::isfinite(opt.gifMB)||opt.gifMB<0||opt.gifMB>100000)
            throw std::runtime_error("GIF 宽度、帧率或文件上限超出范围");
        cap=opt.gifMB>0?std::max<qint64>(1,qint64(opt.gifMB*1000000.)):0;
        encoder=qEnvironmentVariable("SOLARTIMELAB_FFMPEG");
#ifdef _WIN32
        if(encoder.isEmpty())encoder=QStandardPaths::findExecutable("ffmpeg");
#else
        if(encoder.isEmpty())encoder=pp::mediaTool("ffmpeg");
#endif
        if(encoder.isEmpty())throw std::runtime_error("GIF 导出需要 FFmpeg");
        if(!scratch.isValid()||!raw.open(QIODevice::WriteOnly))throw std::runtime_error("无法创建 GIF 临时帧文件");
    }
    void encode(const QStringList& args){
        QProcess ff;
        ff.start(encoder,QStringList{"-hide_banner","-loglevel","error","-nostdin","-y","-filter_threads","2","-filter_complex_threads","2"}+args);
        if(!ff.waitForStarted())throw std::runtime_error("无法启动 GIF 编码器");
        QElapsedTimer t;t.start();
        while(!ff.waitForFinished(200)){
            if((cancel&&cancel->load())||t.elapsed()>1800000||ff.state()==QProcess::NotRunning){
                ff.kill();ff.waitForFinished(3000);checkCancel(cancel);
                throw std::runtime_error("GIF 编码超时或中断");
            }
        }
        if(ff.exitStatus()!=QProcess::NormalExit||ff.exitCode())
            throw std::runtime_error("GIF 编码失败 "+ff.readAllStandardError().left(500).toStdString());
    }
    void finish(Progress progress){
        if(!count||!raw.flush()||raw.size()!=qint64(w)*h*3*count)throw std::runtime_error("GIF 临时帧不完整，请检查磁盘空间");
        raw.close();
        const QStringList input{"-f","rawvideo","-pixel_format","rgb24","-video_size",QString("%1x%2").arg(w).arg(h),
            "-framerate",QString::number(fps,'g',12),"-i",raw.fileName()};
        // Generate the global palette separately. A split filter would buffer the entire animation in RAM.
        const QString palette=scratch.filePath("palette.png"),trial=scratch.filePath("trial.gif"),best=scratch.filePath("best.gif");
        int paletteColors=0,attempts=0,kept=0,colors=0;
        qint64 bytes=0;
        QString dither;
        auto attempt=[&](int frames,int n,const QString& method){
            checkCancel(cancel);
            const double rate=fps*frames/count;
            ++attempts;
            if(progress)progress(0,0,QString("GIF 试编码 %1 · %2 色 · %3 帧 · %4 fps").arg(attempts).arg(n).arg(frames).arg(rate,0,'f',2).toStdWString());
            if(paletteColors!=n){
                encode(input+QStringList{"-vf",QString("palettegen=max_colors=%1:reserve_transparent=0:stats_mode=full").arg(n),
                        "-frames:v","1","-threads","1","-update","1",palette});
                paletteColors=n;
            }
            QString filter="[0:v]";
            if(frames!=count)filter+="fps="+QString::number(rate,'g',12)+":round=near,";
            filter+="format=rgb24[x];[x][1:v]paletteuse=dither="+method;
            // The final packet has no following timestamp to define its delay.
            const int last=std::clamp(int(std::round(100.*frames/rate)-std::round(100.*(frames-1)/rate)),1,65535);
            encode(input+QStringList{"-i",palette,"-filter_complex",filter,"-fps_mode","passthrough",
                "-final_delay",QString::number(last),"-loop","0",trial});
            bytes=QFileInfo(trial).size();
            if(bytes<=0)throw std::runtime_error("GIF 编码器未输出文件");
            if(cap&&bytes>cap)return false;
            if(QFile::exists(best)&&!QFile::remove(best))throw std::runtime_error("无法更新 GIF 候选文件");
            if(!QFile::rename(trial,best))throw std::runtime_error("无法保存 GIF 候选文件");
            colors=n;kept=frames;dither=method;
            return true;
        };
        // Keep the requested canvas and playback duration. Try the best full-rate palette
        // first. Avoid decreasing temporal resolution when a simpler dither already fits.
        int frames=count;
        if(!attempt(frames,256,"sierra2_4a")&&!attempt(frames,256,"none")){
            int high=256;
            while(true){
                if(attempt(frames,128,"none"))break;
                high=128;
                if(attempt(frames,64,"none"))break;
                high=64;
                if(!opt.gifAutoFps||frames<=std::min(2,count)){
                    for(int n:{32,16,8,4}){
                        if(attempt(frames,n,"none"))break;
                        high=n;
                    }
                    break;
                }
                // Reduce the frame count only if allowed. Always resample from the original RGB frames.
                const int next=std::clamp(int(frames*(double(cap)/bytes)*.92),2,frames-1);
                if(fps*next/count<.01)break;
                frames=next;high=256;
                if(attempt(frames,256,"sierra2_4a")||attempt(frames,256,"none"))break;
            }
            if(!kept)throw std::runtime_error("GIF 在指定宽度、帧率和文件上限内无法完整输出。请增大上限、减小宽度或允许自动降帧。");
            for(int probe=0;probe<4&&high-colors>1;++probe){
                const int middle=(high+colors)/2;
                if(!attempt(frames,middle,"none"))high=middle;
            }
        }
        if(progress)progress(0,0,L"逐帧校验 GIF");
        verifyMovie(encoder,best,w,h,kept,cancel);
        const qint64 size=QFileInfo(best).size();
        if(size<1||(cap&&size>cap))throw std::runtime_error("GIF 未通过文件大小校验");
        QJsonObject report{{"width",w},{"height",h},{"input_frames",count},{"frames",kept},{"fps",fps*kept/count},
            {"target_fps",fps},{"bytes",size},{"limit_bytes",cap},{"max_colors",colors},{"dither",dither},{"attempts",attempts}};
        QSaveFile file(result.filePath("gif-settings.json"));
        const auto payload=QJsonDocument(report).toJson();
        // Renaming a file out of QTemporaryDir on Windows preserves its restrictive
        // ACL. Create the deliverable beside the MP4 so it inherits the result folder's ACL.
        QFile candidate(best);
        QSaveFile output(result.filePath("animation.gif"));
        if(!candidate.open(QIODevice::ReadOnly)||!output.open(QIODevice::WriteOnly))
            throw std::runtime_error("无法打开 GIF 成片文件");
        QByteArray buffer(1024*1024,Qt::Uninitialized);
        while(!candidate.atEnd()){
            checkCancel(cancel);
            const auto n=candidate.read(buffer.data(),buffer.size());
            if(n<=0||output.write(buffer.constData(),n)!=n)throw std::runtime_error("无法写入 GIF 成片，请检查输出盘空间");
        }
        if(output.pos()!=size||!file.open(QIODevice::WriteOnly)||file.write(payload)!=payload.size()||
           !file.commit()||!output.commit())throw std::runtime_error("无法保存 GIF 或编码记录");
        if(progress)progress(1,1,QString("GIF · %1 帧 · %2 MB").arg(kept).arg(size/1.e6,0,'f',2).toStdWString());
    }
};

GifWriter::GifWriter(const fs::path& run,const ExportOptions& options,int width,double fps,const std::atomic_bool* stop):
    impl(std::make_unique<Impl>(run,options,width,fps,stop)){}
GifWriter::~GifWriter()=default;
void GifWriter::finish(Progress progress){impl->finish(progress);}
void GifWriter::write(const RGB& rgb){
    auto& g=*impl;
    if(!g.count){
        g.w=g.opt.gifWidth?g.opt.gifWidth:(g.limitWidth?std::min(g.limitWidth,rgb.w):rgb.w);
        g.h=std::max(1,int(std::round(double(g.w)*rgb.h/rgb.w)));
        if(g.w>65535||g.h>65535||qint64(g.w)*g.h>100000000)throw std::runtime_error("GIF 尺寸过大");
    }
    QImage source(rgb.w,rgb.h,QImage::Format_RGB888);
    if(source.isNull())throw std::runtime_error("无法分配 GIF 帧");
    for(int y=0;y<rgb.h;++y){
        const auto* in=rgb.p.data()+size_t(y)*rgb.w*3;
        auto* line=source.scanLine(y);
        for(int x=0;x<rgb.w*3;++x)line[x]=uchar((in[x]+128)/257);
    }
    auto scaled=source.scaled(g.w,g.h,Qt::KeepAspectRatio,Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
    if(scaled.isNull())throw std::runtime_error("无法缩放 GIF 帧");
    const int left=(g.w-scaled.width())/2,top=(g.h-scaled.height())/2;
    QByteArray bytes(g.w*g.h*3,0);
    for(int y=0;y<scaled.height();++y)
        std::copy_n(scaled.constScanLine(y),scaled.width()*3,reinterpret_cast<uchar*>(bytes.data())+((top+y)*g.w+left)*3);
    if(g.raw.write(bytes)!=bytes.size())throw std::runtime_error("无法写入 GIF 临时帧，请检查磁盘空间");
    ++g.count;
}
}
