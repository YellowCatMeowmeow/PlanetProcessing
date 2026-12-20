#include "solar_programs.h"
#include "catalog_fields.h"
#include "solar.hpp"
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
Field brightnessJump(QString key){return n(key,"剔除亮度突变（%，0 关闭）",0,0,100);}
Field screenSelection(){return Field{"screen-selection","手动筛帧清单",QVariantMap{}};}
Field filenameTimezone(){return choice("north-timezone","未标注时区的文件名",{"local","utc"},{"本机时区","UTC"});}
Field direction(bool optional){
    QStringList values{"manual","gong"},labels{"手动北向角","GONG UTC 自动定标"};
    if(optional){values.prepend("none");labels.prepend("不旋转");}
    return choice("north-mode","校准方式",values,labels);
}
Field align(QString key,bool stable){
    auto f=choice(key,"配准方式",{"none","disk","hybrid","texture"},{"无","整盘轮廓","整盘 + 邻帧互相关","局部相位相关"});
    if(stable)f.initial=QString("disk");
    return f;
}
QVector<Field> flatFields(){
    return {n("temporal-flat","时序局部平场强度（0 关闭）",0,0,1,2),
            flag("flat-recover","整盘修复（平场后重新测光）"),
            n("flat-radius","前后各取帧数",3,1,15),
            n("flat-scale","平滑尺度（日轮半径比）",.16,.03,.50,2),
            n("flat-limit","最大补偿倍数",1.35,1,2,2),
            n("flat-anchor","参考帧权重（持续调谐偏移）",0,0,1,2),
            n("flat-gap","最大间隔（秒，0 自动）",0,0,86400),
            Field{"flat-meter","平场基准区",QString()},Field{"flat-protect","免校正区",QString()}};
}
QVector<Field> colorFields(){
    const auto gradient=QString::fromStdString(solar::gradientJson(solar::haFourPointGradient()));
    return {Field{"gradient-stops","渐变映射",gradient},
            // Measured on the same full disk used to tune the crimson H-alpha gradient, after detail.
            flag("map-adapt","日面自适应"),Field{"map-reference","配色基准",
                QStringLiteral("[0.27341076731681824,0.29858553409576416,0.32803207635879517]")},
            n("map-black","输入黑场",0,0,255),n("map-gamma","中间调 γ",1,.05,10,2),n("map-white","输入白场",255,0,255),
            n("map-out-black","输出黑场",0,0,255),n("map-out-white","输出白场",255,0,255),
            toggle("invert","映射前反相"),n("saturation","饱和度",1,0,3,2)};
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
            screenMode(),n("threshold","最低质量分",60,0,100),brightnessJump("brightness-jump"),
            reference(),flag("require-disk","只保留完整日轮"),screenSelection()}},
        {"solar-photometry","太阳去云与帧间亮度匹配","亮度与背景","云",Input::Sequence,Engine::Solar,"photometry",QVector<Field>{
            align("mode",false),flag("meridian-flip","自动检测翻中天并精校转角"),n("jitter-radius","互相关平滑半径（帧）",10,1,50),reference(),n("match","帧间亮度匹配",.85,0,1,2),n("cloud","薄云补偿强度",.30,0,1,2),
            scaling,flag("linear","保持线性亮度范围",true)}+flatFields()},
        {"solar-colorize","太阳渐变映射上色","颜色与通道","彩",Input::Image,Engine::Image,"solar-colorize",colorFields()},
        {"solar-north","太阳北向校准与旋转","图像几何","北",Input::Sequence,Engine::Solar,"north",{
            direction(false),n("north-angle","太阳北向角（°）",0,-180,180,2),Field{"gong-utc","拍摄 UTC",QString()},filenameTimezone(),
            flag("mirror","水平镜像纠正"),reference(),flag("auto-crop","裁除公共黑边")}}
    };
}

QVector<Field> animationOutputFields(QString prefix){
    auto formats=multiChoice(prefix+"format","输出格式",{"mp4","gif","png","tiff"},"mp4");
    formats.choiceLabels={"MP4","GIF","PNG 序列","TIFF 序列"};
    return {formats,n(prefix+"fps","帧率（fps）",15,.01,100,2),
        n(prefix+"width","最大宽度（0 原宽）",0,0,8192),
        n(prefix+"gif-width","GIF 固定宽度（px）",0,0,8192),
        n(prefix+"gif-mb","GIF 上限（MB）",0,0,10000,2),
        n(prefix+"gif-fps","GIF 帧率（0 跟随）",0,0,100,2),
        flag(prefix+"gif-auto-fps","超限时允许降帧保时长")};
}

QVector<Field> solarScriptFields(){
    QVector<Field> result{
        flag("enable-screen","启用筛帧"),screenMode(),n("screen-threshold","最低质量分",60,0,100),
        brightnessJump("screen-brightness-jump"),flag("screen-require-disk","只保留完整日轮"),screenSelection(),
        flag("enable-align","启用几何稳像",true),align("align-mode",true),
        flag("meridian-flip","自动检测翻中天并精校转角",true),n("jitter-radius","互相关平滑半径（帧）",10,1,50),reference(),
        flag("enable-photometry","启用线性亮度校正",true),n("match","帧间亮度匹配",.85,0,1,2),n("cloud","薄云补偿强度",0,0,1,2),
        n("cloud-scale","薄云补偿尺度（相对日轮半径）",.20,.05,.80,2),
        flag("enable-curve","启用统一曲线",true),choice("curve-mode","曲线方式",{"points","levels"},{"多点曲线","色阶"}),
        inherit("imppg-points","curve-points"),flag("smooth","平滑曲线"),
        inherit("stretch","black"),inherit("stretch","white"),inherit("stretch","gamma"),
        inherit("stretch","out-black"),inherit("stretch","out-white"),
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
          <<flag("enable-export","启用导出",true);
    result+=animationOutputFields("export-");
    result<<flag("export-passthrough","直通编码",true);
    return result;
}

int solarScriptPage(QStringView key){
    if(key==u"enable-screen"||key.startsWith(u"screen-"))return 0;
    if(key==u"enable-align"||key==u"align-mode"||key==u"reference"||key==u"jitter-radius"||key==u"meridian-flip")return 1;
    if(key==u"enable-photometry"||key==u"match"||key.startsWith(u"cloud")||key==u"temporal-flat"||key.startsWith(u"flat-"))return 2;
    if(key==u"enable-curve"||key.startsWith(u"curve-")||key==u"smooth"||key==u"black"||key==u"white"||key==u"gamma"||key==u"out-black"||key==u"out-white")return 3;
    if(key==u"enable-colorize"||key==u"gradient-stops"||key.startsWith(u"map-")||key==u"invert"||key==u"saturation")return 5;
    if(key==u"enable-export"||key.startsWith(u"export-"))return 7;
    if(key==u"enable-geometry"||key==u"gong-utc"||key==u"auto-crop"||key.startsWith(u"north-")||
       key.startsWith(u"crop-")||key.startsWith(u"resize-")||key==u"enable-crop"||key==u"enable-resize")return 6;
    return 4;
}
