#include "catalog.h"
#include "script_workflow.h"
#include "core.h"
#include <QCoreApplication>
#include <QSize>
#include <QDir>
#include <QDataStream>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <iostream>
#include <memory>

static void require(bool ok,const QString& msg){if(!ok)throw std::runtime_error(msg.toStdString());}
// Neutral defaults can make an ignored control indistinguishable from a correct operation.
static QVariantMap effectProbe(const QString& id){
    static const QMap<QString,QVariantMap> probes{
        {"panel-swap",{{"order","BGR"}}},
        {"panel-canvas",{{"left",4},{"bottom",3},{"fill","复制边缘"}}},
        {"panel-perspective",{{"x1",3},{"y2",2}}},
        {"panel-clone",{{"x1",36},{"y1",36},{"x2",10},{"y2",8},{"radius",4}}},
        {"panel-arithmetic",{{"operation","乘"},{"value",.75}}},
        {"panel-kernel",{{"k22",.5},{"offset",.1}}},
        {"menu-rotate",{{"angle",90}}},
        {"menu-translate",{{"x",2},{"y",-1}}},
        {"menu-rgb-gain",{{"red",1.2},{"green",.85},{"blue",.7}}},
        {"menu-saturation",{{"saturation",0}}},
        {"astro-hsl",{{"hue",30},{"sat",12}}}
    };
    return probes.value(id);
}
static void checkEffect(const QString& id,const sms::Image& src,const sms::Image& dst){
    for(int y=0;y<src.h;++y)for(int x=0;x<src.w;++x)for(int c=0;c<src.c;++c){
        const float v=src.at(x,y,c);
        double expected;
        if(id=="panel-swap")expected=src.at(x,y,2-c);
        else if(id=="panel-canvas")expected=src.at(std::max(0,x-4),y,c);
        else if(id=="panel-arithmetic")expected=.75*v;
        else if(id=="panel-kernel")expected=.5*v+.1;
        else if(id=="menu-rotate")expected=src.at(y,src.h-1-x,c);
        else if(id=="menu-translate"&&x>=2&&y+1<src.h)expected=src.at(x-2,y+1,c);
        else if(id=="menu-rgb-gain")expected=v*(c==0?1.2:c==1?.85:.7);
        else if(id=="menu-saturation")expected=.2126*src.at(x,y,0)+.7152*src.at(x,y,1)+.0722*src.at(x,y,2);
        else if(id=="panel-clone"&&x==10&&y==8)expected=src.at(36,36,c);
        else continue;
        if(std::abs(dst.at(x,y,c)-expected)>1e-5)
            throw std::runtime_error(QString("%1 wrong pixel (%2,%3,%4): expected %5 got %6")
                .arg(id).arg(x).arg(y).arg(c).arg(expected).arg(dst.at(x,y,c)).toStdString());
    }
}
static void checkFilterEdges(const QDir& root,const QString& directory);
static void checkScriptEffects(){
    auto stackArgs=[](const QString& id,const QVariantMap& values){
        return argumentsFor(*findTool(id),"capture.ser","out",values);
    };
    require(stackArgs("analyze",{}).contains("--global-quality"),"ranking-only analysis computes unused AP scores");
    for(const auto& id:{"stack","drizzle"}){
        require(stackArgs(id,{{"percent",100}}).contains("--global-quality"),"whole-stack AP score pass not skipped");
        require(!stackArgs(id,{{"percent",20}}).contains("--global-quality")&&
                !stackArgs(id,{{"percent",100},{"extra-percentages","25"}}).contains("--global-quality"),
                "AP-local frame selection lost for partial stack");
    }
    auto recipe=storeSteps({{findTool("menu-gaussian"),{{"sigma",1.75},{"sequence-output","浮点 FITS 序列"}}},
                            {findTool("rl"),{{"iterations",33}}},
                            {findTool("menu-median"),{{"radius",2}}}});
    auto muted=recipe[1].toMap();muted["enabled"]=false;muted["label"]="暂时关闭";recipe[1]=muted;
    auto allMuted=recipe;
    for(auto& entry:allMuted){auto row=entry.toMap();row["enabled"]=false;entry=row;}
    const auto nested=storeSteps({{findTool("script-preprocess"),{}}});
    require(!validSolarDetailRecipe(nested)&&!validSolarDetailRecipe(storeSteps({{findTool("wj-macro"),{}}})),
            "nested scripts accepted as post effects");
    for(const QString id:{"script-as4","script-preprocess","script-derotation"}){
        const auto* tool=findTool(id);
        require(tool&&hasScriptPostSteps(*tool),id+" missing post-steps");
        QVariantMap settings;
        if(id=="script-derotation")settings={{"green","g.fits"},{"blue","b.fits"}};
        if(id=="script-as4")settings={{"scale","1.5"},{"selection","全局排名选帧"}};
        const auto old=workflowStages({tool,settings});
        settings["post-steps"]=allMuted;
        const auto bypassed=workflowStages({tool,settings});
        settings["post-steps"]=recipe;
        const auto saved=QJsonDocument::fromVariant(storeSteps({{tool,settings}})).toVariant().toList();
        const auto restored=restoreSteps(saved);
        require(restored.size()==1&&restored.front().values["post-steps"].toList()[1].toMap()["label"]=="暂时关闭",
                id+" lost effect label on JSON round trip");
        const auto stages=workflowStages(restored.front());
        require(!old.isEmpty()&&old.size()==bypassed.size()&&stages.size()==old.size()+2,id+" incorrect effect count");
        for(int i=0;i<old.size();++i){
            for(const auto* stage:{&stages[i],&bypassed[i]}){
                require(stage->process.tool==old[i].process.tool&&stage->process.values==old[i].process.values&&
                        stage->forwardReport==old[i].forwardReport,id+" changed pre-existing stages");
            }
        }
        const auto& first=stages[old.size()].process;
        const auto& last=stages.last().process;
        require(first.tool->id=="menu-gaussian"&&first.values["sigma"].toDouble()==1.75&&
                last.tool->id=="menu-median"&&last.values["radius"].toInt()==2,id+" wrong order or parameter snapshot");
        if(id=="script-preprocess")require(first.values["sequence-output"]=="16 位 SER"&&last.values["sequence-output"]=="16 位 SER",
                                            "preprocessing lost recording output");
        if(id=="script-as4")require(old.last().process.tool->id=="drizzle","effects must come after drizzle");
        if(id=="script-derotation")require(old.last().process.tool->id=="rgb-combine","effects must come after RGB assembly");
        settings["post-steps"]=nested;require(workflowStages({tool,settings}).isEmpty(),id+" recursive recipe executed");
    }
    for(const QString id:{"imppg-original","wj-macro"}){
        const auto* tool=findTool(id);
        require(tool&&hasScriptPostSteps(*tool),id+" missing post-steps");
        const auto before=argumentsFor(*tool,"input","output",{});
        const auto mutedArgs=argumentsFor(*tool,"input","output",{{"post-steps",allMuted}});
        require(before==mutedArgs&&!before.contains("post-steps"),id+" altered legacy arguments");
        require(workflowStages({tool,{{"post-steps",recipe}}}).size()==1,id+" image workflow ran twice");
    }
}
static QByteArray run(const QString& directory,const QString& program,const QStringList& args) {
    QProcess proc;
    proc.start(QDir(directory).filePath(program+".exe"),args);
    require(proc.waitForFinished(60000),program+" timed out");
    require(proc.exitStatus()==QProcess::NormalExit&&proc.exitCode()==0,
        program+" "+args.value(0)+" "+QString::fromUtf8(proc.readAllStandardError()).right(1200));
    return proc.readAllStandardOutput();
}
static QDir solarPair(const QDir& scratch,const QString& sun){
    require(scratch.mkdir("solar"),"solar fixture directory");
    QDir solar(scratch.filePath("solar"));auto disk=sms::readImage(sun.toStdWString());
    const double scale=std::min(1.,512./std::max(disk.w,disk.h));disk=sms::resize(disk,int(disk.w*scale),int(disk.h*scale));
    sms::writeFits(solar.filePath("0.fits").toStdWString(),disk);
    sms::writeFits(solar.filePath("1.fits").toStdWString(),sms::warpRigid(disk,{3,-2},0));
    return solar;
}
static int observedNative(const QStringList& args,const QDir& scratch){
    require(args.size()==5,"expected RGB image, planetary recording, and solar image");
    const auto rgb=args[2],recording=args[3],sun=args[4],bin=QCoreApplication::applicationDirPath();
    auto reader=sms::SerReader(recording.toStdWString());std::vector<uint32_t> indices;
    for(uint32_t i=0;i<std::min(16u,reader.info.frames);++i)indices.push_back(i);
    const auto sequence=scratch.filePath("capture.ser");reader.exportSer(sequence.toStdWString(),indices);
    const auto solar=solarPair(scratch,sun);
    auto fixture=[&](const QString& name,const QByteArray& content){QFile file(scratch.filePath(name));require(file.open(QIODevice::WriteOnly)&&file.write(content)==content.size(),name);return file.fileName();};
    const auto curve=fixture("tone.xml","<imppg><tone_curve smooth='true'>0;0;.5;.6;1;1;</tone_curve></imppg>");
    const auto script=fixture("process.lua","local im=imppg.load_image(PP_INPUT); im:multiply(1.1);return im");
    const auto macro=fixture("steps.json",R"([{"id":"menu-invert","values":{}},{"id":"menu-invert","values":{}}])");
    int failures=0,count=0;
    for(const auto& t:catalog()){
        if(!QStringList{"as4","astro","pipp","imppg","registax","wj"}.contains(t.id.section('-',0,0))||t.id=="wj-measurement-time")continue;
        ++count;try{
            QString input=t.input==Input::Image?rgb:sequence;QVariantMap params;
            if(t.input==Input::Folder)input=solar.path();
            if(t.id=="imppg-original")params["preset"]=script;
            if(t.id=="imppg-channel-settings")params["r"]=curve;
            if(t.id=="wj-macro")params["preset"]=macro;
            if(t.command=="derotate-stack")params["interval"]=1;
            if(t.id=="pipp-original"){params["overexposed"]=-1;params["minsize"]=10;}
            if(t.id=="pipp-aoi"||t.id=="pipp-anchor"){
                params["x"]=reader.info.w/2-32;params["y"]=reader.info.h/2-32;params["width"]=64;params["height"]=64;
                params["aoi-width"]=96;params["aoi-height"]=96;
            }
            require(scratch.mkdir(t.id),"job directory");auto out=outputPath(t,scratch.filePath(t.id),input);
            const auto bytes=run(bin,engineName(t.engine),argumentsFor(t,input,out,params));
            require(QFileInfo::exists(out),"missing result");
            if(t.command=="stack")out=QJsonDocument::fromJson(bytes).object()["outputs"].toArray().first().toObject()["file"].toString();
            if(QFileInfo(out).isDir()||out.endsWith(".ser")){
                sms::SerReader result(out.toStdWString());require(result.info.frames>0,"empty output sequence");
                auto first=result.frame(0);require(!first.empty(),"unreadable output frame");
            }else{
                auto result=sms::readImage(out.toStdWString());require(!result.empty()&&std::all_of(result.p.begin(),result.p.end(),[](float v){return std::isfinite(v);}),"invalid pixels");
            }
            std::cout<<"PASS "<<t.id.toStdString()<<std::endl;
        }catch(const std::exception& e){++failures;std::cerr<<"FAIL "<<t.id.toStdString()<<" "<<e.what()<<std::endl;}
    }
    std::cout<<count-failures<<"/"<<count<<" observed native routes"<<std::endl;return failures?1:0;
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    try{
        checkScriptEffects();
        QTemporaryDir tmp;require(tmp.isValid(),"temporary directory");
        if(app.arguments().value(1)=="--observed-native")return observedNative(app.arguments(),QDir(tmp.path()));
        QDir root(tmp.path());
        const auto archiveBody=app.arguments().value(1)=="--recording"?observationBody(app.arguments().value(2)):QString();
        const auto seqName=archiveBody+"序列";require(root.mkdir(seqName),"sequence fixture directory");QDir seq(root.filePath(seqName));
        const auto bayerFile=root.filePath("bayer.ser");
        QFile bayer(bayerFile);require(bayer.open(QIODevice::WriteOnly),"Bayer fixture");
        QDataStream ser(&bayer);ser.setByteOrder(QDataStream::LittleEndian);
        ser.writeRawData("LUCAM-RECORDER",14);ser<<quint32(0)<<quint32(8)<<quint32(0)<<quint32(72)<<quint32(72)<<quint32(16)<<quint32(8);
        ser.writeRawData(QByteArray(136,'\0').constData(),136);
        std::unique_ptr<sms::SerReader> archive;
        QString solarFrames;
        if(app.arguments().value(1)=="--recording"){
            require(app.arguments().size()==4,"expected a color planetary recording and a full solar disk image");
            archive=std::make_unique<sms::SerReader>(app.arguments().value(2).toStdWString());
            require(archive->info.frames>=8,"at least eight real frames required");
            solarFrames=solarPair(root,app.arguments()[3]).path();
        }
        sms::Image im(72,72,3);
        for(int k=0;k<8;++k){
            for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x){
                const bool inside=std::hypot(x-36-(k%3),y-35)<24;
                float v=inside?float(.45+.18*std::sin(.53*y)+.08*std::cos(.41*x)):.01f;
                for(int c=0;c<3;++c)im.at(x,y,c)=v*(1-.2f*c);
            }
            auto input=im;
            if(archive){
                const auto full=archive->frame(k);
                const double scale=72./std::max(full.w,full.h);
                const auto small=sms::resize(full,std::max(1,qRound(full.w*scale)),std::max(1,qRound(full.h*scale)));
                input=sms::Image(72,72,small.c);
                for(int y=0;y<small.h;++y)for(int x=0;x<small.w;++x)for(int c=0;c<small.c;++c)
                    input.at((72-small.w)/2+x,(72-small.h)/2+y,c)=small.at(x,y,c);
            }
            require(input.c==3,"this test requires a color or Bayer recording");
            for(int y=0;y<72;++y)for(int x=0;x<72;++x)
                ser<<quint16(std::round(std::clamp(input.at(x,y,sms::bayerChannel(8,x,y)),0.f,1.f)*65535));
            sms::writeTiff(seq.filePath(QString("%1.tif").arg(k)).toStdWString(),input);
        }
        const quint64 epoch=638886534561234567ULL;
        const std::array<int,8> delays{0,350000,230000,920000,1170000,3640000,4790000,5234567};
        for(auto delay:delays)ser<<quint64(epoch+delay);
        bayer.close();
        sms::Image dark(72,72,1,.03f);dark.at(20,24)=.8f;
        auto darkFile=root.filePath("暗场.tif");sms::writeTiff(darkFile.toStdWString(),dark);
        auto rgbFile=seq.filePath("0.tif");
        const bool legacy=app.arguments().value(1)=="--legacy-engines";
        const QString directory=(legacy||app.arguments().value(1)=="--engines")?QFileInfo(app.arguments().value(2)).absoluteFilePath():QCoreApplication::applicationDirPath();
        const auto rawSer=root.filePath("original.ser"),segmentPlan=root.filePath("test.ppsegments");
        const auto red=root.filePath("red.fits"),green=root.filePath("green.fits"),blue=root.filePath("blue.fits");
        if(!legacy){
            checkFilterEdges(root,directory);
            auto balance=[&](QString name,float r,float g,float b,bool unchanged){
                sms::Image source(23,19,3);
                for(size_t i=0;i<source.p.size();i+=3){
                    source.p[i]=r;source.p[i+1]=g;source.p[i+2]=b;
                }
                const auto in=root.filePath(name+".fits"),out=root.filePath(name+"-balanced.fits");
                sms::writeFits(in.toStdWString(),source);
                run(directory,"pp_image",{"imppg-awb",in,out});
                const auto result=sms::readImage(out.toStdWString());
                if(unchanged)require(result.p==source.p,name+" auto white balance changed incomplete RGB");
                else for(auto v:result.p)require(std::abs(v-g)<g*1e-5f,name+" auto white balance changed neutral reference");
            };
            balance("absent-green",.25f,0,.1f,true);
            balance("near-zero-red",1e-10f,.25f,.1f,true);
            balance("negative-blue",.25f,.13f,-.01f,true);
            balance("faint-rgb",2e-9f,4e-9f,1e-9f,false);
            balance("gray-card",.25f,.1f,.4f,false);
            run(directory,"sms_cli",{"export-ser",seq.path(),"--output",rawSer});
            run(directory,"pp_image",{"segment-plan",rawSer,segmentPlan,"seconds","1.5","fps","2"});
            for(auto [name,file]:{std::pair{QString("红"),red},std::pair{QString("绿"),green},std::pair{QString("蓝"),blue}})
                run(directory,"pp_image",{"extract-channel",rgbFile,file,"channel",name});
            const auto weighted=root.filePath("weighted.fits");
            run(directory,"pp_image",{"rgb-combine",red,weighted,"green",green,"blue",blue,"red-gain","1.25","green-gain","0.8","blue-gain","0.5"});
            const auto original=sms::readImage(rgbFile.toStdWString()),mixed=sms::readImage(weighted.toStdWString());
            const float gains[]{1.25f,.8f,.5f};
            for(size_t pixel=0;pixel<original.p.size();++pixel)
                require(std::abs(mixed.p[pixel]-original.p[pixel]*gains[pixel%3])<1e-6f,"RGB channel gain did not stay with its channel");
            auto listFor=[&](const QString& plane){
                QFile list(plane+".smslist");require(list.open(QIODevice::WriteOnly),"channel sequence fixture");
                const auto line=QFileInfo(plane).fileName().toUtf8()+'\n';
                require(list.write(line+line)==line.size()*2,"save channel sequence fixture");return list.fileName();
            };
            const auto redList=listFor(red),greenList=listFor(green),blueList=listFor(blue);
            const auto combined=root.filePath("weighted.smslist");
            run(directory,"pp_image",{"apply-frames",redList,combined,"frame-operation","rgb-combine","green",greenList,"blue",blueList,
                "red-gain","1.25","green-gain","0.8","blue-gain","0.5"});
            sms::SerReader reconstructed(combined.toStdWString());
            require(reconstructed.info.frames==2&&reconstructed.frame(1).p==mixed.p,"matching three channel recordings changed weighted pixels");
        }
        const bool auditAll=archive&&qEnvironmentVariableIntValue("PP_TEST_CONTINUE")==1;
        int failures=0;
        for(auto& t:catalog())try{
            require(engineName(t.engine)!="pp_original"&&std::none_of(t.fields.begin(),t.fields.end(),[](const Field& f){return f.key=="exe";}),"unexpected external engine or executable selector");
            if(t.id=="derotate-windows"||t.id=="derotation-calibrate"||t.id=="derotate-combine")continue; // Timed stills are covered by the planetary tests.
            if(legacy&&(t.id.startsWith("as4-")||t.id.startsWith("imppg-")||t.id.startsWith("astro-")||t.id.startsWith("registax-")||t.id.startsWith("wj-")||t.id.startsWith("pipp-")))continue;
            if(legacy && (t.id=="cfa-drizzle"||t.id=="sigma-stack"||t.id=="multi-stack"||t.id=="as3-stack"))continue;
            if(legacy&&((t.group==findTool("diskgrid")->group||t.id=="wj-macro"||t.id=="panel-polarization")||t.id=="extract-frame"||t.id=="extract-channel"||t.id=="autostf"||t.id=="ranked-export"||t.id=="rgb-shift"||t.id=="lrgb"||t.id=="wavelet-layers"||t.id=="register"||t.id=="rgb-combine"||t.id.startsWith("segment-")))continue;
            const auto probe=legacy?QVariantMap{}:effectProbe(t.id);
            QVariantMap p=probe;auto input=t.input==Input::Image?rgbFile:seq.path();
            if(archive&&(t.id=="limb-stabilize"||t.id=="imppg-limb"))input=solarFrames;
            if(archive&&t.id=="planet-screen"&&qEnvironmentVariableIntValue("PP_TEST_ALLOW_CLIPPED")==1){
                std::cout<<"TEST OPTION planet-screen max-saturated=-1"<<std::endl;
                p["max-saturated"]=-1;
            }
            if(archiveBody=="Saturn"&&t.command.startsWith("derotate"))p["body"]="土星近似";
            if(legacy&&(t.id.startsWith("panel-")||t.id.startsWith("drift-")||t.id=="longitude-rate"||t.id=="intensity-profile"))continue;
            if(t.id=="panel-polarization"){
                input=red;
                for(int i=2;i<=6;++i)p["plane"+QString::number(i)]=red;
            }
            if(t.id=="panel-psf-apply"){
                sms::Image kernel(3,3,1);kernel.at(1,1)=1;
                const auto file=root.filePath("psf.fits");sms::writeFits(file.toStdWString(),kernel);p["psf-file"]=file;
            }
            if(t.id=="drift-pair"){
                p["second"]=rgbFile;p["projection"]="原始盘面";p["time-mode"]="手动间隔";p["band-deg"]=15;p["map-width"]=128;
                for(const QString prefix:{"d1-","d2-"}){p[prefix+"cx"]=36;p[prefix+"cy"]=35;p[prefix+"radius"]=24;}
            }
            if(t.id=="drift-track")p["track-points"]="[[0,357],[4,1],[8,5]]";
            if(t.id=="satellite-offset"){p["x1"]=36;p["y1"]=35;p["x2"]=20;p["y2"]=11;p["scale"]=.2;}
            if(t.id=="drift-average"||t.id=="drift-chart"){
                for(int i=0;i<2;++i){
                    const auto path=root.filePath(QString("pair-%1.drift.json").arg(i));QFile json(path);require(json.open(QIODevice::WriteOnly),"drift fixture");
                    json.write(QJsonDocument(QJsonObject{{"format","planetprocessing-drift-1"},{"kind","pair"},{"target","木星"},{"system","III"},{"band_deg",5},
                        {"first",QString::number(i)},{"second","later"},{"rows",QJsonArray{QJsonObject{{"latitude",2.5},{"degrees_per_day",3+i}}}}}).toJson());
                    if(i==0)p["report"]=path;else p["more-records"]=QString::fromUtf8(QJsonDocument(QJsonArray{path}).toJson(QJsonDocument::Compact));
                }
            }
            if(t.id=="wj-measurement-time"){
                p["measurement"]=root.filePath("observation.ims.xml");
                QFile xml(p["measurement"].toString());require(xml.open(QIODevice::WriteOnly),"measurement XML");
                xml.write("<WinJUPOS><ImageMeasurementSettings><FileName>"+QFileInfo(input).fileName().toUtf8()+"</FileName><JulianDateUT>2451545.0</JulianDateUT></ImageMeasurementSettings></WinJUPOS>");
            }
            if(t.id=="crop"){
                if(legacy)continue;
                p["crop-x"]=3;p["crop-y"]=7;p["crop-width"]=11;p["crop-height"]=13;
            }
            if(t.id=="banding"){
                if(legacy)continue;
                auto stripes=im;
                for(int y=0;y<stripes.h;++y)for(int x=0;x<stripes.w;++x)for(int c=0;c<3;++c)
                    stripes.at(x,y,c)+=float(.005*(y%5)+.007*(x%4));
                input=root.filePath("stripes.fits");sms::writeFits(input.toStdWString(),stripes);
                p["direction"]="先横后纵";p["baseline"]="固定背景";p["level"]=.02;p["percentile"]=0;
            }
            if(t.id=="range"){p["first"]=1;p["last"]=6;p["step"]=2;}
            if(t.id=="extract-frame")p["number"]=3;
            if(t.id=="cfa-drizzle"){input=bayerFile;p["percent"]=100;p["stack-output"]="浮点 FITS（含可用 UTC）";}
            if(t.id=="sigma-stack"){p["percent"]=100;p["transparency-recovery"]="启用";}
            if(t.id=="multi-stack"){p["percent"]=25;p["percent-2"]=50;p["percent-3"]=25;p["percent-4"]=0;}
            if(t.id=="as3-stack"){
                p["as3"]=root.filePath("replay.as3");
                run(directory,"sms_cli",{"save-as3",input,"--output",p["as3"].toString(),"--percent","75","--ap-size","32"});
                p["stack-output"]="浮点 FITS（含可用 UTC）";
            }
            if(t.id=="extract-channel")p["channel"]="蓝";
            if(t.id=="lrgb")p["luma"]=darkFile;
            if(t.id=="register")p["reference"]=rgbFile;
            if(t.id=="difference"){
                if(legacy)continue;
                input=root.filePath("compare.fits");auto changed=sms::readImage(rgbFile.toStdWString());
                changed.at(30,31,1)-=.2f;sms::writeFits(input.toStdWString(),changed);
                p["reference"]=rgbFile;p["gain"]=2;
            }
            if(t.id=="background-plane"){
                if(legacy)continue;
                auto field=im;
                for(int y=0;y<field.h;++y)for(int x=0;x<field.w;++x)for(int c=0;c<3;++c)
                    field.at(x,y,c)+=float(.001*(c+1)*(x-35.5)-.002*(3-c)*(y-35.5));
                input=root.filePath("gradient.fits");sms::writeFits(input.toStdWString(),field);
                QFile samples(root.filePath("background.csv"));require(samples.open(QIODevice::WriteOnly),"sample file");
                samples.write("8,8,8\n60,8,8\n8,60,8\n60,60,8\n");samples.close();p["samples"]=samples.fileName();
            }
            if(t.id=="rgb-combine"){input=red;p["green"]=green;p["blue"]=blue;}
            if(t.id=="segment-plan"){input=rawSer;p["seconds"]=1.5;p["fps"]=2;}
            if(t.id=="segment-export"){input=rawSer;p["plan"]=segmentPlan;p["segment-first"]=2;}
            if(t.id=="rgb-shift"){p["red-x"]=1;p["red-y"]=-2;p["blue-x"]=.5;p["resampling"]="双线性";}
            if(t.id=="color-calibrate"){
                if(legacy)continue;
                p["white-x"]=35;p["white-y"]=35;p["white-width"]=2;p["white-height"]=2;
                p["background-width"]=2;p["background-height"]=2;
            }
            if(t.command=="derotate-stack")p["interval"]=60;
            if(t.id=="pipp-anchor"||t.id=="pipp-aoi"){p["x"]=5;p["y"]=5;p["width"]=64;p["height"]=64;p["aoi-width"]=30;p["aoi-height"]=30;}
            if(t.id=="imppg-original"){
                QFile lua(root.filePath("current.lua"));require(lua.open(QIODevice::WriteOnly),"Lua fixture");lua.write("local im=imppg.load_image(PP_INPUT); im:multiply(1.2); return im");lua.close();p["preset"]=lua.fileName();
            }
            if(t.id=="imppg-channel-settings"){
                QFile xml(root.filePath("linear.xml"));require(xml.open(QIODevice::WriteOnly),"XML fixture");xml.write("<imppg><tone_curve smooth='false'>0;0;1;0.75;</tone_curve></imppg>");xml.close();p["r"]=xml.fileName();
            }
            if(t.id=="wj-macro"){
                QFile macro(root.filePath("steps.json"));require(macro.open(QIODevice::WriteOnly),"workflow fixture");macro.write(R"([{"id":"menu-invert","values":{}}])");macro.close();p["preset"]=macro.fileName();
            }
            if(t.id=="disk-atlas"){
                input=root.filePath("timed-maps");QDir().mkpath(input);
                for(int i=0;i<3;++i){
                    const auto when=sms::referenceObservation({},epoch+uint64_t(i+1)*10000000,"fixture");
                    const auto mapInput=sms::readImage(seq.filePath(QString::number(i)+".tif").toStdWString());
                    sms::writeFits(QDir(input).filePath(QString::number(i)+".fits").toStdWString(),mapInput,when);
                }
                QFile times(root.filePath("meridians.csv"));require(times.open(QIODevice::WriteOnly),"write test ephemeris");
                times.write("utc,body,cm_iii_deg\n");
                times.write(QByteArray::fromStdString(sms::utcString(epoch))+"Z,Jupiter,350\n");
                times.write(QByteArray::fromStdString(sms::utcString(epoch+40000000))+"Z,Jupiter,10\n");times.close();
                p["ephemeris"]=times.fileName();p["cx"]=36;p["cy"]=35;p["radius"]=23;p["map-width"]=128;
            }
            if(t.id=="derotate-rgb"){p["r-offset"]=2;p["b-offset"]=-2;}
            if(t.id=="derotate")p["minutes"]=8;
            if(t.id=="hotpixels"||t.id=="debayer")input=darkFile;
            if(t.id=="best")p["top"]=4;
            if(t.id=="ranked-export"){
                const auto saved=root.filePath("saved-analysis");
                run(directory,"sms_cli",{"analyze",input,"--output",saved});
                p["ranking"]=QDir(saved).filePath("analysis.pprank");p["top"]=4;
            }
            if(t.id=="center"){p["width"]=47;p["height"]=47;}
            if(t.id=="calibrate")p["dark"]=darkFile;
            if(t.id=="animate"){
                if(QStandardPaths::findExecutable("ffmpeg").isEmpty()&&qEnvironmentVariableIsEmpty("SOLARTIMELAB_FFMPEG")){
                    std::cout<<"Animation requires an optional FFmpeg installation\n";continue;
                }
                p["format"]="gif";
            }
            auto folder=root.filePath("job-"+t.id);QDir().mkpath(folder);
            auto output=outputPath(t,folder);
            QElapsedTimer clock;clock.start();
            auto data=QJsonDocument::fromJson(run(directory,engineName(t.engine),argumentsFor(t,input,output,p))).object();
            const auto ms=clock.elapsed();
            QByteArray digest;
            require(QFileInfo::exists(output),t.id+" missing output");
            if(t.input==Input::Image){
                auto result=sms::readImage(output.toStdWString());
                digest=QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char*>(result.p.data()),result.p.size()*sizeof(float)),QCryptographicHash::Sha256).toHex();
                const int edge=t.id=="menu-bin"?36:72;
                QSize expected(edge,edge);
                if(t.id=="panel-canvas"&&!legacy)expected={76,75};
                if(t.id=="diskmap")expected={720,360};
                if(t.id=="crop")expected={11,13};
                if(t.id=="panel-spectrum")expected={128,128};
                if(t.id=="panel-psf")expected={25,25};
                if(t.id=="drift-chart"||t.id=="drift-track")expected={800,460};
                require(result.w==expected.width()&&result.h==expected.height(),t.id+" output shape");
                require(std::all_of(result.p.begin(),result.p.end(),[](float v){return std::isfinite(v);}),t.id+" non-finite pixels");
                if(!probe.isEmpty())checkEffect(t.id,sms::readImage(input.toStdWString()),result);
                if(const auto dir=qEnvironmentVariable("PP_EFFECT_SAMPLES");!dir.isEmpty()){
                    require(QFileInfo(dir).isDir(),"missing sample directory");
                    sms::writeFits(QDir(dir).filePath(t.id+".fits").toStdWString(),result);
                }
                if(t.id=="hotpixels")require(result.c==1&&result.at(20,24)==1&&std::count(result.p.begin(),result.p.end(),1.f)==1,"hot pixel mask");
                else if(t.id=="menu-threshold")require(result.c==1,"threshold mask must be mono");
                else if(t.id=="panel-spectrum"||t.id=="panel-psf"||t.id=="panel-polarization")require(result.c==1,"expected a monochrome product");
                else if(t.id=="extract-channel"){
                    const auto source=sms::readImage(input.toStdWString());
                    require(result.c==1,"channel count");
                    for(size_t i=0;i<result.p.size();++i)require(result.p[i]==source.p[3*i+2],"channel pixels");
                }
                else if(t.id=="crop"){
                    const auto original=sms::readImage(input.toStdWString());
                    for(int y=0;y<result.h;++y)for(int x=0;x<result.w;++x)for(int c=0;c<3;++c)
                        require(result.at(x,y,c)==original.at(x+3,y+7,c),"crop did not preserve source samples");
                }else if(t.id=="banding"){
                    for(int y=0;y<im.h;++y)for(int x=0;x<im.w;++x)for(int c=0;c<3;++c)
                        require(std::abs(result.at(x,y,c)-(im.at(x,y,c)-im.at(0,0,c)+.02))<2e-7,"striping or color contrast survived calibration incorrectly");
                }else if(t.id=="difference"){
                    auto errors=data["difference"].toObject()["channels"].toArray();
                    require(errors.size()==3&&errors[0].toObject()["rms"].toDouble()==0&&std::abs(errors[1].toObject()["max_absolute"].toDouble()-.2)<1e-7,"linear comparison metrics");
                    require(std::abs(result.at(30,31,1)-.1f)<1e-7&&result.at(20,20,2)==.5f,"centered residual and display gain");
                }else if(t.id=="background-plane"){
                    const auto model=data["background"].toObject();
                    require(model["samples"].toArray().size()==4&&model["channels"].toArray().size()==3&&QFileInfo::exists(output+".background.json"),"background fit provenance");
                    for(size_t i=0;i<result.p.size();++i)require(std::abs(result.p[i]-im.p[i])<1e-7,"gradient fit changed planetary contrast");
                }else if(t.id=="register"||t.id=="rgb-combine"){
                    require(result.p==sms::readImage(rgbFile.toStdWString()).p,"identity alignment or RGB reconstruction changed pixels");
                    require(QFileInfo::exists(output+".alignment.json"),"missing registration information");
                }
                else if(t.id=="rgbalign"){
                    const auto alignment=data["alignment"].toObject();
                    require(alignment["format"]=="planetprocessing-rgb-alignment/1"&&QFileInfo::exists(output+".alignment.json"),
                            "RGB alignment is missing its measurements");
                }
                else if(t.id=="color-calibrate"){
                    auto neutral=[&](int x,int y){
                        std::array<double,3> sum{};
                        for(int dy=0;dy<2;++dy)for(int dx=0;dx<2;++dx)for(int c=0;c<3;++c)sum[c]+=result.at(x+dx,y+dy,c);
                        return std::abs(sum[0]-sum[1])<1e-6&&std::abs(sum[1]-sum[2])<1e-6;
                    };
                    require(neutral(0,0)&&neutral(35,35)&&QFileInfo::exists(output+".color-calibration.json"),
                            "Sampling did not neutralize the tested background and white point");
                }
                else if(t.id=="rgb-shift"){
                    const auto src=sms::readImage(input.toStdWString());
                    for(int y=0;y<src.h;++y)for(int x=0;x<src.w;++x){
                        require(result.at(x,y,1)==src.at(x,y,1),"green reference shifted");
                        require(result.at(x,y,0)==(x>0&&y+2<src.h?src.at(x-1,y+2,0):0),"red shift direction or border");
                        require(result.at(x,y,2)==(x>0?src.sample(x-.5f,float(y),2):0),"blue subpixel interpolation");
                    }
                }
                else if(t.id=="lrgb"){
                    const auto src=sms::readImage(input.toStdWString()),luma=sms::readImage(darkFile.toStdWString()),achieved=sms::gray(result);
                    for(size_t i=0;i<luma.p.size();++i){
                        require(std::abs(achieved.p[i]-luma.p[i])<2e-6,"LRGB luminance mismatch");
                        require(std::abs(result.p[3*i+1]*src.p[3*i]-result.p[3*i]*src.p[3*i+1])<2e-6,"LRGB hue ratio changed");
                    }
                }
                else if(t.id=="wavelet-layers"){
                    const auto before=sms::readImage(input.toStdWString());
                    require(result.p!=before.p,"six-layer sharpening had no effect");
                    const auto zero=root.filePath("wavelet-zero.fits");
                    run(directory,"pp_image",{"wavelet-layers",input,zero,"layer-1","0"});
                    require(sms::readImage(zero.toStdWString()).p==before.p,"neutral layer controls changed linear pixels");
                    const auto previous=root.filePath("wavelet-old.fits");
                    run(directory,"pp_image",{"wavelet",input,previous,"hfGain","50"});
                    require(sms::readImage(previous.toStdWString()).p==result.p,"first band disagrees with original spline engine");
                }
                else if(t.id=="autostf"){
                    const auto source=sms::readImage(input.toStdWString());
                    require(result.c==3 && result.p!=source.p,"auto stretch has no effect");
                    const auto i=3*(35*72+36);
                    require(result.p[i]>.01 && std::abs(result.p[i+1]/result.p[i]-source.p[i+1]/source.p[i])<1e-5,"auto stretch changed RGB ratios");
                }
                else if(t.id=="imppg-channel"){
                    const auto source=sms::readImage(input.toStdWString());require(result.c==1,"channel count");
                    for(size_t i=0;i<result.p.size();++i)require(result.p[i]==source.p[3*i],"wrong channel extracted");
                }else require(result.c==3,t.id+" lost RGB");
                if(!legacy&&acceptsStillAndSequence(t)){
                    const auto list=QDir(folder).filePath("input.smslist");
                    QFile sequence(list);require(sequence.open(QIODevice::WriteOnly),"create framewise fixture");
                    // A repeated still cannot detect a cached first frame, frame swaps, or dropped frames.
                    // Preserve a real limb for measurements. For single-frame calibration
                    // fixtures vary the exposure and retain the correct channel count.
                    auto second=seq.filePath("1.tif"); // Its parent also identifies the observed planet.
                    if(input!=rgbFile){
                        auto next=sms::readImage(input.toStdWString());
                        for(auto& v:next.p)v=.7f*v+.015f;
                        second=QDir(folder).filePath("second.fits");
                        sms::writeFits(second.toStdWString(),next);
                    }
                    const auto nextOut=QDir(folder).filePath("next-out.fits");
                    run(directory,engineName(t.engine),argumentsFor(t,second,nextOut,p));
                    const auto nextResult=sms::readImage(nextOut.toStdWString());
                    const auto lines=input.toUtf8()+'\n'+second.toUtf8()+'\n';
                    require(sequence.write(lines)==lines.size(),"save framewise fixture");sequence.close();
                    require(accepts(t,list),t.id+" did not accept sequence");
                    auto frameParams=p;frameParams["sequence-output"]="浮点 FITS 序列";
                    require(QDir(folder).mkdir("video"),"create framewise outputs");
                    const auto video=outputPath(t,QDir(folder).filePath("video"),list,frameParams);
                    run(directory,engineName(t.engine),argumentsFor(t,list,video,frameParams));
                    sms::SerReader frames(video.toStdWString());
                    require(frames.info.frames==2,t.id+" changed frame count");
                    for(int k=0;k<2;++k){
                        const auto actual=frames.frame(k);
                        const auto& reference=k?nextResult:result;
                        require(actual.w==reference.w&&actual.h==reference.h&&actual.c==reference.c,t.id+" changed output geometry");
                        for(size_t i=0;i<actual.p.size();++i){
                            const auto error=std::abs(actual.p[i]-reference.p[i]);
                            if(!std::isfinite(error)||error>1e-5f)
                                throw std::runtime_error(QString("%1 still and framewise pixels differ at frame %2, index %3")
                                    .arg(t.id).arg(k+1).arg(i).toStdString());
                        }
                    }
                }
            }else if(t.id=="disk-atlas"){
                const auto atlas=sms::readImage(data["file"].toString().toStdWString()),coverage=sms::readImage(data["coverage"].toString().toStdWString());
                require(atlas.w==128&&atlas.h==64&&atlas.c==3&&coverage.c==1&&coverage.at(0,32)==1&&coverage.at(64,32)==0,"atlas sampling or visibility");
                QFile measurements(QDir(output).filePath("atlas.json"));require(measurements.open(QIODevice::ReadOnly),"atlas measurements");
                const auto observations=QJsonDocument::fromJson(measurements.readAll()).object()["observations"].toArray();
                require(observations.size()==3&&observations[0].toObject()["central_meridian_deg"]==355&&observations[1].toObject()["central_meridian_deg"]==0&&observations[2].toObject()["central_meridian_deg"]==5,"wrapped interpolation");
            }else if(t.id=="segment-plan"){
                require(data["segments"].toInt()==3&&data["time_basis"]=="manual fps","wrong segment boundaries");
            }else if(t.id=="segment-export"){
                require(data["segments"].toInt()==2&&data["frames"].toInt()==5,"wrong exported segment range");
                const auto paths=QDir(output).entryList({"*.ser"},QDir::Files,QDir::Name);require(paths.size()==2,"missing segment recordings");
                sms::SerReader src(rawSer.toStdWString());uint32_t i=3;
                for(const auto& name:paths){sms::SerReader part(QDir(output).filePath(name).toStdWString());
                    for(uint32_t j=0;j<part.info.frames;++j)require(part.frame(j).p==src.frame(i++).p,"lost segment pixels or order");}
            }else if(t.id=="extract-frame"){
                const auto third=sms::readImage(seq.filePath("2.tif").toStdWString());
                require(sms::readImage(output.toStdWString()).p==third.p,"one-based frame extraction lost pixels");
            }else if(t.id=="center"){
                sms::SerReader result(output.toStdWString());
                require(result.info.w==47&&result.info.h==47&&result.info.frames==8,"centered sequence shape");
                auto frame=result.frame(0);sms::Image origin(2,2);origin.at(0,0)=1;
                auto center=sms::centroidShift(origin,frame,.25f);
                require(std::abs(center.x-23)<1&&std::abs(center.y-23)<1,"centroid missed crop center");
            }else if(t.id=="best"||t.id=="range"||t.id=="ranked-export"){
                sms::SerReader result(output.toStdWString());require(result.info.frames==(t.id=="range"?3u:4u),"SER frame selection");
            }else if(t.id=="analyze"){
                QFile file(QDir(output).filePath("analysis.json"));require(file.open(QIODevice::ReadOnly),"quality analysis");
                require(QJsonDocument::fromJson(file.readAll()).object()["frames"].toArray().size()==8 && QFileInfo::exists(QDir(output).filePath("reference.tif")),"quality ranking/reference");
            }else if(t.id=="dark"||t.id=="flat"||t.id=="derotate-stack"){
                auto master=sms::readImage(output.toStdWString());require(master.w==72&&master.h==72 && sms::mean(master)>0,"empty master/stack");
            }else if(t.engine==Engine::Stack&&t.command=="stack"){
                auto item=data["outputs"].toArray().at(0).toObject();require(item["frames"].toInt()>0,"no frames stacked");
                auto result=sms::readImage(item["file"].toString().toStdWString());require(result.w==(t.id.contains("drizzle")?108:72)&&result.c==3,t.id+" wrong output scale/channels");
                if(t.id=="as3-stack")require(item["file"].toString().endsWith(".fits")&&item["frames"].toInt()==6,"AS4 session lost output format or selected percentage");
                if(t.id=="multi-stack"){
                    auto variants=data["outputs"].toArray();require(variants.size()==2&&variants.at(0).toObject()["frames"].toInt()==2&&variants.at(1).toObject()["frames"].toInt()==4,"multi-stack percentages, duplicates or disabled variant");
                }
                if(t.id=="sigma-stack"||t.id=="cfa-drizzle"){
                    const auto path=QFileInfo(item["file"].toString());QFile report(path.dir().filePath(path.completeBaseName()+".json"));
                    require(report.open(QIODevice::ReadOnly),"missing stack report");
                    const auto meta=QJsonDocument::fromJson(report.readAll()).object();
                    if(t.id=="sigma-stack")require(meta["sigma_applied"].toBool(),"sigma pass not applied");
                    else{
                        require(meta.contains("cfa_uncovered_channel_samples"),"missing CFA coverage");
                        auto obs=sms::readObservation(item["file"].toString().toStdWString());
                        require(meta["contributing_utc_count"].toInt()==8&&obs.ticks==epoch+delays.back()/2&&obs.basis=="DATE-AVG","FITS stack has the wrong SER span");
                        require(std::any_of(obs.cards.begin(),obs.cards.end(),[&](const auto& card){return card.starts_with("DATE-END")&&card.find(sms::utcString(epoch+delays.back()))!=std::string::npos;}),"FITS span end missing");
                    }
                }
            }else if(t.command=="export-frames"){
                require(QDir(output).entryList({"*.tif","*.tiff"},QDir::Files).size()==8,t.id+" frame export missing images");
            }else if(t.id=="as3"){
                require(QFileInfo(output).size()>100,"empty AS4 session");
            }else if(t.id=="temporal"||t.id=="animate"){
                const auto final=QDir(data["output"].toString()).filePath(t.id=="temporal"?"stack_linear.fits":"animation.gif");
                require(QFileInfo(final).size()>0,t.id+" missing final file");
                if(t.id=="animate"&&!legacy){
                    const auto list=root.filePath("ordered-animation.smslist");
                    sms::SerReader frames(input.toStdWString());
                    const auto first=QString::fromStdWString(frames.imagePath(1).wstring());
                    const auto second=QString::fromStdWString(frames.imagePath(0).wstring());
                    QFile manifest(list);require(manifest.open(QIODevice::WriteOnly),"create animation list");
                    manifest.write(("# playback order\n"+first+"\n"+second+"\n").toUtf8());manifest.close();
                    p["mode"]="none";
                    const auto ordered=QJsonDocument::fromJson(run(directory,engineName(t.engine),argumentsFor(t,list,root.filePath("ordered-animate"),p))).object();
                    QFile receipt(QDir(ordered["output"].toString()).filePath("manifest.json"));
                    require(receipt.open(QIODevice::ReadOnly),"read animation source order");
                    const auto steps=QJsonDocument::fromJson(receipt.readAll()).object()["frames"].toArray();
                    require(steps.size()==2&&QFileInfo(steps[0].toObject()["source"].toString())==QFileInfo(first)&&
                            QFileInfo(steps[1].toObject()["source"].toString())==QFileInfo(second),"animation reordered the FITS sequence");
                }
            }
            std::cout<<"PASS "<<t.id.toStdString()<<" "<<ms<<" ms "<<digest.constData()<<"\n";
        }catch(const std::exception& e){
            if(!auditAll)throw;
            std::cerr<<"FAIL "<<t.id.toStdString()<<" "<<e.what()<<std::endl;
            ++failures;
        }
        return failures?1:0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}

static void checkFilterEdges(const QDir& root,const QString& directory){
    auto apply=[&](const sms::Image& input,QString id,QString tag,QStringList args){
        auto src=root.filePath(tag+".fits"),dst=root.filePath(tag+"-filtered.fits");
        sms::writeFits(src.toStdWString(),input);
        run(directory,"pp_image",QStringList{id,src,dst}+args);
        return sms::readImage(dst.toStdWString());
    };
    sms::Image colors(101,103,3,.25f);
    colors.at(0,0,0)=1;colors.at(0,0,1)=colors.at(0,0,2)=0;
    colors.at(1,0,0)=1e-7f;colors.at(1,0,1)=colors.at(1,0,2)=0;
    colors.at(2,0,0)=1;colors.at(2,0,1)=.75f;colors.at(2,0,2)=0;
    const auto shifted=apply(colors,"astro-hsl","hsl-test",{"hue","120","sat","25"});
    require(shifted.at(0,0,1)==1&&shifted.at(0,0,0)==0&&shifted.at(0,0,2)==0,"hue sector mapping");
    require(std::abs(shifted.at(1,0,1)-1e-7f)<1e-11,"HSL lost faint floating point color");
    require(shifted.at(2,0,0)==0&&shifted.at(2,0,1)==1&&shifted.at(2,0,2)==.75f,"HSL sector interpolation");
    for(size_t i=9;i<colors.p.size();++i)require(shifted.p[i]==colors.p[i],"hue or saturation changed a neutral pixel");
    sms::Image edge(101,103,1,.25f),grid(101,103);
    for(int y=0;y<edge.h;++y)for(int x=0;x<edge.w;++x){
        if(x<3)edge.at(x,y)=1;
        grid.at(x,y)=float(.3+.05*std::cos(sms::pi*x/4.));
    }
    const auto deblur=apply(edge,"astro-motion","motion-edge",{});
    const auto filtered=apply(edge,"panel-notch","notch-edge",{"boundary","reflect"});
    for(int y=0;y<edge.h;++y)for(int x=edge.w-4;x<edge.w;++x){
        require(std::abs(deblur.at(x,y)-.25f)<.001,"motion correction wrapped the opposite edge");
        require(std::abs(filtered.at(x,y)-.25f)<.001,"notch wrapped the opposite edge");
    }
    const auto clean=apply(grid,"panel-notch","notch-grid",{"boundary","reflect"});
    for(float v:clean.p)require(std::abs(v-.3f)<1e-5,"reflected notch did not reject a periodic grid");
}
