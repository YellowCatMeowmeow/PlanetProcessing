#include "solar_scan.h"
#include "registration.hpp"
#include "solar_checkpoint.h"
#include "core.h"
#include "observation.h"
#include "sequence.h"
#include <QtCore>
#include <QtConcurrentMap>
#include <QProgressBar>
#include <cmath>

namespace SolarScan {
namespace {
constexpr int batchSize=12;

void measure(Sample& s,const solar::Frame& item,const std::shared_ptr<sms::SerReader>& reader,int side){
    sms::RasterSize full;constexpr sms::RasterSize limit{192,192};
    sms::Image raw;
    if(reader){
        full={reader->info.w,reader->info.h};auto size=full.fit(limit);
        raw=reader->sampledFrame(item.recordingIndex,size.w,size.h);
    }else raw=sms::readImageSampled(item.path,nullptr,limit,full);
    if(raw.empty())throw std::runtime_error("empty");
    s.size={full.w,full.h};
    auto gray=sms::gray(std::move(raw));solar::Image thumb;
    thumb.w=gray.w;thumb.h=gray.h;thumb.p=std::move(gray.p);
    s.disk=solar::detectDisk(thumb);
    s.tiles=solar::diskTiles(thumb,s.disk);
    QImage image(thumb.w,thumb.h,QImage::Format_Grayscale8);
    for(int y=0;y<thumb.h;++y){
        auto* line=image.scanLine(y);
        for(int x=0;x<thumb.w;++x)line[x]=uchar(255*std::clamp(thumb.at(x,y),0.f,1.f));
    }
    s.thumbnail=image.scaled(side,side,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    if(s.disk.valid){
        s.disk.x*=double(full.w)/thumb.w;s.disk.y*=double(full.h)/thumb.h;
        s.disk.r*=double(full.w)/thumb.w;
    }
    for(int y=1;y<thumb.h;++y)for(int x=1;x<thumb.w;++x){
        const auto p=thumb.at(x,y);
        s.brightness+=std::max(0.f,p);
        s.sharpness+=std::abs(p-thumb.at(x-1,y))+std::abs(p-thumb.at(x,y-1));
    }
    s.sharpness/=std::max(1e-8,s.brightness);
    s.brightness/=std::max(1,(thumb.w-1)*(thumb.h-1));
}

// One bounded snapshot, shared by the timeline and review. Store only decoded
// measurements and grayscale thumbnails. Never persist user selections.
QString cacheFile(){
    const auto dir=QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if(dir.isEmpty())return {};
    return QDir(dir).filePath("solar-scan-v3.bin");
}

struct Session {
    QString stamp;
    std::vector<Sample> samples;
    std::array<QMutex,32> stripes;
    std::atomic_bool complete=false;
    bool restore(){
        QFile file(cacheFile());
        if(!file.open(QIODevice::ReadOnly)||file.size()>80*1024*1024||file.size()<96)return false;
        auto bytes=file.readAll();
        if(bytes.left(64)!=stamp.toLatin1()||
           bytes.right(32)!=QCryptographicHash::hash(QByteArrayView(bytes).chopped(32),QCryptographicHash::Sha256))return false;
        QDataStream in(&bytes,QIODevice::ReadOnly);in.skipRawData(64);
        auto restored=samples;
        for(auto& s:restored){
            int w=0,h=0;
            in>>s.size>>s.disk.x>>s.disk.y>>s.disk.r>>s.disk.valid>>s.brightness>>s.sharpness>>w>>h;
            if(w<1||h<1||w>176||h>176||!s.size.isValid())return false;
            s.thumbnail=QImage(w,h,QImage::Format_Grayscale8);
            if(in.readRawData(reinterpret_cast<char*>(s.tiles.data()),s.tiles.size())!=s.tiles.size())return false;
            for(int y=0;y<h;++y)
                if(in.readRawData(reinterpret_cast<char*>(s.thumbnail.scanLine(y)),w)!=w)return false;
        }
        if(in.status()!=QDataStream::Ok||in.device()->bytesAvailable()!=32)return false;
        samples.swap(restored);return true;
    }
    void save()const{
        const QString path=cacheFile();
        if(path.isEmpty()||samples.size()<32||samples.size()>32000)return;
        if(!QDir().mkpath(QFileInfo(path).absolutePath()))return;
        QByteArray bytes=stamp.toLatin1();
        QDataStream out(&bytes,QIODevice::Append);
        for(const auto& s:samples){
            if(s.thumbnail.isNull())return;
            out<<s.size<<s.disk.x<<s.disk.y<<s.disk.r<<s.disk.valid<<s.brightness<<s.sharpness
               <<s.thumbnail.width()<<s.thumbnail.height();
            out.writeRawData(reinterpret_cast<const char*>(s.tiles.data()),s.tiles.size());
            for(int y=0;y<s.thumbnail.height();++y)
                out.writeRawData(reinterpret_cast<const char*>(s.thumbnail.constScanLine(y)),s.thumbnail.width());
        }
        if(out.status()!=QDataStream::Ok)return;
        bytes+=QCryptographicHash::hash(bytes,QCryptographicHash::Sha256);
        QSaveFile file(path);
        if(file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size())file.commit();
    }
};

std::shared_ptr<Session> acquire(const Scan& index){
    static QMutex mutex;
    static std::shared_ptr<Session> recent;
    QMutexLocker lock(&mutex);
    if(!recent||recent->stamp!=index.stamp){
        auto next=std::make_shared<Session>();
        next->stamp=index.stamp;
        next->samples.assign(index.frames.begin(),index.frames.end());
        next->complete=next->samples.size()>=32&&next->samples.size()<=32000&&next->restore();
        recent=std::move(next);
    }
    return recent;
}

void flagNeighbors(QList<Sample>& frames,bool partial=false){
    const int count=int(frames.size());
    for(int i=0;i<count;++i){
        Sample& s=frames[i];if(!s.size.isValid())continue;
        if(partial){
            // Don't label a frame until both sides of its comparison window
            // have been visited. Otherwise a seek could change the evidence.
            bool ready=true;
            for(int j=qMax(0,i-5);j<=qMin(count-1,i+5);++j)
                if(frames[j].thumbnail.isNull()&&frames[j].reasons.isEmpty()){ready=false;break;}
            if(!ready)continue;
        }
        std::vector<const solar::DiskTiles*> neighbors;
        for(int j=qMax(0,i-5);j<=qMin(count-1,i+5);++j)
            if(i!=j&&frames[j].size.isValid())neighbors.push_back(&frames[j].tiles);
        const auto shadow=solar::localizedShadow(s.tiles,neighbors,&s.shadow);
        if(shadow>=solar::shadowThreshold)s.reasons<<QString("局部变暗 %1%，疑似云影").arg(qRound(shadow*100));
        QList<double> levels,sharp,x,y,r,w,h;
        for(int j=qMax(0,i-4);j<=qMin(count-1,i+4);++j){
            if(j==i||!frames[j].size.isValid())continue;
            const Sample& n=frames[j];levels<<n.brightness;sharp<<n.sharpness;w<<n.size.width();h<<n.size.height();
            if(n.disk.valid){x<<n.disk.x-n.size.width()*.5;y<<n.disk.y-n.size.height()*.5;r<<n.disk.r;}
        }
        if(levels.isEmpty())continue;
        auto mid=[](QList<double>& values){
            std::sort(values.begin(),values.end());auto n=values.size();return .5*(values[(n-1)/2]+values[n/2]);
        };
        const double base=mid(levels);
        if(base>1e-6&&std::abs(s.brightness/base-1)>.2)
            s.reasons<<QString("亮度变化 %1%").arg(qRound((s.brightness/base-1)*100));
        if(s.sharpness<mid(sharp)*.62)s.reasons<<"细节明显减弱";
        if(std::abs(s.size.width()/mid(w)-1)>.08||std::abs(s.size.height()/mid(h)-1)>.08)
            s.reasons<<"画幅变化";
        if(r.size()>=2&&r.size()*2>=levels.size()){
            if(!s.disk.valid)s.reasons<<"盘缘不完整或疑似重影";
            else{
                double radius=mid(r);
                if(std::hypot(s.disk.x-s.size.width()*.5-mid(x),s.disk.y-s.size.height()*.5-mid(y))>.08*radius)
                    s.reasons<<"盘心偏移";
                if(std::abs(s.disk.r/radius-1)>.08)s.reasons<<"半径跳变";
            }
        }
    }
}
}

QProgressBar* scanProgress(QFutureWatcher<Scan>& scan,QWidget* parent){
    auto* bar=new QProgressBar(parent);
    bar->setObjectName("solarScanProgress");
    bar->setRange(0,0);
    bar->setFormat("索引原片…");
    QElapsedTimer timer;timer.start();
    QObject::connect(&scan,&QFutureWatcher<Scan>::progressRangeChanged,bar,&QProgressBar::setRange);
    QObject::connect(&scan,&QFutureWatcher<Scan>::progressValueChanged,bar,[bar,timer](int done){
        bar->setValue(done);
        const int total=bar->maximum();
        auto duration=[](qint64 seconds){
            return QString("%1:%2").arg(seconds/60).arg(seconds%60,2,10,QChar('0'));
        };
        const auto ms=timer.elapsed();
        auto time=duration(ms/1000);
        const auto left=ms>=700&&done>0?duration(qCeil(ms/1000.*(total-done)/done)):QString("—");
        bar->setFormat(QString("%v/%m  %p%  ·  %1  ·  剩余 %2").arg(time,left));
        bar->setToolTip(QString("已扫描 %1 / %2 帧，已用 %3，预计剩余 %4").arg(done).arg(total).arg(time,left));
    });
    return bar;
}

QString meridianNote(const QJsonObject& frame){
    QStringList parts;
    if(frame["meridian_transition"].toBool()&&frame.contains("meridian_pairs")){
        const int pairs=frame["meridian_pairs"].toInt();
        if(pairs>0)parts<<QString("%1 对纹理精校").arg(pairs);
        else parts<<"纹理不足，仅按 180° 翻转";
    }
    const double angle=(frame["meridian_rotated"].toBool()?180.:0.)+frame["meridian_extra_deg"].toDouble();
    if(std::abs(angle)>.005){
        if(std::abs(angle-180.)<.005)parts<<"上次成片已转 180°";
        else parts<<QString("上次成片%1 %2°").arg(angle>0?"顺时针":"逆时针").arg(std::abs(angle),0,'f',2);
    }
    return parts.join(" · ");
}

QString flatReason(const QJsonObject& frame){
    if(!frame["flat_review"].toBool())return {};
    const auto issue=frame["flat_issue"].toString();
    QString reason;
    if(issue=="limit")reason=QString("补偿达上限 ×%1").arg(frame["flat_peak"].toDouble(),0,'f',2);
    else if(issue=="neighbors")reason=QString("有效邻帧仅 %1 张").arg(frame["flat_neighbors"].toInt());
    else if(issue=="meter")reason="基准区有效样本不足";
    else if(issue=="coverage")reason=QString("有效覆盖 %1%").arg(qRound(100*frame["flat_coverage"].toDouble()));
    else if(issue=="no_signal")reason="盘面或信号不可用";
    else return "平场待复核";
    return (frame["flat_applied"].toBool()?QString("平场待复核 · "):QString("已跳过局部平场 · "))+reason;
}

int suggestedReference(const Scan& data,const QBitArray& excluded,int first,int last,bool requireDisk){
    if(data.part!=Scan::Complete||first<0||last>=data.frames.size()||excluded.size()!=data.frames.size())return -1;
    QVector<int> candidates;
    QVector<double> levels;
    for(int i=first;i<=last;++i){
        const auto& s=data.frames[i];
        if(excluded[i]||!s.reasons.isEmpty()||s.shadow.any()||!s.size.isValid()||
           data.measures.value(s.original)["flat_review"].toBool()||(requireDisk&&!s.disk.valid)||
           !(s.brightness>1.e-6)||!(s.sharpness>0))continue;
        levels<<s.brightness;candidates<<i;
    }
    if(candidates.isEmpty())return -1;
    std::sort(levels.begin(),levels.end());
    const auto middle=.5*(levels[levels.size()/2]+levels[(levels.size()-1)/2]);
    candidates.removeIf([&](int i){return std::abs(data.frames[i].brightness/middle-1.)>.15;});
    if(candidates.isEmpty())return -1;
    // Prefer a central time among the sharpest 10%. This avoids anchoring
    // an entire movie on one high-frequency outlier near a sequence end.
    std::sort(candidates.begin(),candidates.end(),[&](int a,int b){
        if(data.frames[a].sharpness!=data.frames[b].sharpness)
            return data.frames[a].sharpness>data.frames[b].sharpness;
        return a<b;
    });
    const auto cutoff=data.frames[candidates[(candidates.size()-1)/10]].sharpness;
    int choice=candidates.front();
    const double center=.5*(first+double(last));
    for(int i:candidates){
        if(data.frames[i].sharpness<cutoff)break;
        if(std::abs(i-center)<std::abs(choice-center))choice=i;
    }
    return choice;
}

void inspectFrames(QPromise<Scan>& progress,QString path,Priority focus,QString report){
    Scan result;
    try{
        const auto sequence=solar::loadSequence(path.toStdWString(),false);
        const int count=int(sequence.frames.size());
        progress.setProgressRange(0,count);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        const int side=qBound(1,int(std::sqrt(double(48*1024*1024)/qMax(1,count))),176);
        std::vector<qint64> sizes(count);
        auto& frames=result.frames;frames.reserve(count);
        QByteArray identity;
        for(int i=0;i<count;++i){
            if(progress.isCanceled())return;
            const auto& item=sequence.frames[i];
            if(!sequence.recording||i==0){
                const QFileInfo file(QString::fromStdWString(item.path.wstring()));
                sizes[i]=file.size();
                identity=file.canonicalFilePath().toUtf8()+'\0'+QByteArray::number(sizes[i])+'/'+
                         QByteArray::number(file.lastModified().toMSecsSinceEpoch())+'/';
            }
            hash.addData(identity);
            hash.addData(QByteArray::number(qulonglong(item.recordingIndex))+'\n');
            Sample s;s.original=int(item.recordingIndex)+1;
            try{
                if(sequence.recording){
                    if(sequence.recording->info.hasTimestamps){
                        s.clock=sequence.recording->timestamp(item.recordingIndex)/10000;s.timeSource="SER UTC";
                    }
                }else{
                    s.clock=sms::readObservation(item.path).ticks/10000;
                    if(s.clock)s.timeSource="头部 UTC";
                    else if(auto t=solar::captureTime(item.path,0)){
                        s.clock=sms::parseUtc(*t)/10000;s.timeSource="文件名";
                    }
                }
            }catch(const std::exception&){}
            frames.append(s);
        }
        result.stamp=hash.result().toHex();
        if(!report.isEmpty()){
            QFile file(report);
            if(file.open(QIODevice::ReadOnly)&&file.size()<=64*1024*1024){
                const auto doc=QJsonDocument::fromJson(file.readAll()).object();
                const auto stamp=doc["stamp"].toString();
                if(doc["format"]=="PlanetProcessing solar result"&&!stamp.isEmpty()&&stamp==solarSequenceStamp(path)){
                    result.reportMatched=true;
                    for(const auto item:doc["linear"].toArray()){
                        const auto m=item.toObject();
                        if(m.contains("corrected"))result.measures.insert(m["original"].toInt(),m);
                    }
                }
            }
        }
        QList<double> dt;
        for(int i=1;i<count;++i)if(frames[i-1].clock&&frames[i].clock>frames[i-1].clock)
            dt<<(frames[i].clock-frames[i-1].clock)/1000.;
        std::sort(dt.begin(),dt.end());
        for(int i=1;i<count;++i)if(frames[i].clock&&frames[i-1].clock&&!dt.isEmpty()){
            const double gap=(frames[i].clock-frames[i-1].clock)/1000.;
            if(gap>1.5*dt[dt.size()/2]||gap<0)frames[i].gap=gap;
        }
        if(progress.isCanceled())return;
        auto session=acquire(result);
        result.cached=session->complete;
        if(result.cached){
            for(int i=0;i<count;++i)frames[i]=session->samples[i];
        }else{
            // Publish frame numbers, times and gaps before decoding the entire sequence.
            result.part=Scan::Index;progress.addResult(result);
            result.part=Scan::Complete;
            const int batches=(count+batchSize-1)/batchSize;
            QBitArray done(batches);int cursor=0,total=0;
            // Probe real work, never reread a frame for a benchmark. A second
            // reader helps on SSDs but can make interleaved HDD seeks costly.
            QThreadPool pool;pool.setMaxThreadCount(2);
            const bool tune=!sequence.recording&&count>=96&&QThread::idealThreadCount()>2;
            double bytes[2]{},elapsed[2]{};
            int probe=0;
            while(total<count){
                if(progress.isCanceled())return;
                while(done.testBit(cursor))++cursor;
                const int wanted=qBound(0,focus->load(),count-1)/batchSize;
                const int batch=done.testBit(wanted)?cursor:wanted;
                const int begin=batch*batchSize,end=std::min(count,begin+batchSize);
                auto decode=[&](int i){
                    if(progress.isCanceled())return;
                    QMutexLocker lock(&session->stripes[i%session->stripes.size()]);
                    auto& s=session->samples[i];
                    if(s.thumbnail.isNull()){
                        try{
                            Sample fresh=s;fresh.reasons.clear();
                            measure(fresh,sequence.frames[i],sequence.recording,side);
                            s=std::move(fresh);
                        }catch(const std::exception&){s.reasons={"无法解码，检查源文件"};}
                    }
                };
                const bool testing=tune&&probe<4&&end-begin==batchSize;
                const bool parallel=testing?(probe==1||probe==2):result.readers==2;
                QElapsedTimer timer;timer.start();
                if(parallel){
                    QList<int> indices;
                    for(int i=begin;i<end;++i)indices<<i;
                    QtConcurrent::blockingMap(&pool,indices,decode);
                }else for(int i=begin;i<end;++i)decode(i);
                if(progress.isCanceled())return;
                if(testing){
                    elapsed[parallel]+=timer.nsecsElapsed();
                    for(int i=begin;i<end;++i)bytes[parallel]+=sizes[i];
                    if(++probe==4&&bytes[0]>0&&elapsed[1]>0&&
                       bytes[1]*elapsed[0]>1.15*bytes[0]*elapsed[1])result.readers=2;
                }
                for(int i=begin;i<end;++i){
                    QMutexLocker lock(&session->stripes[i%session->stripes.size()]);
                    frames[i]=session->samples[i];
                }
                done.setBit(batch);total+=end-begin;
                progress.setProgressValue(total);
                // Include the border of already decoded batches so the five-frame
                // comparison window can be completed on either side of a jump.
                Scan update;update.part=Scan::Batch;update.offset=std::max(0,begin-10);
                update.frames=frames.mid(update.offset,end+10-update.offset);
                flagNeighbors(update.frames,true);
                const int left=std::max(0,begin-5);
                update.frames=update.frames.mid(left-update.offset,end+5-left);
                update.offset=left;
                progress.addResult(std::move(update));
            }
            if(std::all_of(frames.cbegin(),frames.cend(),[](const Sample& s){return !s.thumbnail.isNull();})
               &&!session->complete.exchange(true))session->save();
        }
        if(progress.isCanceled())return;
        flagNeighbors(frames);
        // Decoding may finish out of order. Walk the cached thumbnails once
        // in capture order. Only the full-resolution run decides the export.
        solar::MeridianTracker tracker;
        for(auto& s:frames){
            if(progress.isCanceled())return;
            const auto& image=s.thumbnail;
            if(!s.disk.valid||image.isNull()||s.size.isEmpty())continue;
            const double sx=double(image.width())/s.size.width(),sy=double(image.height())/s.size.height();
            const solar::Disk disk{s.disk.x*sx,s.disk.y*sy,s.disk.r*sx,true};
            if(disk.r<32)continue;
            solar::Image thumb(image.width(),image.height());
            for(int y=0;y<thumb.h;++y)for(int x=0;x<thumb.w;++x)
                thumb.at(x,y)=image.constScanLine(y)[x]/255.f;
            s.meridianTransition=tracker.observe(thumb,disk).transition;
            auto m=result.measures.constFind(s.original);
            if(m!=result.measures.cend()&&m.value().contains("meridian_transition"))
                s.meridianTransition=m.value()["meridian_transition"].toBool();
        }
        progress.setProgressValue(count);
    }catch(const std::exception&){
        result.frames.clear();
        result.problem="无法读取序列。请确认文件存在，并检查图像或录像是否可打开。";
    }
    progress.addResult(std::move(result));
}
}
