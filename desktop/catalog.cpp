#include "catalog.h"
#include "solar_layer_plan.h"
#include "catalog_fields.h"
#include "script_workflow.h"
#include "catalog_consolidation.h"
#include "solar_programs.h"
#include "framewise_operations.h"
#include "channel_names.h"
#include "frame_exclusions.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>

using namespace catalog_fields;
static const QString measurementGroup="行星测量与自转", observingGroup="观测与天体图鉴";
static const QString serOutput="16 位 SER", floatingOutput="浮点 FITS 序列";
static Field postStepsField(){return Field{"post-steps","后处理步骤",QVariantList{}};}

static QString experimentalName(QString name) {
    name.append(experimentalProgramSuffix);
    return name;
}

// This function constructs static UI metadata once. Optimizing its hundreds
// of temporary QString/QVector initializers needlessly dominates MSVC builds.
#ifdef _MSC_VER
#pragma optimize("", off)
#endif
const QVector<Tool>& catalog() {
    static const auto tools = []{
        QVector<Tool> items;
        const QString preparation="素材与标定", stacking="分析与叠加", detail="细节与颜色", time="时间序列";
        const Field target=choice("target","配准目标",{"planet","surface"},{"行星盘面","月面或日面"});
        const Field quality=choice("quality","质量估计",{"gradient","laplacian"},{"梯度","拉普拉斯"});
        const Field percent=n("percent","叠加比例（%）",30,.1,100,1);
        const Field ap=n("ap-size","对齐点尺寸（px）",48,16,256);
        const QVector<Field> apThresholds{
            n("ap-brightness","自动 AP 框最低亮度",.04,0,1,3),
            n("ap-contrast","自动 AP 框最低纹理",.002,0,.5,4),
            n("ap-center-brightness","自动 AP 中心最低亮度",.04,0,1,3)};
        const auto previewRange=choice("preview-range","预览计算范围",{"自动抽样","完整帧范围"});
        auto autoReference=choice("reference-auto","自动参考帧数",{"关闭","启用"});
        autoReference.switchFlag=true;
        const QVector<Field> referenceFields{n("reference","固定参考帧数",16,1,1000000),
            autoReference,n("reference-center","参考取录像中央时段（%）",100,1,100,1),
            n("normalize","输出亮度归一化（0 关闭）",0,0,1,2)};
        auto edgePoints = choice("edge-aps", "边缘对齐点", {"关闭", "启用"});
        edgePoints.initial = QString("启用");
        edgePoints.switchFlag = true;
        auto expandCanvas = choice("expand", "自动扩大输出画布", {"关闭", "启用"});
        expandCanvas.switchFlag = true;
        const Field first=n("first","起始帧（从 0 开始）",0,0,1000000000);
        const Field last=n("last","末帧（−1 为结尾）",-1,-1,1000000000);
        const Field stride=n("step","帧步长",1,1,100000);
        auto transparency=choice("transparency-recovery","透明度变化补偿",{"关闭","启用"});
        transparency.switchFlag=true;
        const auto scale=choice("drizzle","输出倍率",{"1.5","2","2.5","3","4"});
        const auto kernel=choice("drizzle-kernel","水滴核",{"auto-gaussian","auto-square","gaussian","square"},
                                 {"自动高斯","自动方形","手动高斯","手动方形"});
        const auto dropSize=n("pixfrac","方形水滴宽度 pixfrac",.8,.1,1.15,2);
        const auto drizzleSigma=n("drizzle-sigma","高斯 σ（原始像素）",.45,.1,1.5,2);
        auto drizzleQuality=choice("drizzle-quality-weights","按帧质量加权",{"关闭","启用"});
        drizzleQuality.switchFlag=true;
        auto drizzleFlux=choice("drizzle-flux-normalize","逐帧亮度补偿",{"关闭","启用"});
        drizzleFlux.switchFlag=true;
        auto recenter=choice("drizzle-recenter","Bayer 采样中心校正",{"关闭","启用"});
        recenter.switchFlag=true;
        auto cfaRgbAlignment=choice("cfa-rgb-align","RGB 色差校正",{"关闭","启用"});
        cfaRgbAlignment.switchFlag=true;
        const Field dark=file("dark","主暗场（可选）"), flat=file("flat","主平场（可选）"), mask=file("defect-map","坏点图（可选）");
        auto sequence=[&](QString id,QString name,QString group,QString mark,QString cmd,QVector<Field> fields){
            items.push_back({id,name,group,mark,Input::Sequence,Engine::Stack,cmd,fields});
        };
        auto image=[&](QString id,QString name,QString group,QString mark,QVector<Field> fields){
            items.push_back({id,name,group,mark,Input::Image,Engine::Image,id,fields});
        };
        sequence("range","截取 SER",preparation,"[ ]","export-ser",{first,last,n("step","帧步长",1,1,100000)});
        items.push_back({"segment-plan","按时长划分 SER",time,"⏱",Input::Sequence,Engine::Image,"segment-plan",{
            first,last,n("seconds","每段时长（秒）",90,.01,86400,2),n("fps","手工帧率（0 用逐帧 UTC）",0,0,1000000,3),
            choice("clock-reset","时钟回退",{"回退时另起片段","回退时报错"})}});
        auto plan=file("plan","录像分段表",true);plan.fileFilter="录像分段表 (*.ppsegments)";
        items.push_back({"segment-export","导出 SER 片段",time,"片",Input::Sequence,Engine::Image,"segment-export",{
            plan,n("segment-first","首段（从 1 开始）",1,1,1000000000),n("segment-last","末段（0 为最后一段）",0,0,1000000000)}});
        items.push_back({"extract-frame","提取指定帧",preparation,"帧",Input::Sequence,Engine::Image,"extract-frame",{
            n("number","帧号（从 1 开始）",1,1,1000000000)}});
        items.push_back({"center","行星居中裁切",preparation,"⊙",Input::Sequence,Engine::Image,"center",{
            n("width","裁切宽度（0 为原宽）",0,0,64000),n("height","裁切高度（0 为原高）",0,0,64000),n("threshold","重心阈值",.25,.01,.95,2)}});
        sequence("best","导出优质帧",preparation,"★","export-ser",{n("top","保留帧数",20,1,10000000),target});
        auto ranking=file("ranking","质量分析记录",true);ranking.fileFilter="质量排名 (*.pprank *.json)";
        items.push_back({"ranked-export","按已有质量排名导出",stacking,"优",Input::Sequence,Engine::Image,"ranked-export",{
            ranking,n("percent","保留比例（%）",30,.01,100,2),n("top","指定帧数（0 用比例）",0,0,1000000000)}});
        sequence("dark","制作主暗场",preparation,"D","make-dark",{first,last});
        sequence("flat","制作主平场",preparation,"F","make-flat",{first,last,dark});
        image("convert","转换为浮点 FITS",preparation,"F32",{});
        image("hotpixels","检测热像素",preparation,"⋮",{n("sigma","阈值（σ）",8,2,100,1)});
        image("crop","精确裁切",preparation,"裁",{n("crop-x","左上角 X（从 0 开始）",0,0,1000000),n("crop-y","左上角 Y（从 0 开始）",0,0,1000000),
            n("crop-width","宽度（0 到右边缘）",0,0,1000000),n("crop-height","高度（0 到下边缘）",0,0,1000000)});
        image("debayer","Bayer 解码",preparation,"▦",{choice("pattern","阵列排列",{"RGGB","GRBG","GBRG","BGGR"})});
        const QString geometryGroup="图像几何";
        QVector<Field> corners;
        for(int i=1;i<=4;++i){
            const auto suffix=QString::number(i);
            const QString corner=QStringList{"左上","右上","右下","左下"}[i-1];
            corners<<n("x"+suffix,corner+"横移（px）",0,-9999,9999,2)<<n("y"+suffix,corner+"纵移（px）",0,-9999,9999,2);
        }
        image("panel-perspective","四角透视校正",geometryGroup,"▱",corners);
        image("panel-canvas","扩展图像画布",geometryGroup,"框",{
            n("left","左侧扩展（px）",0,0,2500),n("right","右侧扩展（px）",0,0,2500),n("top","上侧扩展（px）",0,0,2500),n("bottom","下侧扩展（px）",0,0,2500),
            choice("fill","新增区域",{"固定强度","复制边缘"}),n("adu","填充强度（16 位 ADU）",0,0,65535)});
        image("panel-swap","交换 RGB 通道",detail,"⇄",{
            choice("order","输出 R、G、B 分别取自",{"RGB","RBG","GRB","GBR","BRG","BGR"})});
        auto xyPair=[&](const QString& firstLabel,const QString& secondLabel){
            return QVector<Field>{n("x1",firstLabel+" X",0,0,1000000),n("y1",firstLabel+" Y",0,0,1000000),
                                  n("x2",secondLabel+" X",1,0,1000000),n("y2",secondLabel+" Y",0,0,1000000)};};
        image("panel-clone","定点克隆图章","图像几何","印",xyPair("取样中心","目标中心")+QVector<Field>{
            n("radius","笔刷半径（px）",8,.5,2048,1),n("feather","边缘羽化（% 半径）",30,0,100),
            n("opacity","不透明度（%）",100,0,100,1)});
        image("intensity-profile","两点间强度剖面","图像分析与测量","剖",xyPair("起点","终点")+QVector<Field>{
            n("samples","含两端的采样数（0 按像素间距）",0,0,4096)});
        image("panel-arithmetic","图像代数运算","图像分析与测量","±",{
            choice("operation","运算（当前图为左操作数）",{"加","减","乘","除","绝对差"}),
            choice("operand","右操作数",{"常数","图像文件"}),n("value","常数（线性强度）",0,-1000,1000,5),file("operand-file","右操作数图像"),
            choice("flat","除法归一化",{"关闭","乘以除数通道均值"}),n("factor","运算后倍率",1,0,100000,4)});
        image("panel-dimensions","按宽高重采样",geometryGroup,"W×H",{n("width","输出宽度（0 沿用原宽）",0,0,32768),
            choice("aspect","纵横比",{"保持宽高比","指定宽高"}),n("height","指定高度（0 沿用原高）",0,0,32768),
            choice("kernel","插值核",{"Mitchell","Lanczos 3","B-Spline","Bell","最近邻（复制像素）"})});
        image("panel-levels","分通道直方图黑白点与伽马",detail,"黑白",{
            choice("channel","处理通道",{"全部","R","G","B"}),n("black","输入黑点",0,0,1,5),
            n("white","输入白点",1,0,1,5),n("gamma","显示伽马（1 为线性）",1,.05,10,3),
            n("out-black","输出黑场",0,0,1,4),n("out-white","输出白场",1,0,1,4)});
        image("panel-resample","重采样滤镜缩放",geometryGroup,"RS",{choice("kernel","插值核",{"Mitchell","Lanczos 3","B-Spline","Bell"}),n("scale","倍率（%）",100,1,400,1)});
        image("panel-spectrum","傅里叶功率谱","图像分析与测量","FFT",{});
        image("panel-notch","傅里叶周期噪声抑制",detail,"±ƒ",{n("fx","水平频率（周期/px）",.125,-.5,.5,5),
            n("fy","垂直频率（向下为正）",0,-.5,.5,5),n("band","陷波宽度 σ（周期/px）",.01,.0001,.25,5),n("strength","抑制比例",1,0,1,3),Field{"notches","已固定的峰",QString()}});
        QVector<Field> weights;
        for(int y=0;y<5;++y)for(int x=0;x<5;++x)weights<<n(QString("k%1%2").arg(y).arg(x),QString("第 %1 行 · 第 %2 列").arg(y+1).arg(x+1),x==2&&y==2?1:0,-999,999,2);
        image("panel-kernel","自定义 5×5 滤波核",detail,"5×5",weights+QVector<Field>{n("divisor","系数除数",1,.001,99999,3),n("offset","输出偏置（0–1 单位）",0,-1,1,3)});
        image("panel-psf","生成环形光瞳衍射 PSF",detail,"PSF",{n("radius","核半径（px）",12,1,64),n("aperture","望远镜口径（mm）",250,10,9999,1),
            n("wave","波长（nm）",550,300,20000,1),n("sampling","像元尺度（角秒/px）",.15,.01,10,3),n("obstruction","中央遮挡直径比",.30,0,.95,3)});
        image("panel-psf-apply","应用自定义 PSF 卷积",detail,"⊛",{file("psf-file","单色 PSF 图像（奇数宽高）",true)});
        const auto sampling=choice("sampling","插值",{"双线性","双三次"});
        image("menu-orient","镜像与直角旋转",geometryGroup,"↱",{choice("orientation","方向",{"水平镜像","垂直镜像","右转 90°","左转 90°","旋转 180°"})});
        image("menu-bin","图像合像素",geometryGroup,"⊞",{n("factor","边长（px，舍弃不足整块的边缘）",2,1,16),choice("mode","合并方式",{"平均","求和"})});
        image("menu-resize","按比例缩放图像",geometryGroup,"↗",{n("scale","双线性缩放（%）",100,1,800,1)});
        image("menu-translate","图像平移",geometryGroup,"⇥",{n("x","向右位移（px）",0,-32000,32000,2),n("y","向下位移（px）",0,-32000,32000,2),sampling});
        image("menu-rotate","绕图心旋转",geometryGroup,"↻",{n("angle","顺时针角度（原画幅）",0,-180,180,2),sampling});
        image("menu-gaussian","高斯平滑",detail,"G",{n("sigma","标准差 σ（px）",1,0,12,2)});
        image("menu-median","中值滤波",detail,"M",{n("radius","邻域半径（px）",1,1,3)});
        image("menu-impulse","脉冲噪声剔除",detail,"I",{n("radius","中值邻域半径（px）",1,1,3),n("threshold","偏离中值的绝对阈值",.05,0,1,4)});
        image("menu-vancittert","Van Cittert 反卷积",detail,"VC",{n("iterations","迭代次数",4,0,40),n("sigma","高斯 PSF σ（px）",1,.1,8,2),n("relax","每步校正比例",.6,.01,1,2)});
        image("menu-invert","反转亮度","亮度与背景","±",{});
        image("menu-gamma","伽马、增益与偏置",detail,"γ",{n("gamma","伽马（指数为 1/γ）",1,.05,10,2),n("gain","增益",1,0,16,3),n("offset","线性偏置",0,-1,1,4)});
        image("menu-rgb-gain","RGB 通道增益",detail,"×",{n("red","红通道增益",1,0,8,3),n("green","绿通道增益",1,0,8,3),n("blue","蓝通道增益",1,0,8,3)});
        image("menu-saturation","色彩饱和度",detail,"彩",{n("saturation","相对线性亮度的色差倍率",1,0,4,2)});
        image("menu-threshold","亮度阈值蒙版","亮度与背景","01",{n("cutoff","线性亮度下限",.25,0,1,4)});
        sequence("calibrate","标定并导出帧",preparation,"±","export-frames",{dark,flat,mask,first,last});
        sequence("analyze","帧质量与择优导出",stacking,"∿","analyze",{target,quality,n("noise","抗噪级别（0 自动）",4,0,8),first,last,stride});
        sequence("stabilize","序列稳像",stacking,"◎","export-frames",{target,first,last});
        sequence("stack","多点择优叠加",stacking,"Σ","stack",{target,percent,ap,first,last,stride,transparency,dark,flat,mask});
        sequence("drizzle","Drizzle 叠加",stacking,"▧","stack",{target,percent,ap,scale,kernel,dropSize,drizzleSigma,
            drizzleQuality,drizzleFlux,cfaRgbAlignment,recenter,first,last,stride,dark,flat,mask});
        sequence("cfa-drizzle","原始 Bayer Drizzle 叠加",stacking,"CFA","stack",{target,percent,ap,scale,kernel,dropSize,drizzleSigma,
            drizzleQuality,drizzleFlux,cfaRgbAlignment,recenter,first,last,stride,dark,flat,mask});
        sequence("sigma-stack","Sigma 异常值剔除叠加",stacking,"σ","stack",{target,percent,ap,n("sigma-clip","剔除阈值（σ，至少叠加 4 帧）",2.5,1.5,10,2),transparency,first,last,stride,dark,flat,mask});
        sequence("multi-stack","多比例择优叠加",stacking,"Σ%","stack",{target,n("percent","第一档（%）",10,.1,100,1),
            n("percent-2","第二档（%，0 跳过）",30,0,100,1),n("percent-3","第三档（%，0 跳过）",50,0,100,1),
            n("percent-4","第四档（%，0 跳过）",0,0,100,1),ap,transparency,first,last,stride,dark,flat,mask});
        sequence("fourier","局部傅里叶叠加",stacking,"ƒ","stack",{target,percent,ap,n("fourier-strength","融合强度",.65,0,1,2)});
        sequence("speckle","Knox–Thompson 散斑重建",stacking,"KT","stack",{target,percent,ap,
            n("speckle-strength","重建混合比例",.45,0,1,2),n("speckle-cutoff","频率截止比例",.7,.01,1,2),
            n("speckle-gain","最大增益",2,1,8,2),first,last,stride});
        sequence("as3","导出叠加会话",stacking,"⇥","save-as3",QVector<Field>{target,percent,ap}+apThresholds+QVector<Field>{edgePoints,expandCanvas});
        auto session=file("as3","叠加会话文件",true);session.fileFilter="叠加会话 (*.as3)";
        sequence("as3-stack","按叠加会话运行",stacking,"Σ","stack",{session});
        auto points=file("aps","手工对齐点（可选）");points.fileFilter="对齐点列表 (*.csv)";
        for(auto& item:items)if(item.engine==Engine::Stack&&item.command=="stack"){
            if(item.id!="as3-stack")item.fields<<apThresholds<<edgePoints<<expandCanvas<<points<<previewRange;
            if(item.id=="stack"||item.id=="drizzle")item.fields<<quality<<n("noise","抗噪级别（0 自动）",4,0,8)<<referenceFields;
            item.fields<<choice("stack-output","结果格式",{"16 位 TIFF","浮点 FITS（含可用 UTC）"});
        }
        image("wavelet","小波锐化",detail,"W",{n("hfSize","高频尺寸（px）",1,.25,64,2),n("hfGain","高频强度（%）",80,0,400),n("lfSize","低频尺寸（px）",12,.25,64,2),n("lfGain","低频强度（%）",0,0,400),n("noise","自适应抑噪（%）",0,0,100),
            n("limb-protection","滑窗盘缘保护（px，0 关闭）",8,0,64)});
        image("wiener","Wiener 反卷积",detail,"Ψ",{n("strength","反卷积强度",1,0,6,2),n("psf","高斯 PSF 尺寸（px）",1,.1,6,2)});
        image("rl","Richardson–Lucy 反卷积",detail,"RL",{n("psf","高斯 PSF σ（px）",2.5,.1,10,2),n("iterations","迭代次数",8,1,60),n("blend","处理结果混合比例",.65,0,1,2)});
        image("unsharp","反锐化掩模（USM）",detail,"U",{n("amount","增强强度",.5,0,5,2)});
        image("rgbalign","RGB 通道对齐",detail,"RGB",{
            choice("registration","对齐方式",{"仅平移","平移与微小倍率校正"})});
        image("rgb-shift","RGB 通道微调",detail,"⇄",{
            n("red-x","红通道 X（向右为正，px）",0,-64,64,2),n("red-y","红通道 Y（向下为正，px）",0,-64,64,2),
            n("red-scale","红通道采样倍率",1,.9,1.1,6),
            n("blue-x","蓝通道 X（向右为正，px）",0,-64,64,2),n("blue-y","蓝通道 Y（向下为正，px）",0,-64,64,2),
            n("blue-scale","蓝通道采样倍率",1,.9,1.1,6),
            choice("resampling","插值方式",{"限幅双三次","双线性"})});
        QVector<Field> colorSamples;
        for(const auto& sample:QVector<QPair<QString,QString>>{{"white","白点"},{"background","背景"}}){
            colorSamples<<n(sample.first+"-x",sample.second+"框 X",0,0,100000)
                        <<n(sample.first+"-y",sample.second+"框 Y",0,0,100000)
                        <<n(sample.first+"-width",sample.second+"框宽（0 跳过）",0,0,100000)
                        <<n(sample.first+"-height",sample.second+"框高（0 跳过）",0,0,100000);
        }
        image("color-calibrate","采样白平衡与背景中和","颜色与通道","WB",colorSamples);
        const auto maximumShift=n("max-shift","允许的最大位移（px）",32,0,1024,2);
        const auto correlation=n("min-correlation","最低交叠相关系数",.25,0,1,2);
        const auto interpolation=choice("resampling","插值方式",{"限幅双三次","双线性"});
        image("register","对齐到参考图像",stacking,"↔",{file("reference","参考图像",true),maximumShift,correlation,interpolation});
        image("difference","双图差异比较","图像分析与测量","Δ",{file("reference","参考图像",true),
            choice("difference-mode","输出方式",{"中灰表示零差","绝对差","带符号残差"}),n("gain","差值倍率",1,.01,100,2)});
        image("rgb-combine","R/G/B 合成（可加 L）",detail,"三色",{channelFile("green","G · 绿色",true),
            channelFile("blue","B · 蓝色",true),channelFile("luma","L · 亮度（可选）"),
            n("red-gain","R 增益",1,0,4,3),n("green-gain","G 增益",1,0,4,3),n("blue-gain","B 增益",1,0,4,3),
            choice("registration","R、B 对齐到 G",{"已对齐","平移到绿色","平移与微小倍率校正"}),maximumShift,correlation,interpolation,
            n("blend","L 混合比例",1,0,1,2),n("luma-gain","L 亮度倍率",1,.01,8,3),
            choice("luma-registration","L 对齐到 RGB",{"已对齐","平移到 RGB"})});
        image("lrgb","RGB + L 亮度合成",detail,"LR",{
            channelFile("luma","L · 单色亮度",true),n("blend","L 混合比例",1,0,1,2),
            n("luma-gain","亮度图倍率",1,.01,8,3),choice("color-model","颜色保留方式",{"保留通道比例","保留通道差"}),
            choice("registration","亮度图配准",{"已对齐","平移到 RGB"}),maximumShift,correlation,interpolation});
        QVector<Field> bands;
        for(int i=0;i<6;++i)bands<<n(QString("layer-%1").arg(i+1),QString("第 %1 层 · %2 px（%）").arg(i+1).arg(1<<i),i==0?50:0,-100,400,1);
        bands<<n("noise","增强时抑噪（%）",0,0,100);
        image("wavelet-layers","六层小波",detail,"W6",bands);
        auto rwv=file("rwv","读取 RWV（可选，覆盖下列手工值）");rwv.fileFilter="小波预设 (*.rwv)";
        QVector<Field> wavelets{rwv,choice("link","分层方式",{"联动","独立"}),choice("scheme","尺度序列",{"线性","二进尺度"}),
            choice("method","滤波器",{"高斯","默认"}),n("initial","起始层",1,1,16),n("step","层间步长",0,0,16)};
        for(int k=1;k<=6;++k){
            const auto id=QString::number(k);
            wavelets<<choice("enabled-"+id,"第 "+id+" 层",{"启用","关闭"})<<n("gain-"+id,"第 "+id+" 层增益",k==1?1:0,-1,10,2)
                    <<n("sharp-"+id,"第 "+id+" 层锐化尺度",.1,0,10,2)
                    <<n("denoise-"+id,"第 "+id+" 层降噪尺度",0,0,10,2);
        }
        image("rwv-wavelets","联动小波与 RWV 预设",detail,"联",wavelets);
        image("local-enhance","选区反卷积与小波",detail,"局",{
            n("crop-x","左上角 X",0,0,1000000),n("crop-y","左上角 Y",0,0,1000000),
            n("crop-width","宽度（0 到右边缘）",0,0,1000000),n("crop-height","高度（0 到下边缘）",0,0,1000000),
            choice("shape","蒙版形状",{"矩形","椭圆","控制点"}),
            n("point-x","控制点 X（px）",0,0,1000000),n("point-y","控制点 Y（px）",0,0,1000000),
            n("point-radius","控制半径（px）",24,1,64000,1),n("luma-tolerance","亮度容差（0 忽略）",.12,0,4,3),
            n("color-tolerance","色差容差（0 忽略）",.12,0,4,3),n("feather","向内羽化（px）",8,0,4096,1),
            n("iterations","RL 迭代次数（0 关闭）",3,0,60),n("psf","高斯 PSF σ（px）",1.2,.1,10,2),
            n("gain","小波增强（%）",40,0,400),n("blend","选区混合比例",1,0,1,2)});
        items.push_back({"planet-screen","出框与过曝筛帧",preparation,"筛",Input::Sequence,Engine::Image,"planet-screen",{
            choice("check-disk","检查盘面",{"启用","关闭"}),n("diameter","目标最小直径（px）",10,1,64000),
            n("margin","边缘保留（px）",1,0,1000),n("threshold","目标亮度阈值（0–1）",.18,0,1,3),
            n("saturation","过曝阈值（0–1）",.99,.01,1,3),n("max-saturated","允许过曝像素数（−1 关闭）",20,-1,1000000000)}});
        items.push_back({"limb-stabilize","整盘与局部稳像",time,"日",Input::Sequence,Engine::Image,"limb-stabilize",{
            choice("align-mode","配准方式",{"disk","hybrid","texture"},{"整盘轮廓","整盘 + 邻帧互相关","局部相位相关"}),
            n("jitter-radius","互相关平滑半径（帧）",10,1,50),
            n("reference-frame","参考帧（从 1 开始）",1,1,1000000000),choice("missing","配准失败",{"遇到无效帧停止","跳过无效帧"})}});
        auto recipe=[&](QString key,QString title,QString filter,bool required=false){auto f=file(key,title,required);f.fileFilter=filter;return f;};
        auto original=[&](QString id,QString name,QString mark,Input in,QVector<Field> fields){
            items.push_back({id,name,detail,mark,in,Engine::Image,id,fields});};
        original("as4-original","会话叠加与锐化副本","Σ",Input::Sequence,{
            recipe("session","叠加会话（可选）","叠加会话 (*.as3)"),
            choice("variants","导回结果",{"原始叠加","含原版锐化副本"})});
        original("registax-original","小波与宏","RWV",Input::Image,{
            recipe("preset","小波预设或宏（可选）","小波预设或宏 (*.rwv *.ini)")});
        auto regSettings=wavelets;regSettings.removeFirst();
        for(auto& field:regSettings)if(field.key.startsWith("gain-"))field.minimum=-.5;
        original("registax-wavelets","独立设置六层小波","W6",Input::Image,regSettings);
        QVector<Field> regFilter{recipe("rsf","RSF（可选，覆盖矩阵）","小波滤波核 (*.rsf)"),n("gain-1","第一层小波增益",5,-.5,10,2)};
        for(int y=0;y<5;++y)for(int x=0;x<5;++x){
            const int value=(x==2&&y==2)?50:(x>=1&&x<=3&&y>=1&&y<=3)?6:0;
            regFilter<<n(QString("k%1%2").arg(y).arg(x),QString("第 %1 行 · 第 %2 列").arg(y+1).arg(x+1),value,-999,999);
        }
        original("registax-filter","自定义小波滤波核","RSF",Input::Image,regFilter);
        const QVector<Field> asInput=QVector<Field>{recipe("session","已有 AP 会话（留空自动建立）","叠加会话 (*.as3)"),
            choice("ap-target","新会话对齐目标",{"行星盘面","月面或日面"}),ap}+apThresholds+QVector<Field>{points};
        original("as4-drizzle","Drizzle 与立方重采样","Drz",Input::Sequence,asInput+QVector<Field>{
            choice("mode","输出模式",{"Drizzle 1.5x","Drizzle 3.0x","Resample 2.0x","None"},
                   {"Drizzle 1.5×","Drizzle 3×","重采样 2×","原尺寸"})});
        original("as4-quality","估质设置与叠加","QE",Input::Sequence,asInput+QVector<Field>{
            choice("auto","抗噪设置",{"手动","自动"}),n("noise","手动抗噪等级",4,2,8),
            choice("local","估质范围",{"局部","全局"})});
        original("as4-reference","参考帧构建","Ref",Input::Sequence,asInput+QVector<Field>{
            choice("ref-mode","参考帧数量",{"自动","手动"}),n("frames","手动使用最佳帧数",20,10,1000),
            n("midpoint","取录像中央时段（%）",100,5,100),choice("double","二次叠加参考帧",{"关闭","启用"})});
        QVector<Field> asOptions=asInput;
        for(int k=1;k<=4;++k)asOptions<<n("pct"+QString::number(k),QString("第 %1 档比例（%，0 跳过）").arg(k),k==1?20:0,0,100)
            <<n("frames"+QString::number(k),QString("第 %1 档帧数（0 跳过）").arg(k),0,0,1000000);
        asOptions<<choice("normalize","叠加归一化",{"启用","关闭"})<<n("level","归一化至峰值（%）",70,1,100)
            <<choice("independent","各 RGB 通道独立归一化",{"关闭","启用"})<<choice("align-rgb","原版 RGB 对齐",{"关闭","启用"})
            <<choice("sharpen","生成原版锐化副本",{"关闭","启用"})<<n("raw","锐化时混入原图（%）",0,0,100);
        original("as4-options","多档叠加与归一化","Σ%",Input::Sequence,asOptions);
        original("as4-field","地平式视场去旋转","AltAz",Input::Sequence,asInput+QVector<Field>{
            choice("angle-mode","旋转角来源",{"从首帧观测方位计算","手动指定首末角","从观测方位计算并反号"},
                   {"观测方位","手动首末角","观测方位（反向）"}),
            n("lat","观测地纬度（°）",0,-90,90,4),n("alt","首帧天体高度（°）",45,0,90,4),n("az","首帧方位角（北起向东，°）",0,0,360,4),
            n("duration","录像时长（秒）",60,.001,3600,3),n("first-angle","手动首帧校正角（°）",0,-3600,3600,4),n("last-angle","手动末帧校正角（°）",0,-3600,3600,4)});
        original("as4-prefilter","配准预滤波","PF",Input::Sequence,asInput+QVector<Field>{
            choice("vertical-on","纵向模糊",{"关闭","启用"}),n("vertical","纵向模糊宽度",15,5,100,2),
            choice("horizontal-on","横向模糊",{"关闭","启用"}),n("horizontal","横向模糊宽度",15,5,100,2),
            n("brightness","原版亮度修正",10,10,50,2),choice("horizontal-only","仅水平梯度估质",{"关闭","启用"})});
        original("as4-sigma","Sigma 多轮剔除叠加","σ",Input::Sequence,asInput+QVector<Field>{
            choice("passes","单色录像剔除（原尺寸，无 Drizzle）",{"一次","两次","关闭"})});
        original("as4-banding","行列背景标定","RC",Input::Sequence,asInput+QVector<Field>{
            choice("rows","按行校正",{"启用","关闭"}),choice("columns","按列校正",{"关闭","启用"}),
            n("percentile","背景采样百分位",6,2,50,2),choice("fixed","固定背景值",{"关闭","启用"}),n("background","原版固定背景（%）",10,0,100,2)});
        original("astro-original","选区反卷积与小波","局",Input::Image,{});
        original("astro-equalize","直方图均衡","HE",Input::Image,{n("strength","均衡强度",10,0,20)});
        original("astro-hsl","色相、饱和度与明度","HSL",Input::Image,{
            n("hue","色相角（°）",0,-180,180),n("sat","饱和度",0,-50,50),n("light","明度",0,-50,50)});
        original("astro-local","局部对比度","LC",Input::Image,{n("strength","强度",4,0,20)});
        original("astro-hdr","HDR 对比度","HDR",Input::Image,{n("reveal","细节显示强度",15,10,40),n("range","范围调整",0,0,40000),n("sat","饱和度",0,-20,140)});
        original("astro-noise","色彩降噪","CN",Input::Image,{n("radius","去噪尺度（px）",1,0,8,1),n("sat","饱和度",0,-20,120),n("gain","增益（%）",100,50,200)});
        original("astro-motion","运动模糊校正","MB",Input::Image,{n("distance","有效拖影长度（px）",2,2,20),n("angle","拖影方向（°）",0,-90,90),n("noise","噪声系数",100,1,500)});
        original("imppg-original"," Lua / XML 处理","Lua",Input::Image,{
            recipe("preset","Lua 脚本或 XML 参数","Lua 脚本与 XML 预设 (*.lua *.xml)",true)});
        original("imppg-limb","太阳边缘稳像","☉",Input::Folder,{
            choice("canvas","输出画幅",{"共同区域","保留全部"}),choice("subpixel","亚像素配准",{"启用","关闭"})});
        original("imppg-phase","相位相关配准","FFT",Input::Folder,{
            choice("canvas","输出画幅",{"共同区域","保留全部"}),choice("subpixel","亚像素配准",{"启用","关闭"})});
        original("imppg-awb","自动白平衡","WB",Input::Image,{});
        original("imppg-exposure","线性强度倍率","×",Input::Image,{n("factor","强度倍率",1.25,0,64,4)});
        original("imppg-channel","提取 RGB 通道","通",Input::Image,{choice("channel","输出通道",{"R","G","B"})});
        QVector<Field> channelPresets;
        for(const QString ch:{"r","g","b"})channelPresets<<recipe(ch,ch.toUpper()+" 通道预设（留空保留像素）","通道预设 (*.xml)");
        original("imppg-channel-settings","分通道 XML 处理","3×",Input::Image,channelPresets);
        original("imppg-align-rgb"," RGB 相位对齐","RGB",Input::Image,{});
        original("imppg-normal","亮度归一化","N",Input::Image,{n("low","目标黑点",0,0,1,4),n("high","目标白点",1,0,1,4)});
        original("imppg-rl","带去振铃的反卷积","RL",Input::Image,{n("sigma","PSF σ（px）",1.3,.2,8,2),n("iterations","迭代次数",5,0,100),choice("deringing","去振铃",{"启用","关闭"})});
        original("imppg-usm","自适应 USM","USM",Input::Image,{n("sigma","高斯 σ（px）",1.5,.2,8,2),n("min","暗区增益",1,0,5,2),n("max","亮区增益",1.5,0,5,2),n("threshold","亮度过渡中心",.25,0,1,3),n("width","过渡宽度",.1,.001,1,3)});
        original("imppg-fixed-usm","定增益 USM","U",Input::Image,{n("sigma","高斯 σ（px）",1.5,.2,8,2),n("amount","全图增益（1 为原图）",1.5,0,5,3)});
        original("imppg-curve","色调曲线","曲",Input::Image,{n("x","控制点输入",.5,.001,.999,3),n("y","控制点输出",.55,0,1,3)});
        auto smoothCurve=choice("smooth","平滑曲线",{"0","1"},{"关闭","启用"});smoothCurve.switchFlag=true;
        original("imppg-points","多控制点曲线","∿",Input::Image,{Field{"curve-points","输入 → 输出","[[0,0],[0.5,0.55],[1,1]]"},smoothCurve});
        original("wj-original","测量与去自转","WJ",Input::Sequence,{
            choice("module","原版操作",{"根据输入自动选择","图像测量","图像去自转","RGB 去自转","视频去自转","执行宏"}),
            recipe("preset","测量 / 配方 / 宏（可选）","测量、配方或宏 (*.ims *.icm *.ics *.drs *.wjm)"),
            choice("body","天体",{"Jupiter","Saturn","Mars","Venus","Mercury","Uranus","Neptune","Moon","Sun"})});
        const auto winjupos=items.back();
        image("wj-measurement-time","从测量记录写入 FITS 时间",measurementGroup,"UT",{
            recipe("measurement","同源 .ims.xml（留空查找图像名.ims.xml）","测量副本 (*.ims.xml *.xml)")});
        const QList<QPair<QString,QString>> modules={{"wj-measure","图像测量"},{"wj-image-derotation","图像去自转"},
            {"wj-rgb-derotation","RGB 去自转"},{"wj-video-derotation","视频去自转"},{"wj-macro","执行宏"}};
        for(const auto& [key,module]:modules){
            auto tool=winjupos;tool.id=key;tool.name=module;tool.originalModule=module;
            tool.fields.removeFirst();items.push_back(tool);
        }
        items.push_back({"pipp-original","盘面检测与过曝剔帧",preparation,"P",Input::Sequence,Engine::Image,"pipp-original",{
            choice("check-disk","检查完整行星",{"启用","关闭"}),n("minsize","最小目标尺寸",25,1,65535),
            n("minpixel","检测阈值（−1 自动，0–255）",-1,-1,255),n("overexposed","最多过曝像素（−1 关闭）",20,-1,1000000000),
            choice("centre","行星居中",{"关闭","启用"}),n("cx","裁切宽度（0 原尺寸）",0,0,64000),n("cy","裁切高度（0 原尺寸）",0,0,64000)}});
        items.push_back({"pipp-orient","序列翻转与旋转",preparation,"↱",Input::Sequence,Engine::Image,"pipp-orient",{
            choice("rotate","旋转",{"0°","90°","180°","270°"}),choice("flip-x","水平翻转",{"关闭","启用"}),choice("flip-y","垂直翻转",{"关闭","启用"})}});
        auto pippTool=[&](QString id,QString title,QString mark,QVector<Field> fields){
            items.push_back({id,title,preparation,mark,Input::Sequence,Engine::Image,id,fields});};
        pippTool("pipp-exposure","序列增益与伽马","γ",{n("gain","输入增益",1,.5,64,2),n("gamma","伽马",1,.1,5,2)});
        pippTool("pipp-resize","序列宽高缩放","尺寸",{n("width","输出宽度",300,10,5000),
            choice("aspect","纵横比",{"保持宽高比","指定宽高"}),n("height","指定高度",300,10,5000)});
        pippTool("pipp-histogram","序列直方图拉伸","HS",{choice("white-on","拉伸白点",{"启用","关闭"}),n("white","目标白点（%）",75,1,100),
            choice("black","拉伸黑点",{"关闭","启用"}),choice("rgb","RGB 通道",{"联合拉伸","独立拉伸"})});
        const QVector<Field> anchorFields{
            n("x","锚点框 X",150,1,5000),n("y","锚点框 Y",150,1,5000),n("width","框宽（px）",128,64,512),n("height","框高（px）",128,64,512),
            choice("stabilise","稳像",{"启用","关闭"}),choice("reject","丢失锚点剔帧",{"启用","关闭"})};
        items.push_back({"pipp-anchor","地表锚点跟踪",preparation,"AFB",Input::Sequence,Engine::Image,"pipp-anchor",anchorFields});
        items.push_back({"pipp-center","行星质心居中",preparation,"◎",Input::Sequence,Engine::Image,"pipp-center",{}});
        items.push_back({"pipp-aoi","跟踪兴趣区裁切",preparation,"AOI",Input::Sequence,Engine::Image,"pipp-aoi",anchorFields+QVector<Field>{
            n("aoi-x","兴趣区 X",10,1,5000),n("aoi-y","兴趣区 Y",10,1,5000),n("aoi-width","兴趣区宽（px）",300,1,5000),n("aoi-height","兴趣区高（px）",300,1,5000),
            choice("aoi-crop","输出裁至兴趣区",{"启用","关闭"}),choice("aoi-reject","剔除兴趣区不完整帧",{"启用","关闭"})}});
        items.push_back({"pipp-bin","序列合像素",preparation,"⊞",Input::Sequence,Engine::Image,"pipp-bin",{
            n("factor","合像素边长",2,2,5),choice("mode","合并方式",{"平均","求和"})}});
        items.push_back({"pipp-mono","通道混合转单色",preparation,"灰",Input::Sequence,Engine::Image,"pipp-mono",{
            multiChoice("channels","参与的颜色通道",{"R","G","B"},"RGB","")}});
        auto samples=file("samples","背景取样列表",true);samples.fileFilter="背景取样 (*.csv)";
        image("background-plane","多点背景梯度校正","亮度与背景","BG",{samples,
            choice("background-mode","背景处理",{"保留中心背景","中和背景颜色","减至零"}),n("strength","校正混合比例",1,0,1,2)});
        image("banding","行列条带校正",preparation,"行列",{choice("direction","条带方向",{"横向条带","纵向条带","先横后纵"}),
            n("percentile","逐行或逐列背景百分位",6,0,100,1),choice("baseline","背景基准",{"保留原背景","固定背景"}),
            n("level","固定背景值（线性）",0,0,1,4)});
        image("chroma","色度降噪",detail,"C",{n("sigma","平滑半径（px）",1,0,3,2)});
        image("stretch","中间调拉伸",detail,"S",{n("black","黑点",0,0,1,4),n("mid","中间调",.35,.001,.999,3),n("white","白点",1,0,1,4)});
        image("autostf","自动亮度拉伸",detail,"A",{n("blend","拉伸混合比例",1,0,1,2),
            n("black-percent","黑点百分位",.25,0,10,2),n("white-percent","白点百分位",99.75,90,100,2)});
        auto channelSelection=multiChoice("channel","提取通道",{"红","绿","蓝","亮度"},"亮度");
        channelSelection.choiceLabels={"R 红","G 绿","B 蓝","L 亮度"};
        image("extract-channel","提取颜色通道（L/R/G/B）",detail,"L",{channelSelection});
        items.push_back({"temporal","序列统计合成",time,"μ",Input::Folder,Engine::Solar,"stack",{
            choice("stack","合成方式",{"mean","median","min","max","sigma","dark-trail","light-trail"}),
            choice("stack-align","几何配准",{"none","disk","current"}),n("stack-step","帧步长",1,1,100000)}});
        items.push_back({"animate","导出延时动画",time,"▷",Input::Sequence,Engine::Solar,"export",animationOutputFields()+QVector<Field>{
            choice("mode","配准方式",{"none","texture","disk","hybrid"},{"无","局部相位相关","整盘轮廓","整盘 + 邻帧互相关"}),
            n("match","帧间亮度匹配",.85,0,1,2),toggle("passthrough","直通编码")}});
        items.append(solarPrograms());
        const QString rotation=measurementGroup;
        QVector<Field> pairFields{file("second","较晚拍摄的图像",true),choice("projection","输入类型",{"经纬等距地图","原始盘面"}),
            choice("target","测量天体",{"木星","土星","火星","其他"}),choice("system","经度系统",{"III","II","I","自定义"}),
            choice("time-mode","时间差来源",{"读取两幅 FITS 的 UTC","手动间隔"}),n("hours","较晚减较早（小时）",1,.00001,87600,5),
            n("band-deg","纬带宽度（°）",5,1,30),n("search","最大经度位移（°）",10,.1,90,2),
            n("corr","最低相关系数",.6,0,1,3),choice("lon-direction","盘面经度增加方向",{"向左","向右"}),n("map-width","原始盘面投影宽度",720,64,4096)};
        for(int i=1;i<=2;++i){
            const QString pre=QString("d%1-").arg(i),label=i==1?"早图":"晚图";
            pairFields<<n(pre+"meridian",label+"中央经线（°）",0,0,360,3)<<n(pre+"cx",label+"圆心 X（−1 自动）",-1,-1,64000,2)
                <<n(pre+"cy",label+"圆心 Y（−1 自动）",-1,-1,64000,2)<<n(pre+"radius",label+"赤道半径（0 自动）",0,0,64000,2)
                <<n(pre+"ratio",label+"视极径比",1,.5,1,4)<<n(pre+"pa",label+"北向角（°）",0,-180,180,2)<<n(pre+"latitude",label+"盘心纬度（°）",0,-90,90,3);
        }
        pairFields<<choice("longitude-positive","地图经度递增方向",{"依据天体与系统","顺自转","逆自转"});
        image("drift-pair","图像对分纬带经度漂移",rotation,"Δλ",pairFields);
        auto report=file("report","漂移记录（留空读取目标图像的旁车文件）");report.fileFilter="漂移记录 (*.drift.json)";
        image("drift-average","多次观测经度漂移平均",rotation,"均",{report,Field{"more-records","其他观测记录","[]"}});
        image("drift-chart","绘制经度漂移纬度图",rotation,"图",{report});
        QVector<Field> polarFields;
        for(int i=0;i<6;++i){
            const QString num=QString::number(i+1);
            if(i)polarFields<<file("plane"+num,"第 "+num+" 幅已配准单色图",true);
            polarFields<<n("angle"+num,i?"第 "+num+" 幅检偏角（°）":"拖入图像的检偏角（°）",30*i,-360,360,2);
        }
        polarFields<<choice("map","输出量",{"线偏振度（比例）","偏振角（半周归一化）","总强度 I","拟合残差 RMS"},
                            {"线偏振度","偏振角","总强度 I","残差 RMS"})
                   <<n("floor","平均强度阈值（低于阈值填零）",.001,0,1,5);
        image("panel-polarization","六角度线偏振测量","图像分析与测量","偏",polarFields);
        image("latitude-convert","行星地理纬度与地心纬度换算",rotation,"φ",{
            n("input-lat","输入纬度（°）",0,-90,90,5),n("polar-ratio","真实极半径 / 赤道半径",1,.1,1,6),
            choice("from","输入类型",{"行星地理纬度","行星地心纬度"})});
        image("surface-distance","经纬度两点球面距离",rotation,"⌒",{
            n("lat1","起点地心纬度（°）",0,-90,90,5),n("lon1","起点经度（°）",0,0,360,5),
            n("lat2","终点地心纬度（°）",0,-90,90,5),n("lon2","终点经度（°）",0,0,360,5),
            n("km-radius","参考球半径（km，0 仅算角距）",0,0,1000000,2)});
        image("longitude-rate","经度漂移、风速与恒星周期换算",rotation,"°/日",{
            Field{"target","测量天体","木星"},Field{"system","经度系统","III"},
            choice("unit","输入量",{"经度漂移（°/日）","相对风速（m/s，顺自转为正）","特征恒星周期（小时）"},
                   {"漂移（°/日）","风速（m/s）","恒星周期（h）"}),
            n("value","输入数值",0,-1000000,1000000,6),choice("direction","经度递增方向",{"逆自转（木星西经）","顺自转","待确认"}),
            n("reference-hours","经度系统恒星周期（小时）",9.925,0,100000,6),n("latitude","行星地理纬度（°）",0,-90,90,5),
            n("equator-km","赤道半径（km）",71492,0,1000000,3),n("polar-ratio","极半径 / 赤道半径",.93512,0,1,6)});
        image("drift-track","特征经度随时间变化图",rotation,"λt",{
            choice("target","测量天体",{"木星","土星","火星","其他"}),choice("system","经度系统",{"III","II","I","自定义"}),
            Field{"track-points","同一特征的测量点","[]"},
            choice("wrap","经度跨零处理",{"相邻点按最短方向展开","使用输入的连续经度"})});
        const QVector<Field> geometry{
            n("cx","圆心 X（−1 自动）",-1,-1,64000,1),n("cy","圆心 Y（−1 自动）",-1,-1,64000,1),
            n("radius","赤道半径 px（0 自动）",0,0,64000,1),n("ratio","视极径 / 赤道径",1,.5,1,3),
            n("pa","北极方向（从上顺时针 °）",0,-180,180,1),n("latitude","盘心纬度（°）",0,-90,90,2)};
        const QVector<Field> spin{choice("body","自转模型",{"木星 III","火星","土星近似","天王星","海王星"}),
            choice("direction","正时间的赤道运动",{"向右","向左"})};
        auto planet=[&](QString id,QString title,QString mark,QVector<Field> fields,bool seq=false){
            items.push_back({id,title,rotation,mark,seq?Input::Sequence:Input::Image,Engine::Image,id,fields+geometry});
        };
        planet("diskgrid","盘面轮廓与经纬网测量","◎",{n("grid","经纬网间隔（°）",30,5,90)});
        planet("saturn-rings","土星环投影轮廓","♄",{n("inner","内缘半径 / 赤道半径",1.24,1.001,5,3),
            n("outer","外缘半径 / 赤道半径",2.27,1.001,5,3)});
        items.back().fields.last().label="环面张角 B（北面朝向观测者为正，°）";
        image("satellite-offset","卫星相对位置测量",rotation,"↗",{
            n("x1","参考点 X（px，−1 待选）",-1,-1,100000,2),n("y1","参考点 Y（px，−1 待选）",-1,-1,100000,2),
            n("x2","卫星 X（px，−1 待选）",-1,-1,100000,2),n("y2","卫星 Y（px，−1 待选）",-1,-1,100000,2),
            n("scale","实测像元尺度（角秒/px，0 待填）",0,0,60,4),n("north","天球北从画面上方顺时针（°）",0,-180,180,3),
            choice("east","天球东相对天球北",{"逆时针 90°","顺时针 90°"})});
        planet("derotate","单幅图像自转校正","↻",spin+QVector<Field>{n("minutes","参考时刻减拍摄时刻（分）",0,-240,240,3)});
        planet("derotate-rgb","RGB 分时自转合成","RGB",spin+QVector<Field>{
            choice("rgb-time","时间来源",{"手动时间差","读取三幅 FITS 的 UTC"}),
            n("r-offset","绿减红拍摄时刻（分）",0,-240,240,3),n("b-offset","绿减蓝拍摄时刻（分）",0,-240,240,3),
            file("green","独立绿通道（可选）"),file("blue","独立蓝通道（可选）")});
        planet("derotate-stack","序列自转校正叠加","Σ",spin+QVector<Field>{
            first,last,n("step","帧步长",1,1,100000),n("interval","原始相邻帧间隔秒（0 读素材）",0,0,86400,6)},true);
        items.push_back({"derotate-windows","行星滑窗自转叠加",rotation,"Σ",Input::Sequence,Engine::Image,"derotate-windows",{
            choice("target","目标天体",{"auto","Jupiter","Mars","Saturn","Uranus","Neptune"},
                {"自动识别","木星","火星","土星","天王星","海王星"}),
            choice("calibration-mode","盘面定标方式",{"individual","equatorial"},{"逐张拟合","赤道仪（共用方向与尺度）"}),
            choice("window-size","每组图像数",{"5","3","7","9","11","13","15"}),
            n("max-span","窗口最大跨度（分钟）",12,1,60,1),
            n("celestial-north","相机天北角（顺时针 °）",0,-180,180,2),
            choice("mirrored","画面镜像",{"0","1"},{"关闭","启用"}),
            choice("output-orientation","输出方向",{"original","north"},{"保留相机方向","北朝上"})}});
        const QVector<Field> combineCalibration{
            choice("target","目标天体",{"auto","Jupiter","Mars","Saturn","Uranus","Neptune"},{"自动识别","木星","火星","土星","天王星","海王星"}),
            n("celestial-north","相机天北角（顺时针 °）",0,-180,180,2),
            choice("mirrored","画面镜像",{"0","1"},{"关闭","启用"}),
            choice("use-measurements","读取同名 .ims.xml",{"1","0"},{"启用","关闭"})};
        items.push_back({"derotation-calibrate","多图盘面定标",rotation,"◎",Input::Sequence,Engine::Image,
            "derotation-calibrate",combineCalibration});
        auto combineFields=combineCalibration;
        auto calibration=file("calibrations","已有多图定标（可选）");calibration.fileFilter="定标记录 (*.json)";
        combineFields<<calibration<<Field{"reference-utc","参考 UTC（留空取加权中点）",QString()}
            <<Field{"weights","逐图权重（输入顺序，逗号分隔）",QString()}
            <<n("limb-darkening","临边昏暗 LD（1 关闭）",.9,.01,1,3)
            <<choice("contribution","导出几何贡献图",{"0","1"},{"关闭","启用"})
            <<n("satellite-radius","卫星保护半径（原参考图 px，0 关闭）",0,0,10000,1)
            <<n("satellite-x","卫星中心 X",0,0,99999,2)<<n("satellite-y","卫星中心 Y",0,0,99999,2)
            <<choice("output-orientation","输出方向",{"original","north"},{"保留相机方向","北朝上"});
        items.push_back({"derotate-combine","多图去自转合成单张主图",rotation,"Σ",Input::Sequence,Engine::Image,
            "derotate-combine",combineFields});
        planet("diskmap","行星圆柱投影图","图",{n("meridian","中央经线（°）",0,0,360,2),
            choice("cm-system","中央经线系统",{"未指定","CM","CM I","CM II","CM III"}),
            choice("lon-direction","盘面经度增加方向",{"向左","向右"}),n("map-width","地图宽度（px）",720,64,4096)});
        auto eph=file("ephemeris","星历时间表",true);eph.fileFilter="星历时间表 (*.csv)";
        planet("disk-atlas","多时刻行星地图拼接","地图",{eph,choice("cm-system","中央经线系统",{"CM III","CM II","CM I","CM"}),
            choice("lon-direction","盘面经度增加方向",{"向左","向右"}),n("map-width","地图宽度（px）",720,64,4096),
            n("min-depth","盘缘剔除阈值（μ）",.1,0,.95,2),n("limb-power","盘缘权重指数",1,0,6,2),
            n("max-gap","星历最大插值间隔（分）",30,.01,240,2),first,last,stride},true);
        for(auto& t:items)if(QStringList{"diskgrid","derotate","derotate-rgb","derotate-stack"}.contains(t.id))
            t.fields<<recipe("preset","测量轮廓（可选）","测量轮廓 (*.ims.xml *.xml *.ims)");
        for(auto& t:items){
            if(t.id.startsWith("as4-")){
                t.name.remove("原版");t.group=stacking;t.engine=Engine::Stack;t.command="stack";
                t.fields<<previewRange;
                
                for(auto& f:t.fields){f.label.remove("原版");if(f.key=="session")f.label="AP 会话（留空自动建立）";}
            }
            if(t.id.startsWith("pipp-")){
                t.name.remove("原版");
            }
            if(t.id=="wj-original"||!t.originalModule.isEmpty()){
                const QMap<QString,QString> native{{"wj-original","diskgrid"},{"wj-measure","diskgrid"},{"wj-image-derotation","derotate"},{"wj-rgb-derotation","derotate-rgb"},{"wj-video-derotation","derotate-stack"}};
                const QString id=t.id;t.originalModule.clear();
                if(id=="wj-macro"){
                    t.engine=Engine::Image;t.command="wj-macro";t.input=Input::Image;t.group="脚本";t.name="执行图像处理流程";
                    t.fields={recipe("preset","处理流程文件","工作台单图流程 (*.json)",true),postStepsField()};
                }else{
                    const auto source=*std::find_if(items.cbegin(),items.cend(),[&](const Tool& o){return o.id==native[id];});
                    t=source;t.id=id;
                }
            }
            const bool astro=t.id.startsWith("astro-");
            const bool imppg=t.id.startsWith("imppg-");
            if(astro||imppg||t.id.startsWith("registax-")){
                t.engine=Engine::Image;t.group=detail;t.name.remove("原版");
                if(t.id=="imppg-original"){t.group="脚本";t.fields<<postStepsField();}
                if(t.input==Input::Folder)t.group=stacking;
                if(t.id=="registax-wavelets")t.command="rwv-wavelets";
                if(t.id=="astro-original"){
                    const auto& native=*std::find_if(items.cbegin(),items.cend(),[](const Tool& other){return other.id=="local-enhance";});
                    t.command=native.command;t.fields=native.fields;
                }
            }
        }
        for(auto& t:items){
            if(const auto* family=modesFor(t.id))t.group=family->group;
            else if(t.id=="astro-original")t.group="锐化与降噪";
            else if(t.id=="imppg-channel")t.group="颜色与通道";
            t.name=t.name.trimmed();
            if(t.id=="fourier"||t.id=="speckle"){
                t.experimental=true;
                t.name=experimentalName(t.name);
            }
            if(t.input==Input::Image&&supportsFramewiseProcessing(t.command)){
                auto format=choice("sequence-output","序列输出格式",{serOutput,floatingOutput});
                if(QStringList{"panel-arithmetic","panel-kernel","difference","menu-bin","menu-gamma","imppg-exposure","solar-colorize"}.contains(t.id))
                    format.initial=floatingOutput;
                t.fields<<format;
            }
            if(t.engine==Engine::Stack&&t.command=="stack"&&t.id!="as3-stack"){
                static const QStringList advancedStack{
                    "first","last","step","transparency-recovery","dark","flat","defect-map",
                    "ap-brightness","ap-contrast","ap-center-brightness","edge-aps","expand","aps",
                    "preview-range","quality","noise","reference","reference-auto","reference-center","normalize",
                    "drizzle-quality-weights","drizzle-flux-normalize","cfa-rgb-align","drizzle-recenter"};
                for(auto& f:t.fields)if(advancedStack.contains(f.key))f.advanced=true;
            }
            if(t.id=="wavelet-layers"||t.id=="menu-median"){
                QVector<Field> scope{n("scope-x","正式作用区域 X",0,0,1000000),n("scope-y","正式作用区域 Y",0,0,1000000),
                    n("scope-width","区域宽度（0 全图）",0,0,1000000),n("scope-height","区域高度（0 全图）",0,0,1000000),
                    n("scope-feather","区域羽化（px）",8,0,4096,1)};
                for(auto f:scope){f.advanced=true;t.fields<<f;}
            }
            if(t.id=="drift-pair"){
                static const QStringList advancedDrift{"band-deg","search","corr","lon-direction","map-width"};
                for(auto& f:t.fields)if(advancedDrift.contains(f.key)||f.key.startsWith("d1-")||f.key.startsWith("d2-"))f.advanced=true;
            }
            if(t.id=="disk-atlas"){
                static const QStringList advancedAtlas{"min-depth","limb-power","max-gap","first","last","step","cx","cy","radius","ratio","pa","latitude"};
                for(auto& f:t.fields)if(advancedAtlas.contains(f.key))f.advanced=true;
            }
            if(QStringList{"wavelet","wavelet-layers","rwv-wavelets","registax-wavelets","rl","wiener","unsharp",
                "imppg-rl","imppg-fixed-usm","imppg-usm"}.contains(t.id)){
                auto enabled=choice("edge-rind","抑制盘缘振铃",{"0","1"},{"关闭","启用"});
                enabled.switchFlag=true;
                t.fields<<enabled;
                QVector<Field> outline{n("edge-inset","盘缘内缩（px）",1,0,256,1),
                    n("edge-feather","盘缘羽化（px）",8,.1,256,1),
                    n("edge-cx","保护圆心 X（−1 自动）",-1,-1,64000,2),
                    n("edge-cy","保护圆心 Y（−1 自动）",-1,-1,64000,2),
                    n("edge-radius","保护赤道半径（0 自动）",0,0,64000,2),
                    n("edge-ratio","保护极径 / 赤道径",1,.5,1,4),
                    n("edge-pa","保护北向角（顺时针 °）",0,-180,180,2)};
                for(auto& f:outline)f.advanced=true;
                t.fields<<outline;
            }
        }
        installConsolidatedTools(items);
        return items;
    }();
    return tools;
}
#ifdef _MSC_VER
#pragma optimize("", on)
#endif
const QVector<Tool>& containerTools(){
    static const QVector<Tool> tools{
        {"image-container","图像容器","容器","图",Input::Image,Engine::Image,{},{}},
        {"process-container","程序容器","容器","序",Input::Image,Engine::Image,{},{}}};
    return tools;
}
const QVector<Tool>& scriptTools(){
    static const QVector<Tool> scripts=[]{
        // Share limits, defaults and file filters with the individual processes.
        QVector<Field> fields=findTool("analyze")->fields;
        fields.prepend(choice("color","像素排列",{"auto","mono","rggb","grbg","gbrg","bggr"},
                              {"自动","单通道","Bayer RGGB","Bayer GRBG","Bayer GBRG","Bayer BGGR"}));
        fields<<choice("selection","择优方式",{"全局排名选帧","对齐点局部择优"});
        auto ranking=findTool("ranked-export")->fields.front();ranking.required=false;ranking.label="已有质量记录（全局择优，可选）";fields<<ranking;
        fields<<findTool("ranked-export")->fields.back();
        const auto* stack=findTool("stack");
        for(const auto& field:stack->fields)
            if(!field.key.startsWith("drizzle")&&field.key!="pixfrac"&&field.key!="preview-range"&&
               std::none_of(fields.begin(),fields.end(),[&](const Field& prior){return prior.key==field.key;}))fields<<field;
        const auto* drizzle=findTool("drizzle");
        for(const auto& field:drizzle->fields){
            if(field.key=="drizzle"){
                auto scale=field;scale.key="scale";scale.choices.prepend("1");scale.initial=QString("1");
                for(const auto& value:scale.choices)scale.choiceLabels<<value+"×";
                scale.choiceLabels[0]="1×（原尺寸）";fields<<scale;
            }else if(field.key.startsWith("drizzle-")||field.key=="pixfrac"||field.key=="cfa-rgb-align")fields<<field;
        }
        fields<<choice("preview-range","预览计算范围",{"自动抽样","完整帧范围"});
        for(auto& f:fields){
            f.advanced=false;
            if(f.key=="percent")f.label="保留比例（%）";
            if(f.key=="rgb-align")f.label="成品 RGB 平移对齐";
        }
        auto fusion=findTool("derotate-combine")->fields;
        fusion<<file("green","可选 G 通道主图")<<file("blue","可选 B 通道主图")<<file("luma","可选 L 通道主图");
        fields<<postStepsField();fusion<<postStepsField();
        auto preprocess=planetaryPreprocessFields();preprocess<<postStepsField();
        return QVector<Tool>{{"script-as4","序列分析与叠加","脚本","Σ",Input::Sequence,Engine::Script,"script-as4",fields},
            {"script-derotation","多图定标与去自转合成","脚本","↻",Input::Sequence,Engine::Script,"script-derotation",fusion},
            {"script-preprocess","行星序列预处理","脚本","⇥",Input::Sequence,Engine::Script,"script-preprocess",preprocess},
            {"script-solar-timelapse","太阳序列后期与延时","脚本","☀",Input::Sequence,Engine::Script,"script-solar-timelapse",solarScriptFields()}};
    }();
    return scripts;
}
const Tool* findTool(const QString& id) {
    if(id=="layer-recipe")return &recipeTool();
    if(id==ephemerisTool().id)return &ephemerisTool();
    for(const auto& tool:observingTools())if(id==tool.id)return &tool;
    if(id==ephemerisTableTool().id)return &ephemerisTableTool();
    for(const auto& t:catalog())if(t.id==id)return &t;
    for(const auto& t:containerTools())if(t.id==id)return &t;
    for(const auto& t:scriptTools())if(t.id==id)return &t;
    return nullptr;
}
const ToolModes* modesFor(const QString& id){
    static const QVector<ToolModes> families{
        {"SER 分段与截取","时间序列",{"segment-plan","segment-export","range"}},
        {"校准素材与坏点","素材与标定",{"dark","flat","hotpixels","calibrate"}},
        {"序列配准与稳像","分析与叠加",{"stabilize","limb-stabilize","imppg-limb","imppg-phase","pipp-center","pipp-anchor"}},
        {"序列叠加","分析与叠加",{"stack","drizzle","cfa-drizzle","sigma-stack","multi-stack","fourier","speckle"}},
        {"叠加会话","分析与叠加",{"as3-stack","as4-original","as3"}},
        {"裁切与画布","图像几何",{"crop","panel-canvas","center","pipp-aoi"}},
        {"图像缩放与合像素","图像几何",{"resize","menu-bin"}},
        {"旧版缩放参数","图像几何",{"panel-dimensions","panel-resample","menu-resize","pipp-resize","pipp-bin"}},
        {"图像旋转与变换","图像几何",{"menu-orient","menu-rotate","menu-translate","panel-perspective","pipp-orient"}},
        {"降噪与滤波","锐化与降噪",{"menu-median","menu-gaussian","menu-impulse","chroma","astro-noise","panel-notch","panel-kernel"}},
        {"小波锐化","锐化与降噪",{"wavelet","wavelet-layers","registax-original","registax-filter","local-enhance"}},
        {"反卷积与反锐化掩模","锐化与降噪",{"rl","wiener","menu-vancittert","astro-motion","unsharp"}},
        {"衍射与点扩散函数","锐化与降噪",{"panel-psf","panel-psf-apply"}},
        {"色调与拉伸","亮度与背景",{"stretch","menu-invert","imppg-exposure","imppg-points",
            "astro-equalize","astro-local","astro-hdr"}},
        {"序列亮度调整","亮度与背景",{"pipp-exposure","pipp-histogram"}},
        {"色彩与白平衡","颜色与通道",{"astro-hsl","menu-saturation","imppg-awb","menu-rgb-gain","color-calibrate"}},
        {"颜色通道操作","颜色与通道",{"extract-channel","rgb-combine","lrgb","panel-swap","imppg-channel-settings","pipp-mono"}},
        {"RGB 通道配准","颜色与通道",{"rgbalign","imppg-align-rgb","rgb-shift"}},
        {"行星自转校正",measurementGroup,{"derotate","derotate-rgb","derotate-stack","derotate-windows","derotation-calibrate","derotate-combine"}},
        {"行星地图与环投影",measurementGroup,{"diskmap","disk-atlas","saturn-rings"}},
        {"经度漂移测量",measurementGroup,{"drift-pair","drift-average","drift-chart","drift-track","longitude-rate"}},
        {"行星坐标换算",measurementGroup,{"latitude-convert","surface-distance"}},
        {"星历与观测高度",observingGroup,{"wj-ephemeris","wj-table"}}
    };
    for(const auto& family:families)if(family.ids.contains(id))return &family;
    return nullptr;
}
const Tool* restoreTool(const QString& id,QVariantMap& params,const QString& input){
    QString actual=id;
    params.remove("exe");
    if(id=="imppg-channel"){
        static const QMap<QString,QString> previous{{"R","红"},{"G","绿"},{"B","蓝"}};
        actual="extract-channel";
        params["channel"]=previous.value(params.value("channel","R").toString(),"红");
    }
    if(id=="wj-original"){
        const auto module=params.take("module").toString();
        const QMap<QString,QString> modules{{"图像测量","wj-measure"},{"图像去自转","wj-image-derotation"},{"RGB 去自转","wj-rgb-derotation"},
            {"视频去自转","wj-video-derotation"},{"执行宏","wj-macro"}};
        const QString suffix=QFileInfo(params.value("preset").toString()).suffix().toLower();
        const QMap<QString,QString> files{{"ics","wj-rgb-derotation"},{"icm","wj-image-derotation"},{"drs","wj-video-derotation"},{"wjm","wj-macro"}};
        actual=modules.value(module,files.value(suffix,input.endsWith(".ser",Qt::CaseInsensitive)?"wj-video-derotation":"wj-measure"));
    }
    if(actual=="diskgrid"||actual=="wj-measure"){
        actual="disk-calibration";params["geometry-mode"]="manual";
        if(!params.contains("grid"))params["grid"]=30;
    }else if(actual=="disk-calibration"&&!params.contains("grid")){
        params["grid"]=0;
        if(!params.contains("target"))params["target"]="Jupiter";
    }
    if(actual.startsWith("wj-")&&params.contains("body")){
        const QMap<QString,QString> names{{"Jupiter","木星 III"},{"Saturn","土星近似"},{"Mars","火星"},{"Uranus","天王星"},{"Neptune","海王星"}};
        const auto body=params["body"].toString();if(names.contains(body)&&actual!="wj-ephemeris"&&actual!="wj-table")params["body"]=names[body];
    }
    return findTool(actual);
}
QVariant fieldValue(const Field& field,const QVariantMap& params){
    // Pre-selector RL presets stored only the optional kernel path.
    if(field.key=="psf-source"&&!params.contains(field.key)&&!params.value("psf-file").toString().isEmpty())return "file";
    return params.value(field.key,field.initial);
}
bool hasImageCanvas(const Tool& tool){
    static const QSet<QString> reports{"latitude-convert","surface-distance","longitude-rate","wj-measurement-time",
        "satellite-offset","intensity-profile","drift-pair","drift-average"};
    return tool.engine==Engine::Image&&!tool.command.isEmpty()&&!reports.contains(tool.id)&&
        (tool.input==Input::Image||acceptsStillAndSequence(tool));
}
bool isImageEditorTool(const Tool& tool){
    static const QSet<QString> separate{"disk-calibration","hotpixels","drift-chart","drift-track","difference","panel-spectrum",
        "panel-polarization","register","rgb-combine","lrgb","derotate-rgb"};
    return hasImageCanvas(tool)&&!separate.contains(tool.id);
}
bool hasMultipleChannelOutputs(const Tool& tool,const QVariantMap& params){
    return tool.id=="extract-channel"&&params.value("channel").toString().contains(',');
}
const Tool& ephemerisTool(){
    static const Tool t{"wj-ephemeris","星历与观测高度",observingGroup,"CM",Input::Image,Engine::Image,{},{}};
    return t;
}
const Tool& ephemerisTableTool(){
    static const Tool t{"wj-table","星历时间表",ephemerisTool().group,"表",Input::Image,Engine::Image,{},{}};
    return t;
}
const QVector<Tool>& observingTools(){
    static const QVector<Tool> tools=[]{
        QVector<Tool> items{
        {"observation-planner","观测计划与天象",observingGroup,"历",Input::Image,Engine::Image,{},{}},
        {"surface-atlas","日月行星与卫星表面图鉴",observingGroup,"图",Input::Image,Engine::Image,{},{}},
        {"satellite-view","行星卫星星历",observingGroup,"卫",Input::Image,Engine::Image,{},{}},
        {"disk-calibration","盘面测量与经纬网",measurementGroup,"⊕",Input::Image,Engine::Image,"disk-calibration",{
            choice("geometry-mode","盘面几何",{"auto","manual"},{"自动定标","手动定向"}),
            n("grid","经纬网间隔（°，0 关闭）",30,0,90),
            {"view","附加叠印",QString("轮廓与定标"),0,0,0,{"轮廓与定标","叠印表面特征","叠印卫星与影点"},false,{},false,false,{"仅盘面","表面特征","卫星与影点"}},
            {"target","天体",QString("auto"),0,0,0,{"auto","Sun","Moon","Mercury","Venus","Mars","Jupiter","Saturn","Uranus","Neptune"},
                false,{},false,false,{"自动识别","太阳","月球","水星","金星","火星","木星","土星","天王星","海王星"}},
            {"utc","观测 UTC（留空读素材）",QString()},
            {"longitude","观测站东经",0.,-180,180,3},
            {"latitude-site","观测站北纬",0.,-90,90,3},
            {"celestial-north","相机天北角（顺时针）",0.,-180,180,2},
            {"mirrored","画面镜像",QString("0"),0,0,0,{"0","1"},false,{},false,false,{"关闭","启用"}},
            {"fit-ring-axis","土星环辅助确定轴线",QString("1"),0,0,0,{"0","1"},false,{},false,false,{"关闭","启用"}},
            {"fit-jupiter-axis","从木星云带拟合轴线",QString("1"),0,0,0,{"0","1"},false,{},false,false,{"关闭","启用"}},
            {"cx","圆心 X（−1 自动）",-1.,-1,64000,2},
            {"cy","圆心 Y（−1 自动）",-1.,-1,64000,2},
            {"radius","赤道半径 px（0 自动）",0.,0,64000,2},
            n("ratio","视极径 / 赤道径",1,.5,1,4),n("pa","盘面北向角（从上顺时针 °）",0,-180,180,2),
            n("latitude","盘心纬度（°）",0,-90,90,2),
            Field{"preset","已有测量轮廓（可选）",QString(),0,0,0,{},true,"测量轮廓 (*.ims.xml *.xml *.ims)"},
            {"feature","筛选特征名称",QString()},
            {"labels","最多叠印标签",12,1,100},
            {"solar-regions","NOAA 太阳活动区公报",QString(),0,0,0,{},true,"文本公报 (*.txt *.srs)"},
            choice("sequence-output","序列输出格式",{serOutput,floatingOutput})}},
        {"solar-transit-search","太阳录像凌日搜索","时间序列","凌",Input::Sequence,Engine::Image,"solar-transit-search",{
            {"first","起始帧（从 0 开始）",0,0,1000000000},
            {"last","末帧（−1 为结尾）",-1,-1,1000000000},
            {"darkening","暗化阈值（%）",10.,1,80,1},
            {"noise-sigma","噪声阈值（σ）",5.,1,15,1},
            {"track-frames","最少检测帧数",3,3,60},
            {"filter","候选筛选",QString("validated"),0,0,0,{"validated","sensitive"},false,{},false,false,{"稳健","灵敏"}},
            {"motion","最短轨迹（分析像素）",8.,1,100,1},
            {"link","最大逐帧位移（分析像素）",55.,4,200,1},
            {"gap","允许间断帧数",2,0,8},
            {"min-area","最小目标面积（分析像素）",8,2,2000},
            {"max-area","最大目标面积（%）",8.,.1,35,1},
            {"resolution","分析图最大边长",768,160,1280},
            {"background-frames","背景采样帧数",25,5,51},
            {"padding","导出前后各保留帧数",5,0,500},
            {"registration","搜索前配准",QString("1"),0,0,0,{"0","1"},false,{},false,false,{"关闭","启用"}},
            {"preview-range","预览范围",QString("连续 240 帧"),0,0,0,{"连续 240 帧","完整帧范围"}}}}
        };
        static const QStringList advancedTransit{"noise-sigma","link","gap","min-area","max-area","resolution","background-frames","padding","registration","preview-range"};
        for(auto& f:items.back().fields)if(advancedTransit.contains(f.key))f.advanced=true;
        static const QStringList advancedDisk{"longitude","latitude-site","fit-ring-axis","fit-jupiter-axis","preset","feature","labels","solar-regions"};
        for(auto& f:items[3].fields)if(advancedDisk.contains(f.key))f.advanced=true;
        return items;
    }();
    return tools;
}
bool isImage(const QString& path) {
    static const QStringList formats={"fit","fits","fts","tif","tiff","png","jpg","jpeg","bmp"};
    return QFileInfo(path).isFile() && formats.contains(QFileInfo(path).suffix().toLower());
}
bool acceptsStillAndSequence(const Tool& t){
    return (t.input==Input::Image&&supportsFramewiseProcessing(t.command))||
        QStringList{"pipp-exposure","pipp-resize","pipp-histogram","pipp-orient","pipp-bin","pipp-mono"}.contains(t.id);
}
bool isSequence(const QString& path){
    static const QStringList formats={"ser","avi","smslist","mp4","mov","mkv","m4v","mpg","mpeg","wmv","webm"};
    const QFileInfo source(path);
    return source.isDir()||(source.isFile()&&formats.contains(source.suffix().toLower()));
}
QString mediaFileFilter(){
    return "天文素材 (*.ser *.avi *.smslist *.tif *.tiff *.fit *.fits *.fts *.png *.bmp *.jpg *.jpeg *.mp4 *.mov *.mkv *.m4v *.mpg *.mpeg *.wmv *.webm)";
}
bool acceptsFile(const Field& field,const QString& path){
    if(field.fileFilter.isEmpty())return isImage(path)||(field.sequenceFile&&isSequence(path));
    if(!QFileInfo(path).isFile())return false;
    const auto patterns=field.fileFilter.section('(',1).section(')',0,0).split(' ',Qt::SkipEmptyParts);
    return QDir::match(patterns,QFileInfo(path).fileName());
}
bool accepts(const Tool& t,const QString& path) {
    if(t.id=="script-as4")return accepts(*findTool("stack"),path);
    if(QStringList{"script-solar-timelapse","solar-preview-sample","solar-screen","solar-photometry","solar-north","animate","solar-stream-movie"}.contains(t.id)){
        const QFileInfo file(path);
        return file.isDir()||(file.isFile()&&QStringList{"ser","smslist"}.contains(file.suffix().toLower()));
    }
    if(acceptsStillAndSequence(t)&&isImage(path))return true;
    if(t.id.startsWith("pipp-"))return isSequence(path);
    if(t.id=="disk-atlas"||t.id=="derotate-windows"||t.id=="animate"||t.id=="derotate-combine"||
       t.id=="derotation-calibrate"||t.id=="script-derotation")
        return QFileInfo(path).isDir()||(QFileInfo(path).isFile()&&QFileInfo(path).suffix().compare("smslist",Qt::CaseInsensitive)==0);
    if(t.id=="segment-plan"||t.id=="segment-export")return QFileInfo(path).isFile()&&QFileInfo(path).suffix().compare("ser",Qt::CaseInsensitive)==0;
    if(t.input==Input::Image)return isImage(path)||(acceptsStillAndSequence(t)&&isSequence(path));
    return t.input==Input::Folder?QFileInfo(path).isDir():isSequence(path);
}
QString engineName(Engine engine) {
    if(engine==Engine::Script)return {};
    if(engine==Engine::Image) return "pp_image";
    return engine==Engine::Stack?"sms_cli":"solar_cli";
}
QString outputPath(const Tool& t,const QString& dir,const QString& input,const QVariantMap& params,bool copy) {
    QString name=t.id=="solar-stream-movie"?QString("animate"):t.id;
    const auto stem=input.isEmpty()?QString():QFileInfo(QDir::cleanPath(input)).completeBaseName();
    if(!input.isEmpty()){
        if(t.id=="extract-channel"){
            name=stem.left(52);
            const auto letter=channelLetter(params.value("channel","亮度").toString());
            if(!letter.isEmpty())name+="_"+letter;
        }else if(t.id=="rgb-combine"||t.id=="lrgb"){
            const auto group=t.id=="rgb-combine"&&!channelSuffix(stem).isEmpty()?stem.chopped(2):stem;
            name=group.left(62)+(t.id=="lrgb"||!params.value("luma").toString().isEmpty()?"_LRGB":"_RGB");
        }
    }
    if(t.input==Input::Image&&supportsFramewiseProcessing(t.command)&&isSequence(input)){
        const auto format=std::find_if(t.fields.cbegin(),t.fields.cend(),[](const Field& field){return field.key=="sequence-output";});
        name+=params.value("sequence-output",format==t.fields.cend()?QVariant(serOutput):format->initial)==floatingOutput?".smslist":".ser";
    }else if(t.engine==Engine::Image && (t.input==Input::Image || t.command=="derotate-stack" || t.id=="derotate-combine" || t.id=="extract-frame" || (acceptsStillAndSequence(t)&&isImage(input)))) name+=".fits";
    else if(t.id=="derotation-calibrate")name+=".json";
    else if(t.id=="segment-plan")name+=".ppsegments";
    else if(t.id=="solar-transit-search")name+=".pptransits";
    else if(t.id=="dark"||t.id=="flat") name+=".tif";
    else if(t.command=="export-ser"||t.id=="ranked-export"||t.id=="planet-screen"||t.id.startsWith("pipp-")) name+=".ser";
    else if(t.id=="as3") name+=".as3";
    if(copy&&!stem.isEmpty()&&(isImage(input)||isSequence(input))&&
       t.id!="extract-channel"&&t.id!="rgb-combine"&&t.id!="lrgb"&&
       (name.endsWith(".fits")||name.endsWith(".ser")||name.endsWith(".smslist"))){
        QString prefix=stem.simplified().replace(' ','_');
        const qsizetype available=240-QDir(dir).absolutePath().size()-name.size()-2;
        prefix=prefix.left(std::clamp<qsizetype>(available,0,48));
        if(!prefix.isEmpty()&&prefix.back().isHighSurrogate())prefix.chop(1);
        while(prefix.endsWith('.')||prefix.endsWith('_'))prefix.chop(1);
        if(!prefix.isEmpty())name=prefix+'_'+name;
    }
    return QDir(dir).filePath(name);
}
QByteArray solarFrameExclusionRecord(const QVariantMap& params,const QString& input){
    const auto mode=params.value("screen-mode").toString();
    if(mode!="manual"&&mode!="both")return {};
    const auto selection=params.value("screen-selection").toMap();
    const auto excluded=selection.value("excluded").toString();
    if(excluded.isEmpty())return {};
    const auto chosen=QFileInfo(selection.value("source").toString()).canonicalFilePath();
    if(chosen.isEmpty()||chosen.compare(QFileInfo(input).canonicalFilePath(),Qt::CaseInsensitive)!=0)return {};
    return QByteArray::number(selection.value("count").toInt())+'\n'+excluded.toUtf8()+'\n';
}
QStringList argumentsFor(const Tool& t,const QString& input,const QString& output,const QVariantMap& params) {
    if(t.id.startsWith("as4-"))return stackModeArguments(t,input,output,params);
    QStringList args;
    if(t.engine==Engine::Image){
        if(t.input==Input::Image&&supportsFramewiseProcessing(t.command)&&isSequence(input))
            args={"apply-frames",input,output,"frame-operation",t.command};
        else args={t.command,input,output};
    }
    else if(t.engine==Engine::Stack) args={t.command,input,"--output",output};
    else args={"--input",input,"--export",output,"--hf-strength","0","--lf-strength","0"};
    if(t.id=="solar-screen"){
        args<<"--screen-only";
        if(params.value("screen-mode")=="manual")args<<"--manual-only";
        if(!solarFrameExclusionRecord(params,input).isEmpty())
            args<<"--exclude-frames-file"<<QFileInfo(output).dir().filePath(solarFrameExclusionFile);
        if(params.contains("preview-frames"))args<<"--preview-frames"<<params.value("preview-frames").toString();
    }
    if(t.id=="solar-photometry")
        args<<"--flat-output"<<"--format"<<params.value("solar-format","tiff").toString();
    if(t.id=="solar-north"){
        args<<"--linear"<<"--flat-output"<<"--format"<<"fits"<<"--mode"<<"none"<<"--match"<<"0";
        const QString mode=params.value("north-mode","manual").toString();
        if(mode!="none"){
            args<<"--north-up";
            if(mode=="manual")args<<"--north-angle"<<params.value("north-angle",0).toString();
            if(mode=="gong")args<<"--gong-utc"<<params.value("gong-utc").toString();
        }else if(params.value("mirror").toString()=="1")args<<"--north-up"<<"--north-angle"<<"0";
    }
    if(t.id=="animate"&&!params.value("format","mp4").toString().contains("mp4")&&!params.value("format","mp4").toString().contains("gif"))args<<"--flat-output";
    const bool nativeStack=t.id=="stack"&&params.value("drizzle",1).toDouble()==1;
    for(const auto& f:t.fields) {
        if(f.key=="sequence-output"||f.key=="preview-range")continue;
        if(f.key=="post-steps"){
            if(t.engine==Engine::Image){
                const auto effects=scriptPostEffects(params.value(f.key));
                if(!effects.isEmpty()){
                    const auto file=QFileInfo(output).dir().filePath(scriptPostFile);
                    if(QFileInfo(file).isFile())args<<"post-steps-file"<<file;
                    else args<<f.key<<QString::fromUtf8(QJsonDocument::fromVariant(effects).toJson(QJsonDocument::Compact));
                }
            }
            continue;
        }
        if(t.id=="solar-photometry"){
            if(f.key=="jitter-radius"&&params.value("mode")!="hybrid")continue;
            if(f.key=="meridian-flip"&&params.value("mode")!="hybrid"&&params.value("mode")!="disk")continue;
            const bool temporal=params.value("temporal-flat").toDouble()>0;
            if(!temporal&&(f.key=="temporal-flat"||f.key.startsWith("flat-")))continue;
            if(temporal&&f.key=="linear"){args<<"--linear";continue;}
            if(temporal&&f.key.startsWith("cloud"))continue;
        }
        if(t.id=="solar-screen"&&(f.key=="screen-mode"||f.key=="screen-selection"||
           (f.key=="brightness-jump"&&!params.value(f.key).toDouble())||
           (params.value("screen-mode")=="manual"&&(f.key=="threshold"||f.key=="require-disk"||f.key=="brightness-jump"))))continue;
        if(t.id=="solar-north"&&QStringList{"north-mode","north-angle","gong-utc","north-timezone"}.contains(f.key))continue;
        if(t.engine==Engine::Solar&&f.key=="reference"&&params.value("manifest-reference").toBool())continue;
        if(t.id=="animate"&&f.key=="mode"&&params.value("passthrough")=="启用")continue;
        if(t.id=="animate"&&f.key.startsWith("gif-")&&!params.value("format").toString().contains("gif"))continue;
        if(nativeStack&&(f.key.startsWith("drizzle")||f.key=="pixfrac"))continue;
        const auto v=f.key=="drizzle-kernel"&&params.contains("pixfrac")&&!params.contains(f.key)?
            QString("square"):fieldValue(f,params).toString();
        if(t.id=="as3-stack"&&f.key=="as3"){args.insert(2,"--as3");args.insert(3,v);continue;}
        if(f.key=="stack-output"){
            if(v==f.choices.value(1))args<<"--no-tiff"<<"--fits";
            else if(t.id=="as3-stack")args<<"--tiff";
            continue;
        }
        if(f.switchFlag&&t.engine!=Engine::Image){if(v==f.choices.value(1))args<<"--"+f.key;continue;}
        if(f.key=="extra-percentages")continue;
        if(f.key=="percent"&&(t.id=="stack"||t.id=="drizzle")){
            const auto more=params.value("extra-percentages").toString().simplified();
            args<<"--percent"<<(more.isEmpty()?v:v+","+more);continue;
        }
        if(t.id=="multi-stack" && f.key.startsWith("percent")){
            if(f.key=="percent"){
                QStringList percentages;
                for(const auto& field:t.fields)if(field.key.startsWith("percent")){
                    const auto value=params.value(field.key,field.initial).toDouble();
                    const auto canonical=QString::number(value,'g',12);
                    if(value>0&&!percentages.contains(canonical))percentages<<canonical;
                }
                args<<"--percent"<<percentages.join(',');
            }
            continue;
        }
        if(!v.isEmpty()||f.multiple) args << (t.engine==Engine::Image?f.key:"--"+f.key) << v;
    }
    if(t.id=="panel-notch"&&params.value("show-removed")=="1")args<<"show-removed"<<"1";
    if(t.id=="cfa-drizzle")args<<"--raw-cfa-drizzle";
    if((t.id=="ranked-export"||t.id=="stack"||t.id=="drizzle")&&!params.value("excluded").toList().isEmpty()){
        args<<(t.engine==Engine::Image?"exclude-file":"--exclude-file")
            <<QFileInfo(output).absoluteDir().filePath(pp::excludedFramesFileName);
    }
    if(t.engine==Engine::Stack){
        const auto color=params.value("color","auto").toString();
        if(color!="auto")args<<"--color"<<color;
    }
    if(t.id=="stabilize") args<<"--stabilized";
    if(t.id=="fourier"||t.id=="speckle") args<<"--method"<<t.id;
    if(t.command=="stack" && t.engine==Engine::Stack) args<<"--no-png";
    if(t.command=="stack"&&t.engine==Engine::Stack){
        const auto stem=QFileInfo(params.value("channel-source",input).toString()).completeBaseName();
        const auto letter=channelSuffix(stem);
        if(!letter.isEmpty()&&!stem.contains('[')&&!stem.contains(']'))
            args<<"--filename-template"<<stem.chopped(2).left(48)+"_n[sc]_"+letter;
    }
    return args;
}
