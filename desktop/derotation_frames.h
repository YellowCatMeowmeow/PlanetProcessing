#pragma once
#include <QString>
#include <functional>

class QWidget;
class AssetInput;
class ParameterControl;
QWidget* createDerotationFrames(AssetInput*,ParameterControl* weights,ParameterControl* reference,
                                std::function<void(const QString&)> preview);
