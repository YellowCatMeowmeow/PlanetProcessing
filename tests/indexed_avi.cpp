#include "core.h"
#include "indexed_avi.h"
#include <QFile>
#include <QTemporaryDir>
#include <iostream>

namespace {
using Bytes=QByteArray;
void set32(Bytes& out,int offset,uint32_t value){
    for(int b=0;b<4;++b)out[offset+b]=char(value>>(8*b));
}
void set64(Bytes& out,int offset,uint64_t value){set32(out,offset,uint32_t(value));set32(out,offset+4,uint32_t(value>>32));}
Bytes chunk(const char* name,Bytes data){
    Bytes header(name,4);header.resize(8);set32(header,4,uint32_t(data.size()));
    if(data.size()%2)data.append('\0');
    return header+data;
}
Bytes list(const char* type,Bytes fields){return chunk("LIST",Bytes(type,4)+fields);}
Bytes riff(const char* type,Bytes fields){return chunk("RIFF",Bytes(type,4)+fields);}
Bytes fixture(const Bytes& palette={}){
    Bytes stream(56,0);stream.replace(0,4,"vids");stream.replace(4,4,"DIB ");
    set32(stream,20,1);set32(stream,24,30);set32(stream,32,2);
    Bytes format(40,0);set32(format,0,40);set32(format,4,2);set32(format,8,2);
    format[12]=1;format[14]=palette.isEmpty()?24:8;
    format+=palette;
    Bytes super(56,0);super[0]=4;set32(super,4,2);super.replace(8,4,"00db");
    const auto hdrl=list("hdrl",list("strl",chunk("strh",stream)+chunk("strf",format)+chunk("indx",super)));
    Bytes whole;
    for(int i=0;i<2;++i){
        const int stride=palette.isEmpty()?8:4;
        Bytes frame(2*stride,0);
        // Positive height is bottom-up. Use the top-left pixel of each frame.
        if(palette.isEmpty()){
            frame[stride]=char(128+i);frame[stride+1]=char(64+i);frame[stride+2]=char(32+i);
        }else frame[stride]=char(32+i);
        Bytes standard(32,0);standard[0]=2;standard[3]=1;set32(standard,4,1);
        standard.replace(8,4,"00db");set32(standard,28,uint32_t(frame.size()));
        const auto segment=riff(i?"AVIX":"AVI ",(i?Bytes{}:hdrl)+list("movi",chunk("00db",frame))+chunk("ix00",standard));
        whole+=segment;
    }
    int cursor=0;
    for(int i=0;i<2;++i){
        const int movie=whole.indexOf("movi",cursor);const int index=whole.indexOf("ix00",movie);
        const int superPos=whole.indexOf("indx")+32+16*i;
        set64(whole,superPos,index);set32(whole,superPos+8,40);set32(whole,superPos+12,1);
        set64(whole,index+20,movie+12);
        cursor=index+40;
    }
    return whole;
}
void check(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
void write(const QString& p,const Bytes& bytes){QFile f(p);check(f.open(QIODevice::WriteOnly)&&f.write(bytes)==bytes.size(),"fixture write");}
}
int main(){
    try{
        QTemporaryDir dir;check(dir.isValid(),"temporary directory");
        const auto p=dir.filePath("segments.avi");auto bytes=fixture();write(p,bytes);
        {
            sms::SerReader avi(p.toStdWString());
            check(avi.info.format=="OpenDML AVI"&&avi.info.frames==2&&avi.info.nominalFps==30,"index or frame rate");
            for(int i:{1,0,1}){
                const auto frame=avi.frame(i);
                check(frame.w==2&&frame.h==2&&frame.c==3&&frame.at(0,0,0)==(32+i)/255.f&&
                    frame.at(0,0,2)==(128+i)/255.f&&frame.at(0,1,0)==0,"segment addressing, BGR, row stride or orientation");
            }
        }
        Bytes palette(256*4,0);
        for(int i=0;i<256;++i)
            for(int channel=0;channel<3;++channel)palette[i*4+channel]=char(i);
        const auto mono=dir.filePath("gray-palette.avi");write(mono,fixture(palette));
        {
            sms::SerReader avi(mono.toStdWString());
            check(avi.info.color==0&&avi.info.channels()==1&&avi.info.bits==8,"gray AVI palette should be reported as one 8-bit channel");
            const auto frame=avi.frame(1);
            check(frame.c==1&&frame.at(0,0,0)==33/255.f&&frame.at(0,1,0)==0,"identity palette altered the raw samples");
            check(avi.frame(1,8).c==3,"explicit Bayer decoding of AVI failed");
        }
        palette[32*4]=char(128);palette[32*4+1]=char(64);
        const auto colored=dir.filePath("color-palette.avi");write(colored,fixture(palette));
        {
            sms::SerReader avi(colored.toStdWString());
            const auto frame=avi.frame(0);
            check(avi.info.channels()==3&&frame.c==3&&frame.at(0,0,0)==32/255.f&&frame.at(0,0,1)==64/255.f&&
                frame.at(0,0,2)==128/255.f,"color AVI palette lost RGB");
        }
        const int last=bytes.lastIndexOf("ix00");set64(bytes,last+20,0xffffffffffffffffULL);
        const auto invalid=dir.filePath("invalid.avi");write(invalid,bytes);
        auto index=sms::IndexedAvi::open(invalid.toStdWString());std::vector<uint8_t> result;bool failed=false;
        try{index->readFrame(1,result);}catch(const std::exception&){failed=true;}
        check(failed,"invalid index accepted");
        std::cout<<"Cross-segment reads and invalid OpenDML offset verified\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
