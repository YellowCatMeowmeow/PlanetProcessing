#pragma once
#include "solar_sequence_list.h"
#include <QStringList>

// Read the arguments actually submitted. A running process can outlive edits
// to its panel, and a screened script takes its reference from the manifest.
inline QString solarProcessError(const QString& detail,const QStringList& args){
    const bool missing=detail.contains("No full solar disk detected.");
    const bool outside=detail.contains("Reference is outside selected sequence")||
                       detail.contains("Reference is outside the sequence");
    const auto input=args.indexOf("--input");
    if((!missing&&!outside)||input<0)return detail;

    const auto ref=args.indexOf("--reference");
    QString frame="自动参考帧";
    if(ref>=0){
        frame=QString("参考帧（第 %1 帧）").arg(args.value(ref+1));
    }else{
        const auto hints=pp::SolarSequenceHints::read(args.value(input+1).toStdWString());
        if(hints.reference){
            const auto index=*hints.reference;
            frame=QString("参考帧（第 %1 帧）").arg(index+1);
            if(index<hints.originals.size())
                frame=QString("参考帧（原序列第 %1 帧，当前第 %2 帧）").arg(hints.originals[index]).arg(index+1);
        }
    }
    if(outside)return frame+"超出当前序列范围。请在「参考帧」中选择序列内的帧号，第一帧为 1。";
    return frame+"未识别到完整日面。请把「参考帧」改为日轮完整、清晰的一帧。局部特写请将「配准方式」设为「局部相位相关」。";
}
