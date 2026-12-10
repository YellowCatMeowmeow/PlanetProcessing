#include "solar.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace solar {
std::vector<GradientStop> parseGradient(std::string_view json){
    if(json.size()>65536)throw std::runtime_error("Gradient JSON is too large");
    QJsonParseError error;
    const auto array=QJsonDocument::fromJson(QByteArray(json.data(),qsizetype(json.size())),&error).array();
    if(error.error!=QJsonParseError::NoError||array.size()<2||array.size()>64)
        throw std::runtime_error("A gradient requires 2 to 64 color stops");
    std::vector<GradientStop> result;
    for(const auto& value:array){
        const auto row=value.toObject();
        GradientStop stop;
        stop.position=row.value("pos").toDouble(-1);
        stop.midpoint=row.contains("mid")?row.value("mid").toDouble(-1):.5;
        const auto color=row.value("color");
        if(color.isString()){
            const auto hex=color.toString();
            bool ok=false;const auto rgb=hex.mid(1).toUInt(&ok,16);
            if(!ok||hex.size()!=7||hex.front()!=QChar('#')||
               !std::all_of(hex.begin()+1,hex.end(),[](QChar c){return (c>=u'0'&&c<=u'9')||
                   (c>=u'A'&&c<=u'F')||(c>=u'a'&&c<=u'f');}))throw std::runtime_error("Invalid gradient color");
            stop.color={double((rgb>>16)&255)/255,double((rgb>>8)&255)/255,double(rgb&255)/255};
        }else{
            const auto rgb=color.toArray();
            if(rgb.size()!=3)throw std::runtime_error("Invalid gradient color");
            for(int c=0;c<3;++c)stop.color[c]=rgb[c].toDouble(-1);
        }
        if(!(stop.position>=0&&stop.position<=1&&stop.midpoint>=.05&&stop.midpoint<=.95)||
           (!result.empty()&&stop.position-result.back().position<.0001)||
           std::any_of(stop.color.begin(),stop.color.end(),[](double c){return !(c>=0&&c<=1);}))
            throw std::runtime_error("Invalid gradient stop, position or midpoint");
        result.push_back(stop);
    }
    return result;
}

std::string gradientJson(std::span<const GradientStop> stops){
    QJsonArray array;
    for(const auto& stop:stops)
        array.append(QJsonObject{{"pos",stop.position},{"color",QJsonArray{stop.color[0],stop.color[1],stop.color[2]}},{"mid",stop.midpoint}});
    return QJsonDocument(array).toJson(QJsonDocument::Compact).toStdString();
}
}
