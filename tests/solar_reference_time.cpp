#include "solar_time.h"
#include "solar_error.h"
#include "core.h"
#include "observation.h"
#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtEndian>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool pass,const char* message){
    if(!pass)throw std::runtime_error(message);
}
void save(const QString& path,const QByteArray& bytes){
    QFile file(path);
    check(file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size(),"Could not make test input");
}
void test(){
    QTemporaryDir dir;
    check(dir.isValid(),"No test directory");
    auto file=[&](const QString& name){return dir.filePath(name);};
    const auto manifest=file("ordered.smslist");
    const QStringList names{
        "2026-08-27-0506_1-U-SolarCoronaHa-Sun_Halpha_lapl3_ap800.tif",
        "2026-04-24-0813_3-u-Sun.tif",
        "2026-09-08_16-32-40_太阳_Hα.tif",
        "2026-09-08_16-32-40-U-filter.tif",
        "2026-09-08_16-32-40_UTC.tif",
        "2026-09-08_16-32-40Z.tif",
        "2026-08-27-0506_1-UV.tif",
        "stack.fits",
        "2026-12-05_10-17-52_太阳.fits",
        "untimed.tif"
    };
    for(const auto& name:names)if(name.endsWith(".tif"))save(file(name),{});
    const auto start=sms::parseUtc("2026-04-24T08:12:59Z");
    const auto finish=sms::parseUtc("2026-04-24T08:13:49Z");
    const auto span=sms::spanObservation({},start,finish);
    for(int i:{7,8})sms::writeFits(file(names.at(i)).toStdWString(),sms::Image(4,4),span);
    save(manifest,("# pp-reference 1\n"+names.join('\n')+"\n").toUtf8());
    auto automatic=[&](int index,bool utc=false){return solarReferenceTime(manifest,index,utc).utc;};
    auto local=[](QDate date,QTime time){return QDateTime(date,time,QTimeZone::systemTimeZone()).toUTC();};
    check(solarUtcString(automatic(1))=="2026-08-27T05:06:06Z","FireCapture UTC was shifted to local time");
    // Also detect a lost marker on CI machines whose local zone is already UTC.
    check(solarReferenceTime(manifest,1,false).basis==solarReferenceTime(manifest,5,false).basis
          &&solarReferenceTime(manifest,1,false).basis!=solarReferenceTime(manifest,3,false).basis,
          "FireCapture marker not recognized as explicit UTC");
    check(automatic(1)==automatic(1,true),"FireCapture explicit offset changed with the default timezone");
    check(solarUtcString(automatic(2))=="2026-04-24T08:13:18Z","FireCapture decimal minute or lower-case marker");
    check(automatic(3)==local({2026,9,8},{16,32,40}),"Local filename timezone");
    check(automatic(4)==automatic(3),"A U filter was mistaken for FireCapture UTC");
    check(solarUtcString(automatic(3,true))=="2026-09-08T16:32:40Z","User-selected UTC timezone");
    check(automatic(5)==automatic(3,true)&&automatic(6)==automatic(5),"Explicit UTC or Z marker");
    check(automatic(7)==local({2026,8,27},{5,6,6}),"Unrelated token beginning with U");
    check(solarUtcString(automatic(8))=="2026-04-24T08:13:24Z"&&automatic(8)==automatic(8,true),"FITS midpoint missing");
    check(solarReferenceTime(manifest,8,false).tooltip().contains("DATE-AVG"),"FITS time source not visible");
    check(automatic(9)==local({2026,12,5},{10,17,52}),"FITS fallback overrode a named frame");
    check(!automatic(0).isValid()&&!automatic(10).isValid()&&!automatic(11).isValid(),"Invalid reference accepted");

    const auto recording=file("capture.SER");
    QByteArray ser(178+2*4*4,'\0');
    ser.replace(0,14,"LUCAM-RECORDER");
    for(int offset:{26,30})qToLittleEndian<quint32>(4,ser.data()+offset);
    qToLittleEndian<quint32>(8,ser.data()+34);
    qToLittleEndian<quint32>(2,ser.data()+38);
    qToLittleEndian<quint64>(start,ser.data()+170);
    save(recording,ser);
    auto ref=[&](int i){return solarReferenceTime(recording,i,false).utc;};
    check(solarUtcString(ref(1))=="2026-04-24T08:12:59Z"&&!ref(2).isValid(),"SER start time leaked to later frames");
    ser.append(QByteArray(16,'\0'));
    qToLittleEndian<quint64>(start+10000000ULL,ser.data()+ser.size()-16);
    qToLittleEndian<quint64>(finish,ser.data()+ser.size()-8);
    save(recording,ser);
    check(solarUtcString(ref(1))=="2026-04-24T08:13:00Z"&&solarUtcString(ref(2))=="2026-04-24T08:13:49Z",
          "Indexed SER timestamps did not take precedence");
    check(!ref(3).isValid(),"SER reference out of range");

    const QString missing="ERROR: No full solar disk detected. Select local texture alignment for closeups.";
    const QStringList explicitArgs{"--input",manifest,"--reference","2"};
    const auto hint=solarProcessError(missing,explicitArgs);
    check(hint.contains("第 2 帧")&&hint.contains("完整日面")&&hint.contains("局部相位相关"),
          "Missing reference frame guidance");
    const auto screened=file("screened.smslist");
    save(screened,"# pp-reference 2\n# pp-originals 1 5 9\n");
    const auto mapped=solarProcessError(missing,{"--input",screened});
    check(mapped.contains("原序列第 5 帧")&&mapped.contains("当前第 2 帧"),"Screened reference lost its original number");
    for(const QString& error:{"Reference is outside selected sequence","Reference is outside the sequence"})
        check(solarProcessError(error,explicitArgs).contains("超出当前序列范围"),"Reference range not localized");
    check(solarProcessError("Unrelated error",explicitArgs)=="Unrelated error","Unrelated diagnostic changed");
}
}

int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    try{
        test();
        std::cout<<"Solar reference UTC tests passed\n";
        for(const auto& path:app.arguments().mid(1)){
            const auto first=solarReferenceTime(path,1,false);
            check(first.utc.isValid(),"Could not read optional real-data sequence");
            std::cout<<first.filename.toUtf8().constData()<<" -> "<<solarUtcString(first.utc).toStdString()<<"\n";
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
