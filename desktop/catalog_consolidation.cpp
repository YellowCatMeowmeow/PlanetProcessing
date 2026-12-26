#include "catalog_consolidation.h"
#include "catalog_fields.h"
#include <QSet>
#include <QSaveFile>
#include <algorithm>
#include <array>

using namespace catalog_fields;

namespace {
Tool& tool(QVector<Tool>& tools,const QString& id){
    return *std::find_if(tools.begin(),tools.end(),[&](const Tool& entry){return entry.id==id;});
}

QVector<Field> fieldsFrom(const Tool& source,const QStringList& keys){
    QVector<Field> result;
    for(const auto& field:source.fields)if(keys.contains(field.key))result.push_back(field);
    return result;
}
}

bool isCompatibilityTool(const QString& id){
    static const QSet<QString> ids{
        "wj-original","wj-measure","wj-image-derotation","wj-rgb-derotation","wj-video-derotation",
        "best","ranked-export","astro-original","imppg-channel","diskgrid",
        "as4-quality","as4-reference","as4-options","as4-drizzle","as4-field","as4-prefilter","as4-sigma","as4-banding",
        "imppg-rl","imppg-usm","imppg-fixed-usm","rwv-wavelets","registax-wavelets",
        "autostf","panel-levels","menu-gamma","imppg-normal","imppg-curve",
        "menu-resize","panel-resample","panel-dimensions","pipp-resize","pipp-bin","pipp-original"
    };
    return ids.contains(id);
}

void installConsolidatedTools(QVector<Tool>& tools){
    const auto extra=QVector<Field>{
        Field{"extra-percentages","额外叠加比例 %（逗号分隔）",QString()},
        Field{"also-count","另按帧数输出（逗号分隔）",QString()},
        toggle("double-reference","双次建立参考帧"),
        n("blur-x","配准预滤波横向 σ",0,0,20,2),n("blur-y","配准预滤波纵向 σ",0,0,20,2),
        n("pre-gain","配准预滤波增益",1,1,5,2),
        Field{"field-rotation","视场自转（纬度,高度,方位,秒）",QString()},
        Field{"rotation-endpoints","手动首末旋转角（度，逗号分隔）",QString()},
        toggle("reverse-field-rotation","反向视场自转"),
        n("sigma-clip","Sigma 阈值（0 关闭）",0,0,10,2),n("sigma-passes","Sigma 剔除次数",1,1,2),
        toggle("row-noise","校正横向条带"),toggle("column-noise","校正纵向条带"),
        n("background-percentile","条带背景分位数（%）",6,0,100,2),
        n("background-adu","固定背景 ADU（−1 保留）",-1,-1,255,2),
        toggle("normalize-rgb","独立归一化 RGB"),toggle("rgb-align","自动对齐 RGB"),
        n("sharpen","叠加后锐化（0 关闭）",0,0,5,2),
        n("sharp-raw-blend","锐化结果混合原图",0,0,1,2)
    };
    for(const QString id:{"stack","drizzle"}){
        auto& target=tool(tools,id);
        for(auto field:extra){field.advanced=true;target.fields.push_back(std::move(field));}
    }
    auto& standard=tool(tools,"stack");
    const auto drizzle=tool(tools,"drizzle").fields;
    for(auto field:drizzle)if(field.key.startsWith("drizzle")||field.key=="pixfrac"){
        if(field.key=="drizzle"){field.choices.prepend("1");field.initial=QString("1");}
        field.advanced=true;standard.fields.push_back(std::move(field));
    }
    // These defaults keep the historical commands reproducible. The consolidated
    // forms expose the alternative implementations as choices on the same tool.
    auto& usm=tool(tools,"unsharp");
    usm.fields.prepend(choice("usm-mode","增益方式",{"classic","fixed","adaptive"},{"经典增强","定增益","亮度自适应"}));
    usm.fields<<n("fixed-gain","固定增益（1 为原图）",1.5,0,5,3)
        <<fieldsFrom(tool(tools,"imppg-usm"),{"sigma","min","max","threshold","width"});
    auto& rl=tool(tools,"rl");
    rl.fields.prepend(choice("psf-source","点扩散函数",{"gaussian","diffraction","file"},{"高斯","衍射","文件"}));
    rl.fields+=tool(tools,"panel-psf").fields;
    rl.fields<<file("psf-file","单色 PSF 图像")
        <<choice("deringing","抑制迭代振铃",{"关闭","启用"})
        <<choice("dark-mask","保护暗背景",{"启用","关闭"});
    auto& local=tool(tools,"local-enhance");
    local.fields.prepend(rl.fields.front());
    local.fields+=tool(tools,"panel-psf").fields;
    local.fields<<file("psf-file","单色 PSF 图像");
    auto& forward=tool(tools,"panel-psf-apply");
    forward.fields.prepend(choice("psf-source","点扩散函数",{"file","diffraction","gaussian"},{"文件","衍射","高斯"}));
    forward.fields+=tool(tools,"panel-psf").fields;forward.fields+=fieldsFrom(rl,{"psf"});
    auto& layers=tool(tools,"wavelet-layers");
    layers.fields.prepend(choice("wavelet-mode","分层算法",{"spline","rwv"},{"样条六层","RWV 分层"}));
    for(auto field:tool(tools,"rwv-wavelets").fields)
        if(field.key!="sequence-output"&&!field.key.startsWith("edge-"))layers.fields.push_back(std::move(field));
    auto& stretch=tool(tools,"stretch");
    stretch.name="直方图拉伸";
    stretch.fields.prepend(choice("stretch-mode","拉伸方式",{"midtones","auto","levels","gamma","normalize"},
        {"手动中间调","自动百分位","分通道色阶","伽马与增益","范围归一化"}));
    stretch.fields<<fieldsFrom(tool(tools,"autostf"),{"blend","black-percent","white-percent"})
        <<fieldsFrom(tool(tools,"panel-levels"),{"gamma","channel","out-black","out-white"})<<fieldsFrom(tool(tools,"menu-gamma"),{"gain","offset"})
        <<fieldsFrom(tool(tools,"imppg-normal"),{"low","high"});
    tool(tools,"imppg-points").name="多点色调曲线";
    auto resize=fieldsFrom(tool(tools,"panel-dimensions"),{"width","height","aspect","kernel","sequence-output"});
    for(auto& field:resize)if(field.key=="kernel")field.choices<<"双线性";
    resize.prepend(n("scale","输出倍率（%）",100,1,800,1));
    resize.prepend(choice("resize-mode","尺寸方式",{"scale","dimensions"},{"按比例","指定宽高"}));
    tools.push_back({"resize","图像与序列缩放","图像几何","W×H",Input::Image,Engine::Image,"resize",resize});
}

QVector<Field> planetaryPreprocessFields(){
    QVector<Field> result{choice("screen","筛选出框与过曝帧",{"启用","关闭"}),
        choice("tracking","稳像方式",{"none","disk","anchor"},{"关闭","行星质心居中","指定地表锚点"}),
        choice("use-crop","裁切稳像画面",{"关闭","启用"}),
        n("bin-factor","合像素边长（1 跳过）",1,1,16),choice("bin-mode","合像素方法",{"平均","求和"})};
    result<<findTool("planet-screen")->fields
        <<fieldsFrom(*findTool("pipp-anchor"),{"x","y","width","height","reject"})
        <<fieldsFrom(*findTool("crop"),{"crop-x","crop-y","crop-width","crop-height"})
        <<findTool("pipp-orient")->fields;
    for(auto& field:result)if(!QStringList{"screen","tracking","use-crop","bin-factor","bin-mode"}.contains(field.key))field.advanced=true;
    return result;
}

QString variantControl(const QString& id){
    if(id=="rl"||id=="local-enhance"||id=="panel-psf-apply")return "psf-source";
    if(id=="wavelet-layers")return "wavelet-mode";
    if(id=="unsharp")return "usm-mode";
    if(id=="stretch")return "stretch-mode";
    if(id=="resize")return "resize-mode";
    return {};
}

bool variantFieldVisible(const QString& id,const QString& key,const QString& mode){
    if(id=="rl"||id=="local-enhance"||id=="panel-psf-apply"){
        if(key=="psf")return mode=="gaussian";
        if(key=="psf-file")return mode=="file";
        if(QStringList{"radius","aperture","wave","sampling","obstruction"}.contains(key))return mode=="diffraction";
    }else if(id=="wavelet-layers"){
        if(key.startsWith("layer-")||key=="noise")return mode=="spline";
        if(key.startsWith("enabled-")||key.startsWith("gain-")||key.startsWith("sharp-")||key.startsWith("denoise-")||
           QStringList{"link","scheme","method","initial","step","rwv"}.contains(key))return mode=="rwv";
    }else if(id=="unsharp"){
        if(key=="amount")return mode=="classic";
        if(key=="fixed-gain")return mode=="fixed";
        if(key=="sigma")return mode!="classic";
        if(QStringList{"min","max","threshold","width"}.contains(key))return mode=="adaptive";
    }else if(id=="stretch"){
        if(key=="black"||key=="white")return mode=="midtones"||mode=="levels";
        if(key=="mid")return mode=="midtones";
        if(key=="gamma")return mode=="gamma"||mode=="levels";
        if(key=="channel"||key=="out-black"||key=="out-white")return mode=="levels";
        if(key=="gain"||key=="offset")return mode=="gamma";
        if(key=="low"||key=="high")return mode=="normalize";
        if(QStringList{"blend","black-percent","white-percent"}.contains(key))return mode=="auto";
    }else if(id=="resize"){
        if(key=="scale")return mode=="scale";
        if(QStringList{"width","height","aspect"}.contains(key))return mode=="dimensions";
    }
    return true;
}

bool saveRwvSettings(const QString& path,const QVariantMap& settings){
    auto integer=[&](const QString& key){return QByteArray::number(settings.value(key).toInt());};
    QByteArray bytes="[scheme]\nLinked=";
    bytes+=settings.value("link")=="联动"?"1":"0";
    bytes+="\ninitial="+integer("initial")+"\nstep="+integer("step")+"\nitemindex=";
    bytes+=settings.value("scheme")=="线性"?"1":"0";
    bytes+="\n[method]\nitemindex=";
    bytes+=settings.value("method")=="高斯"?"1":"0";
    bytes+='\n';
    for(const auto& [section,key]:std::array<std::pair<const char*,const char*>,4>{{
        {"checkbox","enabled-"},{"slider","gain-"},{"Gauss","sharp-"},{"Blur","denoise-"}}}){
        bytes+="["+QByteArray(section)+"]\n";
        for(int i=1;i<=6;++i){
            const auto value=settings.value(QString(key)+QString::number(i));
            bytes+="layer"+QByteArray::number(i)+"=";
            bytes+=QByteArrayView(key)=="enabled-"?QByteArray(value=="启用"?"1":"0"):
                QByteArray::number(qRound(100*value.toDouble()));
            bytes+='\n';
        }
    }
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size()&&file.commit();
}
