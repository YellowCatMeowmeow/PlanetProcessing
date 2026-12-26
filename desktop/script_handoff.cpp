#include "script_handoff.h"

StageSettings stageSettings(const Tool& script,const ProcessStep& source){
    const auto& id=source.tool->id;
    const auto& values=source.values;
    StageSettings result;
    auto use=[&](int page){
        result.index=page;
        for(const auto& field:script.fields)
            if(values.contains(field.key)&&field.key!="post-steps")
                result.changes.insert(field.key,values.value(field.key));
    };
    auto rename=[&](const QString& from,const QString& to){
        if(values.contains(from))result.changes.insert(to,values.value(from));
    };
    auto& p=result.changes;
    if(script.id=="script-preprocess"){
        if(id=="planet-screen"){use(0);p["screen"]="启用";}
        else if(id=="pipp-center"){use(1);p["tracking"]="disk";}
        else if(id=="pipp-anchor"){use(1);p["tracking"]="anchor";}
        else if(id=="crop"){use(2);p["use-crop"]="启用";}
        else if(id=="pipp-orient")use(3);
        else if(id=="menu-bin"){use(3);rename("mode","bin-mode");rename("factor","bin-factor");}
    }else if(script.id=="script-derotation"){
        if(id=="derotation-calibrate"){use(0);p["calibrations"]=QString();}
        else if(id=="derotate-combine")use(2);
        else if(id=="rgb-combine"||id=="lrgb"){
            use(3);
            if(id=="lrgb"){p["green"]=QString();p["blue"]=QString();}
        }
    }else if(script.id=="script-as4"){
        if(id=="analyze"){use(1);p["selection"]="全局排名选帧";p["ranking"]=QString();}
        else if(id=="stack"||id=="drizzle"){
            use(2);p["scale"]=id=="drizzle"?values.value("drizzle","1.5"):QVariant("1");
            p["selection"]="对齐点局部择优";p["top"]=0;p["ranking"]=QString();
        }
    }else if(script.id=="script-solar-timelapse"){
        if(id=="solar-screen"){
            use(0);p["enable-screen"]="1";rename("threshold","screen-threshold");
            rename("require-disk","screen-require-disk");rename("brightness-jump","screen-brightness-jump");
        }else if(id=="solar-colorize"){use(5);p["enable-colorize"]="1";}
        else if(id=="resize"){
            use(6);p["enable-geometry"]="1";p["enable-resize"]="1";
            for(const QString k:{"width","height","scale","kernel"})rename(k,"resize-"+k);
        }else if(id=="crop"){use(6);p["enable-geometry"]="1";p["enable-crop"]="1";}
        else if(id=="animate"){
            result.index=7;p["enable-export"]="1";
            for(const auto& field:script.fields)if(field.key.startsWith("export-"))rename(field.key.mid(7),field.key);
        }
    }
    return result;
}
