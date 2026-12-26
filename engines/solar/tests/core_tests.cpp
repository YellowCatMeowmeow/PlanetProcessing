#include "solar.hpp"
#include <QCoreApplication>
#include "registration.hpp"
#include "temporal_flat.hpp"
#ifdef _WIN32
#include <windows.h>
#endif
#include <bit>
#include <fstream>
#include <iostream>
#include <random>
#include <chrono>

using namespace solar;
static void require(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
static Image synthetic(){
    Image a(420,360);std::mt19937 random(17);
    for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x)if(std::hypot(x-205,y-170)<130)a.at(x,y)=.55f;
    for(int i=0;i<80;++i){int px=115+int(random()%170),py=85+int(random()%170);float v=.2f+float(random()%40)/100;
        for(int y=py-3;y<=py+3;++y)for(int x=px-3;x<=px+3;++x)if(std::hypot(x-205,y-170)<120)a.at(x,y)=v;}
    return blur(a,1.2);
}
static double mae(const Image& a,const Image& b){double sum=0;for(size_t i=0;i<a.p.size();++i)sum+=std::abs(a.p[i]-b.p[i]);return sum/a.p.size();}
int main(int argc,char** argv){
    QCoreApplication application(argc,argv);
    const auto temp=fs::temp_directory_path();
    const auto prefix=L"太阳 Native 测试_"+std::to_wstring(QCoreApplication::applicationPid());
    fs::path root=temp/prefix;
    // A previous run may have left a directory for this recycled PID.
    for(unsigned suffix=1;!fs::create_directory(root);++suffix)
        root=temp/(prefix+L"_"+std::to_wstring(suffix));
    int passed=0,failed=0;
    auto test=[&](const char* name,auto body){try{body();++passed;std::cout<<"PASS "<<name<<'\n';}catch(const std::exception& e){++failed;std::cout<<"FAIL "<<name<<": "<<e.what()<<'\n';}};
    Image ref=synthetic();
    test("multi-format export selection is order independent and resets extras",[&]{
        ExportOptions out;
        require(out.selectFormats("png,gif,mp4")==ExportFormat::Mp4&&out.png&&out.gif&&!out.tiff,"missing MP4 companions");
        require(out.selectFormats("tiff,gif,png")==ExportFormat::Gif&&out.png&&out.tiff&&!out.gif,"incorrect GIF companions");
        require(out.selectFormats("png")==ExportFormat::Png&&!out.png&&!out.tiff&&!out.gif,"leaked extra formats");
        for(auto invalid:{"","gif,","png,bad","fits,gif"}){
            bool rejected=false;
            try{out.selectFormats(invalid);}catch(const std::runtime_error&){rejected=true;}
            require(rejected,"accepted malformed export selection");
        }
    });
    test("disk centre and radius",[&]{auto d=detectDisk(ref);std::cout<<"disk "<<d.x<<' '<<d.y<<' '<<d.r<<'\n';require(d.valid&&std::abs(d.x-205)<3&&std::abs(d.y-170)<3&&std::abs(d.r-130)<4,"disk fit inaccurate");});
    test("local closeup is not a full disk",[&]{Image full(240,200);for(int y=0;y<full.h;++y)for(int x=0;x<full.w;++x)full.at(x,y)=float(.4+.05*std::sin(x*.07)*std::cos(y*.1));require(!detectDisk(full).valid,"closeup misidentified as disk");});
    test("disk translation and scale",[&]{Transform motion;motion.a=motion.d=.94;motion.tx=17;motion.ty=-11;Image source=warp(ref,ref.w,ref.h,motion);auto t=diskTransform(source,ref,detectDisk(source),detectDisk(ref));require(mae(ref,warp(source,ref.w,ref.h,t))<.015,"alignment error");});
    test("FFT subpixel translation",[&]{Transform motion;motion.tx=5.25;motion.ty=-3.5;auto source=warp(ref,ref.w,ref.h,motion);auto s=phaseShift(ref,source);std::cout<<"phase "<<s.x<<' '<<s.y<<' '<<s.confidence<<'\n';require(std::abs(s.x-5.25)<.8&&std::abs(s.y+3.5)<.8&&s.confidence>.15,"phase shift inaccurate");});
    test("temporal filter retains smooth motion",[&]{std::vector<double> p(81);for(size_t i=0;i<p.size();++i)p[i]=i*.08+(i%2?1.5:-1.5);auto c=jitterCorrections(p,40,15);double before=0,after=0;for(size_t i=10;i+10<p.size();++i){before+=std::abs(p[i+1]-2*p[i]+p[i-1]);after+=std::abs(p[i+1]+c[i+1]-2*(p[i]+c[i])+p[i-1]+c[i-1]);}require(after<before*.25&&std::abs(c[40])<1e-8,"jitter filter failed");require(std::abs((p[65]+c[65]-p[15]-c[15])-4)<.4,"smooth drift lost");});
    test("transit silhouettes, limb overlap and prominence do not move the disk",[&]{
        Image base(912,864);
        for(int y=0;y<base.h;++y)for(int x=0;x<base.w;++x){
            const double r=std::hypot(x-454.3,y-434.7);
            if(r<380)base.at(x,y)=float(.51-.16*r/380);
        }
        const auto anchor=detectDisk(blur(base,1.6));
        require(anchor.valid&&std::hypot(anchor.x-454.3,anchor.y-434.7)<.3,"subpixel limb");
        for(int cx:{90,135,340,563,805,830}){
            auto transit=base;
            for(int y=0;y<base.h;++y)for(int x=0;x<base.w;++x){
                if(std::hypot(x-454,y-57)<27)transit.at(x,y)=.37f;
                if(std::hypot(x-cx,(y-389)*2)<90||std::hypot(x-650,y-510)<35)transit.at(x,y)=0;
            }
            const auto disk=detectDisk(blur(transit,1.6));
            require(disk.valid&&std::hypot(disk.x-anchor.x,disk.y-anchor.y)<.3&&std::abs(disk.r-anchor.r)<.3,"transit moved disk");
        }
    });
    test("meridian flip retains a reliable anchor across blank exposures",[&]{
        const Disk disk{205,170,130,true};
        MeridianTracker tracker;
        require(!tracker.observe(ref,disk).transition,"first frame switched");
        auto dark=ref;for(float& v:dark.p)v*=.35f;
        require(!tracker.observe(dark,disk).transition,"brightness change mistaken for a flip");
        auto reversed=ref;std::reverse(reversed.p.begin(),reversed.p.end());
        require(!tracker.observe(Image(420,360),disk).transition,"cloud caused a flip");
        auto match=tracker.observe(reversed,{214,189,130,true});
        require(match.transition&&match.rotated&&match.opposite>.95,"missed flip after cloud");
        require(tracker.observe(ref,{}).rotated,"missing disk reset orientation");
        require(!tracker.observe(ref,disk).rotated,"return flip missed");
        MeridianTracker uniform;
        Image quiet(420,360);for(auto& v:quiet.p)v=.5f;
        uniform.observe(quiet,disk);
        require(!uniform.observe(quiet,disk).transition,"uniform disk falsely switched");
    });
    test("meridian fine roll rejects drift, re-anchors and survives a second flip",[&]{
        Image solarDisk(740,720);
        const Disk disk{365,350,310,true};
        std::mt19937 rng(414);
        for(int y=0;y<solarDisk.h;++y)for(int x=0;x<solarDisk.w;++x)
            if(std::hypot(x-disk.x,y-disk.y)<disk.r)solarDisk.at(x,y)=.25f+.6f*float(rng()%1000)/1000;
        solarDisk=blur(solarDisk,1.9);
        auto rotate=[&](double degrees){return warp(solarDisk,740,720,northTransform(disk,-degrees,false));};
        auto flipped=rotate(180.83);
        auto drifted=warp(flipped,740,720,{1,0,0,1,4.,-2.5});
        for(auto& v:drifted.p)v*=.65f;
        auto roll=meridianRoll(solarDisk,disk,drifted,disk);
        require(roll.pairs>=10&&std::abs(roll.degrees+.83)<.05,"translation or brightness biased roll");
        auto other=meridianRoll(solarDisk,disk,rotate(179.31),disk);
        require(other.pairs>=10&&std::abs(other.degrees-.69)<.05,"wrong sign of additional correction");
        require(!meridianRoll(solarDisk,disk,Image(740,720),disk).pairs,"blank frame gave a roll");
        auto dir=root/L"meridian-fine";fs::create_directory(dir);
        writeGray16(dir/L"1.tif",solarDisk);writeGray16(dir/L"2.tif",flipped);
        writeGray16(dir/L"3.tif",flipped);writeGray16(dir/L"4.tif",solarDisk);
        auto seq=loadSequence(dir);
        Settings cfg;cfg.mode=AlignMode::Hybrid;cfg.meridianFlip=true;cfg.linear=true;
        for(size_t index:{0u,2u}){
            seq.reference=index;analyze(seq,cfg);
            require(seq.frames[1].meridianPairs>=10&&seq.frames[3].meridianPairs>=10,"missed roll evidence");
            for(size_t j=0;j<seq.frames.size();++j){
                auto& f=seq.frames[j];
                const double expected=(index==2?.83:0.)-(j==1||j==2?.83:0.);
                require(std::abs(f.meridianExtra-expected)<.05,"inconsistent segment rotation");
                const auto aligned=warp(readFrame(seq,j),seq.w,seq.h,f.transform);
                require(mae(aligned,index==2?flipped:solarDisk)<.005,"residual angle after re-anchoring");
            }
        }
    });
    test("meridian correction composes once with limb registration and re-anchors",[&]{
        auto dir=root/L"meridian";fs::create_directory(dir);
        auto turned=ref;std::reverse(turned.p.begin(),turned.p.end());
        for(int j=0;j<6;++j)writeGray16(dir/(std::to_wstring(j)+L".tif"),j>=2&&j<=4?turned:ref);
        auto seq=loadSequence(dir);
        Settings cfg;cfg.meridianFlip=true;cfg.linear=true;cfg.flat.strength=1;
        for(auto mode:{AlignMode::Disk,AlignMode::Hybrid}){
            cfg.mode=mode;
            for(size_t index:{0u,3u}){
                seq.reference=index;
                analyze(seq,cfg);
                for(size_t j=0;j<seq.frames.size();++j){
                    auto& f=seq.frames[j];
                    require(f.halfTurn==((j>=2&&j<=4)!=(index==3)),"wrong orientation relative to reference");
                    require(f.meridianTransition==(j==2||j==5),"spurious meridian boundary");
                    auto aligned=warp(readFrame(seq,j),seq.w,seq.h,f.transform);
                    require(mae(aligned,index==3?turned:ref)<.002,"unstable flipped geometry");
                }
            }
        }
        for(double strength:{0.,1.}){
            cfg.flat.strength=strength;
            auto path=dir/L"meridian.sunproj";saveProject(path,seq,cfg);
            Sequence loaded;Settings restored;loadProject(path,loaded,restored);
            require(restored.meridianFlip&&restored.flat.strength==strength,"meridian setting not restored");
        }
        auto oldSignature=analysisSignature(seq,cfg);
        cfg.meridianFlip=false;
        require(analysisSignature(seq,cfg)!=oldSignature,"stale flip decision");
        analyze(seq,cfg);
        for(auto& f:seq.frames)require(!f.halfTurn&&!f.meridianTransition&&f.transform.a>0,"disabled correction still active");
    });
    test("adjacent texture rejects occlusions and preserves drift and arbitrary anchor",[&]{
        std::mt19937 rng(13);Image texture(320,320);
        for(auto& v:texture.p)v=float(rng()%1000)/1000;
        texture=blur(texture,1.35);
        constexpr int count=31,anchor=14;
        AdjacentDiskTracker tracker(145);
        for(int i=0;i<count;++i){
            Transform t;t.tx=.15*(i-anchor)+(i%2?.22:0.);
            auto frame=warp(texture,320,320,t);
            if(i==16)for(int y=62;y<132;++y)for(int x=56;x<129;++x)frame.at(x,y)=0;
            tracker.observe(i,frame,{160,160,145,true});
        }
        auto offsets=tracker.corrections(count,anchor,15);
        require(offsets[anchor].x==0&&offsets[anchor].y==0,"anchor moved");
        double error=0;
        for(int i=2;i<count-2;++i)error+=std::abs(offsets[i].x+(i%2?.22:0.))+std::abs(offsets[i].y);
        require(error/(count-4)<.065,"neighbor correction failed or lost linear drift");
        require(std::abs(offsets.front().x-offsets.back().x)<.2,"endpoint drift");
        AdjacentDiskTracker blank(145);
        for(int i=0;i<5;++i)blank.observe(i,Image(320,320),{160,160,145,true});
        for(auto d:blank.corrections(5,0,21))require(!d.x&&!d.y,"empty texture shifted disk");
        Transform move;move.tx=8.45;move.ty=-5.25;
        auto shift=textureShift(texture,warp(texture,320,320,move));
        require(shift.confidence>.45&&std::hypot(shift.x-move.tx,shift.y-move.ty)<.25,"texture subpixel shift");
    });
    test("local temporal flat removes transparency without averaging a transient",[&]{
        Image quiet(160,160);Disk disk{80,80,72,true};
        for(int y=0;y<160;++y)for(int x=0;x<160;++x)if(std::hypot(x-80,y-80)<72)quiet.at(x,y)=.48f;
        Image cloudy=quiet;
        for(int y=0;y<160;++y)for(int x=0;x<160;++x)cloudy.at(x,y)*=float(.8+.18*std::sin((x-80)*.031));
        for(int y=74;y<=78;++y)for(int x=48;x<=52;++x)cloudy.at(x,y)*=1.65f;
        Settings s;s.flat.strength=1;s.flat.scale=.13;s.linear=true;
        auto field=estimateFlat(cloudy,{&quiet,&quiet,&quiet,&cloudy},nullptr,disk,s.flat);
        require(!field.review&&field.peak<=s.flat.limit&&field.neighbors==4,"unreliable flat");
        auto narrowRange=s.flat;
        narrowRange.limit=field.peak-.00001;
        auto saturated=estimateFlat(cloudy,{&quiet,&quiet,&quiet,&cloudy},nullptr,disk,narrowRange);
        require(saturated.review&&saturated.limited>0&&std::string(saturated.issue)=="limit"&&
                std::abs(saturated.peak-narrowRange.limit)<1e-6,"small saturated patch not flagged");
        cloudy.rgb.resize(3*cloudy.p.size());
        for(size_t i=0;i<cloudy.p.size();++i)for(int c=0;c<3;++c)cloudy.rgb[3*i+c]=cloudy.p[i]*(1+c*.1f);
        auto out=processLinear(cloudy,quiet,{},s,{},1,&field.gain);
        double before=0,after=0;
        for(int x=30;x<=130;++x){
            before+=std::abs(cloudy.at(x,90)-.384);
            after+=std::abs(out.at(x,90)-.384);
        }
        double ratio=out.at(50,76)/out.at(50,82);
        std::cout<<"flat residual "<<before/101<<" -> "<<after/101<<" event ratio "<<ratio<<std::endl;
        require(after<before*.5&&std::abs(ratio/1.65-1)<.05,"local variation or event peak");
        require(out.at(0,0)==0&&out.at(8,80)==cloudy.at(8,80)&&std::abs(out.rgb[(76*160+50)*3+2]/out.at(50,76)-1.2)<1e-5,"limb or color changed");
        auto custom=s.flat;custom.meter={.48,.44,.1,.1};custom.protect={.25,.42,.1,.1};
        auto limited=estimateFlat(cloudy,{&quiet,&quiet,&quiet},nullptr,disk,custom);
        require(limited.meterSamples>100&&limited.gain.at(50,76)==1,"protected event or quiet region");
        custom.meter={.01,.01,.03,.03};
        require(estimateFlat(cloudy,{&quiet,&quiet},nullptr,disk,custom).review,"meter off disk");
        auto missing=estimateFlat(cloudy,{&quiet},nullptr,disk,s.flat);
        require(missing.gain.empty()&&missing.review,"single neighbor accepted");
        auto persistent=estimateFlat(cloudy,{&cloudy,&cloudy},nullptr,disk,s.flat);
        require(persistent.peak<1.0001,"unstable at steady state");
        s.flat.anchor=1;
        auto anchored=estimateFlat(cloudy,{&cloudy,&cloudy},&quiet,disk,s.flat);
        require(anchored.peak>1.1,"anchor failed to correct persistent gradient");
        Image black(160,160);
        require(estimateFlat(black,{&quiet,&quiet},nullptr,disk,s.flat).gain.empty(),"black frame amplified");
    });
    if(const auto file=qEnvironmentVariable("PP_SOLAR_INJECTION").toStdWString();!file.empty())test("measured solar proxy cloud and event injection",[&]{
        auto original=thumbnail(readImage(file),192);
        auto disk=detectDisk(original);require(disk.valid,"real solar disk");
        Image cloudy=original;
        for(int y=0;y<original.h;++y)for(int x=0;x<original.w;++x){
            double k=.78-.15*std::sin((x-disk.x)*2/disk.r);
            if(std::hypot(x-disk.x-.25*disk.r,y-disk.y)<4)k*=1.55;
            cloudy.at(x,y)*=float(k);
        }
        Settings s;s.flat.strength=.8;s.flat.radius=3;s.linear=true;
        auto field=estimateFlat(cloudy,{&original,&original,&original,&original},nullptr,disk,s.flat);
        auto out=processLinear(cloudy,original,profile(original),s,{},1,&field.gain);
        double after=0,before=0,count=0,event=0,samples=0;
        for(int y=0;y<original.h;++y)for(int x=0;x<original.w;++x){
            if(std::hypot(x-disk.x,y-disk.y)>.7*disk.r||original.at(x,y)<.02)continue;
            const double ratio=out.at(x,y)/original.at(x,y)/.78;
            if(std::hypot(x-disk.x-.25*disk.r,y-disk.y)<4){event+=ratio;++samples;continue;}
            before+=std::abs(cloudy.at(x,y)/original.at(x,y)/.78-1);after+=std::abs(ratio-1);++count;
        }
        std::cout<<"injected real proxy error "<<before/count<<" -> "<<after/count<<" peak "<<event/samples<<" vs 1.55"<<std::endl;
        require(after<before*.5&&std::abs(event/samples/1.55-1)<.05,"real injection exceeded tolerance");
    });
    test("cloud gradient reduction",[&]{Image cloudy=ref;for(int y=0;y<ref.h;++y)for(int x=0;x<ref.w;++x)cloudy.at(x,y)*=float(.58+.42*x/(ref.w-1));auto corrected=correctCloud(cloudy,ref,profile(ref),1,.16);auto spread=[&](const Image& in){Image low=blur(in,18),base=blur(ref,18);double sum=0,sq=0,n=0;for(int y=0;y<ref.h;++y)for(int x=0;x<ref.w;++x)if(std::hypot(x-205,y-170)<85){double v=std::log(std::max(low.at(x,y),1e-6f)/std::max(base.at(x,y),1e-6f));sum+=v;sq+=v*v;++n;}return std::sqrt(sq/n-sum*sum/(n*n));};double before=spread(cloudy),after=spread(corrected);std::cout<<"cloud "<<before<<" -> "<<after<<'\n';require(after<before*.55,"cloud gradient not reduced");});
    test("16-bit TIFF unicode roundtrip",[&]{fs::path path=root/L"精度 测试.tif";writeGray16(path,ref);auto read=readImage(path);require(read.w==ref.w&&read.h==ref.h&&mae(read,ref)<1./65535,"16-bit precision lost");});
    test("48-bit TIFF and PNG roundtrip",[&]{Settings s;s.palette=Palette::Mono;s.sharpen=0;s.match=0;auto rgb=process(ref,ref,profile(ref),s,{},1);writeRGB(root/L"彩色16.tif",rgb,true);writeRGB(root/L"preview.png",rgb,false);auto read=readImage(root/L"彩色16.tif");require(read.w==ref.w&&std::abs(read.p[50000]-rgb.p[150000]/65535.)<2./65535,"RGB16 precision lost");require(readImage(root/L"preview.png").w==ref.w,"PNG read failed");});
    test("gain matching retains black sky",[&]{Image dark=ref;for(float& p:dark.p)p*=.6f;Settings s;s.sharpen=0;s.palette=Palette::Mono;s.match=1;auto p=profile(ref);auto output=process(dark,ref,p,s,{},p.mid/profile(dark).mid),base=process(ref,ref,p,s,{},1);double diff=0;for(size_t i=0;i<output.p.size();++i)diff+=std::abs(int(output.p[i])-int(base.p[i]));require(diff/output.p.size()<2,"brightness matching inconsistent");require(output.p[0]==0,"black background raised");});
    fs::path source=root/L"source";fs::create_directory(source);writeGray16(source/L"frame_10.tif",ref);writeGray16(source/L"frame_2.tif",ref);writeGray16(source/L"frame_1.tif",ref);
    test("natural file order",[&]{auto s=loadSequence(source);require(s.frames[1].path.filename()==L"frame_2.tif","natural sorting failed");});
    test("stored photometry sample matches re-decoding a mono TIFF",[&]{
        auto s=loadSequence(source);Settings cfg;
        cfg.mode=AlignMode::Disk;cfg.linear=true;cfg.flat.strength=.8;
        analyze(s,cfg);
        for(size_t i=0;i<s.frames.size();++i)s.frames[i].flatSample=sampleFlatSource(readFrame(s,i));
        auto uncached=s;
        for(auto& frame:uncached.frames)frame.flatSample.reset();
        const std::vector<size_t> indices{0,1,2};
        TemporalFlat reused(s,cfg,indices),direct(uncached,cfg,indices);
        for(size_t i:indices){
            const auto a=reused.estimate(i),b=direct.estimate(i);
            require(!a.gain.empty()&&a.gain.p==b.gain.p&&a.coverage==b.coverage&&a.rms==b.rms,
                    "sample reuse changed temporal gain");
        }
    });
    test("read ahead keeps decode errors on their original frame",[&]{
        const auto folder=root/L"read-ahead";fs::create_directory(folder);
        for(int i=0;i<9;++i){
            auto path=folder/(std::to_wstring(i)+L".tif");
            if(i==3)std::ofstream(path,std::ios::binary)<<"invalid";
            else writeGray16(path,ref);
        }
        auto seq=loadSequence(folder);seq.reference=6;
        screenSequence(seq,root/L"read-ahead-keep",0,false);
        for(size_t i=0;i<seq.frames.size();++i)require(seq.frames[i].readable==(i!=3),"screening shifted a frame");
        Settings cfg;cfg.mode=AlignMode::Disk;analyze(seq,cfg);
        for(size_t i=0;i<seq.frames.size();++i)require(seq.frames[i].readable==(i!=3),"alignment shifted a frame");
    });
    test("brightness screening is two-sided, stable and optional",[&]{
        std::vector<double> levels{1.,.95,.90,.85,.80,.5,.49,.48,.47,.46,.45};
        for(size_t i=0;i<levels.size();++i)
            require(brightnessJumpPercent(levels,i)==0,"monotonic fade or exposure step rejected");
        levels={1,1,-1,.6,-1,1,1};
        require(std::abs(brightnessJumpPercent(levels,3)+40)<1.e-8,"invalid neighbor affected the baseline");
        levels[0]=-1;
        require(brightnessJumpPercent(levels,3)==0,"not enough evidence on one side");
        const auto folder=root/L"transient-light";fs::create_directory(folder);
        for(int i=0;i<19;++i){
            auto im=ref;
            const float light=i>=5&&i<=7?.78f:i==13?1.24f:1.f;
            for(auto& v:im.p)v*=light;
            if(i==10)for(int y=150;y<162;++y)for(int x=208;x<220;++x)im.at(x,y)=.95f;
            writeGray16(folder/(std::to_wstring(100+i)+L".tif"),im);
        }
        auto seq=loadSequence(folder);seq.reference=6;
        const auto list=screenSequence(seq,root/L"transient-screen",0,true,{},true,12);
        for(int i=0;i<19;++i)
            require(seq.frames[i].enabled==((i<5||i>7)&&i!=13),"wrong transient or flare rejection");
        require(seq.frames[5].metrics.reason.find("brightness dip")!=std::string::npos&&
                seq.frames[13].metrics.reason.find("brightness spike")!=std::string::npos,"no rejection reason");
        const auto kept=loadSequence(list);
        require(kept.frames.size()==15&&kept.frames[kept.reference].recordingIndex==4&&
                kept.frames[5].recordingIndex==8,"reference selection or source indices lost");
        auto original=loadSequence(folder);
        require(loadSequence(screenSequence(original,root/L"off",0,true)).frames.size()==19,"old preset changed");
        require(loadSequence(screenSequence(original,root/L"manual",100,true,{},false,12)).frames.size()==19,
                "manual selection overridden");
        Settings cfg;cfg.flat.strength=1;cfg.flat.recoverDisk=true;cfg.linear=true;
        saveProject(root/L"flat-recovery.sunproj",original,cfg);
        Sequence restored;Settings settings;
        loadProject(root/L"flat-recovery.sunproj",restored,settings);
        require(settings.flat.recoverDisk&&settings.flat.strength==1,"lost flat recovery setting");
    });
    test("full disk flat remeters a cloud dip without replacing local events",[&]{
        auto cloudy=ref;
        for(auto& v:cloudy.p)v*=.8f;
        for(int y=120;y<125;++y)for(int x=188;x<194;++x)cloudy.at(x,y)=.72f;
        Settings cfg;cfg.linear=true;cfg.match=1;cfg.flat.strength=1;cfg.flat.recoverDisk=true;
        const auto p=profile(ref);
        auto field=estimateFlat(cloudy,{&ref,&ref,&ref},nullptr,p.disk,cfg.flat);
        require(!field.gain.empty(),"cannot estimate recovery field");
        double gain=0;
        auto out=processLinear(cloudy,ref,p,cfg,{},1.20,&field.gain,&gain);
        require(std::abs(gain-1.25)<.003&&mae(out,ref)<.002&&out.at(190,122)>.86f,"residual dip or lost event");
        cfg.match=0;
        processLinear(cloudy,ref,p,cfg,{},1.20,&field.gain,&gain);
        require(gain==1,"matching disabled but remeter changed exposure");
        cfg.match=1;cfg.flat.recoverDisk=false;
        processLinear(cloudy,ref,p,cfg,{},1.20,&field.gain,&gain);
        require(std::abs(gain-1.2)<1.e-5,"old flat setting no longer respected");
    });
    test("local cloud rejection preserves exposure changes, small spots and bright events",[&]{
        std::vector<Frame> f(11);
        auto baseline=measure(ref);
        for(auto& frame:f)frame.metrics=baseline;
        auto change=[&](auto fn){
            Image modified=ref;
            for(int y=0;y<ref.h;++y)for(int x=0;x<ref.w;++x)fn(x,y,modified.at(x,y));
            f[5].metrics.tiles=diskTiles(modified,baseline.disk);
            scoreQuality(f);
        };
        change([](int,int,float& v){v*=.58f;});
        require(f[5].metrics.score>=60,"uniform exposure mistaken for cloud");
        change([](int x,int y,float& v){if(x>237)v*=1.5f;if(std::hypot(x-158,y-152)<7)v*=.1f;});
        require(f[5].metrics.score>=60,"small spot or bright region mistaken for cloud");
        change([](int x,int,float& v){if(x>255)v*=.55f;});
        require(f[5].metrics.score<55&&f[5].metrics.reason.find("local shadow")!=std::string::npos,"dark band survived screening");
        require(f[4].metrics.score>=60&&f[6].metrics.score>=60,"shadow contaminated neighboring scores");
        ShadowCells cells;
        const DiskTiles* nearby[]={&f[4].metrics.tiles,&f[6].metrics.tiles};
        auto dark=localizedShadow(f[5].metrics.tiles,nearby,&cells);
        require(dark>=shadowThreshold&&cells.count()>=3&&!cells[40],"cloud marker on wrong tiles");
        require(localizedShadow(f[4].metrics.tiles,nearby,&cells)==0&&cells.none(),"stale tile markers");
        auto offcenter=baseline.disk;
        offcenter.x=offcenter.r*.68;
        auto cropped=diskTiles(ref,offcenter);
        require(!cropped[36],"out-of-bounds tile was flagged as dark");
    });
    test("quality structural hard rejection",[&]{std::vector<Frame> f(9);for(auto& frame:f){frame.metrics=measure(ref);frame.metrics.sharpness=.1;frame.metrics.seam=2;}f.back().metrics.w=700;f.back().metrics.h=600;f.back().metrics.seam=9;scoreQuality(f);require(f.back().metrics.score<35,"bad structure escaped hard cap");});
    test("project identity and frame selection",[&]{auto s=loadSequence(source);Settings settings;settings.mode=AlignMode::Disk;s.frames[1].enabled=false;saveProject(root/L"项目.sunproj",s,settings);Sequence restored;Settings restoredSettings;loadProject(root/L"项目.sunproj",restored,restoredSettings);require(restored.frames.size()==3&&!restored.frames[1].enabled&&!restored.analyzed,"project state mismatch");std::ofstream altered(source/L"frame_2.tif",std::ios::app);altered<<'x';altered.close();bool refused=false;try{loadProject(root/L"项目.sunproj",restored,restoredSettings);}catch(...){refused=true;}require(refused,"changed source accepted");writeGray16(source/L"frame_2.tif",ref);});
    test("safe export, disabled frames, stale analysis",[&]{auto s=loadSequence(source);Settings settings;settings.mode=AlignMode::Disk;s.frames[1].enabled=false;analyze(s,settings);bool refused=false;try{exportSequence(s,settings,source,true);}catch(...){refused=true;}require(refused,"source output allowed");auto output=exportSequence(s,settings,root/L"out",true);int count=0;for(auto& e:fs::directory_iterator(output))if(e.path().extension()==L".tif")++count;require(count==2,"disabled frame exported");std::ifstream manifest(output/L"manifest.json");std::string text((std::istreambuf_iterator<char>(manifest)),{});require(text.find("\"complete\": true")!=std::string::npos,"export not marked complete");s.frames[1].enabled=true;refused=false;try{exportSequence(s,settings,root/L"out",true);}catch(...){refused=true;}require(refused,"stale transform exported");});
    test("cancellation leaves sequence unchanged",[&]{auto s=loadSequence(source);Settings settings;settings.mode=AlignMode::Disk;std::atomic_bool cancel=true;bool stopped=false;try{analyze(s,settings,{},&cancel);}catch(const Cancelled&){stopped=true;}require(stopped&&!s.analyzed,"cancelled analysis committed");});
    test("corrupt frame isolated",[&]{std::ofstream broken(source/L"frame_99.tif");broken<<"broken";broken.close();auto s=loadSequence(source);Settings settings;settings.mode=AlignMode::Disk;analyze(s,settings);require(!s.frames.back().readable&&!s.frames.back().enabled&&s.frames.back().metrics.score==0,"corrupt frame escaped");});
    test("first corrupt frame does not block import",[&]{std::ofstream broken(source/L"frame_0.tif");broken<<"broken";broken.close();auto s=loadSequence(source);require(s.reference==1&&!s.frames[0].readable&&!s.frames[0].enabled,"bad first frame blocked import");fs::remove(source/L"frame_0.tif");});
    test("reference gain stays one after temporal smoothing",[&]{Image dark=ref;for(auto& v:dark.p)v*=.6f;writeGray16(source/L"frame_2.tif",dark);auto s=loadSequence(source);Settings settings;settings.mode=AlignMode::Disk;analyze(s,settings);require(std::abs(s.frames[s.reference].gain-1)<1e-7,"reference brightness drifted");writeGray16(source/L"frame_2.tif",ref);});
    test("cancelled export keeps an incomplete manifest",[&]{auto s=loadSequence(source);Settings settings;settings.mode=AlignMode::Disk;analyze(s,settings);std::atomic_bool cancel=false;bool stopped=false;try{exportSequence(s,settings,root/L"cancel_out",false,0,[&](size_t,size_t,const std::wstring&){cancel=true;},&cancel);}catch(const Cancelled&){stopped=true;}require(stopped,"export cancellation ignored");auto run=fs::directory_iterator(root/L"cancel_out")->path();std::ifstream file(run/L"manifest.json");std::string text((std::istreambuf_iterator<char>(file)),{});require(text.find("\"complete\": false")!=std::string::npos&&text.find("\"written_frames\": 1")!=std::string::npos,"partial output mislabeled");});
    test("FITS unsigned 16-bit scale and row direction",[&]{fs::path path=root/L"测试.fits";std::ofstream f(path,std::ios::binary);auto card=[&](std::string v){v.resize(80,' ');f<<v;};card("SIMPLE  =                    T");card("BITPIX  =                   16");card("NAXIS   =                    2");card("NAXIS1  =                    2");card("NAXIS2  =                    2");card("BZERO   =                32768");card("BSCALE  =                    1");card("END");std::string padding(2880-8*80,' ');f<<padding;unsigned char pixels[]={0x80,0x00,0xff,0xff,0x00,0x00,0x7f,0xff};f.write(reinterpret_cast<char*>(pixels),8);f.close();auto image=readImage(path);require(image.w==2&&image.h==2&&std::abs(image.at(0,0)-32768./65535)<1e-6&&image.at(1,0)==1&&image.at(0,1)==0,"FITS scaling/orientation failed");});
    test("floating FITS blocks, RGB plane order and incomplete rows",[&]{
        const auto path=root/L"float-planes.fits";
        constexpr int w=517,h=509;
        for(bool topDown:{true,false}){
            std::ofstream out(path,std::ios::binary);
            auto card=[&](std::string line){line.resize(80,' ');out<<line;};
            card("SIMPLE  = T");card("BITPIX  = -32");card("NAXIS   = 3");
            card("NAXIS1  = 517");card("NAXIS2  = 509");card("NAXIS3  = 3");
            card(topDown?"ROWORDER= 'TOP-DOWN'":"ROWORDER= 'BOTTOM-UP'");card("END");
            out<<std::string(2880-8*80,' ');
            for(int c=0;c<3;++c)for(int y=0;y<h;++y){
                const unsigned char sample[]={static_cast<unsigned char>(0x3f+c),0,static_cast<unsigned char>(y>>8),static_cast<unsigned char>(y)};
                const unsigned char invalid[]={0x7f,0x80,0,0};
                for(int x=0;x<w;++x)out.write(reinterpret_cast<const char*>(x?sample:invalid),4);
            }
            out.close();
            const auto im=readImage(path);
            require(im.color()&&im.w==w&&im.h==h,"wrong floating FITS size");
            for(int y=0;y<h;++y)for(int c=0;c<3;++c){
                const size_t row=size_t(y)*w*3;
                const auto bits=(uint32_t(0x3f+c)<<24)|uint32_t(topDown?y:h-1-y);
                require(im.rgb[row+c]==0&&im.rgb[row+3*(w-1)+c]==std::bit_cast<float>(bits),"float FITS plane or row changed");
            }
        }
        fs::resize_file(path,fs::file_size(path)-1);
        bool rejected=false;try{readImage(path);}catch(const std::exception&){rejected=true;}
        require(rejected,"truncated floating FITS accepted");
    });
    test("gradient nodes and Photoshop-style midpoint",[&]{
        std::vector<GradientStop> stops={{0,{0,0,0},.25},{1,{1,.8,.4},.5}};
        auto mid=gradientColor(stops,.25),end=gradientColor(stops,1);
        require(std::abs(mid[0]-.5)<1e-9&&std::abs(mid[1]-.4)<1e-9&&end[2]==.4,"gradient midpoint incorrect");
        stops.insert(stops.begin()+1,{.6,{.2,.7,.4},.5});
        require(gradientColor(stops,.6)==stops[1].color,"gradient control point not exact");
        Image ramp(256,256);
        for(size_t i=0;i<ramp.p.size();++i)ramp.p[i]=float(i)/65535;
        for(bool invert:{false,true}){
            auto colors=ramp;
            colors.rgb=colorize(ramp.p,stops,invert,1.45);
            const auto coded=applyGradientCodes(ramp,gradientCodes(stops,invert,1.45));
            require(coded.p==pixelCodes(colors).p,"movie palette changed a 16-bit sample");
        }
    });
    test("custom gradient reaches exported RGB16 channels",[&]{
        Image ramp(512,2);for(int y=0;y<2;++y)for(int x=0;x<512;++x)ramp.at(x,y)=float(x)/511;
        Settings s;s.match=0;s.sharpenMode=SharpenMode::Legacy;s.sharpen=0;s.palette=Palette::Custom;
        s.gradient={{0,{0,0,1},.5},{1,{1,0,0},.5}};Profile p;p.low=0;p.high=1;
        auto rgb=process(ramp,ramp,p,s,{},1);
        require(rgb.p[2]==65535&&rgb.p[511*3]==65535&&rgb.p[511*3+2]==0,"custom RGB mapping ignored");
    });
    test("wavelet zero strengths are an identity",[&]{require(mae(ref,waveletSharpen(ref,1,0,12,0,0))==0,"disabled wavelets changed image");});
    test("HF and LF wavelets select different spatial scales",[&]{
        Image pattern(512,128);for(int y=0;y<pattern.h;++y)for(int x=0;x<pattern.w;++x)
            pattern.at(x,y)=float(.5+.04*std::cos(2*3.141592653589793*x/8)+.04*std::cos(2*3.141592653589793*x/128));
        auto hf=waveletSharpen(pattern,1,200,12,0,0),lf=waveletSharpen(pattern,1,0,12,200,0);
        auto amplitude=[](const Image& a,int period){double v=0;for(int x=0;x<a.w;++x)v+=(a.at(x,64)-.5)*std::cos(2*3.141592653589793*x/period);return std::abs(v)*2/a.w;};
        require(amplitude(hf,8)>amplitude(lf,8)*1.1,"HF did not isolate fine detail");
        require(amplitude(lf,128)>amplitude(hf,128)*1.1,"LF did not isolate broad detail");
    });
    test("adaptive wavelet threshold avoids amplifying noise",[&]{
        Image noise(240,200);std::mt19937 generator(91);std::normal_distribution<float> normal(0,.01f);
        for(auto& v:noise.p)v=.5f+normal(generator);
        auto raw=waveletSharpen(noise,1,200,12,0,0),protectedImage=waveletSharpen(noise,1,200,12,0,100);
        auto variance=[](const Image& a){double sum=0;for(float v:a.p)sum+=(v-.5)*(v-.5);return sum/a.p.size();};
        require(variance(protectedImage)<variance(raw)*.6,"adaptive threshold did not suppress noise amplification");
    });
    test("Wiener preserves DC and mirrored tile boundaries",[&]{
        Image flat(500,390);std::fill(flat.p.begin(),flat.p.end(),.42f);
        auto corrected=wienerDeconvolve(flat,3,1.4);double maximum=0;
        for(float v:corrected.p)maximum=std::max(maximum,std::abs(double(v)-.42));
        require(maximum<2e-5,"Wiener introduced bias or tile seams");
        require(mae(flat,wienerDeconvolve(flat,0,1.4))==0,"disabled Wiener changed image");
    });
    test("Wiener reduces known Gaussian blur error",[&]{
        Image truth(420,260);for(int y=0;y<truth.h;++y)for(int x=0;x<truth.w;++x)
            truth.at(x,y)=float(.5+.15*std::cos(x*.35)+.10*std::cos(y*.27));
        auto blurred=blur(truth,1.2),restored=wienerDeconvolve(blurred,2,1.2);
        auto mse=[&](const Image& a){double error=0;size_t n=0;for(int y=32;y<a.h-32;++y)for(int x=32;x<a.w-32;++x){double d=a.at(x,y)-truth.at(x,y);error+=d*d;++n;}return error/n;};
        std::cout<<"Wiener MSE "<<mse(blurred)<<" -> "<<mse(restored)<<'\n';
        require(mse(restored)<mse(blurred)*.5,"Wiener did not recover known blur");
    });
    test("project v2 preserves gradient and deconvolution",[&]{
        auto s=loadSequence(source);Settings config;config.palette=Palette::Custom;config.wienerStrength=2.5;config.hfStrength=200;config.lfSize=16;
        config.gradient={{0,{0,0,0},.23},{.45,{.8,.1,0},.72},{1,{1,.9,.6},.5}};
        saveProject(root/L"v2.sunproj",s,config);Sequence loaded;Settings restored;loadProject(root/L"v2.sunproj",loaded,restored);
        require(restored.wienerStrength==2.5&&restored.hfStrength==200&&restored.gradient[1].midpoint==.72&&restored.palette==Palette::Custom,"project v2 lost new settings");
        config.gradient[1].position=0;saveProject(root/L"bad-gradient.sunproj",s,config);bool refused=false;
        try{loadProject(root/L"bad-gradient.sunproj",loaded,restored);}catch(...){refused=true;}
        require(refused,"invalid duplicate gradient positions accepted");
    });
    test("native v1 project retains the legacy sharpening mode",[&]{
        auto s=loadSequence(source);Settings config;config.palette=Palette::Mono;saveProject(root/L"new.sunproj",s,config);
        std::ifstream in(root/L"new.sunproj");std::ofstream old(root/L"v1.sunproj");std::string line;
        while(std::getline(in,line)){if(line.rfind("ENHANCEMENT ",0)==0||line.rfind("SOLAR ",0)==0||line.rfind("PLAYBACK ",0)==0)continue;if(line=="SOLARTIMELAB_NATIVE 4")line="SOLARTIMELAB_NATIVE 1";old<<line<<'\n';}old.close();
        Sequence restored;Settings restoredSettings;loadProject(root/L"v1.sunproj",restored,restoredSettings);
        require(restoredSettings.sharpenMode==SharpenMode::Legacy,"v1 project unexpectedly enabled new sharpening");
    });
    test("playback cache skips disabled frames and keeps source order",[&]{
        auto s=loadSequence(source);s.frames[1].enabled=false;s.frames.back().enabled=false;Settings config;config.sharpenMode=SharpenMode::Legacy;config.sharpen=0;
        auto cache=preparePlayback(s,config,160,false);require(cache->count()==2&&cache->sourceIndex(0)==0&&cache->sourceIndex(1)==2,"playback cache order incorrect");
        auto frame=cache->read(1);require(frame.w==160&&frame.pixels.size()==size_t(frame.w)*frame.h,"playback cache pixel size mismatch");
        bool outOfRange=false;try{cache->read(2);}catch(...){outOfRange=true;}require(outOfRange,"playback read beyond cache");
    });
    test("playback clock does not accumulate per-frame timer delay",[&]{
        require(playbackOrdinal(60,25)==1500&&playbackOrdinal(3600,25)==90000,"playback clock drifted");
        require(playbackOrdinal(.12,25)==3&&playbackOrdinal(.039,25)==0,"late tick did not follow timeline");
        require(playbackOrdinal(-1,25)==0,"negative playback time wrapped");
    });
    test("cancelled playback preparation releases its temporary cache",[&]{
        auto s=loadSequence(source);s.frames.back().enabled=false;Settings config;std::atomic_bool cancel=false;bool stopped=false;
        try{preparePlayback(s,config,128,false,[&](size_t,size_t,const std::wstring&){cancel=true;},&cancel);}catch(const Cancelled&){stopped=true;}
        require(stopped,"playback preparation ignored cancellation");
    });
    test("cancellation at the last playback frame does not start playback",[&]{
        auto s=loadSequence(source);s.frames.back().enabled=false;Settings config;std::atomic_bool cancel=false;bool stopped=false;
        try{preparePlayback(s,config,128,false,[&](size_t i,size_t n,const std::wstring&){if(i==n)cancel=true;},&cancel);}catch(const Cancelled&){stopped=true;}
        require(stopped,"last-frame cancellation returned a playable cache");
    });
    test("STF identity endpoints and midtones transfer",[&]{
        Settings s;for(double x:{0.,.01,.2,.5,.9,1.})require(std::abs(stfTransfer(x,s)-x)<1e-10,"neutral STF changed pixels");
        s.stfShadows=.1;s.stfHighlights=.9;s.stfMidtones=.25;
        require(stfTransfer(.05,s)==0&&stfTransfer(.95,s)==1&&std::abs(stfTransfer(.3,s)-.5)<1e-9,"STF clipping/midpoint failed");
    });
    test("STF preview export opt-in and full resolution",[&]{
        Settings s;s.sharpenMode=SharpenMode::Legacy;s.sharpen=0;s.palette=Palette::Mono;s.match=0;s.stfEnabled=true;s.stfMidtones=.2;Profile p=profile(ref);
        auto raw=process(ref,ref,p,s,{},1);s.stfEnabled=false;auto neutral=process(ref,ref,p,s,{},1);require(raw.p==neutral.p,"preview STF leaked into export");
        s.stfEnabled=true;auto preview=renderPreview(ref,ref,p,s,{},1,0,false);s.stfExport=true;auto output=process(ref,ref,p,s,{},1);
        require(preview.w==ref.w&&preview.pixels==bgra(output,ref.w),"STF preview/export differ");require(output.p!=raw.p,"export opt-in ignored");
    });
    test("auto STF reaches target median on a known disk",[&]{
        Settings s;auto p=profile(ref);p.high=.8;autoSTF(ref,p,s);double value=std::clamp((.55-p.low)/(p.high-p.low),0.,1.);
        require(s.stfEnabled&&s.stfShadows<s.stfHighlights&&std::abs(stfTransfer(value,s)-.25)<.03,"auto STF target not reached");
        require(s.stfShadows==0,"auto STF clipped the solar limb despite a black sky background");
    });
    test("capture UTC parsing timezone rollover and missing timestamps",[&]{
        auto modern=captureTime(L"2026-10-10_03-52-30_太阳_Hα_lapl.tif",480),old=captureTime(L"2026-07-14-0533_9-U-Sun_lapl.tif",0);
        require(modern&&*modern=="2026-10-09T19:52:30Z"&&old&&*old=="2026-07-14T05:33:54Z","capture time wrong");
        require(!captureTime(L"1.tif")&&!parseUtc("2026-02-30T12:00:00Z")&&!parseUtc("2026-10-01 25:00:00"),"invalid UTC accepted");
        auto utc=parseUtc("2026-10-10 07:52:30");require(utc&&formatUtc(*utc)=="2026-10-10T07:52:30Z","UTC roundtrip failed");
    });
    test("solar ephemeris seasonal tilt and position angle",[&]{
        auto autumn=solarEphemeris(*parseUtc("2026-09-07T00:00:00Z"));auto spring=solarEphemeris(*parseUtc("2026-03-07T00:00:00Z"));
        require(autumn.b0Degrees>7&&autumn.b0Degrees<7.26&&spring.b0Degrees< -7&&std::abs(autumn.pAngleDegrees)<27,"solar ephemeris implausible");
    });
    test("solar anchor orientation and reflection recover known transforms",[&]{
        Disk disk{205,170,130,true};for(auto [angle,mirror]:{std::pair{37.,false},std::pair{-52.,true}}){
            // Invert the rectifying map to generate a camera-oriented local frame.
            auto t=northTransform(disk,angle,mirror);double det=t.a*t.d-t.b*t.c;
            Transform forward{t.d/det,-t.b/det,-t.c/det,t.a/det};forward.tx=disk.x-forward.a*disk.x-forward.b*disk.y;forward.ty=disk.y-forward.c*disk.x-forward.d*disk.y;
            auto local=warp(ref,ref.w,ref.h,forward);auto result=estimateSolarOrientation(local,disk,ref,disk);
            std::cout<<"orientation "<<angle<<" -> "<<result.angleDegrees<<" mirrored "<<result.mirrored<<" anchors "<<result.matchedAnchorCount<<" unique "<<result.anchorUniqueness<<" corr "<<result.score<<'\n';
            require(result.accepted&&result.mirrored==mirror&&std::abs(signedDegrees(result.angleDegrees-angle))<1.,"solar orientation recovery failed");
            require(mae(warp(local,ref.w,ref.h,northTransform(disk,result.angleDegrees,result.mirrored)),ref)<.006,"north-up rectification wrong");
        }
    });
    test("featureless solar north is rejected and calibration cancels",[&]{
        Image flat(256,256);for(int y=0;y<256;++y)for(int x=0;x<256;++x)flat.at(x,y)=std::hypot(x-127.5,y-127.5)<100?.5f:0;
        auto r=estimateSolarOrientation(flat,{127.5,127.5,100,true},flat,{127.5,127.5,100,true});require(!r.accepted,"symmetric disk got absolute north");
        std::atomic_bool cancel=true;bool stopped=false;try{estimateSolarOrientation(ref,{205,170,130,true},ref,{205,170,130,true},&cancel);}catch(const Cancelled&){stopped=true;}require(stopped,"orientation cancellation ignored");
    });
    test("project v3 preserves STF solar orientation and supports v2",[&]{
        auto s=loadSequence(source);Settings config;config.palette=Palette::Mono;config.stfEnabled=true;config.stfExport=true;config.stfMidtones=.2;config.northAngle=37;config.northCalibrated=true;config.northUp=true;config.solarMirror=true;config.observationUtc="2026-10-10T07:52:30Z";config.gongUtc="2026-10-10T07:52:14Z";config.northReference="test";
        saveProject(root/L"v3.sunproj",s,config);Sequence restored;Settings c;loadProject(root/L"v3.sunproj",restored,c);require(c.stfExport&&c.stfMidtones==.2&&c.northAngle==37&&c.solarMirror&&c.northUp&&c.observationUtc==config.observationUtc,"v3 settings lost");
        std::ifstream in(root/L"v3.sunproj");std::ofstream old(root/L"v2-real.sunproj");std::string line;
        while(std::getline(in,line)){if(line.rfind("SOLAR ",0)==0||line.rfind("PLAYBACK ",0)==0)continue;if(line=="SOLARTIMELAB_NATIVE 4")line="SOLARTIMELAB_NATIVE 2";old<<line<<'\n';}old.close();loadProject(root/L"v2-real.sunproj",restored,c);require(!c.stfEnabled&&!c.northCalibrated,"v2 gained new processing effects");
    });
    test("north-up correction reaches full-resolution processing and preview",[&]{
        Settings s;s.palette=Palette::Mono;s.match=0;s.sharpenMode=SharpenMode::Legacy;s.sharpen=0;Profile p;p.disk={205,170,130,true};
        auto neutral=process(ref,ref,p,s,{},1);s.northCalibrated=true;s.northUp=true;s.solarMirror=true;
        auto mirrored=process(ref,ref,p,s,{},1);for(int y=20;y<330;y+=17)for(int x=20;x<390;x+=19)
            require(std::abs(int(mirrored.p[(size_t(y)*ref.w+x)*3])-int(neutral.p[(size_t(y)*ref.w+410-x)*3]))<=1,"north-up reflection was not applied to output");
        auto preview=renderPreview(ref,ref,p,s,{},1,0,false);require(preview.pixels==bgra(mirrored,ref.w),"north-up preview and output disagree");
    });
    test("stack frame ranges are inclusive and reject invalid steps",[&]{
        require(stackFrameRange(20,1,11,3)==std::vector<size_t>({1,4,7,10}),"stack range or stride wrong");
        require(stackFrameRange(4,3,3,1)==std::vector<size_t>({3}),"single frame range failed");
        bool rejected=false;try{stackFrameRange(20,0,19,0);}catch(...){rejected=true;}require(rejected,"zero stack step accepted");
        rejected=false;try{stackFrameRange(20,10,3,2);}catch(...){rejected=true;}require(rejected,"inverted stack range accepted");
        rejected=false;try{stackFrameRange(20,0,20,1);}catch(...){rejected=true;}require(rejected,"range past last frame accepted");
    });
    test("all stack arithmetic modes match known pixel values",[&]{
        std::vector<float> values{.1f,.2f,.4f,.8f};StackOptions o;
        auto check=[&](StackMode mode,double expected){o.mode=mode;require(std::abs(stackSamples(values,o)-expected)<2e-6,"stack arithmetic incorrect");};
        check(StackMode::Mean,.375);check(StackMode::Maximum,.8);check(StackMode::Minimum,.1);check(StackMode::Median,.3);
        o.percentile=25;check(StackMode::Percentile,.175);o.trimPercent=25;check(StackMode::TrimmedMean,.3);
        check(StackMode::RMS,std::sqrt(.85/4));check(StackMode::GeometricMean,std::pow(.0064,.25));check(StackMode::HarmonicMean,4/18.75);
        check(StackMode::Sum,1);check(StackMode::Multiply,.0064);check(StackMode::Screen,1-.9*.8*.6*.2);check(StackMode::Range,.7);
        check(StackMode::StandardDeviation,std::sqrt(.85/4-.375*.375));
        o.trailThreshold=.05;check(StackMode::DarkTrail,.1);check(StackMode::LightTrail,.8);
        o.mode=StackMode::SigmaClippedMean;o.sigma=1.5;std::vector<float> outliers{.5f,.5f,.5f,.5f,0,1};require(std::abs(stackSamples(outliers,o)-.5)<1e-6,"sigma clipping failed");
    });
    test("stack missing coverage is ignored while real black pixels survive",[&]{
        StackOptions o;o.mode=StackMode::Minimum;std::vector<float> v{.6f,std::numeric_limits<float>::quiet_NaN(),.4f};require(std::abs(stackSamples(v,o)-.4)<1e-6,"missing coverage became black");v.push_back(0);require(stackSamples(v,o)==0,"real black silhouette was excluded");
        for(auto m:{StackMode::GeometricMean,StackMode::HarmonicMean,StackMode::Multiply}){o.mode=m;require(stackSamples(v,o)==0,"zero did not propagate to multiplicative mean");}
        o.mode=StackMode::Median;std::vector<float> empty{std::numeric_limits<float>::quiet_NaN()};require(std::isnan(stackSamples(empty,o)),"empty coverage invented a pixel");
    });
    test("trail modes suppress small variation without losing moving silhouettes",[&]{
        StackOptions o;o.mode=StackMode::DarkTrail;o.trailThreshold=.05;std::vector<float> noise{.49f,.5f,.51f};require(std::abs(stackSamples(noise,o)-.5)<1e-6,"dark trail retained low-amplitude noise");
        std::vector<float> dark{.5f,.5f,0};require(stackSamples(dark,o)==0,"dark trail lost the transit");o.mode=StackMode::LightTrail;std::vector<float> bright{.5f,.5f,1};require(stackSamples(bright,o)==1,"light trail lost a bright target");
    });
    test("minimum stack builds a spaced moving-target trajectory",[&]{
        auto dir=root/L"transit";fs::create_directory(dir);for(int i=0;i<7;++i){Image frame(64,48);std::fill(frame.p.begin(),frame.p.end(),.7f);for(int y=20;y<24;++y)for(int x=8+i*6;x<12+i*6;++x)frame.at(x,y)=.05f;writeGray16(dir/(L"transit_"+std::to_wstring(i)+L".tif"),frame);}
        auto seq=loadSequence(dir);auto before=analysisSignature(seq,Settings{});StackOptions o;o.alignment=StackAlignment::None;o.normalizeBrightness=false;
        auto indices=stackFrameRange(7,0,6,2);auto stack=stackSequence(seq,Settings{},indices,o);
        require(stack.sources.size()==4&&stack.image.w==64&&stack.image.h==48&&!seq.analyzed&&analysisSignature(seq,Settings{})==before,"stack mutated sequence or selected wrong frames");
        for(int i=0;i<7;++i)require(std::abs(stack.image.at(9+i*6,21)-(i%2==0?.05:.7))<2e-5,"trajectory sampling incorrect");
        o.mode=StackMode::Median;auto median=stackSequence(seq,Settings{},indices,o);require(std::abs(median.image.at(9,21)-.7)<2e-5,"median should remove sparse moving target");
        o.mode=StackMode::DarkTrail;auto dark=stackSequence(seq,Settings{},indices,o);require(mae(dark.image,stack.image)<2e-5,"dark trail differs from known noise-free silhouette");
        Settings s;s.palette=Palette::Mono;s.sharpenMode=SharpenMode::Legacy;s.sharpen=0;auto out=exportStack(stack,s,root/L"stack-out");
        require(fs::exists(out/L"trajectory.tif")&&fs::exists(out/L"trajectory.png"),"stack TIFF/PNG missing");auto linear=readImage(out/L"stack_linear.fits");require(mae(linear,stack.image)<1e-7,"linear float stack changed orientation or precision");
        std::ifstream manifest(out/L"stack.json");std::string json((std::istreambuf_iterator<char>(manifest)),{});require(json.find("\"complete\":true")!=std::string::npos&&json.find("\"index\":7")!=std::string::npos,"stack manifest missing selected source indices");
        bool refused=false;try{exportStack(stack,s,dir);}catch(...){refused=true;}require(refused,"stack allowed source folder output");
    });
    test("stack geometry masks padded borders and normalizes brightness",[&]{
        auto dir=root/L"coverage";fs::create_directory(dir);Image big(50,40),small(30,20);std::fill(big.p.begin(),big.p.end(),.8f);std::fill(small.p.begin(),small.p.end(),.4f);writeGray16(dir/L"1.tif",big);writeGray16(dir/L"2.tif",small);
        auto seq=loadSequence(dir);StackOptions o;o.alignment=StackAlignment::None;o.normalizeBrightness=true;auto stack=stackSequence(seq,Settings{},std::vector<size_t>{0,1},o);
        require(std::abs(stack.image.at(0,0)-.8)<2e-5&&std::abs(stack.image.at(20,20)-.8)<2e-5,"padding entered minimum or brightness mismatch persisted");
        o.normalizeBrightness=false;stack=stackSequence(seq,Settings{},std::vector<size_t>{0,1},o);require(std::abs(stack.image.at(0,0)-.8)<2e-5&&std::abs(stack.image.at(20,20)-.4)<2e-5,"no-normalization mode wrong");
    });
    test("streaming and cached stack modes agree with the pixel reducer",[&]{
        auto dir=root/L"stack-modes";fs::create_directory(dir);for(int i=0;i<5;++i){Image frame(24,20);for(size_t p=0;p<frame.p.size();++p)frame.p[p]=float(.1+.13*i+.04*std::sin(p*.17));writeGray16(dir/(std::to_wstring(i)+L".tif"),frame);}
        auto seq=loadSequence(dir);Settings s;auto p=profile(readImage(seq.frames[0].path),s.black,s.white);double span=p.high-p.low;
        for(int mode=0;mode<=int(StackMode::LightTrail);++mode){StackOptions o;o.mode=StackMode(mode);o.alignment=StackAlignment::None;o.normalizeBrightness=false;auto stack=stackSequence(seq,s,{0,1,2,3,4},o);std::vector<float> values;
            for(auto& frame:seq.frames)values.push_back(float((readImage(frame.path).p[180]-p.low)/span));double expected=p.low+span*stackSamples(values,o);require(std::abs(stack.image.p[180]-expected)<2e-5,"streaming and statistical reducers disagree");}
    });
    test("stack cancellation and duplicate selection are rejected safely",[&]{
        auto seq=loadSequence(source);StackOptions o;o.alignment=StackAlignment::None;std::atomic_bool stop=true;bool cancelled=false;
        try{stackSequence(seq,Settings{},{0,1},o,{},&stop);}catch(const Cancelled&){cancelled=true;}require(cancelled,"stack ignored early cancellation");
        bool refused=false;try{stackSequence(seq,Settings{},{0,0},o);}catch(...){refused=true;}require(refused,"duplicate stack source accepted");
        o.mode=StackMode::Median;stop=false;cancelled=false;try{stackSequence(seq,Settings{},{0,1},o,[&](size_t,size_t,const std::wstring&){stop=true;},&stop);}catch(const Cancelled&){cancelled=true;}require(cancelled,"statistical stack ignored cancellation");
    });
    test("project preserves stack recipe separately from playback selection",[&]{
        auto seq=loadSequence(source);seq.frames[1].enabled=false;Settings config;config.hasStackRecipe=true;config.stackOptions.mode=StackMode::DarkTrail;config.stackOptions.trailThreshold=.07;config.stackIndices={1,2};
        saveProject(root/L"stack-recipe.sunproj",seq,config);Sequence loaded;Settings restored;loadProject(root/L"stack-recipe.sunproj",loaded,restored);
        require(!loaded.frames[1].enabled&&restored.hasStackRecipe&&restored.stackIndices==config.stackIndices&&restored.stackOptions.mode==StackMode::DarkTrail&&restored.stackOptions.trailThreshold==.07,"stack recipe changed playback checks or was not restored");
        config.stackIndices={1,1};saveProject(root/L"bad-stack-recipe.sunproj",seq,config);bool refused=false;try{loadProject(root/L"bad-stack-recipe.sunproj",loaded,restored);}catch(...){refused=true;}require(refused,"duplicate stack recipe indices accepted");
    });
    RGB colorFixture{48,32,std::vector<uint16_t>(48*32*3)};
    for(int y=0;y<32;++y)for(int x=0;x<48;++x){size_t i=(size_t(y)*48+x)*3;colorFixture.p[i]=uint16_t(5000+x*900);colorFixture.p[i+1]=uint16_t(3000+y*1100);colorFixture.p[i+2]=uint16_t(1500+(x+y)*300);}
    auto neutral=[](){Settings s;s.palette=Palette::Original;s.match=0;s.sharpenMode=SharpenMode::Legacy;s.sharpen=0;return s;};
    test("linear export and passthrough retain the upstream pixel range and color",[&]{
        const auto path=root/L"linear-source.tif";writeRGB(path,colorFixture,true);
        auto image=readImage(path);
        auto s=neutral();s.linear=true;s.match=.5;
        Profile clipped;clipped.low=.5;clipped.high=.6;
        const auto scaled=processLinear(image,image,clipped,s,{},1.2);
        require(scaled.color()&&std::abs(scaled.rgb[0]-image.rgb[0]*1.1)<1e-6,"linear brightness was stretched or lost color");
        s.linear=false;s.passthrough=true;s.invert=true;s.palette=Palette::Gold;
        require(process(image,image,clipped,s,{},1.9).p==colorFixture.p,"passthrough altered RGB");
        auto seq=loadSequence(source);s=neutral();s.mode=AlignMode::None;s.linear=true;s.flatOutput=true;
        analyze(seq,s,{});
        const auto folder=exportSequence(seq,s,root/L"linear-flat",ExportFormat::Tiff16,0,15,{});
        require(fs::exists(folder/L"sequence.smslist"),"missing flat TIFF list");
        const auto exported=loadSequence(folder/L"sequence.smslist");
        const auto enabled=std::count_if(seq.frames.begin(),seq.frames.end(),[](const auto& f){return f.enabled&&f.readable;});
        require(exported.frames.size()==size_t(enabled),"flat export dropped enabled frames");
        auto evaluated=seq;
        const auto kept=screenSequence(evaluated,root/L"screen-flat",0,false);
        require(loadSequence(kept).frames[0].path==seq.frames[0].path&&fs::exists(kept.parent_path()/L"quality.csv"),"screening re-encoded static input or omitted report");
    });
    test("shared gradient JSON and lookup preserve asymmetric midpoints",[&]{
        const auto stops=parseGradient(R"([{"pos":0,"color":"#000000","mid":0.25},{"pos":1,"color":[1,0.5,0],"mid":0.5}])");
        const std::array<float,3> pixels{0,.25f,1};
        const auto rgb=colorize(pixels,stops,false,1);
        require(std::abs(rgb[3]-.5f)<.0001f&&rgb[6]==1,"gradient midpoint did not reach the halfway color");
        const auto inverted=colorize(pixels,parseGradient(gradientJson(stops)),true,0);
        require(inverted[0]==inverted[1]&&inverted[1]==inverted[2]&&inverted[6]==0,"inversion or saturation changed");
    });
    test("Four-stop H-alpha disk, limb and highlights",[&]{
        const auto stops=haFourPointGradient();
        require(stops.size()==4&&gradientJson(parseGradient(gradientJson(stops)))==gradientJson(stops),"four-stop round trip");
        const auto disk=gradientColor(stops,.38),limb=gradientColor(stops,.23);
        require(disk[0]>.85&&disk[1]>.48&&disk[1]<.58&&disk[2]<.1&&limb[1]<.16,"orange disk and deep limb");
        const auto codes=gradientCodes(stops,false,1.);
        require(codes.front()==GradientCodes::value_type{}&&codes.back()[2]==206*257,"sky and flare endpoints");
        for(size_t i=1;i<codes.size();++i)for(int c=0;c<3;++c)
            require(codes[i][c]>=codes[i-1][c],"solar gradient reversal");
        const auto pixels=colorize(std::array<float,3>{0,.38f,1},stops,false,1.);
        for(int c=0;c<3;++c)
            require(codes[std::lround(.38*65535)][c]==uint16_t(pixels[3+c]*65535+.5),"disk preview/movie mismatch");
    });
    test("disk color reference ignores sky, a compact flare and exposure changes",[&]{
        Image sun(384,368);
        for(int y=0;y<sun.h;++y)for(int x=0;x<sun.w;++x){
            if(std::hypot(x-176,y-191)<146)
                sun.at(x,y)=float(.30+.03*std::sin(x*.17)+.012*std::cos(y*.21));
        }
        auto measure=[](const Image& a){return diskTones(a.p,a.w,a.h);};
        auto base=measure(sun);
        require(base.valid()&&std::abs(base.mid-.30)<.005,"wrong quiet disk");
        Image bright=sun;
        for(float& v:bright.p)v=v>0?2*v:.034f;
        for(int y=148;y<164;++y)for(int x=231;x<247;++x)bright.at(x,y)=.994f;
        auto sample=measure(bright);
        require(sample.valid()&&std::abs(sample.mid-2*base.mid)<.003&&
                std::abs(sample.high-2*base.high)<.004,"flare or sky biased reference");
        const auto palette=haCrimsonGradient();
        GradientLevels fixed{0,1,1.29,0,1},adaptive=fixed;
        adaptive.target=base;adaptive.source=base;
        require(colorize(sun.p,palette,false,1,adaptive)==colorize(sun.p,palette,false,1,fixed),"reference changed");
        adaptive.source=sample;
        auto expected=colorize(std::array<float,3>{float(base.low),float(base.mid),float(base.high)},palette,false,1,fixed);
        auto mapped=colorize(std::array<float,3>{float(sample.low),float(sample.mid),float(sample.high)},palette,false,1,adaptive);
        for(int i=0;i<9;++i)require(std::abs(expected[i]-mapped[i])<.0003,"anchor drift");
        Image ramp(1024,1);
        for(int i=0;i<1024;++i)ramp.p[i]=float(i)/512;
        const auto still=colorize(ramp.p,palette,false,1,adaptive);
        const auto movie=applyGradientCodes(ramp,gradientCodes(palette,false,1,adaptive));
        for(size_t i=0;i<still.size();++i){
            require(movie.p[i]==uint16_t(still[i]*65535+.5),"still/movie mismatch");
            if(i>=3)require(movie.p[i]>=movie.p[i-3],"tone reversal");
        }
        require(still[3*600+2]>still[3*512+2],"float highlights clipped before the transfer");
        Image close(128,96);std::fill(close.p.begin(),close.p.end(),.9f);
        adaptive.source=measure(close);
        require(!adaptive.source.valid()&&colorize(close.p,palette,false,1,adaptive)==colorize(close.p,palette,false,1,fixed),
                "no disk must retain the original palette");
    });
    test("Xihe gradient and levels match the movie LUT",[&]{
        const auto stops=xiheGradient();
        require(gradientJson(parseGradient(gradientJson(stops)))==gradientJson(stops),"gradient round trip");
        const auto shadow=gradientColor(stops,.2),disk=gradientColor(stops,.4),plage=gradientColor(stops,.64);
        require(shadow[0]>.5&&shadow[1]<.04&&disk[1]>.24&&disk[1]<.30&&plage[2]>.75,"Xihe color anchors");
        const auto mono=paletteGradient(Palette::Mono);
        const GradientLevels levels{.2,.8,2,.1,.9};
        const auto values=colorize(std::array<float,3>{0,.35f,1},mono,false,1,levels);
        require(std::abs(values[0]-.1)<1e-6&&std::abs(values[3]-.5)<.0001&&std::abs(values[6]-.9)<1e-6,"input, gamma or output levels missing");
        const auto reversed=colorize(std::array<float,2>{0,1},mono,false,1,{0,1,1,.8,.3});
        require(std::abs(reversed[0]-.8)<1e-6&&std::abs(reversed[3]-.3)<1e-6,"inverted output levels");
        bool refused=false;
        try{gradientCodes(stops,false,1,{.4,.4,1,0,1});}catch(const std::invalid_argument&){refused=true;}
        require(refused,"zero input interval accepted");
        const auto codes=gradientCodes(stops,true,.92,levels);
        std::vector<float> samples(65536);
        for(int i=0;i<65536;++i)samples[i]=float(i)/65535;
        const auto pixels=colorize(samples,stops,true,.92,levels);
        for(int i=0;i<65536;++i)for(int c=0;c<3;++c)
            require(codes[i][c]==uint16_t(pixels[3*i+c]*65535+.5),"16-bit movie and still colors differ");
    });
    test("RGB TIFF16 and PNG8 preserve independent channels",[&]{
        for(bool tiff:{true,false}){auto path=root/(tiff?L"rgb.tif":L"rgb.png");writeRGB(path,colorFixture,tiff);auto image=readImage(path);require(image.color(),"RGB was converted to monochrome");
            double error=0;for(size_t i=0;i<image.rgb.size();++i)error=std::max(error,std::abs(image.rgb[i]-colorFixture.p[i]/65535.));require(error<(tiff?1e-7:1./255),"channel order or source depth changed");}
    });
    test("native colour identity, luminance sharpening and saturation",[&]{
        auto image=readImage(root/L"rgb.tif");auto s=neutral();Profile p;auto rgb=process(image,image,p,s,{},1);int error=0;
        for(size_t i=0;i<rgb.p.size();++i)error=std::max(error,std::abs(int(rgb.p[i])-int(colorFixture.p[i])));require(error<=4,"native colour changed in neutral processing");
        s.exposure=6;auto bright=process(image,image,p,s,{},1);require(bright.p[150]>bright.p[151]&&bright.p[151]>bright.p[152],"stretched bright solar colour became white");s.exposure=0;
        s.gamma=1.4;s.stfEnabled=s.stfExport=true;s.stfMidtones=.35;s.sharpenMode=SharpenMode::WaveletsWiener;s.hfStrength=100;
        auto sharp=process(image,image,p,s,{},1);require(sharp.p[150]>sharp.p[152],"native hue lost with STF/sharpening");
        s.saturation=0;auto gray=process(image,image,p,s,{},1);for(size_t i=0;i<gray.p.size();i+=3)require(gray.p[i]==gray.p[i+1]&&gray.p[i]==gray.p[i+2],"zero saturation is coloured");
        s.palette=Palette::Custom;s.gradient={{0,{0,0,0},.5},{1,{0,0,1},.5}};s.saturation=1;auto mapped=process(image,image,p,s,{},1);require(mapped.p[0]==0&&mapped.p[1]==0&&mapped.p[2]>0,"gradient cannot replace original colour");
    });
    test("RGB registration resize north-up and preview share channel geometry",[&]{
        auto image=readImage(root/L"rgb.tif");auto small=resize(image,24,16);require(small.color(),"resize discarded colour");Transform shift;shift.tx=2;auto moved=warp(image,48,32,shift);require(moved.rgb[(5*48+10)*3]==image.rgb[(5*48+8)*3]&&moved.rgb[0]==0,"channel geometry differs");
        auto s=neutral();s.northUp=s.northCalibrated=s.solarMirror=true;Profile p;auto rgb=process(image,image,p,s,{},1);
        for(int c=0;c<3;++c)require(std::abs(int(rgb.p[(5*48+10)*3+c])-int(colorFixture.p[(5*48+37)*3+c]))<=4,"north-up colour channels not mirrored together");
        auto preview=renderPreview(image,image,p,s,{},1,0,false);require(preview.pixels==bgra(rgb,48),"native colour preview differs from export");
    });
    test("all seventeen RGB stacking modes retain channels and float FITS roundtrip",[&]{
        auto dir=root/L"rgb-stack";fs::create_directory(dir);for(int i=0;i<3;++i){auto rgb=colorFixture;for(size_t j=0;j<rgb.p.size();++j)rgb.p[j]=uint16_t(rgb.p[j]*(.6+.15*i));writeRGB(dir/(std::to_wstring(i)+L".tif"),rgb,true);}
        auto seq=loadSequence(dir);auto s=neutral();auto p=profile(readImage(seq.frames[0].path));double span=p.high-p.low;StackResult last;
        for(int mode=0;mode<=int(StackMode::LightTrail);++mode){StackOptions o;o.mode=StackMode(mode);o.alignment=StackAlignment::None;o.normalizeBrightness=false;last=stackSequence(seq,s,{0,1,2},o);require(last.image.color(),"stack lost RGB");
            for(int c=0;c<3;++c){std::vector<float> v;size_t j=155*3+c;for(auto& f:seq.frames)v.push_back(float((readImage(f.path).rgb[j]-p.low)/span));double expected=p.low+span*stackSamples(v,o);require(std::abs(last.image.rgb[j]-expected)<2e-6,"RGB reducer channel mismatch");}}
        auto exported=exportStack(last,s,root/L"rgb-export");auto restored=readImage(exported/L"stack_linear.fits");require(restored.color()&&restored.rgb==last.image.rgb&&restored.p==last.image.p,"RGB FITS planes lost precision or row direction");
        auto restoredTif=readImage(exported/L"trajectory.tif");require(restoredTif.color()&&restoredTif.rgb[150]!=restoredTif.rgb[152],"colour composite TIFF became gray");
    });
    test("mixed RGB and grayscale stacks are explicitly rejected",[&]{
        auto dir=root/L"mixed-stack";fs::create_directory(dir);writeRGB(dir/L"1.tif",colorFixture,true);Image gray(48,32);writeGray16(dir/L"2.tif",gray);auto seq=loadSequence(dir);StackOptions o;o.alignment=StackAlignment::None;bool rejected=false;try{stackSequence(seq,neutral(),{0,1},o);}catch(...){rejected=true;}require(rejected,"mixed sources silently discarded colour");
    });
    test("exact stack count includes endpoints without duplicates",[&]{
        for(size_t n=1;n<=181;++n){auto indices=stackFrameCount(200,7,187,n);require(indices.size()==n&&indices.front()==7&&(n==1||indices.back()==187),"wrong exact count or endpoints");for(size_t i=1;i<n;++i)require(indices[i]>indices[i-1],"duplicate exact-count frame");}
        bool rejected=false;try{stackFrameCount(20,1,10,11);}catch(...){rejected=true;}require(rejected,"impossible count accepted");
    });
    test("v4 project preserves source colour and fractional fps with v3 compatibility",[&]{
        auto seq=loadSequence(source);Settings s;s.palette=Palette::Original;s.fps=29.97;saveProject(root/L"v4.sunproj",seq,s);Sequence restored;Settings c;loadProject(root/L"v4.sunproj",restored,c);require(c.fps==29.97&&c.palette==Palette::Original,"v4 settings lost");
        s.palette=Palette::Halpha;saveProject(root/L"v4.sunproj",seq,s);std::ifstream in(root/L"v4.sunproj");std::ofstream old(root/L"v3-real.sunproj");std::string line;while(std::getline(in,line)){if(line.rfind("PLAYBACK ",0)==0)continue;if(line=="SOLARTIMELAB_NATIVE 4")line="SOLARTIMELAB_NATIVE 3";old<<line<<'\n';}old.close();loadProject(root/L"v3-real.sunproj",restored,c);require(c.fps==10&&c.palette==Palette::Halpha,"v3 palette changed");
        require(playbackOrdinal(100,29.97)==2997&&playbackOrdinal(2,.5)==1&&playbackOrdinal(1,120)==120,"fractional playback clock rounded FPS");
    });
    if(argc==3&&std::string(argv[1])=="--fixtures"){
        auto dir=fs::absolute(argv[2]);fs::create_directories(dir);for(int f=0;f<24;++f){RGB rgb{ref.w,ref.h,std::vector<uint16_t>(ref.p.size()*3)};
            for(int y=0;y<ref.h;++y)for(int x=0;x<ref.w;++x){size_t i=size_t(y)*ref.w+x;double v=ref.p[i];if(std::hypot(x-(100+f*8),y-170)<9)v*=.08;
                rgb.p[i*3]=uint16_t(std::clamp(v*(.95+.35*x/ref.w),0.,1.)*65535);rgb.p[i*3+1]=uint16_t(v*.70*65535);rgb.p[i*3+2]=uint16_t(v*(.35+.30*y/ref.h)*65535);}
            writeRGB(dir/(L"frame_"+std::to_wstring(f+1)+L".tif"),rgb,true);}
    }
    std::cout<<passed<<" passed, "<<failed<<" failed\n";
    // Only delete the dedicated test directory that this process created.
    if(root.parent_path()==fs::temp_directory_path()&&root.filename().wstring().find(L"太阳 Native 测试_")==0)fs::remove_all(root);
    return failed?1:0;
}
