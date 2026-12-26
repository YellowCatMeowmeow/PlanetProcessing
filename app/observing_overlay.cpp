#include "observing_overlay.h"
#include "core.h"
#include "observing.h"
#include "observing_body.h"
#include "display_font.h"
#include "solar.hpp"
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <array>
#include <optional>

namespace {
constexpr double rad=sms::pi/180.;
struct Geometry {double x,y,r;};

struct BeltScore {double power=0,coherence=0,level=0;bool bothBelts=false;};

// At the equator, a cloud belt crosses several nearly parallel chords at the
// same latitude. Suppress broad limb shading before comparing their profiles.
BeltScore beltScore(const sms::Image& mono,Geometry g,double angle){
    constexpr int chords=13, samples=61, lag=5, length=samples-2*lag;
    std::array<double,length> profile{};
    double energy=0,level=0;
    const auto c=std::cos(angle),s=std::sin(angle);
    for(int j=0;j<chords;++j){
        const double u=g.r*1.12*(double(j)/(chords-1)-.5);
        std::array<double,samples> light;
        for(int i=0;i<samples;++i){
            const double v=g.r*1.16*(double(i)/(samples-1)-.5);
            light[i]=mono.sample(float(g.x+c*u+s*v),float(g.y+s*u-c*v));
            level+=std::abs(light[i]);
        }
        std::array<double,length> contrast;
        double mean=0;
        for(int i=0;i<length;++i){
            contrast[i]=light[i+lag]-.5*(light[i]+light[i+2*lag]);
            mean+=contrast[i]/length;
        }
        for(int i=0;i<length;++i){
            const double v=contrast[i]-mean;
            profile[i]+=v/chords;energy+=v*v;
        }
    }
    double power=0;
    for(double v:profile)power+=v*v/length;
    const double dip=-.5*std::sqrt(power);
    const bool belts=*std::min_element(profile.begin()+4,profile.begin()+length/2-2)<dip&&
                     *std::min_element(profile.begin()+length/2+3,profile.end()-4)<dip;
    return {power,energy>0?power*chords*length/energy:0,level/(samples*chords),belts};
}

// Estimate the orientation of the interior texture on a fixed disk grid.
// Weight the centre to suppress the planetary limb. Only refine a direction
// already supported by both cloud belts, never infer north from noise alone.
double refineBeltDirection(const sms::Image& mono,Geometry disk,double coarse){
    if(disk.r<32)return coarse;
    constexpr int half=56,step=1,side=2*half+1;
    constexpr double resolution=56,limit=.62*resolution;
    sms::Image grid(side,side,1);
    for(int y=0;y<side;++y)for(int x=0;x<side;++x)
        grid.at(x,y)=mono.sample(float(disk.x+(x-half)*disk.r/resolution),
                                  float(disk.y+(y-half)*disk.r/resolution));
    // Suppress both high-frequency sensor noise and broad illumination
    // gradients before accumulating the band orientation tensor.
    auto image=sms::blur(grid,1.6f);
    const auto background=sms::blur(grid,6.5f);
    for(size_t i=0;i<image.p.size();++i)image.p[i]-=background.p[i];
    double xx=0,xy=0,yy=0;
    for(int y=step;y<side-step;++y)for(int x=step;x<side-step;++x){
        const double weight=1-((x-half)*(x-half)+(y-half)*(y-half))/(limit*limit);
        if(weight<=0)continue;
        const double gx=image.at(x+step,y)-image.at(x-step,y);
        const double gy=image.at(x,y+step)-image.at(x,y-step);
        const double w=std::sqrt(weight);
        xx+=w*gx*gx;xy+=w*gx*gy;yy+=w*gy*gy;
    }
    if(xx+yy<1.e-12||std::hypot(xx-yy,2*xy)<.68*(xx+yy))return coarse;
    const double axis=.5*std::atan2(2*xy,xx-yy)-sms::pi/2;
    const double delta=std::remainder(axis-coarse,sms::pi);
    // Keep the chord fit in the estimate. Directional ripples can bias the
    // texture tensor even when the two dark bands remain well defined.
    return std::abs(delta)<=7*rad?coarse+.75*delta:coarse;
}

std::optional<double> jupiterBeltAxis(const sms::Image& mono,Geometry disk,double north){
    if(disk.r<12||std::min({disk.x,disk.y,mono.w-1-disk.x,mono.h-1-disk.y})<.82*disk.r)return {};
    BeltScore best;double angle=0;
    auto test=[&](double degrees){
        auto score=beltScore(mono,disk,degrees*rad);
        if(score.power>best.power){best=score;angle=degrees;}
    };
    for(int deg=0;deg<180;deg+=3)test(deg);
    const auto coarse=angle;
    for(int i=-5;i<=5;++i)test(coarse+i*.5);
    if(!best.bothBelts||best.coherence<.55||std::sqrt(best.power)<.009*best.level||
       best.power<=2*beltScore(mono,disk,(angle+90)*rad).power)return {};
    return north+std::remainder(refineBeltDirection(mono,disk,angle*rad)-north,sms::pi);
}

struct RingSeed {Geometry center;double angle;};
std::optional<RingSeed> saturnSeed(const sms::Image& mono,double ratio,double north){
    const double scale=std::min(1.,600./std::max(mono.w,mono.h));
    const auto work=scale<1?sms::resize(mono,qRound(mono.w*scale),qRound(mono.h*scale)):mono;
    std::vector<float> order=work.p;
    auto quantile=[&](double value){
        auto at=order.begin()+qsizetype((order.size()-1)*value);
        std::nth_element(order.begin(),at,order.end());return *at;
    };
    const auto dark=quantile(.10),bright=quantile(.995);
    if(!std::isfinite(bright)||bright-dark<.015)return {};
    const auto floor=dark+.19f*(bright-dark);
    double weight=0,xs=0,ys=0,xx=0,yy=0,xy=0;
    for(int y=0;y<work.h;++y)for(int x=0;x<work.w;++x){
        const double w=std::clamp(double(work.at(x,y)-floor),0.,double(bright-floor));
        weight+=w;xs+=x*w;ys+=y*w;xx+=x*x*w;xy+=x*y*w;yy+=y*y*w;
    }
    if(weight<4)return {};
    const double cx=xs/weight,cy=ys/weight;
    xx=xx/weight-cx*cx;yy=yy/weight-cy*cy;xy=xy/weight-cx*cy;
    const auto anisotropy=std::hypot(xx-yy,2*xy);
    double angle=north;
    if(anisotropy>(xx+yy)*.24){
        const auto major=std::atan2(2*xy,xx-yy)/2;
        angle=north+std::remainder(major-north,sms::pi);
    }
    const double c=std::cos(angle),s=std::sin(angle);
    const auto breadth=std::sqrt(std::max(xx,yy));
    const auto radiusLimit=std::min(std::hypot(work.w,work.h)/2,3*breadth);
    QVector<double> lows,highs;
    for(int u=-4;u<=4;++u){
        const auto along=u*breadth*.045;
        auto intensity=[&](double v){
            return work.sample(float(cx+c*along+s*v),float(cy+s*along-c*v));
        };
        int first=0,last=0,run=0;
        for(int v=-int(radiusLimit);v<=int(radiusLimit);++v){
            if(intensity(v)>=floor){
                if(++run==3)first=v-2;
                if(run>=3)last=v;
            }else if(run>=3){
                if(first<0&&last>0)break;
                run=0;
            }else run=0;
        }
        if(first<0&&last>0){lows<<first;highs<<last;}
    }
    if(lows.size()<5)return {};
    std::sort(lows.begin(),lows.end());std::sort(highs.begin(),highs.end());
    const auto low=lows[lows.size()/2],high=highs[highs.size()/2];
    const auto displacement=(low+high)/2,r=(high-low)/(2*ratio);
    if(r<9||r>breadth*2.7)return {};
    return RingSeed{{(cx+s*displacement)/scale,(cy-c*displacement)/scale,r/scale},angle};
}

enum class Limb { General, RingedSaturn, Jupiter };
Geometry refine(const sms::Image& source,Geometry seed,double ratio,double pa,Limb limb,bool fixedRadius=false,
                double* limbResidual=nullptr){
    const auto scale=std::min(1.,900./std::max(source.w,source.h));
    auto image=scale<1?sms::resize(sms::gray(source),qRound(source.w*scale),qRound(source.h*scale)):sms::gray(source);
    if(limb==Limb::Jupiter)image=sms::blur(image,1.3f);
    Geometry fit{seed.x*scale,seed.y*scale,seed.r*scale};
    double residualPx=-1;
    const double c=std::cos(pa),s=std::sin(pa);
    const double band=std::clamp(fit.r*.16,3.,42.);
    for(int pass=0;pass<4;++pass){
        struct Edge {double angle,radius,weight;};
        QVector<Edge> edges;
        for(int i=0;i<96;++i){
            const double a=i*2*sms::pi/96;
            if(limb==Limb::RingedSaturn&&std::abs(std::sin(a))<.35)continue;
            const double x=c*std::cos(a)+s*ratio*std::sin(a),y=s*std::cos(a)-c*ratio*std::sin(a);
            const double distance=std::max(1.3,fit.r*.012);
            auto value=[&](double r){return image.sample(float(fit.x+x*r),float(fit.y+y*r));};
            double best=0,at=fit.r;
            for(double r=fit.r-band;r<=fit.r+band;r+=.55){
                if(r<distance||fit.x+x*(r+2*distance)<1||fit.x+x*(r+2*distance)>=image.w-1||
                   fit.y+y*(r+2*distance)<1||fit.y+y*(r+2*distance)>=image.h-1)continue;
                const double inner=.5*(value(r-distance)+value(r-2*distance));
                const double outer=.5*(value(r+distance)+value(r+2*distance));
                // On a limb-darkened Jupiter the threshold seed is several pixels
                // inside the edge. Let the outward gradient locate the limb.
                const double prior=limb==Limb::Jupiter?1.:std::max(.35,1-.7*std::abs(r-fit.r)/band);
                const double quality=(inner-outer)*prior;
                if(quality>best){best=quality;at=r;}
            }
            if(best>.018)edges.append({a,at,best});
        }
        if(edges.size()<45)break;
        std::vector<double> radii;
        for(const auto& e:edges)radii.push_back(e.radius);
        auto mid=radii.begin()+radii.size()/2;std::nth_element(radii.begin(),mid,radii.end());
        const auto middle=*mid;
        double total=0,dx=0,dy=0,dr=0;
        for(const auto& e:edges){
            if(std::abs(e.radius-middle)>std::max(2.,fit.r*.09))continue;
            const double w=std::sqrt(e.weight);
            const auto residual=e.radius-fit.r;
            dx+=w*std::cos(e.angle)*residual;dy+=w*std::sin(e.angle)*residual;dr+=w*residual;total+=w;
        }
        if(total<4)break;
        const double east=1.5*dx/total,north=1.5*dy*ratio/total;
        fit.x+=c*east+s*north;fit.y+=s*east-c*north;
        if(!fixedRadius)fit.r+=dr/total;
        if(limbResidual){
            // Include outlying edge samples in the diagnostic, even though
            // they were excluded from the robust position/scale estimate.
            for(int i=0;i<edges.size();++i){
                const double shift=east*std::cos(edges[i].angle)+north*std::sin(edges[i].angle)/ratio;
                radii[i]=std::abs(edges[i].radius-fit.r-shift);
            }
            std::nth_element(radii.begin(),mid,radii.end());
            residualPx=*mid/scale;
        }
    }
    if(std::hypot(fit.x-seed.x*scale,fit.y-seed.y*scale)>band||std::abs(fit.r-seed.r*scale)>band)return seed;
    if(limbResidual)*limbResidual=residualPx;
    return {fit.x/scale,fit.y/scale,fit.r/scale};
}
}

std::optional<SaturnOutline> fitSaturnOutline(const sms::Image& image,double ratio,double northRadians,bool useRingAxis,double fixedRadius){
    const auto rings=saturnSeed(sms::gray(image),ratio,northRadians);
    if(!rings)return {};
    const double angle=useRingAxis?rings->angle:northRadians;
    auto seed=rings->center;
    if(fixedRadius>0)seed.r=fixedRadius;
    const auto fit=refine(image,seed,ratio,angle,Limb::RingedSaturn,fixedRadius>0);
    return SaturnOutline{fit.x,fit.y,fit.r,angle};
}

sms::Image observingOverlay(const sms::Image& src,const Params& p,const sms::Observation& observation,QJsonObject& record,bool render,
                            const SharedDiskCalibration* shared){
    using namespace pp::observing;
    auto id=p.value("target","Jupiter");
    if(id=="auto"){
        id=observationBody(QString::fromStdString(observation.object));
        if(id.isEmpty())id=observationBody(p.value("source-file"));
    }
    auto configured=p.value("utc").trimmed();
    if(configured.isEmpty()&&observation.ticks)configured=QString::fromStdString(sms::utcString(observation.ticks));
    if(configured.size()>=19&&!configured.endsWith('Z')&&!configured.mid(19).contains('+')&&!configured.mid(19).contains('-'))configured+='Z';
    auto utc=QDateTime::fromString(configured,Qt::ISODateWithMs);
    if(!utc.isValid())utc=QDateTime::fromString(configured,Qt::ISODate);
    if(!configured.isEmpty()&&!utc.isValid())throw std::runtime_error("观测 UTC 格式无效");
    const bool sky=utc.isValid()&&!id.isEmpty();
    const auto view=p.value("view","轮廓与定标");
    if(!sky&&view!="轮廓与定标")throw std::runtime_error("叠印特征或卫星需要天体名称和观测 UTC");
    const bool manual=p.value("geometry-mode")=="manual"||!p.value("preset").isEmpty();
    const double spacing=number(p,"grid",0,0,90);
    if(spacing>0&&spacing<1)throw std::runtime_error("经纬网间隔须为 0 或至少 1°");
    if(!sky&&(id!="Jupiter"||manual)){
        auto geometry=p;geometry["body"]=id;geometry["grid"]=QString::number(spacing);
        auto metadata=observation;
        auto out=planetImage(src,"diskgrid",geometry,metadata,&record);
        record["format"]="planetprocessing-disk-calibration/1";record["source"]=p.value("source-file");
        record["body"]=id;record["utc"]=utc.toUTC().toString(Qt::ISODateWithMs);
        record["grid_spacing_deg"]=spacing;record["grid_reference"]="relative";
        return out;
    }
    Disk diskInfo;
    if(sky)diskInfo=disk(id,utc,{number(p,"longitude",0,-180,180),number(p,"latitude-site",0,-90,90),0});
    else diskInfo.aspect=diskInfo.polarRatio=bodyPolarRatio(id);
    const double sensor=shared?shared->celestialNorth:number(p,"celestial-north",0,-180,180);
    const bool mirrored=p.value("mirrored","0")=="1";
    double angle=std::remainder(sensor+(mirrored?1:-1)*diskInfo.poleAngle,360.);
    if(manual){
        angle=number(p,"pa",0,-180,180);diskInfo.aspect=number(p,"ratio",1,.5,1);
        diskInfo.latitude=number(p,"latitude",0,-90,90);
    }
    double a=angle*rad;
    bool ringAxis=false;
    double limbResidual=-1;
    const bool useBelts=id=="Jupiter"&&!manual&&!shared&&p.value("fit-jupiter-axis","1")=="1";
    std::optional<double> beltAxis;
    Geometry g{number(p,"cx",-1,-1,64000),number(p,"cy",-1,-1,64000),number(p,"radius",0,0,64000)};
    if(shared)g.r=diskInfo.diameter/(2*shared->arcsecPerPixel);
    auto fitBelts=[&](const sms::Image& mono,Geometry seed){
        beltAxis=jupiterBeltAxis(mono,seed,a);
        if(beltAxis){a=*beltAxis;angle=std::remainder(a/rad,360.);}
    };
    if(g.x<0||g.y<0||g.r<1){
        const bool useAxis=!manual&&!shared&&p.value("fit-ring-axis","1")=="1";
        const auto rings=id=="Saturn"?fitSaturnOutline(src,diskInfo.aspect,a,useAxis,shared?g.r:0):std::optional<SaturnOutline>{};
        Geometry fitted;
        if(rings){
            fitted={rings->x,rings->y,rings->radius};
            if(useAxis){
                a=rings->northRadians;angle=std::remainder(a/rad,360.);ringAxis=true;
            }
        }else{
            auto mono=sms::gray(src);
            solar::Image scalar;scalar.w=mono.w;scalar.h=mono.h;scalar.p.swap(mono.p);
            const bool smallDisk=id=="Mars"||id=="Uranus"||id=="Neptune";
            const auto found=solar::detectDisk(scalar,smallDisk);
            if(!found.valid)throw std::runtime_error("找不到完整盘缘，请输入圆心及赤道半径");
            scalar.p.swap(mono.p);
            Geometry seed{g.x<0?found.x:g.x,g.y<0?found.y:g.y,g.r<1?found.r/std::sqrt(diskInfo.aspect):g.r};
            if(useBelts)fitBelts(mono,seed);
            const bool fullAuto=g.x<0&&g.y<0&&g.r<1;
            fitted=refine(mono,seed,diskInfo.aspect,a,id=="Jupiter"?Limb::Jupiter:Limb::General,
                          shared!=nullptr,fullAuto&&id=="Jupiter"?&limbResidual:nullptr);
        }
        if(g.x<0)g.x=fitted.x;
        if(g.y<0)g.y=fitted.y;
        if(g.r<1)g.r=fitted.r;
    }else if(useBelts)fitBelts(sms::gray(src),g);
    if(g.x>=src.w||g.y>=src.h||g.r<1||g.r>std::max(src.w,src.h)*4.)
        throw std::runtime_error("圆心或半径超出图像支持的范围");
    record={{"format","planetprocessing-disk-calibration/1"},{"source",p.value("source-file")},
        {"cx",g.x},{"cy",g.y},{"equatorial_radius_px",g.r},{"apparent_polar_radius_px",g.r*diskInfo.aspect},
        {"north_clockwise_deg",angle},{"disk_center_latitude_deg",diskInfo.latitude},{"width",src.w},{"height",src.h},
        {"utc",utc.toUTC().toString(Qt::ISODateWithMs)},{"body",id},{"mirrored",mirrored},
        {"ring_axis_fit",ringAxis},{"grid_spacing_deg",spacing},{"grid_reference",sky?"planetographic":"relative"}};
    if(sky){
        record["pole_angle_deg"]=diskInfo.poleAngle;
        record["central_meridian_west_deg"]=diskInfo.west;
        record["arcsec_per_px"]=shared?shared->arcsecPerPixel:diskInfo.diameter/(2*g.r);
    }
    if(id=="Jupiter")record["axis_source"]=manual?"manual":beltAxis?"cloud-belts":useBelts?"camera-fallback":"camera";
    if(shared)record["axis_source"]="shared-camera";
    if(limbResidual>=0)record["limb_residual_px"]=limbResidual;
    if(!render)return {};
    const auto direction=[&](QPointF v){
        const double x=v.x()*g.r*(mirrored?-1:1),y=v.y()*g.r;
        return QPointF(g.x+x*std::cos(a)+y*std::sin(a),g.y+x*std::sin(a)-y*std::cos(a));
    };
    QImage diagram(src.w,src.h,QImage::Format_ARGB32_Premultiplied);
    if(diagram.isNull())throw std::runtime_error("图像过大，无法绘制盘面标记");
    diagram.fill(Qt::transparent);
    QPainter painter(&diagram);painter.setRenderHint(QPainter::Antialiasing);
    if(view!="轮廓与定标")painter.setFont(displayFont(9));
    painter.setPen(QPen(QColor("#5ae1bc"),std::clamp(g.r/180,1.,3.)));
    QPainterPath outline;
    for(int i=0;i<=360;i+=2){
        const auto xy=direction({std::cos(i*rad),diskInfo.aspect*std::sin(i*rad)});
        if(i)outline.lineTo(xy);else outline.moveTo(xy);
    }
    painter.drawPath(outline);
    painter.drawLine(direction({0,.83*diskInfo.aspect}),direction({0,diskInfo.aspect}));
    if(spacing>0){
        painter.setPen(QPen(QColor(90,225,188,185),std::clamp(g.r/230,.8,2.5)));
        const double sample=std::clamp(40./std::sqrt(g.r),.25,2.);
        auto curve=[&](double fixed,bool meridian){
            const double limit=meridian?90.:180.;
            const int segments=int(std::ceil(2*limit/sample));
            Feature point;point.planetographic=true;
            QPainterPath path;bool previous=false;
            for(int i=0;i<=segments;++i){
                const double variable=-limit+2*limit*i/segments;
                point.east=meridian?fixed:variable;point.latitude=meridian?variable:fixed;
                bool visible=false;const auto xy=direction(project(point,diskInfo,&visible));
                if(visible){if(previous)path.lineTo(xy);else path.moveTo(xy);}
                previous=visible;
            }
            painter.drawPath(path);
        };
        for(double lon=0;lon<360;lon+=spacing)curve(lon,true);
        for(double lat=0;lat<90;lat+=spacing){curve(lat,false);if(lat>0)curve(-lat,false);}
    }
    if(p.value("view","轮廓与定标")=="叠印表面特征"){
        const auto query=p.value("feature").trimmed();
        auto entries=features(id,utc);
        if(id=="Sun"&&!p.value("solar-regions").isEmpty()){
            QFile bulletin(p.value("solar-regions"));
            if(!bulletin.open(QIODevice::ReadOnly)||bulletin.size()>1024*1024)
                throw std::runtime_error("无法读取 NOAA SRS 公报");
            entries+=solarRegions(bulletin.readAll());
        }
        std::stable_sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){return a.diameter>b.diameter;});
        int points=0;
        const int limit=int(number(p,"labels",12,1,100));
        for(const auto& f:entries){
            if(!query.isEmpty()&&!f.name.contains(query,Qt::CaseInsensitive))continue;
            QPainterPath path;bool continuing=false;
            auto point=f;
            for(const auto& coord:f.outline){
                point.east=coord.x();point.latitude=coord.y();
                bool visible=false;const auto pos=direction(project(point,diskInfo,&visible));
                if(!visible){continuing=false;continue;}
                if(continuing)path.lineTo(pos);else path.moveTo(pos);
                continuing=true;
            }
            painter.setPen(QPen(QColor("#5ae1bc"),1.2));painter.drawPath(path);
            if(!f.positioned||points>=limit)continue;
            bool visible=false;const auto pos=direction(project(f,diskInfo,&visible));
            if(!visible||!diagram.rect().contains(pos.toPoint()))continue;
            painter.setPen(QPen(QColor("#ffd77a"),1.3));painter.drawEllipse(pos,3,3);
            painter.drawText(pos+QPointF(5,-5),f.name);
            ++points;
        }
        record["rendered_labels"]=points;
    }
    if(p.value("view")=="叠印卫星与影点"){
        if(!satelliteBodies().contains(id))throw std::runtime_error("此天体没有可用的行星卫星星历");
        const auto moons=satellites(id,utc);
        int labels=0;
        for(const auto& moon:moons){
            const auto imagePoint=direction({moon.x,moon.y});
            if(moon.hasShadow){
                const auto shadow=direction(moon.shadow);
                if(diagram.rect().contains(shadow.toPoint())){
                    painter.setPen(QPen(QColor("#84d4ef"),1.2));painter.drawEllipse(shadow,4,4);
                    painter.drawText(shadow+QPointF(5,-6),moon.name+" 影");++labels;
                }
            }
            if(moon.visible&&moon.illuminated&&diagram.rect().contains(imagePoint.toPoint())){
                painter.setPen(QPen(QColor("#ffd77a"),1.2));painter.drawEllipse(imagePoint,4,4);
                painter.drawText(imagePoint+QPointF(5,-6),moon.name);++labels;
            }
        }
        record["rendered_labels"]=labels;
    }
    painter.end();
    sms::Image out(src.w,src.h,3);
    #pragma omp parallel for if(src.p.size()>450000)
    for(int y=0;y<src.h;++y){
        const auto* pixels=reinterpret_cast<const QRgb*>(diagram.constScanLine(y));
        for(int x=0;x<src.w;++x){
            const QRgb pixel=pixels[x];const double keep=1-qAlpha(pixel)/255.;
            int channels[]{qRed(pixel),qGreen(pixel),qBlue(pixel)};
            for(int i=0;i<3;++i)out.at(x,y,i)=float(keep*src.at(x,y,src.c==1?0:i)+channels[i]/255.);
        }
    }
    return out;
}
