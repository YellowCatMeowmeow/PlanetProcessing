#include "parameter_compare.h"
#include "compare_view.h"
#include "script_workflow.h"
#include "solar_programs.h"
#include "workspace.h"
#include <QtWidgets>

namespace {
QVariantList comparisonSteps(const Tool& tool,QVariantMap p,QString& problem){
    QVector<ProcessStep> steps;
    if(tool.id=="script-solar-timelapse"){
        p["enable-geometry"]="0";
        steps=solarPreviewStages({&tool,p});
    }else if(tool.id=="process-container"){
        if(!p.value("bypass").toBool())steps=activeSteps(p.value("steps").toList());
    }else steps.append(ProcessStep{&tool,p});
    QVariantList result;
    for(const auto& step:steps){
        if(step.tool->engine!=Engine::Image||step.tool->input!=Input::Image){
            problem="请先旁路需要整段序列的步骤，再比较单帧效果。";break;
        }
        QVariantMap values;
        for(const auto& f:step.tool->fields)values[f.key]=step.values.value(f.key,f.initial).toString();
        result<<QVariantMap{{"id",step.tool->command},{"values",values}};
    }
    return result;
}
}

QWidget* parameterCompare(QWidget* parent,Workspace& host,const Tool& tool,
                          std::function<QString()> source,std::function<QVariantMap()> read,
                          std::function<void(QVariantMap)> write){
    const bool solar=tool.id=="script-solar-timelapse";
    auto* button=new QToolButton(parent);button->setObjectName("parameterCompare");
    button->setText("存 A");button->setPopupMode(QToolButton::MenuButtonPopup);
    auto* menu=new QMenu(button);button->setMenu(menu);
    auto* pin=menu->addAction("固定当前参数为 A");pin->setObjectName("pinVariant");
    auto* compare=menu->addAction("与当前 B 对比…");compare->setEnabled(false);
    auto* clear=menu->addAction("清除 A");clear->setEnabled(false);
    auto saved=std::make_shared<QVariantMap>();
    auto snapshot=[=]{
        auto p=read();
        if(solar)p.removeIf([](auto it){int page=solarScriptPage(it.key());return page<3||page>5;});
        return p;
    };
    button->setToolTip("固定当前参数为 A，再调节参数并点击 A/B 对比");
    QObject::connect(pin,&QAction::triggered,parent,[=]{
        *saved=snapshot();compare->setEnabled(true);clear->setEnabled(true);
        button->setText("A/B");button->setToolTip("对比固定的 A 和当前的 B。下拉菜单可更新 A。");
    });
    QObject::connect(clear,&QAction::triggered,parent,[=]{
        saved->clear();compare->setEnabled(false);clear->setEnabled(false);
        button->setText("存 A");button->setToolTip("固定当前参数为 A");
    });
    QObject::connect(button,&QToolButton::clicked,parent,[=]{(compare->isEnabled()?compare:pin)->trigger();});
    QObject::connect(compare,&QAction::triggered,parent,[=,&host,&tool]{
        auto path=source();
        if(path.isEmpty()){QMessageBox::information(parent,"参数对比","请先选择一幅图像或序列。");return;}
        QVariantMap manifest;int frame=1;
        if(auto* w=host.currentDocument();w&&w->property("asset")==path){
            manifest=w->property("manifest").toMap();
            if(auto* n=w->findChild<QSpinBox*>("frameNumber"))frame=n->value();
        }
        if(solar)frame=read().value("reference",1).toInt();
        QVariantList rows;
        const auto a=*saved,b=snapshot();
        for(const auto& p:{a,b}){
            QString problem;
            auto effects=comparisonSteps(tool,p,problem);
            if(!problem.isEmpty()){QMessageBox::information(parent,"参数对比",problem);return;}
            rows<<QVariantMap{{"alias",rows.isEmpty()?"已固定":"当前参数"},{"path",path},{"manifest",manifest},
                              {"representativeFrame",frame},{"solar",solar},{"steps",effects}};
        }
        auto* dialog=new QDialog(parent);dialog->setObjectName("parameterVariants");
        dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setWindowTitle("参数对比 · "+tool.name);
        auto* box=new QVBoxLayout(dialog);
        box->addWidget(new QLabel(QString("第 %1 帧   ·   Shift 拖选放大同一区域   ·   滚轮缩放   ·   空格暂停闪烁").arg(frame)));
        auto* view=new CompareView(rows,true);box->addWidget(view,1);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");
        if(solar)box->addWidget(new QLabel("对比代表帧的曲线、细节和上色。采用参数会保留当前筛帧、稳像、几何与导出设置。"));
        box->addWidget(buttons);
        auto* acceptA=buttons->addButton("采用 A",QDialogButtonBox::ActionRole);
        auto* acceptB=buttons->addButton("采用 B",QDialogButtonBox::ActionRole);
        acceptA->setObjectName("useVariantA");acceptB->setObjectName("useVariantB");
        view->readyChanged=[=](bool ready){acceptA->setEnabled(ready);acceptB->setEnabled(ready);};
        view->readyChanged(false);
        QObject::connect(acceptA,&QPushButton::clicked,dialog,[=]{write(a);dialog->accept();});
        QObject::connect(acceptB,&QPushButton::clicked,dialog,&QDialog::accept);
        QObject::connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
        dialog->resize(1024,720);dialog->open();
    });
    return button;
}
