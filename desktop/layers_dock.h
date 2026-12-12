#pragma once
#include "layer_stack.h"
#include "workspace_state.h"
#include <QPointer>
class Workspace;
class QListWidget;
class QComboBox;
class QLabel;
class QSpinBox;
class QSlider;
class LayersDock final : public QWidget {
public:
    explicit LayersDock(Workspace&);
    void refresh();
    void addAdjustment(AssetWindow*,const Tool&,QVariantMap,bool edit=false);
    void apply(AssetWindow*,QVariantMap preset);
    void loadRepresentative(QString path,QVariantMap recipe,std::function<void(QVariantMap)>,bool prepared=false);
    QVariantMap recipe(QString name={}) const;
    void showPresets();
private:
    Workspace& host;
    QLabel *title,*message;
    QListWidget* list;
    QComboBox *blend,*view;
    QSpinBox* opacity;
    QSlider* slider;
    QWidget *properties,*actions;
    QPointer<AssetWindow> current;
    QPointer<QWidget> overlay;
    QMap<QString,std::function<void(QVariantMap)>> bindings;
    bool updating=false;
    void controls();
    void update(QString key,QVariant value,bool continuous=false);
    void write(QVariantList,QString id,QString title,bool continuous=false);
    void editAdjustment(AssetWindow*,QVariantMap);
    void menu();
    void merge(int action);
    void maskTools();
    void drawMask();
    int index()const;
};
