#include "core.h"
#include "native_paths.h"
#include "observation.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QProcess>
#include <iostream>

void ensure(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    try{
        QTemporaryDir dir;ensure(dir.isValid(),"temporary directory");
        const QString exe=pp::workerPath("pp_image");
        auto run=[&](const QStringList& args,bool success=true){
            QProcess p;p.start(exe,args);ensure(p.waitForFinished(30000),"registration timeout");
            if(success && p.exitCode())throw std::runtime_error(p.readAllStandardError().toStdString());
            ensure(success==(p.exitCode()==0),"unexpected registration status");
            return QJsonDocument::fromJson(p.readAllStandardOutput()).object();
        };
        sms::Image reference(156,140);
        for(int y=0;y<reference.h;++y)for(int x=0;x<reference.w;++x){
            const auto xx=(x-77)/54.,yy=(y-69)/49.,r=std::hypot(xx,yy);
            const auto disk=std::clamp((1-r)*11,0.,1.);
            reference.at(x,y)=float(.01+disk*(.46+.10*std::sin(y*.32+x*.03)+.13*std::cos(x*.21-y*.17)+.04*std::sin(y*.57+x*.4)));
        }
        const auto green=dir.filePath("G.fits"),red=dir.filePath("R.fits"),blue=dir.filePath("B.fits");
        const auto shifted=[&](float x,float y,float gain){
            auto out=sms::warpRigid(reference,{-x,-y},0,sms::Resampling::Cubic);for(auto& p:out.p)p*=gain;return out;
        };
        const uint64_t utc=638886534561234567ULL;
        sms::writeFits(green.toStdWString(),reference,sms::referenceObservation({},utc,"fixture"));
        sms::writeFits(red.toStdWString(),shifted(3.25f,-2.5f,.85f),sms::referenceObservation({},utc-10000000,"fixture"));
        sms::writeFits(blue.toStdWString(),shifted(-4.0f,2.f,1.12f),sms::referenceObservation({},utc+10000000,"fixture"));
        const auto single=dir.filePath("aligned.fits");
        auto fit=run({"register",blue,single,"reference",green}).value("alignment").toObject();
        ensure(std::abs(fit["translation_x"].toDouble()-4.)<.2&&std::abs(fit["translation_y"].toDouble()+2.)<.2,"integer translation fit");
        const auto combined=dir.filePath("RGB.fits");
        auto info=run({"rgb-combine",red,combined,"green",green,"blue",blue,"registration","平移到绿色"}).value("alignment").toObject();
        auto rfit=info["red_alignment"].toObject();ensure(rfit["correlation"].toDouble()>.99,"low overlap on a matching channel");
        ensure(std::abs(rfit["translation_x"].toDouble()+3.25)<.25&&std::abs(rfit["translation_y"].toDouble()-2.5)<.25,"fractional translation fit");
        sms::Observation obs;auto cube=sms::readImage(combined.toStdWString(),&obs);
        ensure(obs.ticks==utc&&info["red_utc"].toString()!=info["blue_utc"].toString(),"RGB reference time/provenance lost");
        double sum=0;int n=0;
        for(int y=6;y<reference.h-6;++y)for(int x=6;x<reference.w-6;++x){
            ensure(cube.at(x,y,1)==reference.at(x,y),"registration changed green reference");
            sum+=std::pow(cube.at(x,y,0)/.85-reference.at(x,y),2)+std::pow(cube.at(x,y,2)/1.12-reference.at(x,y),2);n+=2;
        }
        ensure(std::sqrt(sum/n)<.008,"registered channels do not match the reference");
        const auto bad=dir.filePath("rejected.fits");run({"register",blue,bad,"reference",green,"max-shift","1"},false);
        ensure(!QFileInfo::exists(bad),"out-of-range fit published a file");
        const auto flat=dir.filePath("flat.fits");sms::writeFits(flat.toStdWString(),sms::Image(156,140,1,.2f));
        run({"register",flat,bad,"reference",green},false);
        ensure(!QFileInfo::exists(bad),"featureless input produced an alignment");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
