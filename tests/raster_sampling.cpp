#include "core.h"
#include "observation.h"
#include <QImage>
#include <QFile>
#include <QDataStream>
#include <QTemporaryDir>
#include <QSize>
#include <QtEndian>
#include <bit>
#include <iostream>
#include <fstream>

static void check(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
static void fits(const QString& path,int bits,bool bad=false){
    auto card=[](QByteArray key,QByteArray value){return (key.leftJustified(8,' ')+"= "+value).leftJustified(80,' ');};
    QByteArray header=card("SIMPLE","T")+card("BITPIX",QByteArray::number(bits))+card("NAXIS","3")+card("NAXIS1","41")+card("NAXIS2","37")+card("NAXIS3","3");
    header+=card("BSCALE","0.75")+card("BZERO",bits==16?"32768":"0.125")+card("DATE-OBS","'2026-01-01T00:00:00Z'")+"END";
    QFile f(path);check(f.open(QIODevice::WriteOnly),"fixture");f.write(header.leftJustified(2880,' '));
    for(int i=0;i<41*37*3;++i){
        const double value=((i*71)%291-133)*.037;
        uchar bytes[8]{};
        if(bits==8)bytes[0]=uchar(i);
        if(bits==16)qToBigEndian(quint16(int16_t(i*29-340)),bytes);
        if(bits==32)qToBigEndian(quint32(int32_t(i*-131291)),bytes);
        if(bits==-32)qToBigEndian(std::bit_cast<quint32>(float(bad&&i==1?NAN:value)),bytes);
        if(bits==-64)qToBigEndian(std::bit_cast<quint64>(value),bytes);
        f.write(reinterpret_cast<char*>(bytes),std::abs(bits)/8);
    }
}
static void compare(const QString& path,sms::RasterSize bounds,const sms::Image* expected=nullptr){
    sms::Observation obs;const auto full=sms::readImage(path.toStdWString(),&obs);sms::RasterSize original;sms::Observation sampledObs;
    if(expected)check(full.w==expected->w&&full.h==expected->h&&full.c==expected->c&&full.p==expected->p,
                      "16-bit raster round trip altered pixels or channels");
    const auto thumb=sms::readImageSampled(path.toStdWString(),&sampledObs,bounds,original);
    const QSize native(full.w,full.h),qt=native.scaled(bounds.w,bounds.h,Qt::KeepAspectRatio).boundedTo(native).expandedTo(QSize(1,1));
    check(original.w==full.w&&original.h==full.h&&QSize(thumb.w,thumb.h)==qt&&thumb.c==full.c,"sampling dimensions changed");
    check(obs.ticks==sampledObs.ticks,"sampling changed observation time");
    for(int y=0;y<thumb.h;++y)for(int x=0;x<thumb.w;++x)for(int c=0;c<thumb.c;++c)
        check(thumb.at(x,y,c)==full.at(int(int64_t(x)*full.w/thumb.w),int(int64_t(y)*full.h/thumb.h),c),"sampling changed linear pixel");
}
static void floatRgbTiff(const QString& path){
    QFile f(path);check(f.open(QIODevice::WriteOnly),"create float TIFF");
    QDataStream s(&f);s.setByteOrder(QDataStream::LittleEndian);
    const quint16 tags=11;
    const quint32 bits=8+2+12*tags+4,format=bits+6,pixels=format+6;
    s.writeRawData("II",2);s<<quint16(42)<<quint32(8)<<tags;
    auto tag=[&](quint16 key,quint16 type,quint32 count,quint32 value){s<<key<<type<<count<<value;};
    tag(256,4,1,3);tag(257,4,1,2);tag(258,3,3,bits);tag(259,3,1,1);tag(262,3,1,2);
    tag(273,4,1,pixels);tag(277,3,1,3);tag(278,4,1,2);tag(279,4,1,72);tag(284,3,1,1);tag(339,3,3,format);
    s<<quint32(0);for(int i=0;i<3;++i)s<<quint16(32);for(int i=0;i<3;++i)s<<quint16(3);
    for(int i=0;i<18;++i)s<<std::bit_cast<quint32>((i-2)/8.f);
    f.close();const auto image=sms::readImage(path.toStdWString());
    check(image.c==3&&image.p.size()==18,"float TIFF dimensions");
    for(int i=0;i<18;++i)check(image.p[i]==(i-2)/8.f,"float RGB levels changed");
    compare(path,{2,2});
}
int main(){
    try{
        QTemporaryDir dir;check(dir.isValid(),"temporary directory");const auto f=dir.filePath("frame.fits");
        floatRgbTiff(dir.filePath("linear-rgb.tif"));
        for(int bit:{8,16,32,-32,-64}){
            fits(f,bit);for(auto size:{sms::RasterSize{1,1},{9,15},{71,70},{27,13}})compare(f,size);
        }
        fits(f,-32,true);sms::RasterSize original;bool rejected=false;
        try{sms::readImageSampled(f.toStdWString(),nullptr,{1,1},original);}catch(const std::exception&){rejected=true;}
        check(rejected,"thumbnail concealed invalid FITS sample outside displayed area");
        for(bool mono:{false,true}){
            sms::Image image(1207,1101,mono?1:3);
            for(size_t i=0;i<image.p.size();++i)image.p[i]=float((i*3947)%65536)/65535;
            for(bool png:{false,true}){
                const auto path=dir.filePath(QString("%1-%2.").arg(mono).arg(png)+(png?"png":"tif"));
                if(png)sms::writePng(path.toStdWString(),image);else sms::writeTiff(path.toStdWString(),image);
                compare(path,{601,409},&image);compare(path,{2000,1000});
            }
        }
        for(int w=1;w<=65;++w)for(int h=1;h<=71;++h){
            const auto fitted=sms::RasterSize{w,h}.fit({21,17});
            check(QSize(fitted.w,fitted.h)==QSize(w,h).scaled(21,17,Qt::KeepAspectRatio).boundedTo(QSize(w,h)).expandedTo(QSize(1,1)),"thumbnail aspect rounding");
        }
        const auto list=dir.filePath("staging.smslist");
        QFile manifest(list);check(manifest.open(QIODevice::WriteOnly),"image manifest fixture");
        manifest.write("1-1.png\npending.png\n");manifest.close();
        sms::SerReader browsing(list.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
        check(browsing.info.frames==2&&!browsing.info.sourceStamp&&browsing.frame(0).w==1207,"preview touched other frames");
        bool missing=false;try{sms::SerReader processing(list.toStdWString());}catch(const std::exception&){missing=true;}
        check(missing,"full sequence validation skipped missing input");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
