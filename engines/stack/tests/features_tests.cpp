#include "core.h"
#include "frame_time_lookup.h"
#include <fstream>
#include <iostream>
#include <cstring>
#include <chrono>
#include <random>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
using namespace sms;
static int checks=0;
static void expect(bool ok,const char* label){++checks;if(!ok)throw std::runtime_error(label);}
static Image texture(int w=192,int h=192){Image a(w,h);for(int y=0;y<h;++y)for(int x=0;x<w;++x)a.at(x,y)=.35f+.11f*std::sin(x*.23f)*std::cos(y*.19f)+.08f*std::sin(x*.081f+y*.16f);return a;}
static double error(const Image& a,const Image& b,int border=20){double sum=0;int n=0;for(int y=border;y<a.h-border;++y)for(int x=border;x<a.w-border;++x){double d=a.at(x,y)-b.at(x,y);sum+=d*d;++n;}return sum/n;}
static void writeSer(const fs::path& path,const std::vector<Image>& frames,int color=0){std::vector<uint8_t> header(178);std::memcpy(header.data(),"LUCAM-RECORDER",14);auto put=[&](int offset,uint32_t value){for(int i=0;i<4;++i)header[offset+i]=uint8_t(value>>(8*i));};put(18,color);put(26,frames[0].w);put(30,frames[0].h);put(34,16);put(38,uint32_t(frames.size()));std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<const char*>(header.data()),header.size());for(auto& a:frames)for(float v:a.p){uint16_t raw=uint16_t(std::round(std::clamp(v,0.f,1.f)*65535));f.put(char(raw));f.put(char(raw>>8));}}
int main(){try{
    fs::path dir=fs::path("test-output")/("features-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));fs::create_directories(dir);
    {
        ULONG_PTR context=0;
        const auto before=CoGetContextToken(&context);
        const auto folder=dir/"mixed-frames";
        fs::create_directories(folder);
        writeTiff(folder/"1.tif",Image(32,32,1,.4f));
        writeTiff(folder/"2.tif",Image(40,36,1,.3f));
        SerReader reader(folder);
        std::string message;
        try{reader.frame(1);}catch(const std::runtime_error& error){message=error.what();}
        expect(message.find("40 × 36")!=std::string::npos&&message.find("32 × 32")!=std::string::npos,
               "Mixed-size sequence must identify the current and expected dimensions");
        expect(CoGetContextToken(&context)==before,"WIC operations must restore the caller's COM initialization state");
    }
    {
        const auto start=parseUtc("2026-11-28T23:59:59.9999989"),end=start+51;
        const auto mid=start+25;
        Image pixels(65,57,3,.21f);pixels.at(1,3,2)=.89f;
        writeTiff(dir/"untimed.tif",pixels);
        const auto untimed=readImage(dir/"untimed.tif");
        expect(!readObservation(dir/"untimed.tif").ticks,"Ordinary TIFF gained an observation");
        writeTiff(dir/"inverted.tif",pixels,TiffCompression::None,end,start);
        expect(!readObservation(dir/"inverted.tif").ticks,"Inverted exposure range was accepted");
        const auto seq=dir/"timed";
        for(int i=0;i<3;++i){
            const auto file=seq/(std::to_string(i)+".TIFF");
            writeTiff(file,pixels,TiffCompression(i),start+i*60,end+i*60);
            Observation meta;
            expect(readImage(file,&meta).p==untimed.p,"Stack time changed TIFF samples");
            expect(meta.ticks==mid+i*60&&readObservation(file).ticks==meta.ticks&&
                   meta.cards==spanObservation({},start+i*60,end+i*60).cards,
                   "Stack TIFF must retain the exact UTC span and midpoint across midnight");
        }
        SerReader(seq).exportSer(dir/"from-tiff.ser",{1,0,2});
        SerReader subset(dir/"from-tiff.ser");
        expect(subset.info.hasTimestamps&&subset.timestamp(0)==mid+60&&subset.timestamp(1)==mid&&
               subset.timestamp(2)==mid+120,"TIFF export must preserve UTC in selected order");
        std::ifstream original(seq/"0.TIFF",std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(original)),{});
        for(const std::string field:{"UTC v1","DATE-AVG="}){
            auto copy=bytes;const auto pos=copy.find(field);
            expect(pos!=std::string::npos,"Missing stack tag");
            copy[pos+field.size()-1]='9';
            const auto target=dir/(field+".tif");
            std::ofstream(target,std::ios::binary).write(copy.data(),copy.size());
            expect(!readObservation(target).ticks&&readImage(target).p==untimed.p,
                   "Unknown or malformed tag must be ignored without changing pixels");
        }
    }
    {
        // Odd dimensions cross the parallel row threshold and exercise Bayer edges.
        std::vector<Image> planes;
        for(int i=0;i<3;++i){
            Image frame(513,395);
            for(int y=0;y<frame.h;++y)for(int x=0;x<frame.w;++x)
                frame.at(x,y)=.35f+.18f*std::sin(.037f*(x-i)+.071f*y)+.2f*std::cos(.00063f*(x-i)*y)+.1f*i;
            planes.push_back(std::move(frame));
        }
        writeSer(dir/"reference-rows.ser",planes,8);
        SerReader source(dir/"reference-rows.ser");
        Options opts;
        opts.threads=1;opts.referenceFrames=3;opts.referenceIndex=1;
        opts.target=Options::Target::Surface;opts.resampling=Resampling::Cubic;
        const auto serial=Pipeline(source,opts).buildReference();
        for(int threads:{2,0}){
            opts.threads=threads;
            const auto parallel=Pipeline(source,opts).buildReference();
            expect(parallel.reference.p==serial.reference.p&&parallel.referenceFramesUsed==3,
                   "Row-parallel reference must retain serial pixels and all reference frames");
            for(size_t i=0;i<serial.frames.size();++i)
                expect(parallel.frames[i].index==serial.frames[i].index&&parallel.frames[i].quality==serial.frames[i].quality,
                       "Worker count changed frame ranking");
        }
    }
    Image truth=texture();Image rotated=warpRigid(truth,{},-2.f);RigidRegistration automatic(truth,true,3);auto r=automatic.match(rotated);std::cout<<"auto rotation="<<r.angle<<" shift="<<r.shift.x<<","<<r.shift.y<<"\n";
    {auto identity=GlobalRegistration(truth).match(truth);expect(std::hypot(identity.x,identity.y)<1e-5,"Exact frame self-match introduces no interpolation blur");}
    expect(std::abs(r.angle-2)<.2f,"Automatic field rotation recovers a known angle");expect(error(truth,warpRigid(rotated,r.shift,r.angle))<error(truth,rotated)*.15,"Rigid registration improves rotated image");
    auto known=RigidRegistration(truth).match(rotated,2);expect(error(truth,warpRigid(rotated,known.shift,known.angle))<error(truth,rotated)*.1,"Known-angle rigid registration has correct sign");
    writeSer(dir/"rotations.ser",{truth,rotated});SerReader rs(dir/"rotations.ser");Options ro;ro.local=false;ro.threads=2;ro.referenceFrames=1;ro.referenceIndex=0;ro.rotationRate=120;ro.fps=1;Pipeline rpm(rs,ro);auto ra=rpm.analyze();expect(ra.referenceIndex==0&&std::abs(ra.frames[0].angle+ra.frames[1].angle-2)<1e-4,"Known rate uses frame time relative to chosen reference");
    {auto roi=rs.frame(0,-1,false,false,{21,25,64,48});expect(error(roi,crop(rs.frame(0),{21,25,64,48}),0)==0,"Direct SER ROI reads preserve row stride and 16-bit samples");
     Image flat(truth.w,truth.h,3,.5f);writeTiff(dir/"equal-rgb-flat.tif",flat);Options o;o.roi={21,25,64,48};o.flat=dir/"equal-rgb-flat.tif";Pipeline p(rs,o);expect(error(p.load(0),roi,0)<1e-12,"Identical RGB flat planes work with mono SER and direct ROI calibration");}
    writeFits(dir/"float.fits",truth);Image fits=readImage(dir/"float.fits");expect(error(truth,fits)<1e-15,"Float FITS read/write round trip and orientation");
    {Image rgb(40,40,3);for(int y=0;y<40;++y)for(int x=0;x<40;++x){rgb.at(x,y,0)=1.2f+x*.001f;rgb.at(x,y,1)=.3f;rgb.at(x,y,2)=-.1f;}writeFits(dir/"rgb.fits",rgb);auto loaded=readFits(dir/"rgb.fits");expect(loaded.c==3&&loaded.at(20,20,0)>1&&loaded.at(20,20,2)<0,"Float RGB FITS preserves HDR, negative values and channel planes");}
    {auto folder=dir/"images";fs::create_directory(folder);writeTiff(folder/"frame10.tif",Image(32,32,1,.8f));writeTiff(folder/"frame2.tif",Image(32,32,1,.2f));SerReader seq(folder);expect(seq.info.frames==2&&mean(seq.frame(0))<.3&&mean(seq.frame(1))>.7,"Image sequence uses numeric filename sorting");std::ofstream manifest(dir/"images.smslist");manifest<<"images/frame10.tif\nimages/frame2.tif\n";manifest.close();SerReader listed(dir/"images.smslist");expect(mean(listed.frame(0))>.7,"Explicit image manifest preserves requested order");}
    {Image constant(64,64,1,.4f);writeSer(dir/"constant.ser",{constant,constant});SerReader source(dir/"constant.ser");Analysis a;a.reference=constant;a.frames={{0,1,{-5,0,1},true},{1,1,{5,0,1},true}};
     Options o;o.local=false;o.expand=true;o.threads=2;Pipeline expanded(source,o);auto e=expanded.stack(a,2);expect(e.image.w==74&&e.image.h==64&&e.originX==-5,"Expand canvas includes displaced frame footprints");expect(std::abs(mean(e.image)-.4)<1e-4&&e.coverage.at(0,20)<.6&&e.coverage.at(20,20)>.99,"Expand weights preserve intensity and expose lower-coverage borders");
     o.expand=false;o.cropValid=true;Pipeline cropped(source,o);auto c=cropped.stack(a,2);expect(c.image.w==54&&c.originX==5,"Common-area crop finds an entirely valid rectangle");
     o.cropValid=false;o.drizzle=1.5f;a.frames[0].angle=3;a.frames[1].angle=-3;Pipeline drizzle(source,o);auto d=drizzle.stack(a,2);expect(std::abs(mean(d.image)-.4)<1e-4,"Rotated pixel-overlap Drizzle preserves a constant field");}
    {
        std::vector<Image> frames;
        for(const float level:{.05f,.30f,.55f,.80f})frames.emplace_back(96,48,1,level);
        writeSer(dir/"ap-quota.ser",frames);
        SerReader source(dir/"ap-quota.ser");
        Analysis analysis;
        analysis.reference=frames.front();
        analysis.frames={{0,4},{1,3},{2,2},{3,1}};
        analysis.aps={{16,16,24},{48,16,24},{80,16,24}};
        analysis.localScores={0,0,0, 10,0,0, 0,10,0, 0,0,10};
        Options options;options.threads=2;
        const auto result=Pipeline(source,options).stack(analysis,1);
        expect(result.used==1&&result.evaluatedFrames==4&&result.contributingFrames==4,
               "The selected frame union can cover the entire sequence without exceeding one frame per AP");
        expect(result.image.at(16,16)<.35f&&result.image.at(48,16)>.45f&&result.image.at(80,16)>.70f,
               "Different APs must accumulate their own ranked frames rather than blend the whole sequence");
        analysis.frames[0].valid=false;
        const auto full=Pipeline(source,options).stack(analysis,4);
        analysis.localScores.clear();
        const auto allGlobal=Pipeline(source,options).stack(analysis,4);
        expect(full.contributingFrames==3&&full.image.p==allGlobal.image.p,
               "All valid frames must give identical local and global results");
        const auto best=Pipeline(source,options).stack(analysis,1);
        expect(best.contributingFrames==1&&best.alignmentPoints==3&&std::abs(mean(best.image)-.30)<.0001,
               "Shared AP membership must skip invalid frames and retain the global ranking");
    }
    {
        const std::array<Shift,1> centered{{{0,0,1}}};
        const auto mono=drizzleProfile(DrizzleKernel::AutoGaussian,.45,.8,2,false,centered,nullptr);
        const auto bayer=drizzleProfile(DrizzleKernel::AutoGaussian,.45,.8,2,true,centered,nullptr);
        expect(mono.parameter==.40&&bayer.parameter==.80&&bayer.minimumRelativeWeight>=.25,
               "AstroDrizzle phase simulation agrees with upstream for a single undithered phase");
        Image sourceImage(32,32,1,.2f);
        sourceImage.at(16,16)=.9f;
        writeSer(dir/"kernel.ser",{sourceImage});
        SerReader source(dir/"kernel.ser");
        Analysis a;a.reference=source.frame(0);a.frames={{0,1,{0,0,1},true}};
        Options options;options.local=false;options.threads=2;options.drizzle=2;options.drizzleSigma=.45f;
        options.drizzleKernel=DrizzleKernel::Gaussian;
        auto gaussian=Pipeline(source,options).stack(a,1);
        auto analytic=[&](double x,double y,bool radial){
            double total=0,sum=0;
            for(int yy=14;yy<=18;++yy)for(int xx=14;xx<=18;++xx){
                double dx=xx-x,dy=yy-y;
                if(radial?std::hypot(dx,dy)>1.125:std::max(std::abs(dx),std::abs(dy))>1.125)continue;
                const double w=std::exp(-.5*(dx*dx+dy*dy)/(.45*.45));
                total+=w;sum+=w*a.reference.at(xx,yy);
            }
            return sum/total;
        };
        expect(std::abs(gaussian.image.at(32,32)-analytic(15.75,15.75,false))<1e-6,
               "Gaussian projection matches upstream separable numerator/denominator");
        a.frames[0].angle=12;
        const double theta=12*pi/180;
        expect(std::abs(Pipeline(source,options).stack(a,1).image.at(32,32)-
            analytic(15.5+.25*(std::cos(theta)-std::sin(theta)),15.5+.25*(std::cos(theta)+std::sin(theta)),true))<1e-6,
            "Rotated Gaussian projection matches the radial kernel");
        a.frames[0].angle=0;options.drizzleKernel=DrizzleKernel::Square;options.pixfrac=1;
        expect(std::abs(Pipeline(source,options).stack(a,1).image.at(32,32)-a.reference.at(16,16))<1e-6,
               "Square overlap retains original samples at aligned output pixels");
        options.drizzle=4;options.pixfrac=.1f;
        const auto narrow=Pipeline(source,options).stack(a,1);
        expect(narrow.uncoveredTotal>0&&narrow.uncoveredPixels==0&&narrow.image.at(64,64)==0,
               "Uncovered AstroDrizzle samples stay empty and are not reported as reference-filled");
    }
    {
        const auto folder=dir/"raw-fits";
        fs::create_directory(folder);
        Image mosaic(48,40);
        const std::array<float,3> values{.7f,.4f,.18f};
        for(int y=0;y<mosaic.h;++y)for(int x=0;x<mosaic.w;++x)mosaic.at(x,y)=values[bayerChannel(8,x,y)];
        const auto first=folder/"frame1.fits",second=folder/"frame2.fits";
        const auto utc=parseUtc("2026-11-30T19:00:00");
        for(const auto& path:{first,second}){
            writeFits(path,mosaic,referenceObservation({},utc+(path==second?170000:0),{}));
            std::fstream file(path,std::ios::in|std::ios::out|std::ios::binary);
            std::string header(2880,' ');file.read(header.data(),header.size());
            const auto end=header.find("END     ");
            std::string pattern="BAYERPAT= 'RGGB'";
            pattern.resize(80,' ');
            header.replace(end,80,pattern);header.replace(end+80,3,"END");
            file.seekp(0);file.write(header.data(),header.size());
        }
        SerReader raw(folder);
        expect(raw.info.color==8&&raw.frame(0,-1,true).p==mosaic.p,"Bayer FITS recognized in top-down sensor coordinates");
        raw.exportSer(dir/"ranked-bayer.ser",{0,1});
        SerReader exported(dir/"ranked-bayer.ser");
        expect(exported.info.color==8&&exported.info.hasTimestamps&&exported.timestamp(1)==utc+170000,
               "Global ranking export preserves both the raw pattern and FITS UTC");
        const auto exact=utcString(utc+170000),midpoint=utcString(utc+85000);
        for(const auto& source:{folder,dir/"ranked-bayer.ser"}){
            FrameTimeLookup lookup(source);
            expect(lookup.find(exact,"nearest").frame==1,"FITS and SER lookup must use the same UTC");
            auto nearest=lookup.find(midpoint,"nearest");
            expect(nearest.frame==0&&nearest.delta==-85000&&nearest.ties==2,"Ties must preserve source order");
            expect(lookup.find(midpoint,"before").frame==0&&lookup.find(midpoint,"after").frame==1,
                   "Directional UTC selection");
            expect(lookup.find(utcString(utc+170001),"nearest").outside,"Missing UTC range warning");
        }
        const auto list=dir/"mixed.smslist";
        std::ofstream(list)<<"raw-fits/frame2.fits\nmissing.fits\nraw-fits/frame1.fits\nraw-fits/frame2.fits\n";
        FrameTimeLookup lookup(list);
        const auto tie=lookup.find(midpoint,"nearest");
        expect(tie.valid==3&&tie.frames==4&&tie.ties==3&&tie.frame==0&&tie.delta==85000,
               "An unreadable FITS header must not shift ordered frame numbers");
        expect(lookup.find(midpoint,"before").frame==2,"Reverse UTC selection with a missing member");
        writeFits(dir/"missing.fits",mosaic,referenceObservation({},utc+85000,{}));
        expect(lookup.find(midpoint,"nearest").valid==3,"Lookup failed to reuse the open list's UTC cache");
        expect(lookup.find(midpoint,"nearest",true).frame==1,"Explicit refresh missed an updated FITS timestamp");
        const auto modified=fs::last_write_time(list);
        std::ofstream(list)<<"raw-fits/frame1.fits\nraw-fits/frame2.fits\n";
        fs::last_write_time(list,modified+std::chrono::seconds(2));
        expect(lookup.find(exact,"nearest").frame==1,"A changed list reused its old frame ordering");
        bool rejected=false;
        try{lookup.find(utcString(utc-1),"before");}catch(const std::runtime_error&){rejected=true;}
        expect(rejected,"Directional UTC lookup must not silently switch to the other direction");
        Analysis a;a.reference=exported.frame(0);a.frames={{0,1},{1,1}};
        Options options;options.threads=2;options.drizzle=2;options.drizzleKernel=DrizzleKernel::AutoGaussian;
        auto result=Pipeline(exported,options).stack(a,2);
        expect(result.drizzleBayer&&result.image.c==3,"Regular AstroDrizzle automatically selects raw Bayer");
        for(int channel=0;channel<3;++channel)
            expect(std::abs(result.image.at(48,40,channel)-values[channel])<1e-5,"CFA projection normalizes photosite channels independently");
    }
    {
        const auto reference = texture(109, 93);
        Options options;
        options.apSize = 32;
        options.multiScale = false;
        const auto interior = makeAPs(reference, options);
        options.apCloseToEdge = true;
        const auto complete = makeAPs(reference, options);
        expect(!interior.empty() && complete.size() > interior.size(), "Edge option adds APs to the interior grid");
        for (const auto& point : interior) {
            expect(std::any_of(complete.begin(), complete.end(), [&](const AP& other) {
                return point.x == other.x && point.y == other.y && point.size == other.size;
            }), "Edge APs preserve the interior centers");
        }
        for (int x : {8, reference.w - 9}) for (int y : {8, reference.h - 9}) {
            expect(std::any_of(complete.begin(), complete.end(), [&](const AP& point) {
                return point.x == x && point.y == y;
            }), "Both ends of both axes cover the corners");
        }
        expect(makeAPs(Image(109, 93, 1, .5f), options).empty(), "Edge grid still requires reference texture");
        const auto moved = translate(reference, {-3, 2});
        const auto matched = localRegister(reference, moved, 8, 41, 32, 8);
        expect(std::abs(matched.x - 3) < .3f && std::abs(matched.y + 2) < .3f,
            "Partly clipped AP tracks real pixels at the border");
    }
    {
        Image reference(96, 80, 1, .005f);
        for (int y = 0; y < reference.h; ++y)
            for (int x = 40; x < reference.w; ++x)
                reference.at(x, y) = .3f + .1f * ((x + y) % 5);
        Options options;
        options.apSize = 32;
        options.multiScale = false;
        const auto boxOnly = makeAPs(reference, options);
        expect(std::any_of(boxOnly.begin(), boxOnly.end(), [](AP point) { return point.x < 40; }),
            "Bright pixels at the edge of a box can admit a point centered in dark sky");
        options.apMinCenterBrightness = .04f;
        const auto foreground = makeAPs(reference, options);
        expect(!foreground.empty() && foreground.size() < boxOnly.size() &&
            std::none_of(foreground.begin(), foreground.end(), [](AP point) { return point.x < 40; }),
            "Automatic AP center threshold keeps foreground points and rejects dark sky centers");
        options.manualAPs = {{20, 30, 32}};
        expect(makeAPs(reference, options).front().x == 20, "Center threshold preserves manually placed APs");
        APBackgroundHint hint;
        Image noisy(144,144);
        for(int y=0;y<noisy.h;++y)for(int x=0;x<noisy.w;++x)
            noisy.at(x,y)=std::hypot(x-72,y-72)<23?.85f:.32f+.012f*float((x+7*y)%5);
        options.manualAPs.clear();options.target=Options::Target::Planet;
        const auto before=makeAPs(noisy,options,&hint);
        expect(hint.kept>0&&hint.kept<int(before.size())&&hint.centerThreshold>.35f,"bright sky AP estimate");
        expect(makeAPs(noisy,options).size()==before.size(),"preview suggestion changed automatic APs");
        options.apMinCenterBrightness=hint.centerThreshold;
        const auto after=makeAPs(noisy,options);
        expect(int(after.size())==hint.kept&&std::all_of(after.begin(),after.end(),[](AP p){
            return std::hypot(p.x-72,p.y-72)<25;
        }),"threshold estimate kept background APs or predicted wrong count");
        options.apMinCenterBrightness=.04f;
        options.target=Options::Target::Surface;makeAPs(noisy,options,&hint);
        expect(!hint.kept,"lunar surface got a planet-only background suggestion");
        options.target=Options::Target::Planet;
        options.manualAPs={{20,30,32}};makeAPs(noisy,options,&hint);
        expect(!hint.kept,"manual APs got a background suggestion");
    }
    {Image flat(64,64),dark(64,64,1,.03f),mosaic(64,64);for(int y=0;y<64;++y)for(int x=0;x<64;++x){flat.at(x,y)=.5f+.4f*x/64;float signal=(y%2==0&&x%2==0)?.6f:(y%2&&x%2)?.2f:.4f;mosaic.at(x,y)=signal*flat.at(x,y)+.03f;}
     writeTiff(dir/"raw-flat.tif",flat);writeTiff(dir/"raw-dark.tif",dark);writeSer(dir/"cfa.ser",{mosaic},8);SerReader source(dir/"cfa.ser");Options o;o.dark=dir/"raw-dark.tif";o.flat=dir/"raw-flat.tif";Pipeline calibration(source,o);auto c=calibration.load(0);float avg=float(mean(flat));expect(std::abs(c.at(30,30,0)-.6f*avg)<.0001&&std::abs(c.at(30,30,2)-.2f*avg)<.0001,"Single-plane CFA calibration runs before demosaic");}
    {std::mt19937 generator(9);std::normal_distribution<float> noise(0,.025f);std::vector<Image> frames;for(int i=0;i<16;++i){auto frame=truth;for(auto& v:frame.p)v+=noise(generator);frames.push_back(std::move(frame));}writeSer(dir/"noisy.ser",frames);SerReader source(dir/"noisy.ser");Options o;o.local=false;o.referenceFrames=1;o.threads=2;o.percentages={50};Pipeline original(source,o);auto first=original.analyze();o.doubleReference=true;Pipeline twice(source,o);auto second=twice.analyze();expect(second.referencePasses==2&&second.bootstrapFrames==8,"Double-reference performs a first-pass stack");expect(error(truth,second.reference)<error(truth,first.reference)*.7,"Stack-derived reference lowers reference noise");
     o.doubleReference=false;o.excluded={1,3};o.referenceIndex=0;Pipeline excluded(source,o);auto a=excluded.analyze();expect(a.frames.size()==14&&a.referenceIndex==0&&std::none_of(a.frames.begin(),a.frames.end(),[](auto f){return f.index==1||f.index==3;}),"Manual reference selection and exclusions affect actual processing");}
    {auto a=texture(256,192),b=a;for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x)b.at(x,y)=a.sample(x+(x<128?12.f:-4.f),y);GlobalRegistration anchor(a,512,{152,48,64,64});auto s=anchor.match(b);expect(std::abs(s.x-4)<.5&&std::abs(s.y)<.5,"Manual surface anchor tracks the chosen feature region");}
    std::cout<<checks<<" feature assertions passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAILED: "<<e.what()<<"\n";return 1;}}
