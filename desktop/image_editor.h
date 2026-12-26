#pragma once
#include "catalog.h"
#include <QPointer>
#include <QSplitter>
#include <functional>

class AssetInput;
class QLabel;
class PreviewClient;
class QTimer;

// A recipe step uses the same parameter form as a standalone process instance.
struct ImageStepForm {
    AssetInput* input;
    std::function<void(QString)> pickRegion;
    QWidget* widget=nullptr;
    std::function<QVariantMap()> values;
};

class EditorSplit final : public QSplitter {
public:
    EditorSplit();
protected:
    void resizeEvent(QResizeEvent*) override;
};

class KernelView final : public QWidget {
public:
    explicit KernelView(PreviewClient*);
    ~KernelView() override;
    void request(const QString& source,const Tool*,const QVariantMap&,bool bypassed=false);
private:
    QPointer<PreviewClient> service;
    QLabel *image,*caption;
    QTimer* delay;
    QString path,requestId,state;
    QVariantMap parameters;
    void render();
};
