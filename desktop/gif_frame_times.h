#pragma once
#include <QByteArrayView>
#include <QVector>

// Qt can expand 1 cs to 100 ms. Read only the timing metadata, walking
// sub-blocks so an image's compressed bytes cannot be mistaken for a GCE.
// Missing or malformed timing falls back to QImageReader.
inline QVector<int> gifFrameDelays(QByteArrayView data,int frames){
    if(frames<=0||data.size()<13||(!data.startsWith("GIF89a")&&!data.startsWith("GIF87a")))return {};
    const auto byte=[&](qsizetype pos){return static_cast<unsigned char>(data[pos]);};
    const auto palette=[](int flags){return flags&128?6<<(flags&7):0;};
    qsizetype pos=13+palette(byte(10));
    QVector<int> delays;
    int pending=0;
    while(pos<data.size()){
        const int type=byte(pos++);
        if(type==0x3b)return delays.size()==frames?delays:QVector<int>{};
        if(type==0x21){
            if(pos>=data.size())return {};
            const int code=byte(pos++);
            if(code==0xf9){
                if(data.size()-pos<6||byte(pos)!=4||byte(pos+5)!=0)return {};
                pending=10*(byte(pos+2)+256*byte(pos+3));
            }else if(code==0x01)pending=0; // A plain-text extension consumes the GCE.
        }else if(type==0x2c){
            if(data.size()-pos<9||delays.size()>=frames)return {};
            pos+=9+palette(byte(pos+8))+1; // descriptor, local table, LZW code size
            delays.push_back(pending);pending=0;
        }else return {};
        for(;;){
            if(pos>=data.size())return {};
            const int bytes=byte(pos++);
            if(bytes==0)break;
            pos+=bytes;
        }
    }
    return {};
}
