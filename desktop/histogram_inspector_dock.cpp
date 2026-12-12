
#include "histogram_inspector_dock.h"
#include "workspace.h"
#include "statistics_panel.h"
#include "preview_client.h"
#include <QtWidgets>
HistogramInspectorDock::HistogramInspectorDock(Workspace& host){
    auto* box=new QVBoxLayout(this);
    auto* title=new QLabel("请打开素材");box->addWidget(title);
    auto* stats=new StatisticsPanel;box->addWidget(stats,1);
    auto* label=new QLabel("将鼠标移到画面上查看邻域读数");label->setWordWrap(true);label->setObjectName("probeText");box->addWidget(label);
    auto* radius=new QSpinBox;radius->setRange(0,64);radius->setValue(2);radius->setPrefix("像素探针半径  ");box->addWidget(radius);
    auto* cancel=new QPushButton("取消统计");box->addWidget(cancel);
    auto* service=new PreviewClient(this);
    auto token=std::make_shared<QString>(),probe=std::make_shared<QString>();
    auto query=[](QMdiSubWindow* w){
        QJsonObject q{{"path",w->property("asset").toString()},{"frame",qMax(0,w->property("displayedFrame").toInt()-1)},{"raw_sequence",true}};
        if(w->property("manifest").isValid())q["manifest"]=QJsonObject::fromVariantMap(w->property("manifest").toMap());
        return q;
    };
    auto refresh=[=,&host,this]{
        service->cancel(*token);service->cancel(*probe);label->clear();
        auto* w=host.currentDocument();stats->setRecord({});
        if(!w||!isVisible()){title->setText("请打开素材");return;}
        title->setText(w->windowTitle()+" · 全图精确统计");
        auto q=query(w);q["op"]=q.contains("manifest")?"compose_layers":"preview";q["statistics"]=true;q["max_size"]=16;
        *token=service->send(q,[=](QJsonObject reply){if(reply["ok"].toBool())stats->setRecord(reply["statistics"].toObject());else title->setText("统计暂不可用");});
    };
    connect(cancel,&QPushButton::clicked,this,[=]{service->cancel(*token);title->setText("已停止统计");});
    stats->resetRegion=refresh;
    auto* changed=new QTimer(this);changed->setSingleShot(true);changed->setInterval(100);connect(changed,&QTimer::timeout,this,refresh);
    connect(&host,&Workspace::documentPixelsChanged,this,[changed]{changed->start();});
    connect(&host,&Workspace::assetSelectionChanged,this,refresh);
    auto* visibility=new QTimer(this);connect(visibility,&QTimer::timeout,this,[this,refresh]{
        if(property("wasVisible").toBool()!=isVisible()){setProperty("wasVisible",isVisible());refresh();}
    });visibility->start(250);
    connect(&host,&Workspace::probeChanged,this,[=,this,&host](QMdiSubWindow* doc,QPoint pos){
        if(!isVisible()||doc!=host.currentDocument())return;
        service->cancel(*probe);auto req=query(doc);req["op"]="inspect";req["kind"]="pixel";req["x"]=pos.x();req["y"]=pos.y();req["radius"]=radius->value();
        *probe=service->send(req,[=](QJsonObject r){
            if(!r["ok"].toBool())return;
            label->setText(QString("(%1, %2) · %3 像素\n线性均值 %4 · 16 位 ADU %5 · SNR %6")
                .arg(pos.x()).arg(pos.y()).arg(r["samples"].toInt()).arg(r["linear"].toObject()["l"].toDouble(),0,'g',6)
                .arg(r["adu16"].toObject()["l"].toInt()).arg(r["snr"].isDouble()?QString::number(r["snr"].toDouble(),'f',2):"—"));
        });
    });
}