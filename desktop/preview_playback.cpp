#include "preview_playback.h"
#include "image_statistics.h"
#include "preview_pixels.h"
#include "sequence.h"
#include <QCache>
#include <QFileInfo>
#include <QImageReader>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QtWidgets>
#include <utility>

namespace {
struct Frame {
    QImage pixels;
    QSize original;
    QJsonObject statistics;
    int duration=67;
};
}

struct PreviewPlayback::Session {
    QString path;
    bool exportedMovie=false;
    std::shared_ptr<QTemporaryDir> lease;
    std::atomic_bool cancelled=false;
    std::unique_ptr<sms::SerReader> recording;
    std::vector<sms::fs::path> images;
    std::unique_ptr<QImageReader> gif;
    QImage gifFrame;
    int gifIndex=-1;
    QCache<int,Frame> thumbnails{48*1024*1024};
    std::optional<int> thumbnailColor;

    int open(){
        if(path.endsWith(".gif",Qt::CaseInsensitive)){
            gif=std::make_unique<QImageReader>(path,"gif");
            const int count=gif->imageCount();
            if(count<=0)throw std::runtime_error("Cannot read GIF frames");
            return count;
        }
        const QFileInfo input(path);
        if(input.isDir()||input.suffix().compare("smslist",Qt::CaseInsensitive)==0){
            images=sms::imageSequencePaths(path.toStdWString());
            return int(images.size());
        }
        recording=std::make_unique<sms::SerReader>(path.toStdWString(),&cancelled,
            exportedMovie?sms::SequenceMetadata::VideoPlayback:sms::SequenceMetadata::Preview);
        if(recording->info.frames>INT_MAX)throw std::runtime_error("素材帧数超出播放器范围");
        return int(recording->info.frames);
    }
    int duration(uint32_t index) const{
        const auto& info=recording->info;
        if(info.hasTimestamps&&info.frames>1){
            const auto first=index==info.frames-1?index-1:index;
            const auto a=recording->timestamp(first),b=recording->timestamp(first+1);
            if(a&&b>a&&b-a<=600000000)return qMax(1,int((b-a+5000)/10000));
        }
        return info.nominalFps>0?qRound(std::clamp(1000./info.nominalFps,1.,100000.)):67;
    }
    Frame read(const Request& request){
        const auto index=request.index;
        const bool cacheable=!request.native&&!request.inspect;
        if(thumbnailColor!=request.color){thumbnails.clear();thumbnailColor=request.color;}
        if(cacheable)if(const auto* cached=thumbnails.object(index))return *cached;
        Frame frame;
        if(gif){
            if(index<gifIndex){
                gif=std::make_unique<QImageReader>(path,"gif");gifIndex=-1;
            }
            while(gifIndex<index&&!cancelled.load()){
                gifFrame=gif->read();++gifIndex;
                if(gifFrame.isNull())throw std::runtime_error(gif->errorString().toStdString());
            }
            frame.original=gifFrame.size();
            frame.pixels=(!request.native&&(gifFrame.width()>1400||gifFrame.height()>1000))?
                gifFrame.scaled(1400,1000,Qt::KeepAspectRatio,Qt::FastTransformation):gifFrame;
            frame.duration=qMax(1,gif->nextImageDelay());
        }else if(!images.empty()){
            sms::RasterSize original;
            const auto limit=request.native||request.inspect?sms::RasterSize{}:sms::RasterSize{1400,1000};
            const auto image=sms::readImageSampled(images.at(index),nullptr,limit,original);
            frame.original={original.w,original.h};
            const auto size=original.fit(request.native?sms::RasterSize{}:sms::RasterSize{1400,1000});
            frame.pixels=previewPixels(image,{size.w,size.h},{},&cancelled);
            if(request.inspect){
                const auto region=request.region.intersected(QRect(QPoint(),frame.original));
                frame.statistics=imageStatistics(image,{region.x(),region.y(),region.width(),region.height()});
            }
        }else{
            const auto& info=recording->info;
            frame.original={info.w,info.h};
            frame.duration=duration(uint32_t(index));
            const auto size=sms::RasterSize{info.w,info.h}.fit(request.native?sms::RasterSize{}:sms::RasterSize{1400,1000});
            sms::Image image;
            const auto file=recording->imagePath(index);
            const bool renderColor=request.color&&(request.color.value()>=0||sms::isMosaicColor(info.color));
            if(!file.empty()&&!request.inspect&&!renderColor){
                sms::RasterSize original;
                image=sms::readImageSampled(file,nullptr,{size.w,size.h},original);
                if(original.w!=info.w||original.h!=info.h||image.c!=info.channels())
                    throw std::runtime_error("序列中此帧的尺寸或通道数与首帧不一致");
            }else if(request.color.value_or(-1)<0&&!request.inspect&&(size.w!=info.w||size.h!=info.h)){
                image=recording->sampledFrame(index,size.w,size.h);
            }else image=recording->frame(index,request.color.value_or(-1));
            frame.pixels=previewPixels(image,{size.w,size.h});
            if(request.inspect)frame.statistics=imageStatistics(image,{request.region.x(),request.region.y(),
                request.region.width(),request.region.height()});
        }
        if(cacheable&&frame.pixels.sizeInBytes()<=thumbnails.maxCost())
            thumbnails.insert(index,new Frame(frame),frame.pixels.sizeInBytes());
        return frame;
    }
};

PreviewPlayback::PreviewPlayback(QWidget* parent):row(new QWidget(parent)),decoderWorker(new QObject){
    row->setObjectName("previewPlayback");
    auto* controls=new QHBoxLayout(row);controls->setContentsMargins(0,0,0,0);controls->setSpacing(5);
    play=new QPushButton("播放");play->setObjectName("previewPlay");controls->addWidget(play);
    previous=new QPushButton("上一帧");previous->setObjectName("previewPrevious");controls->addWidget(previous);
    next=new QPushButton("下一帧");next->setObjectName("previewNext");controls->addWidget(next);
    slider=new QSlider(Qt::Horizontal);slider->setObjectName("previewSeek");slider->setTracking(true);controls->addWidget(slider,1);
    slider->setAccessibleName("预览进度");slider->setToolTip("拖动时更新画面，方向键可逐帧调整");
    number=new QSpinBox;number->setObjectName("previewFrameNumber");number->setKeyboardTracking(false);
    number->setAccessibleName("跳到帧号");controls->addWidget(number);
    total=new QLabel;total->setTextFormat(Qt::PlainText);controls->addWidget(total);
    row->hide();
    connect(play,&QPushButton::clicked,this,&PreviewPlayback::togglePlay);
    connect(previous,&QPushButton::clicked,this,[this]{seek(desired-1);});
    connect(next,&QPushButton::clicked,this,[this]{seek(desired+1);});
    connect(slider,&QSlider::sliderPressed,this,[this]{pause();decode();});
    connect(slider,&QSlider::valueChanged,this,[this](int frame){pause();updatePosition(frame-1);decode();});
    connect(slider,&QSlider::sliderReleased,this,&PreviewPlayback::decode);
    connect(number,&QSpinBox::valueChanged,this,[this](int frame){seek(frame-1);});
    tick.setSingleShot(true);tick.setTimerType(Qt::PreciseTimer);
    connect(&tick,&QTimer::timeout,this,[this]{
        frameClock.start();
        updatePosition(animationFps>0&&desired==count-1?0:desired+1);
        decode();
    });
    decoderWorker->moveToThread(&decoderThread);
    connect(&decoderThread,&QThread::finished,decoderWorker,&QObject::deleteLater);
    decoderThread.start();
}
PreviewPlayback::~PreviewPlayback(){
    close();
    QMetaObject::invokeMethod(decoderWorker,[]{},Qt::BlockingQueuedConnection);
    decoderThread.quit();decoderThread.wait();
}
void PreviewPlayback::close(){
    pause();++generation;count=0;presented.reset();busy=false;row->hide();
    const QSignalBlocker block(slider),blockNumber(number);
    slider->setSliderDown(false);
    // Do not expose Qt's default range or the previous movie's length while
    // the decoder is opening the next clip on the background thread.
    slider->setRange(0,0);number->setRange(0,0);number->setSpecialValueText("—");
    refreshControls();
    if(auto old=std::exchange(session,{})){
        old->cancelled=true;
        QMetaObject::invokeMethod(decoderWorker,[old]{
            old->recording.reset();old->gif.reset();old->lease.reset();
        },Qt::QueuedConnection);
    }
}
bool PreviewPlayback::matches(const QString& path) const{
    return session&&session->path==path;
}
void PreviewPlayback::open(const QString& path,int initialFrame,std::shared_ptr<QTemporaryDir> lease,double fps,bool exportedMovie,std::optional<int> previewColor){
    close();
    animationFps=fps;color=previewColor;
    session=std::make_shared<Session>();session->path=path;session->lease=std::move(lease);session->exportedMovie=exportedMovie;
    desired=qMax(0,initialFrame);busy=true;row->show();total->setText("读取帧数…");refreshControls();
    const auto id=generation;
    QMetaObject::invokeMethod(decoderWorker,[this,state=session,id]{
        if(state->cancelled.load())return;
        int frames=0;
        QString error;
        try{frames=state->open();}
        catch(const std::exception& e){error=QString::fromUtf8(e.what());}
        if(state->cancelled.load())return;
        QMetaObject::invokeMethod(this,[this,id,frames,error]{
            if(id!=generation)return;
            busy=false;
            if(!error.isEmpty()||frames<1){
                close();failed(error.isEmpty()?QString("素材没有可预览帧"):error);return;
            }
            count=frames;
            {
                const QSignalBlocker blockSlider(slider),blockNumber(number);
                slider->setRange(1,count);number->setSpecialValueText({});number->setRange(1,count);
            }
            total->setText(QString("/ %1 帧").arg(count));
            playing=animationFps>0&&count>1;
            frameClock.start();updatePosition(desired);decode();
        },Qt::QueuedConnection);
    },Qt::QueuedConnection);
}
void PreviewPlayback::configure(bool showStatistics,QRect inspection,bool nativeSize){
    if(inspect==showStatistics&&region==inspection&&native==nativeSize)return;
    inspect=showStatistics;region=inspection;native=nativeSize;
    decode();
}
void PreviewPlayback::seek(int index){
    seek(index,color);
}
void PreviewPlayback::seek(int index,std::optional<int> previewColor){
    color=previewColor;
    pause();
    if(index>=0)updatePosition(index);
    decode();
}
void PreviewPlayback::updatePosition(int index){
    desired=count?qBound(0,index,count-1):qMax(0,index);
    const QSignalBlocker blockSlider(slider),blockNumber(number);
    slider->setValue(desired+1);number->setValue(desired+1);
    refreshControls();
}
void PreviewPlayback::refreshControls(){
    play->setText(playing?"暂停":"播放");
    play->setEnabled(count>1);slider->setEnabled(count>1);number->setEnabled(count>0);
    previous->setEnabled(count>0&&desired>0);next->setEnabled(count>0&&desired<count-1);
}
void PreviewPlayback::pause(){
    playing=false;tick.stop();refreshControls();
}
void PreviewPlayback::togglePlay(){
    if(playing){seek(presented?presented->index:desired);return;}
    playing=true;
    if(desired==count-1)updatePosition(0);
    frameClock.start();refreshControls();decode();
}
void PreviewPlayback::scheduleNext(){
    if(!playing)return;
    if(animationFps<=0&&desired>=count-1){pause();return;}
    if(!tick.isActive()){
        const int interval=animationFps>0?qMax<qint64>(0,qRound(1000./animationFps)-frameClock.elapsed()):delayMs;
        tick.start(interval);
    }
}
void PreviewPlayback::decode(){
    if(!session||!count||busy)return;
    const bool motion=playing||slider->isSliderDown();
    const Request wanted{desired,native&&!motion,inspect&&!motion,inspect&&!motion?region:QRect{},color};
    if(presented==wanted){scheduleNext();return;}
    busy=true;
    const auto id=generation;
    QMetaObject::invokeMethod(decoderWorker,[this,state=session,id,wanted]{
        if(state->cancelled.load())return;
        Frame frame;
        QString error;
        try{frame=state->read(wanted);}
        catch(const std::exception& e){error=QString::fromUtf8(e.what());}
        if(state->cancelled.load())return;
        QMetaObject::invokeMethod(this,[this,id,wanted,frame=std::move(frame),error]() mutable {
            if(id!=generation)return;
            const bool currentColor=wanted.color==color;
            const bool current=wanted.index==desired&&currentColor;
            if(!frame.pixels.isNull()&&(current||(currentColor&&slider->isSliderDown()))){
                presented=wanted;delayMs=frame.duration;
                frameReady(std::move(frame.pixels),frame.original,wanted.index,frame.statistics);
            }else if(current){
                busy=false;pause();failed(error);return;
            }
            busy=false;decode();
        },Qt::QueuedConnection);
    },Qt::QueuedConnection);
}
