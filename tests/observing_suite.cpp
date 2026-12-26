#include "observing.h"
#include "core.h"
#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
using namespace pp::observing;
void require(bool passed,const char* message){if(!passed)throw std::runtime_error(message);}
QDateTime at(const char* date){return QDateTime::fromString(QString::fromLatin1(date),Qt::ISODate);}
bool near(QDateTime value,const char* expected,int seconds){return value.isValid()&&std::abs(value.secsTo(at(expected)))<=seconds;}

void ephemerides(){
    const auto time=at("2024-04-08T18:42:00Z");
    const Site dallas{-96.797,32.777,130};
    const auto solar=disk("Sun",time,dallas);
    require(solar.diameter>1900&&solar.diameter<1940&&solar.latitude< -5&&solar.altitude>60,"solar disk or site geometry");
    const auto phases=plan(Plan::MoonPhases,"Moon",time.addDays(-2),time.addDays(2),dallas);
    require(phases.size()==1&&phases.first().kind=="朔"&&near(phases.first().peak,"2024-04-08T18:21:00Z",180),"new moon timestamp");
    const auto sunrise=plan(Plan::Horizon,"Sun",time.addSecs(-12*3600),time.addSecs(10*3600),dallas);
    require(sunrise.size()==3,"rise, meridian and set");
    const auto twilight=plan(Plan::Twilight,"Sun",time.addSecs(-14*3600),time.addSecs(10*3600),dallas);
    require(twilight.size()==6,"twilight thresholds");
    const auto eclipses=plan(Plan::EclipsesAndTransits,"Sun",time.addDays(-1),time.addDays(1),dallas);
    require(std::any_of(eclipses.begin(),eclipses.end(),[](const auto& e){
        return e.kind=="日全食"&&near(e.peak,"2024-04-08T18:42:00Z",180)&&e.start<e.peak&&e.peak<e.end;
    }),"Dallas totality");
    const auto lunar=plan(Plan::EclipsesAndTransits,"Moon",at("2022-11-08T00:00:00Z"),at("2022-11-09T00:00:00Z"));
    require(std::any_of(lunar.begin(),lunar.end(),[](const auto& e){return e.kind.startsWith("月全食")&&near(e.peak,"2022-11-08T10:59:00Z",180);}),"lunar eclipse");
    const auto transits=plan(Plan::EclipsesAndTransits,"Sun",at("2019-11-11T00:00:00Z"),at("2019-11-12T00:00:00Z"));
    require(std::any_of(transits.begin(),transits.end(),[](const auto& e){
        return e.kind=="行星凌日"&&near(e.start,"2019-11-11T12:35:00Z",100)&&near(e.peak,"2019-11-11T15:20:00Z",100)
               &&near(e.end,"2019-11-11T18:04:00Z",100);
    }),"Mercury catalog contacts");
    const auto venus=plan(Plan::EclipsesAndTransits,"Sun",at("2012-06-05T00:00:00Z"),at("2012-06-07T00:00:00Z"));
    require(std::any_of(venus.begin(),venus.end(),[](const auto& e){return e.target=="金星"&&near(e.peak,"2012-06-06T01:29:00Z",120);}),"Venus transit");
    const auto moon=features("Moon",time);
    require(moon.size()>9000&&featureBodies().size()>40,"offline catalog coverage");
    const auto tycho=std::find_if(moon.begin(),moon.end(),[](const auto& f){return f.name=="Tycho";});
    require(tycho!=moon.end()&&std::abs(tycho->latitude+43.3)<1&&std::abs(std::remainder(tycho->east,360.)+11.2)<1,"Tycho IAU center");
    const auto jupiter=features("Jupiter",at("2026-11-29T00:00:00Z"));
    require(std::any_of(jupiter.begin(),jupiter.end(),[](const auto& f){return f.name=="木星大红斑"&&f.positioned&&f.outline.size()>10;}),"dated GRS");
    const auto regions=solarRegions("I. Regions with Sunspots. Locations Valid at 05/2400Z\nNmbr Location Lo Area Z LL NN Mag Type\n 3998 S12W10 291 80 HAX 01 01 ALPHA\nIA. H-alpha Plages without Spots\n");
    require(regions.size()==1&&regions.first().latitude==-12&&regions.first().east==-291,"NOAA SRS parser");
    const auto view=disk("Jupiter",time);
    // Horizons observer quantities 14 and 17. East longitude, latitude and
    // altitude of the terrestrial station are all zero. Horizons uses geodetic latitude.
    const auto epochDisk=disk("Jupiter",at("2026-11-28T21:51:30.976Z"),{0,0,0});
    const auto geodetic=std::atan(std::tan(epochDisk.latitude*sms::pi/180)/
        (epochDisk.polarRatio*epochDisk.polarRatio))*180/sms::pi;
    require(std::abs(epochDisk.west-157.516373)<.15&&std::abs(geodetic+.401200)<.05&&
            std::abs(epochDisk.poleAngle-22.1540)<.15,"Jupiter observer geometry vs JPL Horizons");
    Feature center;center.east=-view.west;
    center.latitude=view.latitude;
    bool facing=false;const auto fit=project(center,view,&facing);
    require(facing&&std::hypot(fit.x(),fit.y())<1e-6,"observer-facing projection");
    auto preceding=center;preceding.east+=20;
    require(project(preceding,view,&facing).x()>.25&&facing,"east of the sub-observer meridian must project to image right");
    auto following=center;following.east-=20;
    require(project(following,view,&facing).x()<-.25&&facing,"a feature west of the observer meridian must approach from image left");
    const QVector<int> counts{2,4,8,5,1};
    const auto bodies=satelliteBodies();
    for(int i=0;i<bodies.size();++i){
        const auto list=satellites(bodies[i],time,dallas);
        require(list.size()==counts[i],"moon model count");
        for(const auto& m:list)require(std::isfinite(m.x)&&std::isfinite(m.y)&&std::isfinite(m.front)&&std::hypot(m.x,m.y)<100,"moon coordinates");
    }
    const auto events=plan(Plan::SatelliteEvents,"Jupiter",time,time.addDays(2),dallas);
    require(std::any_of(events.begin(),events.end(),[](const auto& e){
        return e.kind.startsWith("过盘")&&e.end>e.start&&e.start.isValid();
    }),"satellite transit search");
    require(std::any_of(events.begin(),events.end(),[](const auto& e){return e.kind.startsWith("影过盘");}),"satellite shadow search");
    bool stopped=false;
    try{plan(Plan::SatelliteEvents,"Jupiter",time,time.addDays(1),dallas,[](int,int){return false;});}
    catch(const std::runtime_error&){stopped=true;}
    require(stopped,"planner cancellation");
}

QJsonObject worker(const QString& exe,const QStringList& args){
    QProcess process;process.start(exe,args);
    if(!process.waitForStarted()||!process.waitForFinished(60000)||process.exitCode())
        throw std::runtime_error(process.readAllStandardError().toStdString());
    const auto data=QJsonDocument::fromJson(process.readAllStandardOutput()).object();
    require(!data.isEmpty(),"worker response");
    return data;
}
QJsonObject object(const QString& path){
    QFile file(path);require(file.open(QIODevice::ReadOnly),"cannot read generated result");
    return QJsonDocument::fromJson(file.readAll()).object();
}

void makeSer(const QString& path,int mode){
    constexpr int w=136,h=92,n=44;
    QFile file(path);require(file.open(QIODevice::WriteOnly),"create SER fixture");
    file.write("LUCAM-RECORDER",14);
    QDataStream stream(&file);stream.setByteOrder(QDataStream::LittleEndian);
    stream<<quint32(0)<<quint32(0)<<quint32(1)<<quint32(w)<<quint32(h)<<quint32(8)<<quint32(n);
    file.write(QByteArray(120,0));
    const quint64 start=sms::parseUtc("2026-11-29T19:00:00.0000000Z");
    stream<<start<<start;
    for(int frame=0;frame<n;++frame){
        QByteArray pixels(w*h,0);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            double gray=150+14*std::sin(.18*x)+8*std::cos(.23*y)+2*(frame%3);
            if(mode==1&&frame>=15&&frame<=26&&std::hypot(x-(10+9*(frame-15)),y-44)<5.3)gray*=.45;
            if(mode==2&&frame>=15&&frame<=20&&std::hypot(x-64,y-44)<5.3)gray*=.45;
            pixels[y*w+x]=char(qRound(gray));
        }
        require(file.write(pixels)==pixels.size(),"write synthetic frame");
    }
    for(int f=0;f<n;++f)stream<<(start+quint64(f)*333333ULL);
    require(stream.status()==QDataStream::Ok,"write synthetic timestamps");
}

void transitPipeline(const QString& exe){
    QTemporaryDir files;require(files.isValid(),"temporary directory");
    for(int mode:{0,1,2}){
        const auto src=files.filePath(QString::number(mode)+".ser"),record=src+".pptransits";
        makeSer(src,mode);
        worker(exe,{"solar-transit-search",src,record,"registration","0"});
        const auto data=object(record);
        const auto hits=data["events"].toArray();
        require(hits.size()==(mode==1?1:0),"moving / stationary / negative fixture");
        if(mode!=1)continue;
        const auto hit=hits.first().toObject();
        require(hit["first"].toInt()==15&&hit["last"].toInt()==26&&hit["detections"].toInt()==12,"candidate frame range");
        require(hit["peak_utc"].toString().startsWith("2026-11-29T19:00:00"),"raw SER timing");
        const auto output=files.filePath("event.ser");
        worker(exe,{"solar-transit-clip",src,output,"source-stamp",data["source_stamp"].toString(),"first","10","last","31"});
        sms::SerReader original(src.toStdWString()),cut(output.toStdWString());
        require(cut.info.frames==22&&cut.timestamp(0)==original.timestamp(10)&&cut.timestamp(21)==original.timestamp(31),"exported clip time and size");
        require(cut.frame(5).p==original.frame(15).p,"lossless clip payload");
    }
}

void jupiterCalibration(const QString& exe,const QTemporaryDir& files){
    const QString utc="2026-11-28T21:51:31Z";
    constexpr double cx=113.4,cy=99.7,r=77.5;
    const auto q=bodyPolarRatio("Jupiter");
    const auto input=files.filePath("Jupiter.fits");
    for(const double angle:{-81.,34.,114.,-41.5,67.25,9.75}){
        const auto a=angle*sms::pi/180.;
        sms::Image image(237,209);
        for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){
            const double u=((x-cx)*std::cos(a)+(y-cy)*std::sin(a))/r;
            const double v=((x-cx)*std::sin(a)-(y-cy)*std::cos(a))/(r*q);
            const double rho=std::hypot(u,v);
            const double limb=std::clamp((1-rho)*r*.7+.5,0.,1.);
            const auto belt=[](double d){return std::exp(-d*d/.002);};
            image.at(x,y)=float(.016+limb*(.33+.28*std::sqrt(std::max(0.,1-rho*rho))-.13*belt(v-.21)-.16*belt(v+.26)+.04*u));
            if(angle!=std::trunc(angle))
                image.at(x,y)+=float(limb*(.02*std::sin(4*x+7*y)+.025*std::cos(.37*x+.71*y)+.045*v));
        }
        const auto name=QString::number(angle);
        const auto src=files.filePath("Jupiter-"+name+".fits");
        sms::writeFits(src.toStdWString(),image);
        const auto measure=[&](const QString& tag,QStringList params){
            return worker(exe,QStringList{"disk-calibration",src,files.filePath(name+tag+".fits"),"target","auto","grid","15"}+params)["geometry"].toObject();
        };
        const auto sky=measure("sky",{"utc",utc,"celestial-north",name});
        const auto relative=measure("relative",{"celestial-north",name});
        for(const auto m:{sky,relative}){
            require(m["limb_residual_px"].isDouble()&&m["limb_residual_px"].toDouble()>=0,
                    "automatically fitted Jupiter should report its limb residual");
            if(m["axis_source"]!="cloud-belts"||std::abs(m["north_clockwise_deg"].toDouble()-angle)>=2)
                std::cerr<<"Jupiter angle "<<angle<<" measured "<<m["north_clockwise_deg"].toDouble()
                         <<" from "<<m["axis_source"].toString().toStdString()<<std::endl;
            require(m["axis_source"]=="cloud-belts"&&std::abs(m["north_clockwise_deg"].toDouble()-angle)<2,
                    "failed to fit rotated belts or resolve their north with the camera");
            require(std::hypot(m["cx"].toDouble()-cx,m["cy"].toDouble()-cy)<1.5&&std::abs(m["equatorial_radius_px"].toDouble()-r)<2,
                    "rotated Jupiter limb location");
        }
        require(relative["grid_reference"]=="relative"&&!relative.contains("central_meridian_west_deg")&&
                sky["grid_reference"]=="planetographic"&&sky.contains("central_meridian_west_deg"),"untimed Jupiter grid invented a longitude");
        // Exercise the rendered overlay independently of its reported angle.
        measure("outline",{"celestial-north",name,"grid","0"});
        const auto mesh=sms::readImage(files.filePath(name+"relative.fits").toStdWString());
        const auto outline=sms::readImage(files.filePath(name+"outline.fits").toStdWString());
        auto hits=[&](double direction){
            int n=0;
            for(int t=-42;t<=42;++t){
                const int x=qRound(cx+t*std::cos(direction)),y=qRound(cy+t*std::sin(direction));
                bool marked=false;
                for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx)
                    marked|=mesh.at(x+dx,y+dy,1)-outline.at(x+dx,y+dy,1)>.025;
                if(marked)++n;
            }
            return n;
        };
        require(hits(a)>79&&hits(a+25*sms::pi/180)<60,"rendered equator must follow the known cloud belts");
        const auto manual=measure("manual",{"utc",utc,"geometry-mode","manual","pa","8"});
        const auto fixed=measure("fixed",{"utc",utc,"geometry-mode","manual","pa","8","cx","113.4","cy","99.7","radius","77.5"});
        require(!fixed.contains("limb_residual_px"),"manual outline reported an automatic residual");
        require(manual["north_clockwise_deg"]==8&&manual["axis_source"]=="manual","belts overrode manual orientation");
        const auto disabled=measure("disabled",{"utc",utc,"fit-jupiter-axis","0"});
        require(disabled["axis_source"]=="camera"&&disabled["north_clockwise_deg"]!=sky["north_clockwise_deg"],"camera orientation override");
    }
    sms::Image smooth(180,180);
    for(int y=0;y<180;++y)for(int x=0;x<180;++x){
        const double d=std::hypot((x-90.)/61,(y-90.)/(61*q));
        smooth.at(x,y)=float(.05+.7*std::sqrt(std::max(0.,1.-d*d)));
    }
    sms::writeFits(input.toStdWString(),smooth);
    auto m=worker(exe,{"disk-calibration",input,files.filePath("smooth.fits"),"target","auto","celestial-north","17"})["geometry"].toObject();
    require(m["axis_source"]=="camera-fallback"&&m["north_clockwise_deg"]==17,"a smooth, unbanded disk reported a belt detection");
}

void planetWindows(const QString& exe,const QTemporaryDir& files,const QString& body){
    QDir root(files.path());require(root.mkdir(body),"timelapse fixture folder");
    QDir inputs(root.filePath(body));
    const auto start=at("2026-11-28T21:51:30Z");
    const auto origin=disk(body,start);
    const bool small=body=="Uranus"||body=="Neptune";
    const double equator=small?8:67;
    std::vector<uint64_t> times;
    for(int i=0;i<7;++i){
        const auto t=start.addSecs(110*i+2*i*i);
        const auto ephemeris=disk(body,t);
        const auto featureX=equator*std::sin((ephemeris.west-origin.west)*sms::pi/180);
        const double cx=99+(i%3)*2,cy=89-i%2;
        sms::Image image(202,180);
        for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){
            const double u=x-cx,v=y-cy;
            const double radius=equator*(i==1&&!small?1.03:1.);
            const double rho=std::hypot(u,v/ephemeris.aspect)/radius;
            const double spot=std::exp(-((u-featureX)*(u-featureX)+(v-6)*(v-6))/5);
            image.at(x,y)=float(.014+std::clamp((1-rho)*equator+.5,0.,1.)*
                (.42+.12*std::sqrt(std::max(0.,1-rho*rho))-.12*std::exp(-std::pow((std::abs(v)-20)/4,2))+.31*spot));
        }
        times.push_back(sms::parseUtc(t.toString(Qt::ISODateWithMs).toStdString()));
        auto observation=sms::referenceObservation({},times.back(),"test UTC");
        if(i==0||i==6)observation=sms::spanObservation({},times.back()-15000001,times.back()+31000002,times.back(),"exposure");
        sms::writeFits(inputs.filePath(QString("%1.fits").arg(i+1)).toStdWString(),image,observation);
    }
    const auto output=root.filePath(body+"-window");
    const auto result=worker(exe,{"derotate-windows",inputs.path(),output,"target","auto","calibration-mode","equatorial",
        "celestial-north",QString::number(origin.poleAngle,'g',12),"window-size","5","output-orientation","north"});
    require(result["frames"]==3&&result["source_frames"]==7&&result["body"]==body,"five-frame window count or detected planet");
    QFile report(QDir(output).filePath("derotation.json"));
    require(report.open(QIODevice::ReadOnly),"per-frame geometry report");
    const auto manifest=QJsonDocument::fromJson(report.readAll()).object();
    const auto emitted=manifest["frames"].toArray(),geometry=manifest["calibrations"].toArray();
    require(geometry.size()==7&&emitted.size()==3&&geometry[0].toObject()["cx"]!=geometry[1].toObject()["cx"],
            "every exposure should have its own disk fit");
    const auto shared=manifest["shared_calibration"].toObject();
    require(manifest["calibration_mode"]=="equatorial"&&shared["arcsec_per_px"].toDouble()>0,"missing shared plate scale");
    require(shared["axis_source"]==(body=="Jupiter"?"sequence-median":"camera-hint"),"wrong source of the common camera angle");
    for(const auto& item:geometry){
        const auto frame=item.toObject();
        require(frame["arcsec_per_px"]==shared["arcsec_per_px"]&&frame["axis_source"]=="shared-camera",
                "one frame deviated from the common plate scale or camera");
        require(std::abs(frame["north_clockwise_deg"].toDouble()+frame["pole_angle_deg"].toDouble()-
                    shared["celestial_north_deg"].toDouble())<1e-10,"camera angle changed between frames");
    }
    for(int i=0;i<3;++i){
        const auto row=emitted[i].toObject();
        require(row["first_frame"]==i+1&&row["reference_frame"]==i+3&&row["last_frame"]==i+5,"window order or center changed");
        const auto expectedMeridian=disk(body,at(sms::utcString(times[i+2]).append("Z").c_str())).west;
        require(std::abs(std::remainder(row["central_meridian_west_deg"].toDouble()-expectedMeridian,360.))<1e-7,
                "window used another planet's ephemeris");
        sms::Observation observation;
        const auto pixels=sms::readImage(QDir(output).filePath(row["file"].toString()).toStdWString(),&observation);
        require(observation.ticks==times[i+2]&&observation.object==body.toStdString(),
                "window output must keep the center exposure timestamp and planet identity");
        const auto begin=sms::utcString(times[i]-(i==0?15000001:0));
        const auto end=sms::utcString(times[i+4]+(i==2?31000002:0));
        const auto checkDates=[&](const sms::Observation& obs){
            const auto contains=[&](const std::string& key,const std::string& expected){
                return std::any_of(obs.cards.begin(),obs.cards.end(),[&](const auto& card){
                    return card.starts_with(key)&&card.find(expected)!=std::string::npos;
                });
            };
            require(contains("DATE-BEG",begin)&&contains("DATE-END",end)&&contains("DATE-AVG",sms::utcString(times[i+2])),
                    "window did not preserve exposure span and center reference");
        };
        checkDates(observation);
        require(row["date_begin"].toString().toStdString()==begin&&row["date_end"].toString().toStdString()==end,
                "window JSON and FITS exposure limits differ");
        if(body=="Jupiter"&&i==1)for(const QString op:{"wavelet","wavelet-layers"}){
            const auto frame=QDir(output).filePath(row["file"].toString());
            const auto masked=root.filePath(op+"-masked.fits"),unmasked=root.filePath(op+"-unmasked.fits");
            const auto args=op=="wavelet"?QStringList{"hfSize","2.4","hfGain","200","lfSize","9","lfGain","48","noise","14"}
                                          :QStringList{"layer-1","50","layer-2","20","layer-3","10"};
            worker(exe,QStringList{op,frame,masked}+args);
            worker(exe,QStringList{op,frame,unmasked,"limb-protection","0"}+args);
            const auto withMask=sms::readImage(masked.toStdWString()),withoutMask=sms::readImage(unmasked.toStdWString());
            const auto canvas=geometry[2].toObject();
            int marks=0,interior=0;
            for(int y=0;y<pixels.h;++y)for(int x=0;x<pixels.w;++x){
                const double r=std::hypot((x-canvas["cx"].toDouble())/canvas["equatorial_radius_px"].toDouble(),
                    (y-canvas["cy"].toDouble())/canvas["apparent_polar_radius_px"].toDouble());
                if(r>=1){
                    require(withMask.at(x,y)==pixels.at(x,y),"masked sharpening changed a sky pixel");
                    if(withoutMask.at(x,y)!=pixels.at(x,y))++marks;
                }
                if(r<.7&&withMask.at(x,y)!=pixels.at(x,y)){
                    require(withMask.at(x,y)==withoutMask.at(x,y),"mask suppressed sharpening in the center");
                    ++interior;
                }
            }
            require(marks>100&&interior>100,"fixture did not exercise both sharpening and limb protection");
            const auto batch=root.filePath(op+"-sharp.smslist"),preview=root.filePath(op+"-preview.png");
            const auto expectedPreview=root.filePath(op+"-expected.png");
            worker(exe,QStringList{"apply-frames",output,batch,"frame-operation",op}+args);
            sms::SerReader sharpened(batch.toStdWString());
            require(sharpened.frame(1).p==withMask.p,"sequence sharpening did not protect the limb");
            checkDates(sms::readObservation(sharpened.imagePath(1)));
            worker(exe,QStringList{"preview",output,preview,"frame","1","effect",op}+args);
            worker(exe,{"preview",masked,expectedPreview});
            require(QImage(preview)==QImage(expectedPreview),"per-frame preview missed the limb mask");
        }
        if(small)continue;
        const auto diskCenter=geometry[2].toObject();
        const int cx=qRound(diskCenter["cx"].toDouble()),cy=qRound(diskCenter["cy"].toDouble());
        auto peakX=cx;float peak=0;
        for(int x=cx-5;x<=cx+25;++x)if(pixels.at(x,cy+6)>peak){peak=pixels.at(x,cy+6);peakX=x;}
        const auto expected=equator*std::sin((row["central_meridian_west_deg"].toDouble()-origin.west)*sms::pi/180);
        require(std::abs(peakX-cx-expected)<2&&peak>.73,"sliding derotation smeared or reversed the moving detail");
    }
}

void calibration(const QString& exe){
    QTemporaryDir files;require(files.isValid(),"temporary disk fixture");
    jupiterCalibration(exe,files);
    for(const auto* body:{"Jupiter","Mars","Uranus","Neptune"})planetWindows(exe,files,body);
    const auto input=files.filePath("Moon.fits"),output=files.filePath("overlay.fits");
    sms::Image image(320,260);
    for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){
        const auto d=std::hypot(x-147.,y-123.);
        image.at(x,y)=float(.03+.65*std::clamp(84.5-d,0.,1.));
    }
    sms::writeFits(input.toStdWString(),image);
    const auto result=worker(exe,{"disk-calibration",input,output,"target","Moon","utc","2024-04-08T18:42:00Z"});
    const auto m=result["geometry"].toObject();
    require(std::abs(m["cx"].toDouble()-147)<1.5&&std::abs(m["cy"].toDouble()-123)<1.5,"auto limb center");
    require(std::abs(m["equatorial_radius_px"].toDouble()-84)<1.5&&m["arcsec_per_px"].toDouble()>0,"auto limb radius and plate scale");
    require(QFile::exists(output+".geometry.json")&&sms::readImage(output.toStdWString()).c==3,"annotated FITS and geometry record");
    const auto gridded=files.filePath("gridded.fits");
    auto g=worker(exe,{"disk-calibration",input,gridded,"target","Moon","utc","2024-04-08T18:42:00Z","grid","15"})["geometry"].toObject();
    require(g["cx"]==m["cx"]&&g["equatorial_radius_px"]==m["equatorial_radius_px"]&&g["grid_spacing_deg"]==15,
            "grid changed the measured disk");
    const auto overlay=sms::readImage(output.toStdWString()),mesh=sms::readImage(gridded.toStdWString());
    int interior=0;
    for(int y=60;y<185;++y)for(int x=85;x<210;++x)
        if(std::hypot(x-147.,y-123.)<60&&mesh.at(x,y)!=overlay.at(x,y))++interior;
    require(interior>200,"graticule missing from the disk interior");
    auto values=QStringList{"cx","147","cy","123","radius","84","ratio",".92","pa","11","latitude","-3","grid","15"};
    const auto old=files.filePath("legacy.fits"),combined=files.filePath("manual.fits");
    worker(exe,QStringList{"diskgrid",input,old}+values);
    const auto hand=worker(exe,QStringList{"disk-calibration",input,combined,"geometry-mode","manual"}+values)["geometry"].toObject();
    require(sms::readImage(old.toStdWString()).p==sms::readImage(combined.toStdWString()).p&&hand["north_clockwise_deg"]==11,
            "untimed legacy grid must preserve manual parameters and pixels");
    const auto frames=files.filePath("input.smslist"),batch=files.filePath("output.smslist");
    const auto moved=files.filePath("Moon2.fits"),movedGrid=files.filePath("moved-grid.fits");
    sms::writeFits(moved.toStdWString(),sms::warpRigid(image,{10,-4},0));
    const auto movedGeometry=worker(exe,{"disk-calibration",moved,movedGrid,"target","Moon","utc","2024-04-08T18:42:00Z","grid","15"})["geometry"].toObject();
    require(std::abs(movedGeometry["cx"].toDouble()-137)<1.5&&std::abs(movedGeometry["cy"].toDouble()-127)<1.5,"second disk was not recentered");
    QFile list(frames);require(list.open(QIODevice::WriteOnly),"disk sequence fixture");list.write("Moon.fits\nMoon2.fits\n");list.close();
    worker(exe,QStringList{"apply-frames",frames,batch,"frame-operation","disk-calibration","grid","15","target","Moon","utc","2024-04-08T18:42:00Z"});
    sms::SerReader movie(batch.toStdWString());
    require(movie.info.frames==2&&movie.frame(0).p==mesh.p&&movie.frame(1).p==sms::readImage(movedGrid.toStdWString()).p,
            "framewise disk grid did not follow the moving disk");
    const auto direct=files.filePath("preview.bmp"),expected=files.filePath("expected.bmp");
    worker(exe,{"preview",input,direct,"effect","disk-calibration","grid","15","target","Moon","utc","2024-04-08T18:42:00Z"});
    worker(exe,{"preview",gridded,expected});
    const auto pixels=[](const QString& path){return QImage(path).convertToFormat(QImage::Format_RGB32);};
    const auto reference=pixels(expected);
    require(!reference.isNull()&&pixels(direct)==reference,"preview and applied grid pixels differ");
    const auto recipe=files.filePath("recipe.json"),pipeline=files.filePath("pipeline.bmp");
    QJsonArray steps{QJsonObject{{"id","extract-channel"},{"values",QJsonObject{{"channel","亮度"}}}},
                     QJsonObject{{"id","disk-calibration"},{"values",QJsonObject{{"target","auto"},{"utc","2024-04-08T18:42:00Z"},{"grid",15}}}}};
    QFile recipeFile(recipe);require(recipeFile.open(QIODevice::WriteOnly),"write grid pipeline");
    recipeFile.write(QJsonDocument(steps).toJson());recipeFile.close();
    worker(exe,{"preview",input,pipeline,"pipeline",recipe});
    require(pixels(pipeline)==reference,"pipeline lost the original observation body");
    const auto ringInput=files.filePath("saturn.fits"),ringOutput=files.filePath("saturn-overlay.fits");
    sms::Image ringed(350,240);
    const auto utc=at("2026-11-28T14:27:56Z");
    const auto saturn=disk("Saturn",utc);
    const double q=saturn.aspect,a=.23,c=std::cos(a),s=std::sin(a);
    const double ringAspect=std::max(.06,std::abs(std::sin(saturn.latitude*sms::pi/180)));
    for(int y=0;y<ringed.h;++y)for(int x=0;x<ringed.w;++x){
        const double u=(c*(x-170)+s*(y-117))/61,v=(s*(x-170)-c*(y-117))/61;
        const auto globe=std::hypot(u,v/q),rings=std::hypot(u,v/ringAspect);
        ringed.at(x,y)=globe<1?.53f:rings>1.28&&rings<2.28?.68f:.015f;
    }
    sms::writeFits(ringInput.toStdWString(),ringed);
    const auto result2=worker(exe,{"disk-calibration",ringInput,ringOutput,"target","Saturn","utc",utc.toString(Qt::ISODate),
                                  "view","叠印卫星与影点"});
    const auto m2=result2["geometry"].toObject();
    require(m2["ring_axis_fit"].toBool()&&std::abs(m2["cx"].toDouble()-170)<3&&std::abs(m2["cy"].toDouble()-117)<3,
            "ringed Saturn disk center");
    require(std::abs(m2["equatorial_radius_px"].toDouble()-61)<3&&std::abs(m2["north_clockwise_deg"].toDouble()-a*180/sms::pi)<4,
            "Saturn body radius and ring axis");
    sms::Image distant(350,240);
    for(int y=0;y<distant.h;++y)for(int x=0;x<distant.w;++x){
        const double u=(c*(x-180)+s*(y-120))/16,v=(s*(x-180)-c*(y-120))/16;
        const auto rings=std::hypot(u,v/ringAspect);
        distant.at(x,y)=std::hypot(u,v/q)<1?.53f:rings>1.28&&rings<2.28?.68f:.015f;
    }
    const auto farInput=files.filePath("distant.fits");
    sms::writeFits(farInput.toStdWString(),distant);
    const auto farGlobe=worker(exe,{"diskgrid",farInput,files.filePath("distant-grid.fits"),
            "ratio",QString::number(q,'g',14),"body","土星近似"})["geometry"].toObject();
    require(!farGlobe["small_disk_fit"].toBool()&&std::abs(farGlobe["equatorial_radius_px"].toDouble()-16)<2&&
            std::abs(farGlobe["cx"].toDouble()-180)<1.5,"distant ringed globe must keep the dedicated Saturn fit");
    for(const auto& op:{QString("diskgrid"),QString("derotate")}){
        const auto record=worker(exe,{op,ringInput,files.filePath(op+".fits"),"ratio",QString::number(q,'g',14),
            "pa","17","cx","168","minutes","2","body","土星近似"})["geometry"].toObject();
        require(record["cx"].toDouble()==168&&record["north_clockwise_deg"].toDouble()==17,"manual coordinates and north angle");
        require(std::abs(record["cy"].toDouble()-117)<3&&std::abs(record["equatorial_radius_px"].toDouble()-61)<3,
                "measurement and derotation should fit Saturn's globe inside its rings");
    }
}
}

int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    try{
        const auto args=app.arguments();
        if(args.value(1)=="ephemerides")ephemerides();
        else if(args.value(1)=="transit")transitPipeline(args.value(2));
        else if(args.value(1)=="disk")calibration(args.value(2));
        else return 2;
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
