#pragma once
#include "preview_service.h"
#include <functional>

struct LayerCache {
    using State=std::shared_ptr<const PreviewState>;
    std::function<State(const QByteArray&)> get;
    std::function<void(const QByteArray&,State)> put;
    QByteArray key;
    int reused=0;
    QJsonObject diagnostic;
};
QString layerSource(const QJsonObject& manifest);
PreviewState composeLayers(const QJsonObject&,const PreviewState&,PreviewStepRunner,LayerCache&,int frame=0);
void writeRaster(const QString& output,const sms::Image& image,const sms::Observation& observation);
void composeFile(const QString& input,const QString& output,PreviewStepRunner);

bool needsLayerGeometry(const QString& manifest);
QJsonObject diskGuide(const sms::Image&,int frame,int count,const std::function<sms::Image(int)>&);