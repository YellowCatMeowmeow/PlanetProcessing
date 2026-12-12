
#include "solar_layer_plan.h"
#include <QJsonDocument>
#include <QFileInfo>
const Tool& recipeTool(){
    static const Tool t{"layer-recipe","图层配方","图层","层",Input::Image,Engine::Image,"layer-recipe",{Field{"manifest","图层清单",QString()}}};
    return t;
}
SolarLayerPlan SolarLayerPlan::compile(const QVariantMap& p){
    SolarLayerPlan plan;
    if(p.isEmpty())return plan;
    plan.problem=Presets::validate(p);if(!plan.problem.isEmpty())return plan;
    QMap<QString,int> seen;
    std::function<int(QVariantMap)> stageOf=[&](QVariantMap layer)->int{
        auto name=layer["name"].toString();
        bool visible=layer.value("visible",true).toBool();
        const bool sync=layer["binding"]=="ordered"||layer["binding"]=="time";
        if(!visible&&layer["kind"]=="pixel"&&!sync&&layer["binding"]!="fixed")return 0;
        if(layer["kind"]=="group"){
            int group=0;
            for(auto v:layer["layers"].toList()){
                int n=stageOf(v.toMap());if(!plan.problem.isEmpty())return 0;
                if(n&&group&&n!=group){plan.problem=name+" 跨越多个阶段，请拆分组后再应用";return 0;}
                if(n)group=n;
            }
            return group;
        }
        if(layer["kind"]=="pixel"&&!sync&&layer["binding"]!="fixed"){
            plan.problem=name+" 只适用于静态图。请指定固定参考、同步素材或关闭此层";return 0;
        }
        int stage=layer.value("stage",4).toInt();
        if(layer["kind"]=="adjustment"){
            auto params=layer["toolParams"].toMap();
            auto* t=restoreTool(layer["toolId"].toString(),params);
            int expected=Layers::adjustment(*t,params)["stage"].toInt();
            if(!layer.contains("stage"))stage=expected;
            if(stage!=expected)plan.problem=name+" 的处理阶段与工具不符";
        }
        if(stage<3||stage>5)plan.problem=name+" 不能应用到序列";
        int n=++seen[name];if(visible)plan.labels<<QString::number(stage)+" · "+name+(n>1?QString(" #%1").arg(n):QString());
        return stage;
    };
    int last=0;
    for(auto v:p["layers"].toList()){
        auto l=v.toMap();int n=stageOf(l);if(!plan.problem.isEmpty())break;
        if(!n)continue;
        if(n<last){plan.problem=l["name"].toString()+" 顺序冲突，请先调整为曲线 → 细节 → 上色";break;}
        plan.blocks[n]<<l;last=n;
    }
    if(plan.blocks.isEmpty()&&plan.problem.isEmpty())plan.problem="请启用要应用的图层";
    if(!plan.problem.isEmpty())plan.blocks.clear();
    return plan;
}
ProcessStep SolarLayerPlan::process(int stage)const{
    QVariantList items{QVariantMap{{"kind","pixel"},{"binding","current-frame"},{"id","bg"},{"fit","native-center"}}};
    items+=Layers::executableList(blocks[stage]);
    auto data=QJsonDocument::fromVariant(QVariantMap{{"version",1},{"layers",items}}).toJson(QJsonDocument::Compact);
    return {&recipeTool(),{{"manifest",QString::fromUtf8(data)},{"sequence-output","浮点 FITS 序列"}}};
}