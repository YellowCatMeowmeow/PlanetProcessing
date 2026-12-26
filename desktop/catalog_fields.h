#pragma once
#include "catalog.h"

namespace catalog_fields {
inline Field n(QString key,QString name,double value,double lo,double hi,int decimals=0){
    return {key,name,value,lo,hi,decimals};
}
inline Field choice(QString key,QString name,QStringList values,QStringList labels={}){
    Field field{key,name,values.front(),0,0,0,values};
    field.choiceLabels=std::move(labels);
    return field;
}
inline Field multiChoice(QString key,QString name,QStringList values,QString initial,QString separator=","){
    auto field=choice(key,name,values);
    field.multiple=true;field.initial=initial;field.selectionSeparator=separator;
    return field;
}
inline Field file(QString key,QString name,bool required=false){
    Field field{key,name,QString()};field.file=true;field.required=required;return field;
}
inline Field channelFile(QString key,QString name,bool required=false){
    auto field=file(key,name,required);field.sequenceFile=true;return field;
}
inline Field toggle(QString key,QString name){
    auto field=choice(key,name,{"关闭","启用"});
    field.switchFlag=true;return field;
}
}
