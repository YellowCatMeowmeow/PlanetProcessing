#include "layer_compose.h"
#ifdef PP_RUST_SHARPEN
#include "pp_ffi.h"
#endif
#include "framewise_operations.h"
#include "solar.hpp"
#include "sequence.h"
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTemporaryDir>
#include <cmath>
#include <numbers>

namespace {
using Object=QJsonObject;
using Array=QJsonArray;
using Image=sms::Image;
using RGB=std::array<float,3>;
[[noreturn]] void invalid(QString why){throw std::runtime_error(why.toStdString());}
float unit(float x){return std::clamp(x,0.f,1.f);}
float number(const Object& ob,QString key,double fallback){
    if(!ob.contains(key))return float(fallback);
    const double x=ob[key].toDouble(NAN);
    if(!std::isfinite(x)||std::abs(x)>1e8)invalid("图层参数无效 "+key);
    return float(x);
}
float Y(RGB p){return .2126f*p[0]+.7152f*p[1]+.0722f*p[2];}
RGB get(const Image& im,int x,int y){
    const float* p=im.p.data()+(size_t(y)*im.w+x)*im.c;
    return im.c==1?RGB{*p,*p,*p}:RGB{*p,p[1],p[2]};
}
RGB interpolate(const Image& im,float x,float y){
    x=std::clamp(x,0.f,float(im.w-1));y=std::clamp(y,0.f,float(im.h-1));
    int i=int(x),j=int(y),ii=std::min(i+1,im.w-1),jj=std::min(j+1,im.h-1);
    auto a=get(im,i,j),b=get(im,ii,j),c=get(im,i,jj),d=get(im,ii,jj);
    for(int k=0;k<3;++k)a[k]=std::lerp(std::lerp(a[k],b[k],x-i),std::lerp(c[k],d[k],x-i),y-j);
    return a;
}
RGB setY(RGB p,float t){
    float l=Y(p);
    if(l<=1e-6f)return {t,t,t};
    for(auto& v:p)v*=t/l;
    float h=*std::max_element(p.begin(),p.end());
    if(h>1)for(auto& v:p)v=t+(v-t)*((1-t)/(h-t));
    return p;
}
int modeOf(QString name){
    static const QStringList modes{"normal","screen","multiply","overlay","softlight","lighten","darken","add","difference","luminosity","color"};
    int i=modes.indexOf(name.toLower().remove('-'));
    if(i<0)invalid("未知混合模式 "+name);
    return i;
}
RGB mix(RGB B,RGB S,int mode){
    if(mode==0)return S;
    if(mode>=9){
        for(auto& x:B)x=unit(x);
        for(auto& x:S)x=unit(x);
        return mode==9?setY(B,Y(S)):setY(S,Y(B));
    }
    for(int k=0;k<3;++k){
        float b=unit(B[k]),s=unit(S[k]);
        switch(mode){
        case 1:B[k]=1-(1-b)*(1-s);break;
        case 2:B[k]=b*s;break;
        case 3:B[k]=b<.5f?2*b*s:1-2*(1-b)*(1-s);break;
        case 4:B[k]=(1-2*s)*b*b+2*s*b;break;
        case 5:B[k]=std::max(B[k],S[k]);break;
        case 6:B[k]=std::min(B[k],S[k]);break;
        case 7:B[k]+=S[k];break;
        case 8:B[k]=std::abs(B[k]-S[k]);break;
        }
    }
    return B;
}
solar::Disk detect(const Image& im){
    solar::Image m;m.w=im.w;m.h=im.h;m.p=sms::gray(im).p;
    return solar::detectDisk(m,true);
}
struct Mapping {
    float cx,cy,sx,sy,a,b;
    Mapping(const Object& layer,const Image& src,const Image& ref,bool pixel,LayerCache& cache){
        cx=(ref.w-1)*.5f;cy=(ref.h-1)*.5f;sx=(src.w-1)*.5f;sy=(src.h-1)*.5f;
        float scale=1,angle=0;
        if(pixel){
            const auto fit=layer["fit"].toString("fit");
            float w=float(ref.w)/src.w,h=float(ref.h)/src.h;
            if(fit=="fit"||fit=="disk")scale=std::min(w,h);
            else if(fit=="fill")scale=std::max(w,h);
            else if(fit!="native-center")invalid("未知画布适配方式");
            if(fit=="disk"){
                auto from=detect(src),to=detect(ref);
                if(from.valid&&to.valid&&from.r>0){cx=to.x;cy=to.y;sx=from.x;sy=from.y;scale=to.r/from.r;}
                else cache.diagnostic["warning"]="未识别盘面，已等比居中，可手动调整";
            }
            auto t=layer["transform"].toObject();
            cx+=number(t,"dx",0);cy+=number(t,"dy",0);
            scale*=number(t,"scale",1);angle=number(t,"angle",0)*std::numbers::pi_v<float>/180;
            if(scale<1e-6f)invalid("图层倍率必须为正");
        }
        a=cosf(angle)/scale;b=sinf(angle)/scale;
    }
    std::pair<float,float> source(float x,float y)const{return {sx+(x-cx)*a+(y-cy)*b,sy-(x-cx)*b+(y-cy)*a};}
};
std::pair<float,float> pairOf(const Object& mask,QString field,float x,float y){
    if(!mask.contains(field))return {x,y};
    auto a=mask[field].toArray();
    if(a.size()!=2||!a[0].isDouble()||!a[1].isDouble())invalid("蒙版坐标无效");
    return {float(a[0].toDouble()),float(a[1].toDouble())};
}
float ramp(float d,float f){return f<=0?float(d>=0):unit(.5f+d/f);}
Image loadImage(const QString& file){
    auto path=file.toStdWString();
    if(!sms::isImagePath(path)||!QFileInfo(file).isFile())invalid("请重新定位图层资源 "+file);
    auto im=sms::readImage(path);
    if(im.c==1&&sms::isFitsPath(path)){
        auto pattern=sms::inspectFits(path).bayer;
        if(sms::isMosaicColor(pattern))im=sms::demosaic(im,pattern);
    }
    return im;
}

struct Mask {
    int kind=0;
    bool inverse=false,local=false;
    float x=0,y=0,rx=1,ry=1,f=0,expand=0,lo=0,hi=1,band=0,cs=1,sn=0,offsetX=0,offsetY=0,ratio=1;
    Image file;
    struct Dab{float x,y,r,hardness,flow;int mode;};
    std::vector<Dab> brush;
    Mask(Object m,const Image& ref,const Image& below,LayerCache& cache,int frame){
        if(m.isEmpty()||!m["enabled"].toBool(true))return;
        static const QStringList types{"white","black","file","radial-ellipse","brightness-range","disk","prominence","limb","highlights","shadows","detail"};
        kind=types.indexOf(m["kind"].toString());
        if(kind<0)invalid("未知蒙版类型");
        inverse=m["inverted"].toBool();local=m["space"]=="layer";
        if(kind==2)file=loadImage(m["path"].toString());
        if(kind==10)file=sms::blur(sms::gray(below),std::clamp(number(m,"sigma",2),.1f,100.f));
        std::tie(x,y)=pairOf(m,"center",(ref.w-1)*.5f,(ref.h-1)*.5f);
        float r=std::min(ref.w,ref.h)*.4f;
        std::tie(rx,ry)=pairOf(m,"radii",r,r);
        if(rx<=0||ry<=0)invalid("请设置正的蒙版半径");
        if(m["space"]=="disk"||(kind>=5&&kind<=7&&!m.contains("center"))){
            auto guide=cache.diagnostic["linearGuide"].toObject();
            auto disk=guide.isEmpty()?detect(ref):solar::Disk{number(guide,"x",0),number(guide,"y",0),number(guide,"r",0),true};
            QString origin=guide["source"].toString("自动盘缘");
            QMap<int,solar::Disk> keys;
            for(auto k:m["keyframes"].toArray()){
                auto d=k.toObject();double radius=number(d,"r",0);
                if(radius>0)keys.insert(d["frame"].toInt(),{number(d,"x",0),number(d,"y",0),radius,true});
            }
            for(auto k:m["originalKeys"].toArray()){
                auto d=k.toObject();double r=number(d,"r",0);
                if(r>0&&d["frame"].toInt()==cache.diagnostic["originalFrame"].toInt(frame))
                    keys[frame]={number(d,"x",0),number(d,"y",0),r,true};
            }
            auto right=keys.lowerBound(frame);
            if(keys.contains(frame)){disk=keys[frame];origin="手动关键帧";}
            else if(!disk.valid&&!keys.isEmpty()){
                if(right!=keys.end()&&right!=keys.begin()){
                    auto left=std::prev(right);double t=double(frame-left.key())/(right.key()-left.key());
                    disk={std::lerp(left->x,right->x,t),std::lerp(left->y,right->y,t),std::lerp(left->r,right->r,t),true};
                }else{
                    auto nearest=right==keys.end()?std::prev(right):right;
                    if(std::abs(nearest.key()-frame)<=3)disk=*nearest;
                }
                origin="邻帧校准";
            }
            if(!disk.valid&&m["fallback"].toBool()&&m.contains("center")){disk={x,y,rx,true};origin="固定参考";}
            if(!disk.valid)invalid(QString("第 %1 帧无法识别盘面，请改用固定画布或添加盘面关键帧").arg(frame+1));
            cache.diagnostic["disk"]=Object{{"x",disk.x},{"y",disk.y},{"r",disk.r},{"source",origin}};
            ratio=float(disk.r)/rx;offsetX=disk.x-x*ratio;offsetY=disk.y-y*ratio;
            auto [dx,dy]=pairOf(m,"delta",0,0);
            x=disk.x+dx;y=disk.y+dy;rx*=ratio;ry*=ratio;
        }
        f=std::max(0.f,number(m,"feather",0));expand=number(m,"expand",0);
        band=number(m,"band",std::max(1.f,rx*.1f));
        lo=number(m,"low",kind==8?.7:kind==10?.01:0);hi=number(m,"high",kind==9?.3:1);
        float a=number(m,"angle",0)*std::numbers::pi_v<float>/180;cs=cosf(a);sn=sinf(a);
        if(m["brushEnabled"].toBool(true))for(auto stroke:m["strokes"].toArray()){
            auto ob=stroke.toObject();
            auto points=ob["points"].toArray();
            float radius=std::max(.5f,number(ob,"radius",10)*ratio);
            for(auto pt:points){
                auto a=pt.toArray();if(a.size()!=2)invalid("笔画数据无效");
                brush.push_back({float(a[0].toDouble())*ratio+offsetX,float(a[1].toDouble())*ratio+offsetY,radius,
                    unit(number(ob,"hardness",.6)),unit(number(ob,"flow",1)),ob["mode"]=="erase"?2:ob["mode"]=="subtract"?1:0});
            }
        }
    }
    float weight(float i,float j,float luminance,const Image& ref)const{
        float m=1;
        if(kind==1)m=0;
        else if(kind==2)m=unit(Y(interpolate(file,(i+.5f)*file.w/ref.w-.5f,(j+.5f)*file.h/ref.h-.5f)));
        else if(kind==4||kind>=8){
            float l=kind==10?fabsf(luminance-interpolate(file,i,j)[0]):luminance;
            m=ramp(std::min(l-lo,hi-l),f/255.f);
        }else if(kind>=3){
            float u=((i-x)*cs+(j-y)*sn)/rx,v=((j-y)*cs-(i-x)*sn)/ry;
            float d=(sqrtf(u*u+v*v)-1)*std::min(rx,ry);
            if(kind==6)m=ramp(std::min(d,band-d)+expand,f)*float(luminance>=lo);
            else if(kind==7)m=ramp(band-fabsf(d)+expand,f);
            else m=ramp(expand-d,f);
        }
        const float initial=m;
        for(const auto& dab:brush){
            float dx=i-dab.x,dy=j-dab.y;
            if(fabsf(dx)>dab.r||fabsf(dy)>dab.r)continue;
            float a=unit((1-sqrtf(dx*dx+dy*dy)/dab.r)/std::max(.00001f,1-dab.hardness))*dab.flow;
            m=std::lerp(m,dab.mode==2?initial:dab.mode==1?0.f:1.f,a);
        }
        return inverse?1-m:m;
    }
};

struct Canvas{Image pixels,alpha;};
Object canonical(Object o){
    for(auto k:{"name","locked","expanded","toolParams","toolId","selected"})o.remove(k);
    for(auto k:{"path","imagePath"})if(o.contains(k)){
        QFileInfo info(o[k].toString());
        o[QString(k)+"Stamp"]=Array{info.size(),info.lastModified().toMSecsSinceEpoch()};
    }
    for(auto k:{"step","mask"})if(o.contains(k))o[k]=canonical(o[k].toObject());
    if(o.contains("layers")){
        Array a;for(auto child:o["layers"].toArray())a.append(canonical(child.toObject()));
        o["layers"]=a;
    }
    return o;
}
QByteArray signature(QByteArray key,const Object& o){
    return QCryptographicHash::hash(key+QJsonDocument(canonical(o)).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256);
}
void validate(const Array& layers,QSet<QString>& ids,int depth){
    if(depth>16||layers.isEmpty())invalid("图层组为空或嵌套过深");
    for(auto v:layers){
        auto o=v.toObject();QString id=o["id"].toString(),kind=o["kind"].toString();
        if(id.isEmpty()||ids.contains(id)||ids.size()>=512)invalid("图层标识重复、缺失或数量过多");
        ids.insert(id);
        if(kind=="group")validate(o["layers"].toArray(),ids,depth+1);
        else if(kind=="adjustment"){
            auto step=o["step"].toObject();auto op=step["id"].toString();
            if(step.contains("kind")||!supportsFramewiseProcessing(op)||QStringList{"imppg-channel-settings","layer-recipe","registax-original","panel-clone","register","lrgb","rgb-combine","difference","panel-arithmetic","panel-psf-apply"}.contains(op))
                invalid("此操作不能作为调整图层 "+op);
            auto values=step["values"].toObject();
            for(auto it=values.begin();it!=values.end();++it)if(!it->isString()&&!it->isDouble()&&!it->isBool())invalid("调整参数无效");
        }else if(kind!="pixel")invalid("图层类型无效");
    }
}
struct Engine {
    const PreviewState& base;
    PreviewStepRunner run;
    LayerCache& cache;
    int frame;
    QString source;
    QString maskView,viewMode;

    void render(Canvas& dst,const Array& layers,bool top){
        const auto& ref=base.image;
        int w=ref.w,h=ref.h;
        for(auto v:layers){
            checkPreviewCancellation();
            auto layer=v.toObject();
            if(!layer["visible"].toBool(true))continue;
            float opacity=number(layer,"opacity",1);
            if(opacity<0||opacity>1)invalid("不透明度超出范围");
            if(!opacity)continue;
            auto kind=layer["kind"].toString();
            bool pixel=kind=="pixel",adjust=kind=="adjustment",pass=false;
            auto id=layer["id"].toString();
            auto key=signature(cache.key,layer);
            if(top&&cache.get&&maskView.isEmpty()){
                if(auto found=cache.get(key)){
                    dst={found->image,Image(w,h,1,1)};cache.key=key;++cache.reused;continue;
                }
            }
            Canvas sub;
            const Image* image=&sub.pixels;
            if(pixel){
                if(cache.diagnostic.contains("framePath")&&(layer["binding"]=="time"||layer["binding"]=="ordered")){
                    const auto list=layer["sync"].toArray();
                    int row=frame;
                    if(layer["binding"]=="time"){
                        row=-1;
                        const auto path=cache.diagnostic["framePath"].toString().toStdWString();
                        auto ticks=base.observation.ticks;
                        if(!ticks){
                            auto stamp=solar::captureTime(path,0);
                            if(stamp)ticks=sms::parseUtc(*stamp);
                        }
                        if(!ticks)invalid("未能读取此帧的拍摄时间，请改用逐帧清单");
                        for(int i=0;i<list.size();++i){
                            if(sms::parseUtc(list[i].toObject()["utc"].toString().toStdString())!=ticks)continue;
                            if(row>=0)invalid("同步素材拍摄时间重复，请改用逐帧清单");
                            row=i;
                        }
                    }
                    if(row<0||row>=list.size())invalid(QString("第 %1 帧缺少对应的同步图像，请检查时间或逐帧清单").arg(frame+1));
                    layer["imagePath"]=list[row].toObject()["imagePath"];
                }
                auto path=layer["imagePath"].toString();
                if(layer["binding"]=="current-frame"||(!path.isEmpty()&&path==source))image=&ref;
                else sub.pixels=loadImage(path);
            }else if(adjust){
                auto step=parsePreviewSteps({layer["step"]}).front();
                auto operation=signature(cache.key,layer["step"].toObject());
                auto prior=top&&cache.get?cache.get(operation):nullptr;
                if(!prior){
                    auto result=run({dst.pixels,base.observation,{}},step,0,source);
                    prior=std::make_shared<PreviewState>(std::move(result));
                    if(top&&cache.put)cache.put(operation,prior);
                }
                sub.pixels=prior->image;
                if(image->w!=w||image->h!=h)invalid("调整图层不能改变画布尺寸");
            }else{
                pass=layer["groupMode"].toString("pass")=="pass";
                sub=pass?dst:Canvas{Image(w,h),Image(w,h)};
                render(sub,layer["layers"].toArray(),false);
            }
            int mode=modeOf(layer["blend"].toString("normal"));
            Mask mask(layer["mask"].toObject(),ref,dst.pixels,cache,frame);
            Mapping map(layer,*image,ref,pixel,cache);
            bool display=maskView==id;
            if(!display&&opacity==1&&mode==0&&!layer.contains("mask")&&
                ((pixel&&image==&ref&&!layer.contains("transform")&&layer["fit"]!="disk")||adjust)){
                dst.pixels=pixel?ref:std::move(sub.pixels);
                if(pixel)std::fill(dst.alpha.p.begin(),dst.alpha.p.end(),1.f);
                if(top){
                    cache.key=key;
                    if(cache.put&&maskView.isEmpty()&&std::all_of(dst.alpha.p.begin(),dst.alpha.p.end(),[](float a){return a==1;}))
                        cache.put(key,std::make_shared<PreviewState>(PreviewState{dst.pixels,base.observation,{}}));
                }
                continue;
            }
            int channels=display?(viewMode=="gray"?1:3):std::max(dst.pixels.c,image->c);
#ifdef PP_RUST_SHARPEN
            // An adjustment preserves coverage. On opaque pixels the disk mask
            // and the blend can share one Rayon/WGSL pass without a mask buffer.
            const bool ellipse=mask.kind==3||mask.kind==5;
            if(adjust&&!display&&channels==dst.pixels.c&&channels==image->c&&mode<=8&&mask.brush.empty()&&
                (mask.kind==0||(ellipse&&mask.f>=1&&mask.expand<=0))&&
                std::all_of(dst.alpha.p.begin(),dst.alpha.p.end(),[](float a){return a==1.f;})){
                Image result(w,h,channels);
                PpImageBuffers buffers{dst.pixels.p.data(),result.p.data(),result.p.size(),uint32_t(w),uint32_t(h),uint32_t(channels)};
                PpLimb region{mask.x,mask.y,mask.rx,mask.ry,std::atan2(mask.sn,mask.cs),-mask.expand,mask.f};
                PpComputeResult actual{};
                if(pp_blend_adjustment(&buffers,image->p.data(),ellipse?&region:nullptr,mode,opacity,mask.inverse,&actual)==PP_OK){
                    checkPreviewCancellation();
                    cache.diagnostic["blend_backend"]=actual.backend==PP_COMPUTE_GPU?"gpu":"cpu";
                    dst.pixels=std::move(result);
                    if(top){
                        cache.key=key;
                        if(cache.put&&maskView.isEmpty())cache.put(key,std::make_shared<PreviewState>(PreviewState{dst.pixels,base.observation,{}}));
                    }
                    continue;
                }
            }
#endif
            Canvas next{Image(w,h,channels),Image(w,h)};
            bool opaque=true,valid=true,contributes=false;
            for(int block=0;block<h;block+=128){
                checkPreviewCancellation();
                const int end=std::min(block+128,h);
                int partial=0,bad=0,any=0;
                #pragma omp parallel for reduction(|:partial,bad,any) if(w*(end-block)>32768)
                for(int j=block;j<end;++j)for(int i=0;i<w;++i){
                    auto [x,y]=map.source(i,j);
                    float coverage=pixel?unit(std::min(x+1,image->w-x))*unit(std::min(y+1,image->h-y)):
                        adjust?1:sub.alpha.at(i,j);
                    RGB B=get(dst.pixels,i,j),S=pixel?interpolate(*image,x,y):get(*image,i,j);
                    float m=mask.weight(mask.local?x:i,mask.local?y:j,Y(B),mask.local?*image:ref);
                    float a=opacity*m,u=dst.alpha.at(i,j);
                    auto R=mix(B,S,mode);
                    float out=display?1:adjust?u:pass?std::lerp(u,coverage,a):u+(1-u)*a*coverage;
                    any|=a*coverage>0&&(!adjust||u>0);
                    next.alpha.at(i,j)=out;
                    partial|=out<1;
                    for(int c=0;c<channels;++c){
                        float value=0;
                        if(display)value=channels==1?m:std::lerp(B[c],c==0?1.f:0.f,.55f*m);
                        else if(out>0){
                            if(adjust)value=std::lerp(B[c],R[c],a);
                            else if(pass)value=std::lerp(u*B[c],coverage*S[c],a)/out;
                            else value=((1-a*coverage)*u*B[c]+a*coverage*std::lerp(S[c],R[c],u))/out;
                        }
                        bad|=!std::isfinite(value);
                        next.pixels.at(i,j,c)=value;
                    }
                }
                valid&=!bad;opaque&=!partial;contributes|=any!=0;
            }
            if(!valid)invalid("图层产生了非有限像素，请检查调整参数");
            if(!contributes&&!display)continue;
            dst=std::move(next);
            if(display){maskView="!done";return;}
            if(top){
                cache.key=key;
                if(cache.put&&opaque&&maskView.isEmpty())cache.put(key,std::make_shared<PreviewState>(PreviewState{dst.pixels,base.observation,{}}));
            }
        }
    }
};
Array resolve(Array a,const QDir& dir){
    Array result;
    for(auto v:a){
        auto ob=v.toObject(),mask=ob["mask"].toObject();
        if(ob.contains("imagePath"))ob["imagePath"]=dir.absoluteFilePath(ob["imagePath"].toString());
        if(mask.contains("path")){mask["path"]=dir.absoluteFilePath(mask["path"].toString());ob["mask"]=mask;}
        if(ob.contains("layers"))ob["layers"]=resolve(ob["layers"].toArray(),dir);
        result.append(ob);
    }
    return result;
}
} // namespace

QString layerSource(const Object& manifest){
    if(!manifest["source"].toString().isEmpty())return manifest["source"].toString();
    for(auto v:manifest["layers"].toArray())if(v.toObject()["kind"]=="pixel")return v.toObject()["imagePath"].toString();
    return {};
}
PreviewState composeLayers(const Object& manifest,const PreviewState& base,PreviewStepRunner runner,LayerCache& cache,int frame){
    if(manifest["version"].toInt()!=1||!runner)invalid("不支持此图层版本");
    auto extent=manifest["canvas"].toObject();
    auto layers=manifest["layers"].toArray();QSet<QString> ids;validate(layers,ids,0);
    int w=extent["width"].toInt(base.image.w),h=extent["height"].toInt(base.image.h);
    if(w<=0||h<=0||qint64(w)*h>268435456||w!=base.image.w||h!=base.image.h)invalid("画布与参考图尺寸不一致");
    cache.key=signature(cache.key,{{"canvas",extent},{"frame",frame},{"version",1}});
    Canvas dst{Image(w,h),Image(w,h)};
    Engine engine{base,runner,cache,frame,layerSource(manifest),manifest["maskView"].toString(),manifest["viewMode"].toString()};
    engine.render(dst,layers,true);
    if(!std::all_of(dst.pixels.p.begin(),dst.pixels.p.end(),[](float x){return std::isfinite(x);}))invalid("合成结果包含无效像素");
    bool checker=manifest["checker"].toBool();
    for(int j=0;j<h;++j)for(int i=0;i<w;++i){
        float a=dst.alpha.at(i,j);
        if(a>=1)continue;
        float bg=checker?(((i/12+j/12)%2)?.23f:.35f):0;
        for(int k=0;k<dst.pixels.c;++k)dst.pixels.at(i,j,k)=std::lerp(bg,dst.pixels.at(i,j,k),a);
    }
    auto obs=base.observation;
    if(dst.pixels.c==3)std::erase_if(obs.cards,[](const std::string& s){return s.starts_with("BAYERPAT");});
    return {std::move(dst.pixels),obs,{}};
}
void composeFile(const QString& input,const QString& output,PreviewStepRunner runner){
    QFile file(input);
    if(!file.open(QIODevice::ReadOnly))invalid("无法读取图层清单");
    auto manifest=QJsonDocument::fromJson(file.readAll()).object();
    QDir dir=QFileInfo(input).absoluteDir();
    manifest["layers"]=resolve(manifest["layers"].toArray(),dir);
    if(manifest.contains("source"))manifest["source"]=dir.absoluteFilePath(manifest["source"].toString());
    for(auto k:{"checker","maskView","viewMode"})manifest.remove(k);
    auto path=layerSource(manifest);
    if(QFileInfo(path)==QFileInfo(output))invalid("请选择其他输出文件，以保留底图");
    PreviewState base{loadImage(path),sms::readObservation(path.toStdWString()),{}};
    LayerCache cache;auto state=composeLayers(manifest,base,runner,cache);
    QTemporaryDir temp(QFileInfo(output).absolutePath()+"/.layers-XXXXXX");
    if(!temp.isValid())invalid("无法创建临时合成结果");
    const auto staged=temp.filePath("image."+QFileInfo(output).suffix());
    writeRaster(staged,state.image,state.observation);
    if(sms::isFitsPath(staged.toStdWString())){
        const auto info=sms::inspectFits(staged.toStdWString());
        if(info.w!=state.image.w||info.h!=state.image.h||info.channels!=state.image.c)invalid("未能验证合成结果");
    }else{
        const auto check=sms::readImage(staged.toStdWString());
        if(check.w!=state.image.w||check.h!=state.image.h)invalid("导出图像的尺寸与画布不同");
    }
    QSaveFile dest(output);QFile src(staged);
    if(!src.open(QIODevice::ReadOnly)||!dest.open(QIODevice::WriteOnly))invalid("无法打开合成结果，请检查输出目录");
    while(!src.atEnd()){
        auto bytes=src.read(1024*1024);
        if(bytes.isEmpty()||dest.write(bytes)!=bytes.size())invalid("磁盘空间不足，原文件未改动");
    }
    if(!dest.commit())invalid("无法保存合成结果");
}
bool needsLayerGeometry(const QString& manifest){
    if(!manifest.contains("mask"))return false;
    std::function<bool(Array)> follows=[&](Array layers){
        for(auto v:layers){
            auto l=v.toObject();if(!l["visible"].toBool(true))continue;
            auto mask=l["mask"].toObject();
            if(mask["enabled"].toBool(true)&&(mask["space"]=="disk"||
                (!mask.contains("center")&&QStringList{"disk","prominence","limb"}.contains(mask["kind"].toString()))))return true;
            if(follows(l["layers"].toArray()))return true;
        }
        return false;
    };
    return follows(QJsonDocument::fromJson(manifest.toUtf8()).object()["layers"].toArray());
}
QJsonObject diskGuide(const sms::Image& im,int frame,int count,const std::function<sms::Image(int)>& fetch){
    auto disk=detect(im);
    QString method="自动盘缘";
    if(!disk.valid){
        // Stacking may crop each frame differently without changing pixel pitch.
        // Translate a neighbouring fit about the two canvas centres, never stretch it.
        auto find=[&](int dir){
            for(int n=1;n<=3;++n){
                int k=frame+n*dir;if(k<0||k>=count)break;
                checkPreviewCancellation();
                auto adjacent=fetch(k);auto d=detect(adjacent);
                if(!d.valid)continue;
                d.x+=(im.w-adjacent.w)*.5;d.y+=(im.h-adjacent.h)*.5;
                if(d.r*1.8>std::min(im.w,im.h))continue;
                return std::pair{d,n};
            }
            return std::pair{solar::Disk{},0};
        };
        auto [a,left]=find(-1);auto [b,right]=find(1);
        if(left&&right){
            if(fabs(a.r-b.r)>.12*std::max(a.r,b.r)||std::hypot(a.x-b.x,a.y-b.y)>.2*std::min(a.r,b.r))return {};
            double t=double(left)/(left+right);
            disk={std::lerp(a.x,b.x,t),std::lerp(a.y,b.y,t),std::lerp(a.r,b.r,t),true};method="相邻盘面插值";
        }else if(left||right){disk=left?a:b;method="邻帧盘面估算";}
    }
    if(!disk.valid)return {};
    return {{"x",disk.x},{"y",disk.y},{"r",disk.r},{"source",method}};
}