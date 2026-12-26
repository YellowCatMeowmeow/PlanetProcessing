#include "script_workflow.h"
#include "solar_layer_plan.h"
#include "framewise_operations.h"
#include <algorithm>

QVariantList storeSteps(const QVector<ProcessStep>& steps){
    QVariantList items;
    for(const auto& step:steps)items<<QVariantMap{{"id",step.tool->id},{"values",step.values},{"copy",step.copy}};
    return items;
}
QVector<ProcessStep> restoreSteps(const QVariantList& items){
    QVector<ProcessStep> steps;
    for(const auto& item:items){
        const auto data=item.toMap();auto params=data["values"].toMap();const auto* tool=restoreTool(data["id"].toString(),params);
        if(!tool||tool->command.isEmpty())return {};
        steps<<ProcessStep{tool,params,data.value("copy",true).toBool()};
    }
    return steps;
}

QVector<ProcessStep> activeSteps(const QVariantList& items){
    QVariantList enabled;
    for(const auto& v:items)if(v.toMap().value("enabled",true).toBool())enabled<<v;
    return restoreSteps(enabled);
}

bool isSolarDetailTool(const Tool& tool){
    return tool.engine==Engine::Image&&tool.input==Input::Image&&supportsSolarDetailProcessing(tool.command);
}

bool hasScriptPostSteps(const Tool& tool){
    return std::any_of(tool.fields.cbegin(),tool.fields.cend(),[](const auto& field){return field.key=="post-steps";});
}

bool validSolarDetailRecipe(const QVariant& recipe){
    if(recipe.typeId()!=QMetaType::QVariantList)return false;
    const auto items=recipe.toList();
    for(const auto& item:items)if(item.typeId()!=QMetaType::QVariantMap||
        item.toMap().value("values").typeId()!=QMetaType::QVariantMap)return false;
    const auto steps=restoreSteps(items);
    return steps.size()==items.size()&&std::all_of(steps.begin(),steps.end(),[](const auto& step){
        return isSolarDetailTool(*step.tool);
    });
}

QVariantMap solarScriptParameters(QVariantMap p){
    // Old step presets may be applied over a fully populated H-alpha panel.
    // Their GIF width followed the export width and there was no file budget.
    if(p.contains("export-format")&&!p.contains("export-gif-width")){
        p["export-gif-width"]=0;
        if(!p.contains("export-gif-mb"))p["export-gif-mb"]=0.;
        if(!p.contains("export-gif-fps"))p["export-gif-fps"]=0.;
        if(!p.contains("export-gif-auto-fps"))p["export-gif-auto-fps"]="0";
    }
    if(p.contains("gradient-stops")&&!p.contains("map-adapt"))p["map-adapt"]="0";
    if(p.contains("detail-steps"))return p;
    if(!p.contains("enable-sharpen")&&!p.contains("sharpen-method")&&!p.contains("rl-iterations"))return p;
    const auto method=p.value("sharpen-method","rl").toString();
    QVector<ProcessStep> steps;
    if(method=="rl"||method=="rl+wavelet"){
        QVariantMap values{{"psf",p.value("rl-psf",1.2)},{"iterations",p.value("rl-iterations",12)}};
        for(const auto* key:{"deringing","dark-mask","blend"})
            if(p.contains("rl-"+QString(key)))values[key]=p.value("rl-"+QString(key));
        steps.push_back({findTool("rl"),values});
    }
    if(method=="wavelet"||method=="rl+wavelet")steps.push_back({findTool("wavelet-layers"),p});
    if(method=="usm")steps.push_back({findTool("unsharp"),p});
    for(auto& step:steps){
        QVariantMap fields;
        for(const auto& field:step.tool->fields)fields[field.key]=step.values.value(field.key,field.initial);
        step.values=fields;
    }
    p["detail-steps"]=storeSteps(steps);
    if(p.contains("enable-sharpen"))p["enable-detail"]=p.value("enable-sharpen");
    return p;
}

namespace {
QVariantMap parametersFor(const Tool& tool,const QVariantMap& settings){
    QVariantMap values;
    for(const auto& field:tool.fields)values[field.key]=settings.value(field.key,field.initial);
    return values;
}
bool enabled(const QVariant& value){
    const auto text=value.toString();
    return text=="1"||text=="true"||text=="启用";
}

QVector<WorkflowStage> solarStages(const ProcessStep& step,bool preview=false){
    const auto p=parametersFor(*step.tool,solarScriptParameters(step.values));
    auto has=[&](const QString& key){return enabled(p.value(key));};
    QVector<WorkflowStage> stages;
    auto append=[&](const QString& id,const QVariantMap& values){
        const auto* tool=findTool(id);
        auto params=parametersFor(*tool,values);
        // Internal sequence options do not appear on the standalone panels.
        for(const auto& key:{"manifest-reference","solar-format"})if(values.contains(key))params[key]=values[key];
        if(tool->engine==Engine::Image)params["sequence-output"]="浮点 FITS 序列";
        stages.push_back({{tool,params}});
    };
    const bool screen=has("enable-screen"),align=has("enable-align"),photo=has("enable-photometry");
    const auto reference=p.value("reference");
    if(!preview&&screen)append("solar-screen",solarScreenParameters(p));
    if(!preview&&(align||photo)){
        const auto mode=align?p["align-mode"].toString():QString("none");
        append("solar-photometry",{{"mode",mode},{"reference",reference},{"manifest-reference",screen},
            {"meridian-flip",(mode=="disk"||mode=="hybrid")&&has("meridian-flip")?"1":"0"},
            {"jitter-radius",p.value("jitter-radius",10)},
            {"match",photo?p["match"]:QVariant(0)},{"cloud",photo&&mode!="texture"?p["cloud"]:QVariant(0)},
            {"cloud-scale",p["cloud-scale"]},{"linear","1"},{"solar-format","fits"}});
        if(photo&&p["temporal-flat"].toDouble()>0){
            auto& params=stages.back().process.values;
            params["cloud"]=0;
            for(const auto* key:{"temporal-flat","flat-recover","flat-radius","flat-scale","flat-limit","flat-anchor","flat-gap","flat-meter","flat-protect"})
                params[key]=p[key];
        }
    }
    // Curves are always evaluated before detail processing, including the single-frame preview.
    const auto plan=SolarLayerPlan::compile(p["layer-recipe"].toMap());
    if(!plan.problem.isEmpty())return {};
    auto usePlan=[&](int stage){
        if(!plan.blocks.contains(stage))return false;
        stages.push_back({plan.process(stage)});return true;
    };
    if(has("enable-curve")&&!usePlan(3)){
        if(p["curve-mode"]=="levels")append("stretch",{{"stretch-mode","levels"},{"black",p["black"]},
            {"white",p["white"]},{"gamma",p["gamma"]},{"out-black",p["out-black"]},{"out-white",p["out-white"]}});
        else append("imppg-points",p);
    }
    if(has("enable-detail")&&!usePlan(4)&&validSolarDetailRecipe(p["detail-steps"])){
        for(const auto& detail:activeSteps(p["detail-steps"].toList()))append(detail.tool->id,detail.values);
    }
    if(has("enable-colorize")&&!usePlan(5))append("solar-colorize",p);
    const bool geometry=has("enable-geometry")||(!step.values.contains("enable-geometry")&&
        (p["north-mode"]!="none"||has("north-mirror")||has("auto-crop")||has("enable-crop")||has("enable-resize")));
    if(geometry){
        if(!preview&&(p["north-mode"]!="none"||has("north-mirror")||has("auto-crop")))
            append("solar-north",{{"north-mode",p["north-mode"]},{"north-angle",p["north-angle"]},{"gong-utc",p["gong-utc"]},
                {"north-timezone",p["north-timezone"]},
                {"mirror",has("north-mirror")?"1":"0"},{"auto-crop",has("auto-crop")?"1":"0"},{"reference",reference},
                {"manifest-reference",screen||align||photo}});
        if(has("enable-crop"))append("crop",p);
        if(has("enable-resize"))append("resize",{{"resize-mode",p["resize-mode"]},{"scale",p["resize-scale"]},
            {"width",p["resize-width"]},{"height",p["resize-height"]},{"kernel",p["resize-kernel"]},{"aspect","指定宽高"}});
    }
    if(!preview&&has("enable-export"))append("animate",{{"format",p["export-format"]},{"fps",p["export-fps"]},
        {"gif-width",p["export-gif-width"]},{"gif-mb",p["export-gif-mb"]},{"gif-fps",p["export-gif-fps"]},
        {"gif-auto-fps",p["export-gif-auto-fps"]},
        {"width",p["export-width"]},{"mode","none"},{"match",0},{"passthrough",has("export-passthrough")?"启用":"关闭"}});
    return stages;
}
}
QVariantMap scriptAnalysisParameters(const QVariantMap& params){
    auto analysis=parametersFor(*findTool("analyze"),params);
    if(params.contains("color"))analysis["color"]=params.value("color");
    return analysis;
}
static QVector<WorkflowStage> baseScriptStages(const ProcessStep& step){
    const auto settings=parametersFor(*step.tool,step.values);
    if(step.tool->id=="script-derotation"){
        const auto* measure=findTool("derotation-calibrate");
        const auto* combine=findTool("derotate-combine");
        QVector<WorkflowStage> stages;
        if(settings.value("calibrations").toString().isEmpty())
            stages.push_back({{measure,parametersFor(*measure,settings)},"calibrations"});
        stages.push_back({{combine,parametersFor(*combine,settings)}});
        if(!settings.value("green").toString().isEmpty()){
            const auto* rgb=findTool("rgb-combine");
            stages.push_back({{rgb,parametersFor(*rgb,settings)}});
        }else if(!settings.value("luma").toString().isEmpty()){
            const auto* lrgb=findTool("lrgb");
            stages.push_back({{lrgb,parametersFor(*lrgb,settings)}});
        }
        return stages;
    }
    if(step.tool->id=="script-preprocess"){
        QVector<WorkflowStage> stages;
        auto append=[&](const QString& id,const QVariantMap& values){
            const auto* tool=findTool(id);
            stages.push_back({{tool,parametersFor(*tool,values)}});
        };
        if(settings["screen"]=="启用")append("planet-screen",settings);
        if(settings["tracking"]=="disk")append("pipp-center",{});
        if(settings["tracking"]=="anchor")append("pipp-anchor",settings);
        if(settings["use-crop"]=="启用"){
            auto crop=settings;crop["sequence-output"]="16 位 SER";
            append("crop",crop);
        }
        if(settings["flip-x"]=="启用"||settings["flip-y"]=="启用"||settings["rotate"]!="0°")
            append("pipp-orient",settings);
        if(settings["bin-factor"].toInt()>1)
            append("menu-bin",{{"factor",settings["bin-factor"]},{"mode",settings["bin-mode"]},{"sequence-output","16 位 SER"}});
        if(stages.isEmpty())append("range",{});
        return stages;
    }
    Q_ASSERT(step.tool->id=="script-as4");
    const QString scale=settings["scale"].toString();
    const auto* stack=findTool(scale=="1"?"stack":"drizzle");
    auto stacking=parametersFor(*stack,settings);
    stacking["color"]=settings["color"];
    const auto forwardExclusions=[&](QVariantMap& values){
        if(!step.values.contains("excluded"))return;
        values["excluded"]=step.values.value("excluded");
        if(step.values.contains("excluded-source"))values["excluded-source"]=step.values.value("excluded-source");
    };
    QVector<WorkflowStage> stages;
    if(settings["selection"]=="全局排名选帧"){
        if(settings["ranking"].toString().isEmpty())
            stages.push_back({{findTool("analyze"),scriptAnalysisParameters(settings)},"ranking"});
        QVariantMap selection{{"ranking",settings["ranking"]},{"percent",settings["percent"]},{"top",settings["top"]}};
        forwardExclusions(selection);
        stages.push_back({{findTool("ranked-export"),selection}});
        // The intermediate SER already contains just the selected source frames.
        stacking["percent"]=100;stacking["first"]=0;stacking["last"]=-1;stacking["step"]=1;
    }else forwardExclusions(stacking);
    if(scale!="1")stacking["drizzle"]=scale;
    stages.push_back({{stack,stacking}});
    return stages;
}

QVector<WorkflowStage> workflowStages(const ProcessStep& step){
    // Image-file recipes stay a single in-memory worker operation, including
    // their effects, so normal preview, layer and container semantics agree.
    if(step.tool->engine!=Engine::Script)return {{step}};
    if(step.tool->id=="script-solar-timelapse")return solarStages(step);
    const auto recipe=step.values.value("post-steps",QVariantList{});
    if(!validSolarDetailRecipe(recipe))return {};
    auto stages=baseScriptStages(step);
    for(const auto& effect:activeSteps(recipe.toList())){
        auto values=parametersFor(*effect.tool,effect.values);
        if(step.tool->id=="script-preprocess")values["sequence-output"]="16 位 SER";
        stages.push_back({{effect.tool,values}});
    }
    return stages;
}

QVariantList scriptPostEffects(const QVariant& recipe){
    QVariantList effects;
    if(!validSolarDetailRecipe(recipe))return effects;
    for(const auto& step:activeSteps(recipe.toList())){
        effects<<QVariantMap{{"id",step.tool->command},{"name",step.tool->name},{"values",parametersFor(*step.tool,step.values)}};
    }
    return effects;
}

QVector<ProcessStep> solarPreviewStages(const ProcessStep& step){
    QVector<ProcessStep> effects;
    for(const auto& stage:solarStages(step,true))effects.push_back(stage.process);
    return effects;
}

QVector<ProcessStep> solarAnimationStages(ProcessStep step,bool full){
    step.values["enable-export"]="0";
    const auto stages=solarStages(step);
    QVector<ProcessStep> recipe;
    const bool manualScreen=!stages.isEmpty()&&stages.front().process.tool->id=="solar-screen"&&
        stages.front().process.values.value("screen-mode")!="auto";
    if(!full&&!manualScreen){
        static const Tool sample{"solar-preview-sample","选取动态预览片段","时间序列","",Input::Sequence,Engine::Solar,"preview-sample",
            {Field{"reference","参考帧",1},Field{"preview-frames","预览帧数",solarAnimationSampleFrames}}};
        recipe.push_back({&sample,{{"reference",step.values.value("reference",1)}}});
    }
    for(const auto& stage:stages){
        auto process=stage.process;
        if(!full&&manualScreen&&process.tool->id=="solar-screen")process.values["preview-frames"]=solarAnimationSampleFrames;
        if(!full&&!manualScreen&&process.tool->engine==Engine::Solar)process.values["manifest-reference"]=true;
        recipe.push_back(std::move(process));
    }
    return recipe;
}

QVariantMap solarScreenParameters(const QVariantMap& values){
    return {{"threshold",values.value("screen-threshold",60)},{"reference",values.value("reference",1)},
        {"brightness-jump",values.value("screen-brightness-jump",0)},
        {"require-disk",enabled(values.value("screen-require-disk"))?"1":"0"},{"screen-mode",values.value("screen-mode","auto")},
        {"screen-selection",values.value("screen-selection",QVariantMap{})}};
}
