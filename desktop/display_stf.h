#pragma once
#include <QJsonObject>
#include <QSignalBlocker>
#include <QSlider>

struct DisplayStfSliders {
    QSlider *shadows,*midtones,*highlights;

    void addTo(QJsonObject& request,bool automatic) const {
        if(automatic){request["stf_auto"]=true;return;}
        request["stf_shadows"]=shadows->value()*.001;
        request["stf_midtones"]=midtones->value()*.001;
        request["stf_highlights"]=highlights->value()*.001;
    }

    void sync(const QJsonObject& reply) const {
        const QSignalBlocker sh(shadows),mid(midtones),hi(highlights);
        shadows->setValue(qRound(1000*reply["stf_shadows"].toDouble()));
        midtones->setValue(qRound(1000*reply["stf_midtones"].toDouble(.5)));
        highlights->setValue(qRound(1000*reply["stf_highlights"].toDouble(1)));
    }

    void guardRange() const {
        if(shadows->value()>=highlights->value()){
            const QSignalBlocker blocker(highlights);
            highlights->setValue(shadows->value()+1);
        }
    }
};
