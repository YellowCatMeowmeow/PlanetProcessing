#pragma once

#include <QDir>
#include <QImage>
#include <QStorageInfo>
#include <QTemporaryFile>
#include <QVector>
#include <memory>

// GIF disposal and transparency make arbitrary frames depend on the whole
// prefix. Retain composited display frames on disk only for clips that won't
// fit the thumbnail LRU. The temporary file lives on the decoder thread.
class GifPreviewCache {
    struct Entry {
        qint64 offset=-1;
        QImage::Format format=QImage::Format_Invalid;
        int delay=0;
    };
    static constexpr qint64 mib=1024*1024;
    static constexpr qint64 maxBytes=320*mib;
    std::unique_ptr<QTemporaryFile> file;
    QVector<Entry> entries;
    QSize size;
    qint64 stride=0;
    bool tried=false;
public:
    void reset(){
        file.reset();
        entries.clear();
    }

    void store(int count,int index,const QImage& image,int delay,qsizetype memoryLimit){
        if(index<0||index>=count||image.isNull()||image.depth()!=32||count>65536)return;
        if(!tried){
            tried=true;
            size=image.size();
            stride=image.sizeInBytes();
            if(stride<=0||stride>maxBytes/count||stride*count<=memoryLimit)return;
            const QStorageInfo disk(QDir::tempPath());
            if(!disk.isReady()||disk.bytesAvailable()<stride*count+1024*mib)return;
            auto temp=std::make_unique<QTemporaryFile>();
            if(!temp->open())return;
            entries.resize(count);
            file=std::move(temp);
        }
        if(!file||entries.size()!=count||entries[index].offset>=0||size!=image.size()||image.sizeInBytes()!=stride)return;
        // Append in access order so a seek never needs to fill gaps in the file.
        const auto pos=file->size();
        if(pos<0||pos>maxBytes-stride||!file->seek(pos)||file->write(reinterpret_cast<const char*>(image.constBits()),stride)!=stride){
            reset();return;
        }
        entries[index]={pos,image.format(),delay};
    }

    bool read(int index,QImage& image,int& delay){
        if(!file||index<0||index>=entries.size()||entries[index].offset<0)return false;
        const auto& entry=entries[index];
        QImage decoded(size,entry.format);
        if(decoded.isNull()||decoded.sizeInBytes()!=stride||!file->seek(entry.offset)
                ||file->read(reinterpret_cast<char*>(decoded.bits()),stride)!=stride){
            reset();return false;
        }
        image=std::move(decoded);
        delay=entry.delay;
        return true;
    }
};
