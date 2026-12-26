#pragma once
#include <QJsonObject>
#include <QJsonArray>
#include <QMap>
#include <QWidget>
#include <functional>

class ParameterControl;
class PreviewClient;
class QLabel;
class QPushButton;
class QTimer;

class LevelsEditor final : public QWidget {
public:
    LevelsEditor(const QMap<QString,ParameterControl*>& fields,bool mapping,PreviewClient* service,QWidget* parent);
    std::function<QJsonObject()> source;
    void refresh();
protected:
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
private:
    class Strip;
    Strip* input;
    QLabel* caption;
    QPushButton* match=nullptr;
    QPushButton* capture=nullptr;
    QJsonArray tones;
    std::function<void()> updateTones;
    double diskLevel=0;
    QTimer* delay;
    PreviewClient* client;
    QString token;
    void query();
};
