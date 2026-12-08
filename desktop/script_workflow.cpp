#include "script_workflow.h"

namespace {
QVariantMap parametersFor(const Tool& tool,const QVariantMap& settings){
    QVariantMap values;
    for(const auto& field:tool.fields)values[field.key]=settings.value(field.key,field.initial);
    return values;
}
}
QVariantMap scriptAnalysisParameters(const QVariantMap& params){
    auto analysis=parametersFor(*findTool("analyze"),params);
    if(params.contains("color"))analysis["color"]=params.value("color");
    return analysis;
}
QVector<WorkflowStage> workflowStages(const ProcessStep& step){
    if(step.tool->engine!=Engine::Script)return {{step}};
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
