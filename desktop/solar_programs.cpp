#include "solar_programs.h"
#include "catalog_fields.h"
#include <algorithm>

using namespace catalog_fields;
namespace {
Field flag(QString key,QString label,bool enabled=false){
    auto field=choice(key,label,{"0","1"},{"关闭","启用"});
    field.initial=QString(enabled?"1":"0");field.switchFlag=true;
    return field;
}
Field reference(){return n("reference","参考帧（从 1 开始）",1,1,999999);}
Field screenMode(){return choice("screen-mode","筛帧方式",{"auto","manual","both"},{"自动","手动","自动 + 手动"});}
Field screenSelection(){return Field{"screen-selection","手动筛帧清单",QVariantMap{}};}
Field filenameTimezone(){return choice("north-timezone","文件名时区",{"local","utc"},{"本机时区","UTC"});}
Field direction(bool optional){
    QStringList values{"manual","gong"},labels{"手动北向角","GONG UTC 自动定标"};
    if(optional){values.prepend("none");labels.prepend("不旋转");}
    return choice("north-mode","校准方式",values,labels);
}
Field align(QString key,bool stable){
    auto f=choice(key,"几何稳像",{"none","disk","hybrid","texture"},{"无","完整日轮","混合","局部纹理"});
    if(stable)f.initial=QString("disk");
    return f;
}
QVector<Field> flatFields(){
    return {n("temporal-flat","时序局部平场强度（0 关闭）",0,0,1,2),
            n("flat-radius","前后各取帧数",3,1,15),
            n("flat-scale","平滑尺度（日轮半径比）",.16,.03,.50,2),
            n("flat-limit","最大补偿倍数",1.35,1,2,2),
            n("flat-anchor","参考帧权重（持续调谐偏移）",0,0,1,2),
            n("flat-gap","最大间隔（秒，0 自动）",0,0,86400),
            Field{"flat-meter","平场基准区",QString()},Field{"flat-protect","免校正区",QString()}};
}
QVector<Field> colorFields(){
    return {Field{"gradient-stops","渐变映射",QString()},toggle("invert","映射前反相"),n("saturation","饱和度",1,0,3,2)};
}
Field inherit(const char* tool,const char* key,QString alias={}){
    for(auto f:findTool(tool)->fields)if(f.key==key){
        if(!alias.isEmpty())f.key=alias;
        return f;
    }
    Q_UNREACHABLE();
}
}

QVector<Tool> solarPrograms(){
    auto scaling=n("cloud-scale","薄云补偿尺度（相对日轮半径）",.20,.05,.80,2);scaling.advanced=true;
    return {
        {"solar-screen","太阳序列质量筛帧","时间序列","筛",Input::Sequence,Engine::Solar,"screen",{
            screenMode(),n("threshold","最低质量分",60,0,100),reference(),flag("require-disk","只保留完整日轮"),screenSelection()}},
        {"solar-photometry","太阳去云与帧间亮度匹配","亮度与背景","云",Input::Sequence,Engine::Solar,"photometry",QVector<Field>{
            align("mode",false),reference(),n("match","帧间亮度匹配",.85,0,1,2),n("cloud","薄云补偿强度",.30,0,1,2),
            scaling,flag("linear","保持线性亮度范围",true)}+flatFields()},
        {"solar-colorize","太阳渐变映射上色","颜色与通道","彩",Input::Image,Engine::Image,"solar-colorize",colorFields()},
        {"solar-north","太阳北向校准与旋转","图像几何","北",Input::Sequence,Engine::Solar,"north",{
            direction(false),n("north-angle","太阳北向角（°）",0,-180,180,2),Field{"gong-utc","拍摄 UTC",QString()},filenameTimezone(),
            flag("mirror","水平镜像纠正"),reference(),flag("auto-crop","裁除公共黑边")}}
    };
}

QVector<Field> solarScriptFields(){
    QVector<Field> result{
        flag("enable-screen","启用筛帧"),screenMode(),n("screen-threshold","最低质量分",60,0,100),
        flag("screen-require-disk","只保留完整日轮"),screenSelection(),
        flag("enable-align","启用几何稳像",true),align("align-mode",true),reference(),
        flag("enable-photometry","启用线性亮度校正",true),n("match","帧间亮度匹配",.85,0,1,2),n("cloud","薄云补偿强度",0,0,1,2),
        n("cloud-scale","薄云补偿尺度（相对日轮半径）",.20,.05,.80,2),
        flag("enable-curve","启用统一曲线",true),choice("curve-mode","曲线方式",{"points","levels"},{"多点曲线","色阶"}),
        inherit("imppg-points","curve-points"),flag("smooth","平滑曲线"),
        inherit("stretch","black"),inherit("stretch","white"),inherit("stretch","gamma"),
        flag("enable-detail","启用图像细节处理",true),Field{"detail-steps","",QVariantList{}},Field{"layer-recipe","",QVariantMap{}}};
    auto pos=std::find_if(result.cbegin(),result.cend(),[](const Field& f){return f.key=="enable-curve";});
    int insertAt=int(pos-result.cbegin());
    for(auto f:flatFields())result.insert(insertAt++,f);
    result<<flag("enable-colorize","启用渐变映射")<<colorFields();
    result<<flag("enable-geometry","启用输出几何")<<direction(true)
          <<n("north-angle","太阳北向角（°）",0,-180,180,2)<<Field{"gong-utc","拍摄 UTC",QString()}<<filenameTimezone()
          <<flag("north-mirror","水平镜像纠正")<<flag("auto-crop","自动裁除稳像公共黑边")
          <<flag("enable-crop","精确裁切");
    for(const auto* key:{"crop-x","crop-y","crop-width","crop-height"})result<<inherit("crop",key);
    result<<flag("enable-resize","统一缩放")<<inherit("resize","resize-mode")<<inherit("resize","scale","resize-scale")
          <<inherit("resize","width","resize-width")<<inherit("resize","height","resize-height")<<inherit("resize","kernel","resize-kernel")
          <<flag("enable-export","启用导出",true)<<choice("export-format","输出格式",{"mp4","gif","tiff"})
          <<n("export-fps","帧率",15,.01,100,2)<<n("export-width","最大宽度（0 原宽）",0,0,8192)
          <<flag("export-passthrough","直通编码",true);
    return result;
}

int solarScriptPage(QStringView key){
    if(key==u"enable-screen"||key.startsWith(u"screen-"))return 0;
    if(key==u"enable-align"||key==u"align-mode"||key==u"reference")return 1;
    if(key==u"enable-photometry"||key==u"match"||key.startsWith(u"cloud")||key==u"temporal-flat"||key.startsWith(u"flat-"))return 2;
    if(key==u"enable-curve"||key.startsWith(u"curve-")||key==u"smooth"||key==u"black"||key==u"white"||key==u"gamma")return 3;
    if(key==u"enable-colorize"||key==u"gradient-stops"||key==u"invert"||key==u"saturation")return 5;
    if(key==u"enable-export"||key.startsWith(u"export-"))return 7;
    if(key==u"enable-geometry"||key==u"gong-utc"||key==u"auto-crop"||key.startsWith(u"north-")||
       key.startsWith(u"crop-")||key.startsWith(u"resize-")||key==u"enable-crop"||key==u"enable-resize")return 6;
    return 4;
}
