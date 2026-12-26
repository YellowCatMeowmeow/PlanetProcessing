#include "preview_pixels.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <chrono>
#include <iostream>

namespace {
void require(bool condition,const char* message) {
    if(!condition)throw std::runtime_error(message);
}

void near(double value,double expected,const char* message) {
    require(std::abs(value-expected)<1e-6,message);
}

void write(const QString& path,const QByteArray& bytes) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size(),"Could not write test fixture");
}

QJsonObject object(const QByteArray& data) {
    const auto document=QJsonDocument::fromJson(data);
    require(document.isObject(),"Worker output is not a JSON object");
    return document.object();
}

QJsonObject runCli(const QString& exe,const QStringList& arguments) {
    QProcess worker;
    worker.start(exe,arguments);
    require(worker.waitForStarted(5000)&&worker.waitForFinished(10000),"Worker CLI did not finish");
    if(worker.exitStatus()!=QProcess::NormalExit||worker.exitCode()!=0)
        throw std::runtime_error(worker.readAllStandardError().toStdString());
    return object(worker.readAllStandardOutput());
}

class Service {
    QProcess worker;
public:
    explicit Service(const QString& exe) {
        worker.start(exe,{"--serve"});
        require(worker.waitForStarted(5000),"Couldn't start preview service");
    }

    ~Service() {
        if(worker.state()==QProcess::NotRunning)return;
        worker.kill();
        worker.waitForFinished(5000);
    }

    void send(const QJsonObject& request) {
        const auto line=QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n';
        require(worker.write(line)==line.size()&&worker.waitForBytesWritten(5000),"Could not send preview request");
    }

    QByteArray line(QProcess::ProcessChannel channel=QProcess::StandardOutput) {
        worker.setCurrentReadChannel(channel);
        QElapsedTimer timer;
        timer.start();
        while(!worker.canReadLine()&&timer.elapsed()<10000){
            if(!worker.waitForReadyRead(int(10000-timer.elapsed())))break;
        }
        require(worker.canReadLine(),"Timed out waiting for a worker response");
        return worker.readLine();
    }

    QJsonObject receive() {
        return object(line());
    }

    QJsonObject call(const QJsonObject& request) {
        send(request);
        const auto result=receive();
        require(result["id"]==request["id"],"Request id was not echoed");
        if(!result["ok"].toBool())throw std::runtime_error(result["error"].toString().toStdString());
        return result;
    }

    void finish() {
        worker.closeWriteChannel();
        require(worker.waitForFinished(10000)&&worker.exitStatus()==QProcess::NormalExit&&worker.exitCode()==0,
                "Preview service did not exit cleanly on EOF");
    }
};

QImage raster(const QJsonObject& result) {
    require(result["format"]=="bmp","Unexpected preview encoding");
    const auto image=QImage::fromData(QByteArray::fromBase64(result["image_base64"].toString().toLatin1()));
    require(!image.isNull(),"The response did not contain a preview bitmap");
    return image;
}

void testBoxFilter() {
    for(int channels:{1,3}){
        sms::Image input(513,147,channels);
        for(size_t i=0;i<input.p.size();++i)input.p[i]=float(i%65536)/65535.f;
        input.p[0]=std::numeric_limits<float>::quiet_NaN();
        input.p[1]=-.1f;input.p[2]=1.3f;input.p[3]=.5f;
        const auto bitmap=previewPixels(input,{input.w,input.h});
        for(int y=0;y<input.h;++y)for(int x=0;x<input.w;++x)for(int c=0;c<3;++c)
            require(bitmap.constScanLine(y)[3*x+c]==PreviewStf{}.byte(input.at(x,y,channels==1?0:c)),
                    "Default 1:1 playback differed from full display conversion");
    }
    sms::Image mono(3,2);
    mono.p={0,1,0, 0,1,0};
    const auto reduced=previewPixels(mono,{2,1});
    require(reduced.pixelColor(0,0)==QColor(85,85,85)&&reduced.pixelColor(1,0)==QColor(85,85,85),
            "Fractional box overlaps were not averaged");
    const auto stretched=previewPixels(mono,{3,2},{0,.25,1});
    require(stretched.pixelColor(1,0)==Qt::white&&mono.p[1]==1,"Display STF modified the float buffer");
    sms::Image rgb(2,2,3);
    rgb.p={0,.25,.5, 1,.25,.5, 1,.25,.5, 0,.25,.5};
    const auto mixed=previewPixels(rgb,{3,1});
    require(mixed.pixelColor(0,0)==QColor(128,64,128)&&mixed.pixelColor(2,0)==QColor(128,64,128),
            "Box averaging must preserve channel values when only one axis shrinks");
    require(previewPixels(rgb,{1,1},{0,.25,1}).pixelColor(0,0)==QColor(191,128,191),
            "STF must be applied after averaging");
}

sms::Image fixture() {
    sms::Image image(192,160,3);
    for(int y=0;y<image.h;++y)for(int x=0;x<image.w;++x){
        const float value=float((x*7+y*13)%161)/200;
        image.at(x,y,0)=value;
        image.at(x,y,1)=value/2;
        image.at(x,y,2)=.3f+value/3;
    }
    image.at(0,0,0)=-.25f;
    image.at(0,0,1)=.5f;
    image.at(0,0,2)=1.25f;
    return image;
}

sms::Observation fixtureHeader() {
    sms::Observation observation;
    observation.cards={
        "DATE-OBS= '2026-11-30T23:40:49'",
        "DATE-AVG= '2026-11-30T23:40:50'",
        "OBJECT  = 'Jupiter / Test' / quoted slash",
        "EXPTIME =           1.234D-02",
        "BAYERPAT= 'RGGB'",
        "COMMENT first duplicate",
        "COMMENT second duplicate",
        "HISTORY exact text keeps spaces",
        "XTEST   = 'application-defined'"
    };
    for(auto& card:observation.cards)card.resize(80,' ');
    return observation;
}

QJsonObject step(const QString& id,QJsonObject values={}) {
    return {{"id",id},{"values",values}};
}

void testScriptEffects(const QString& exe,const QDir& dir){
    // A median first removes the isolated bright pixel. A blur first leaves
    // a small halo, so a reversed order cannot pass by coincidence.
    const auto input=dir.filePath("后处理测试.fits");
    sms::Image image(47,39,1,.2f);image.at(23,19)=.95f;
    sms::writeFits(input.toStdWString(),image);
    write(dir.filePath("run.lua"),"local im=imppg.load_image(PP_INPUT); im:multiply(0.7); return im");
    write(dir.filePath("run.xml"),"<imppg><tone_curve smooth='false'>0;0;1;0.75;</tone_curve></imppg>");
    write(dir.filePath("run.json"),R"([{"id":"menu-invert","values":{}}])");
    const auto blur=step("menu-gaussian",{{"sigma",1.0}}),median=step("menu-median",{{"radius",1}});
    auto disabled=step("menu-gaussian",{{"sigma",5.0}});disabled["enabled"]=false;
    const QJsonArray effects{blur,disabled,median};
    const auto file=dir.filePath("post-steps.json");
    write(file,QJsonDocument(effects).toJson());
    Service service(exe);
    for(const QString ext:{"lua","xml","json"}){
        const QString id=ext=="json"?"wj-macro":"imppg-original";
        const auto script=dir.filePath("run."+ext);
        const auto base=step(id,{{"preset",script}});
        auto with=[&](const QJsonArray& items){return step(id,{{"preset",script},{"post-steps",items}});};
        auto preview=[&](const QJsonArray& steps){
            return raster(service.call({{"id","script-effects"},{"op","preview"},{"native",true},{"path",input},{"steps",steps}}));
        };
        const auto original=preview({base});
        require(preview({with({})})==original&&preview({with({disabled})})==original,"legacy or disabled effects changed pixels");
        const auto expected=preview({base,blur,median});
        require(expected!=original&&expected!=preview({base,median,blur}),"script fixture does not distinguish effect order");
        require(preview({with(effects)})==expected,"live preview skipped, reordered or repeated a post effect");
        const auto fallback=dir.filePath(ext+"-pipeline.json"),bmp=dir.filePath(ext+"-fallback.bmp");
        write(fallback,QJsonDocument(QJsonArray{with(effects)}).toJson());
        runCli(exe,{"preview",input,bmp,"native","1","pipeline",fallback});
        require(QImage(bmp)==expected,"fallback preview differs from live script pipeline");
        const auto output=dir.filePath(ext+"-processed.fits");
        runCli(exe,{id,input,output,"preset",script,"post-steps-file",file});
        const auto published=service.call({{"id","published"},{"op","preview"},{"path",output},{"native",true}});
        require(raster(published)==expected,"published FITS differs from live script preview");
        service.send({{"id","nested"},{"op","preview"},{"path",input},{"steps",QJsonArray{with({base})}}});
        require(!service.receive()["ok"].toBool(),"a nested script was accepted as a post effect");
    }
    service.finish();
}

void testLayers(const QString& exe,const QDir& dir){
    using O=QJsonObject;using A=QJsonArray;
    QString base=dir.filePath("base.fits"),top=dir.filePath("top.fits"),out=dir.filePath("composition.fits");
    sms::Image b(6,4,1,.25f);b.at(0,0)=-.5f;sms::writeFits(base.toStdWString(),b,fixtureHeader());
    sms::Image s(2,2,3,.75f);s.at(0,0,0)=0;sms::writeFits(top.toStdWString(),s);
    O bg{{"id","bg"},{"kind","pixel"},{"imagePath",base}};
    O pixel{{"id","p"},{"kind","pixel"},{"fit","native-center"},{"imagePath",top},{"opacity",.5}};
    O manifest{{"version",1},{"layers",A{bg,pixel}}};
    auto cli=[&](O data){
        QFile::remove(out);auto file=dir.filePath("layers.json");write(file,QJsonDocument(data).toJson());
        runCli(exe,{"compose-layers",file,out});return sms::readImage(out.toStdWString());
    };
    for(const auto binding:{"ordered","time"}){
        O current{{"kind","pixel"},{"id","bg"},{"binding","current-frame"}};
        O sync{{"id","overlay"},{"kind","pixel"},{"binding",binding},{"imagePath",base},{"fit","native-center"},
            {"sync",A{O{{"imagePath",base},{"utc","2025-01-01T00:00:00Z"}},
                      O{{"imagePath",top},{"utc","2026-11-30T23:40:50Z"}}}}};
        auto path=dir.filePath("sync.json");
        write(path,QJsonDocument(O{{"version",1},{"layers",A{current,sync}}}).toJson());
        QFile::remove(out);
        runCli(exe,{"layer-recipe",base,out,"manifest-file",path,"layer-frame",QString(binding)=="time"?"0":"1"});
        auto resolved=sms::readImage(out.toStdWString());
        near(resolved.at(3,1),.75,"companion selection did not resolve expected frame");
    }
    auto im=cli(manifest);
    require(im.w==6&&im.h==4&&im.c==3,"canvas geometry");
    near(im.at(0,0),-.5,"transparent margins");near(im.at(2,1),.125,"black is opaque");
    near(im.at(3,1,1),.5,"pixel opacity");
    for(bool stf:{false,true}){
        manifest["stf_auto"]=stf;
        const auto path=dir.filePath(stf?"enabled.tif":"disabled.tif");
        const auto input=dir.filePath(stf?"enabled.json":"disabled.json");
        write(input,QJsonDocument(manifest).toJson());runCli(exe,{"compose-layers",input,path});
        auto quantized=sms::readImage(path.toStdWString());
        require(quantized.w==im.w&&quantized.h==im.h&&quantized.c==im.c,"TIFF canvas geometry");
        for(size_t i=0;i<im.p.size();++i)
            require(std::abs(std::clamp(im.p[i],0.f,1.f)-quantized.p[i])<1.0/65535,"STF applied or TIFF precision lost");
    }
    Service service(exe);
    O request{{"id","layers"},{"op","compose_layers"},{"manifest",manifest},{"stf_auto",true}};
    auto r=service.call(request);require(!r["composition_key"].toString().isEmpty(),"missing layer signature");
    require(service.call(request)["reused_layers"]==2,"layer cache reuse");
    O inspect{{"id","probe"},{"op","inspect"},{"kind","pixel"},{"x",3},{"y",1},{"manifest",manifest}};
    near(service.call(inspect)["linear"].toObject()["r"].toDouble(),.5,"inspect composite");
    inspect["scope"]="base";near(service.call(inspect)["linear"].toObject()["l"].toDouble(),.25,"inspect base");
    for(auto pair:QMap<QString,double>{{"normal",.75},{"screen",.8125},{"multiply",.1875},{"overlay",.375},{"softlight",.34375},
        {"lighten",.75},{"darken",.25},{"add",1},{"difference",.5},{"luminosity",.75},{"color",.25}}.asKeyValueRange()){
        pixel["blend"]=pair.first;manifest["layers"]=A{bg,pixel};inspect["manifest"]=manifest;inspect.remove("scope");
        near(service.call(inspect)["linear"].toObject()["r"].toDouble(),(.25+pair.second)*.5,"blend mismatch");
    }
    O adjust{{"id","inv"},{"kind","adjustment"},{"step",step("menu-invert")},{"mask",O{{"kind","radial-ellipse"},{"center",A{3,1}},{"radii",A{1,1}}}}};
    manifest["layers"]=A{bg,adjust};im=cli(manifest);
    near(im.at(3,1),.75,"masked adjustment");near(im.at(0,0),-.5,"adjustment leaked");
    manifest["layers"]=A{bg,adjust,adjust};request["manifest"]=manifest;service.send(request);
    require(!service.receive()["ok"].toBool(),"duplicate ids accepted");
    adjust["step"]=step("imppg-original");manifest["layers"]=A{bg,adjust};request["manifest"]=manifest;service.send(request);
    require(!service.receive()["ok"].toBool(),"script accepted in adjustment");
    service.finish();
}
void testService(const QString& exe,const QDir& directory) {
    const auto path=directory.filePath("月面样本.fits");
    const auto image=fixture();
    const auto header=fixtureHeader();
    sms::writeFits(path.toStdWString(),image,header);
    Service service(exe);
    for(auto size:{QSize(320,180),QSize(180,320)}){
        const auto sample=directory.filePath(size.width()==320?"landscape.tif":"portrait.fits");
        sms::Image field(size.width(),size.height(),1,.4f);
        if(size.width()==320)sms::writeTiff(sample.toStdWString(),field);else sms::writeFits(sample.toStdWString(),field);
        QJsonObject small{{"id","tiny"},{"op","preview"},{"path",sample},{"max_size",160},{"stf_auto",true}};
        auto reply=service.call(small);
        require(raster(reply).size()==size/2&&reply["width"]==size.width(),"thumbnail scale or metadata");
        small["id"]="second";
        auto repeated=service.call(small);
        require(repeated["display_cache_hit"].toBool()&&repeated["id"]=="second"&&raster(repeated)==raster(reply),"thumbnail not reused");
        auto linear=small;linear["stf_auto"]=false;
        require(!service.call(linear)["display_cache_hit"].toBool(),"display transfer reused wrong thumbnail");
        auto roi=small;roi["roi"]=QJsonArray{3,1,40,55};
        require(raster(service.call(roi)).size()==QSize(40,55),"display cache ignored ROI");
        auto stats=small;stats["statistics"]=true;
        require(service.call(stats)["statistics"].isObject(),"cached display dropped statistics");
        small["native"]=true;require(raster(service.call(small)).size()==size,"native priority");
        for(auto bad:QJsonArray{0,-1,2.5,"160"}){small["max_size"]=bad;service.send(small);require(!service.receive()["ok"].toBool(),"bad max_size");}
    }

    const auto edited=directory.filePath("edited.fits");
    sms::writeFits(edited.toStdWString(),sms::Image(64,48,1,.2f));
    QJsonObject display{{"id","edited"},{"op","preview"},{"path",edited},{"max_size",32}};
    const auto old=raster(service.call(display));
    require(service.call(display)["display_cache_hit"].toBool(),"display fixture did not cache");
    require(QFile::remove(edited),"display cache kept an open source handle");
    sms::writeFits(edited.toStdWString(),sms::Image(128,96,1,.8f));
    auto fresh=service.call(display);
    require(!fresh["display_cache_hit"].toBool()&&raster(fresh)!=old&&fresh["width"]==128,"stale display after file replacement");
    const QJsonObject pixel{{"id","pixel"},{"op","inspect"},{"kind","pixel"},{"path",path},{"x",0},{"y",0}};
    const auto single=service.call(pixel);
    const auto linear=single["linear"].toObject(),adu=single["adu16"].toObject();
    near(linear["r"].toDouble(),-.25,"Float data below zero was clipped");
    near(linear["b"].toDouble(),1.25,"Float data above one was clipped");
    near(linear["l"].toDouble(),.2126*(-.25)+.7152*.5+.0722*1.25,"Incorrect linear luminance");
    require(adu["r"]==0&&adu["g"]==32768&&adu["b"]==65535,"Incorrect equivalent 16-bit ADU");
    auto neighborhood=pixel;
    neighborhood["id"]=12;
    neighborhood["radius"]=1;
    const auto average=service.call(neighborhood);
    require(average["source_cache_hit"].toBool()&&average["samples"]==4,"Clipped neighborhood should use four cached source samples");
    near(average["linear"].toObject()["r"].toDouble(),(-.25+.035+.065+.1)*.25,"Incorrect neighborhood mean");
    require(runCli(exe,{"inspect",path,"pixel","x","0","y","0"})["linear"]==single["linear"],"CLI inspect disagrees with service");

    const auto cards=service.call({{"id","header"},{"op","inspect"},{"kind","fits-header"},{"path",path}}).value("cards");
    require(cards.toArray().size()==16,"FITS primary header is missing cards");
    require(cards.toArray().last().toString().trimmed()=="END","Missing original FITS END card");
    for(qsizetype i=0;i<qsizetype(header.cards.size());++i)
        require(cards.toArray()[i+6]==QString::fromStdString(header.cards[i]),"FITS custom or duplicate card changed");
    require(runCli(exe,{"inspect",path,"fits-header"})["cards"]==cards,"CLI FITS header disagrees with service");

    const auto amount=.7;
    const auto blur=step("unsharp",{{"amount",amount}});
    QJsonObject request{{"id","preview"},{"op","preview"},{"path",path},{"native",true},
        {"steps",QJsonArray{step("convert"),blur}}};
    const auto first=service.call(request);
    require(first["reused_steps"]==0&&first["source_cache_hit"].toBool(),"Preview should start with source cache only");
    const auto bmp=directory.filePath("legacy.bmp");
    runCli(exe,{"preview",path,bmp,"native","1","effect","unsharp","amount",QString::number(amount)});
    const auto full=raster(first);
    require(full==QImage(bmp),"Service pixels disagree with legacy preview");

    request["steps"]=QJsonArray{step("convert"),step("unsharp",{{"amount",1.1}})};
    const auto changed=service.call(request);
    require(changed["reused_steps"]==1&&raster(changed)!=full,"Editing the final step did not reuse exactly the prefix");
    request["stf_midtones"]=.25;
    const auto transferred=service.call(request);
    require(transferred["reused_steps"]==2&&raster(transferred)!=raster(changed),"Display STF should reuse float steps");
    require(service.call(pixel)["linear"]==linear,"The preview changed source floats");
    request.remove("stf_midtones");
    request["stf_auto"]=true;
    const auto automatic=service.call(request);
    const auto shadows=automatic["stf_shadows"],midtones=automatic["stf_midtones"],highlights=automatic["stf_highlights"];
    require(automatic["reused_steps"]==2&&shadows.isDouble()&&midtones.isDouble()&&highlights.isDouble()&&
        shadows.toDouble()>=0&&shadows.toDouble()<highlights.toDouble()&&highlights.toDouble()<=1&&
        midtones.toDouble()>0&&midtones.toDouble()<1&&midtones.toDouble()!=.5,"Automatic STF did not return useful slider values");
    request.remove("stf_auto");
    request["stf_shadows"]=shadows;request["stf_midtones"]=midtones;request["stf_highlights"]=highlights;
    require(raster(service.call(request))==raster(automatic),"Automatic STF cannot be replayed from the returned sliders");
    request.remove("stf_shadows");request.remove("stf_midtones");request.remove("stf_highlights");

    request["steps"]=QJsonArray{step("convert"),blur};
    request["roi"]=QJsonArray{70,73,18,19};
    const auto roi=service.call(request);
    require(roi["reused_steps"]==0,"An ROI reused a full-frame filter snapshot");
    require(raster(roi)==full.copy(70,73,18,19),"The padded result did not crop back to the exact ROI");
    request["steps"]=QJsonArray{step("convert"),step("unsharp",{{"amount",1.1}})};
    require(service.call(request)["reused_steps"]==1,"Editing the final ROI step lost its tile prefix");
    request["roi"]=QJsonArray{71,73,18,19};
    require(service.call(request)["reused_steps"]==0,"Moving ROI reused a different tile");
    request["roi"]=QJsonArray{0,0,13,11};
    request["steps"]=QJsonArray{step("crop",{{"crop-x",2},{"crop-y",3},{"crop-width",40},{"crop-height",30}}),blur};
    const auto geometry=service.call(request);
    require(geometry["full_width"]==40&&geometry["full_height"]==30&&raster(geometry).size()==QSize(13,11),
            "Dimension-changing step must run before selecting ROI coordinates");
    request["roi"]=QJsonArray{39,29,2,2};
    service.send(request);
    const auto invalid=service.receive();
    require(invalid["id"]==request["id"]&&!invalid["ok"].toBool()&&invalid["error"].toString().contains("ROI"),
            "Out-of-bounds ROI did not return an identified error");

    const auto list=directory.filePath("sequence.smslist");
    const auto second=directory.filePath("second.fits");
    sms::Image replacement=image;
    replacement.at(0,0,0)=.875f;
    sms::writeFits(second.toStdWString(),replacement);
    write(list,QFileInfo(path).fileName().toUtf8()+'\n'+QFileInfo(second).fileName().toUtf8()+'\n');
    auto sequencePixel=pixel;
    sequencePixel["path"]=list;
    sequencePixel["frame"]=1;
    const auto secondFrame=service.call(sequencePixel);
    near(secondFrame["linear"].toObject()["r"].toDouble(),.875,"Wrong frame was selected");
    sequencePixel["frame"]=0;
    require(service.call(sequencePixel)["linear"]==linear,"Different sequence frames shared a cache entry");

    const auto stamp=sms::fs::last_write_time(path.toStdWString());
    require(QFile::remove(path),"Could not update the image fixture");
    sms::writeFits(path.toStdWString(),replacement,header);
    sms::fs::last_write_time(path.toStdWString(),stamp+std::chrono::seconds(2));
    const auto replaced=service.call(pixel);
    require(!replaced["source_cache_hit"].toBool(),"An edited file reused stale float data");
    near(replaced["linear"].toObject()["r"].toDouble(),.875,"Updated source pixel was not read");
    require(!service.call(sequencePixel)["source_cache_hit"].toBool(),"Sequence cache missed an edit to a member file");

    const auto mosaic=directory.filePath("bayer.fits"),mosaicList=directory.filePath("bayer.smslist");
    sms::Image cfa(16,12,1);
    for(int y=0;y<cfa.h;++y)for(int x=0;x<cfa.w;++x)cfa.at(x,y)=(x%2==y%2)?.5f:.25f;
    sms::writeFits(mosaic.toStdWString(),cfa,header);
    write(mosaicList,"bayer.fits\n");
    QJsonObject sharing{{"id","mosaic"},{"op","preview"},{"path",mosaicList}};
    const auto color=service.call(sharing);
    sharing["raw_sequence"]=true;
    const auto raw=service.call(sharing);
    require(color["source_bits"].isDouble()&&raw["source_bits"].isDouble(),"Preview omitted source precision metadata");
    require(color["source_channels"]==1&&color["channels"]==3&&raw["source_channels"]==1&&raw["channels"]==1&&
        !raw["source_cache_hit"].toBool(),"Image document and demosaiced previews shared the wrong Bayer representation");
    require(service.call(sharing)["source_cache_hit"].toBool(),"Frame cache missed a repeated raw sequence preview");

    const auto mixed=directory.filePath("mixed.smslist"),small=directory.filePath("small.fits");
    auto mono=sms::Image(47,31,1,.37f);
    sms::writeFits(small.toStdWString(),mono,header);
    write(mixed,"missing-first.fits\nsmall.fits\nsecond.fits\n");
    const QJsonObject mixedRequest{{"id","mixed-frame"},{"op","preview"},{"path",mixed},{"frame",1},
        {"solar_sequence",true},{"native",true},{"steps",QJsonArray{step("convert")}}};
    const auto adaptive=service.call(mixedRequest);
    require(adaptive["frames"]==3&&adaptive["width"]==47&&adaptive["height"]==31&&
        adaptive["source_channels"]==1&&raster(adaptive).pixelColor(0,0)==QColor(94,94,94),
        "Mixed image sequence did not use the dimensions and pixels of the chosen frame");
    const auto fallback=directory.filePath("mixed-cli.bmp");
    const auto direct=runCli(exe,{"preview",mixed,fallback,"frame","1","effect","convert","solar-sequence","1","native","1"});
    require(direct["has_frame_utc"].toBool()&&adaptive["has_frame_utc"].toBool()&&direct["utc"]==adaptive["utc"],
        "Timed FITS sequence lost UTC lookup in service or fallback preview");
    require(direct["frames"]==3&&raster(adaptive)==QImage(fallback),"CLI fallback did not match the adaptive preview");
    auto rgb=mixedRequest;rgb["frame"]=2;rgb.remove("solar_sequence");
    const auto rgbFrame=service.call(rgb);
    require(!rgbFrame["has_frame_utc"].toBool(),"An untimed sequence member inherited another frame's UTC");
    require(rgbFrame["width"]==image.w&&rgbFrame["height"]==image.h&&rgbFrame["source_channels"]==3,
        "Ordinary sequence preview did not adapt to an RGB frame after a monochrome one");

    const auto script=directory.filePath("cancel.lua");
    write(script,"print('running preview')\nwhile true do end\n");
    service.send({{"id","running"},{"op","preview"},{"path",path},
        {"steps",QJsonArray{step("imppg-original",{{"preset",script}})}}});
    require(service.line(QProcess::StandardError).contains("running preview"),"The in-flight script was not started");
    service.send({{"id","cancel"},{"op","cancel"},{"target","running"}});
    const auto cancel=service.receive(),cancelled=service.receive();
    require(cancel["id"]=="cancel"&&cancel["ok"].toBool()&&cancel["cancelled"].toBool(),"Cancel was not acknowledged");
    require(cancelled["id"]=="running"&&!cancelled["ok"].toBool()&&cancelled["cancelled"].toBool(),
            "The cancelled request delivered stale data");
    require(service.call(pixel)["linear"]==replaced["linear"],"Cancelled request damaged the session");
    service.finish();
}
}

int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    try{
        const QTemporaryDir directory;
        require(directory.isValid()&&app.arguments().size()==2,"Preview test requires worker binary and scratch space");
        testBoxFilter();
        testScriptEffects(app.arguments()[1],QDir(directory.path()));
        testLayers(app.arguments()[1],QDir(directory.path()));
        testService(app.arguments()[1],QDir(directory.path()));
        return 0;
    }catch(const std::exception& error){
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
