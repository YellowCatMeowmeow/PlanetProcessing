#include "statistics_panel.h"
#include <QtWidgets>
#include <cmath>

namespace {
// The graph and filled histogram follow the PlanetCapture HistogramWidget.
// Counts come from linear processing pixels and can exceed 32 bits.
class HistogramPlot final : public QWidget {
public:
    QVector<QPair<QJsonArray,QColor>> series;
    bool logarithmic=true;
    HistogramPlot(){setMinimumHeight(68);setMaximumHeight(112);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);}
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);painter.fillRect(rect(),palette().color(QPalette::Base));
        const QRect graph=rect().adjusted(8,5,-8,-17);
        painter.setPen(palette().color(QPalette::Mid));painter.drawRect(graph);
        for(int division=1;division<4;++division){
            const int x=graph.left()+graph.width()*division/4;painter.drawLine(x,graph.top(),x,graph.bottom());
        }
        double maximum=0;
        for(const auto& [bins,_]:series)
            for(const auto bin:bins)maximum=std::max(maximum,bin.toDouble());
        if(maximum>0){
            painter.setRenderHint(QPainter::Antialiasing);
            const int fillAlpha=series.size()>1?46:88;
            for(const auto& [bins,color]:series){
                if(bins.isEmpty())continue;
                QPainterPath path;path.moveTo(graph.left(),graph.bottom());
                for(int i=0;i<bins.size();++i){
                    const auto x=graph.left()+(graph.width()-1)*double(i)/255.;
                    const auto value=bins[i].toDouble();
                    const auto fraction=logarithmic?std::log1p(value)/std::log1p(maximum):value/maximum;
                    path.lineTo(x,graph.bottom()-fraction*(graph.height()-1));
                }
                path.lineTo(graph.right(),graph.bottom());path.closeSubpath();
                QColor fill=color;fill.setAlpha(fillAlpha);
                painter.fillPath(path,fill);
                painter.setPen(QPen(color,1.5));
                painter.drawPath(path);
            }
        }
        painter.setPen(palette().color(QPalette::Text));
        painter.drawText(graph.left(),height()-3,"0");painter.drawText(graph.right()-8,height()-3,"1");
    }
};
}
StatisticsPanel::StatisticsPanel(){
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,1,0,0);layout->setSpacing(2);
    auto* row=new QHBoxLayout;layout->addLayout(row);
    selection=new QComboBox;selection->setObjectName("statisticsChannel");row->addWidget(selection);
    auto* rgbOverlay=new QCheckBox("RGB 叠加");rgbOverlay->setObjectName("statisticsRgbOverlay");
    rgbOverlay->setToolTip("同时叠加显示红、绿、蓝三通道直方图");rgbOverlay->hide();row->addWidget(rgbOverlay);
    auto* log=new QCheckBox("对数纵轴");log->setChecked(true);row->addWidget(log);
    auto* hint=new QLabel("Shift + 拖动选区");row->addWidget(hint);row->addStretch();
    auto* reset=new QPushButton("全图");reset->setObjectName("statisticsReset");row->addWidget(reset);
    auto* plot=new HistogramPlot;layout->addWidget(plot);
    auto* summary=new QLabel;summary->setWordWrap(true);summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    summary->setObjectName("statisticsSummary");layout->addWidget(summary);
    refresh=[=,this]{
        const auto bands=record["channels"].toArray();const int index=selection->currentIndex();
        const bool hasRgb=bands.size()==4;
        rgbOverlay->setVisible(hasRgb);
        if(index<0||index>=bands.size()){
            plot->series.clear();plot->update();summary->setText("正在读取线性像素…");return;
        }
        const auto band=bands[index].toObject();
        const QColor colors[]={QColor("#49d5c5"),QColor("#f4978c"),QColor("#73d58e"),QColor("#85b9ff")};
        plot->series.clear();
        if(hasRgb&&rgbOverlay->isChecked()){
            for(int c=1;c<=3;++c)plot->series.append({bands[c].toObject()["bins"].toArray(),colors[c]});
        }else{
            plot->series.append({band["bins"].toArray(),colors[std::clamp(index,0,3)]});
        }
        plot->logarithmic=log->isChecked();
        plot->update();
        const auto n=record["samples"].toInteger();
        const auto text=QString("(%1, %2)  ·  %3 × %4  ·  %5 像素\n最小 %6    最大 %7    均值 %8    标准差 %9\n≤ 0  %10%     ≥ 1  %11%")
            .arg(record["x"].toInt()).arg(record["y"].toInt()).arg(record["width"].toInt()).arg(record["height"].toInt()).arg(n)
            .arg(band["min"].toDouble(),0,'g',6).arg(band["max"].toDouble(),0,'g',6).arg(band["mean"].toDouble(),0,'g',6)
            .arg(band["sigma"].toDouble(),0,'g',5).arg(100.*band["black"].toDouble()/n,0,'f',3).arg(100.*band["white"].toDouble()/n,0,'f',3);
        summary->setText(text);
    };
    connect(selection,&QComboBox::currentIndexChanged,this,[this]{refresh();});
    connect(rgbOverlay,&QCheckBox::toggled,this,[this]{refresh();});
    connect(log,&QCheckBox::toggled,this,[this]{refresh();});
    connect(reset,&QPushButton::clicked,this,[this]{if(resetRegion)resetRegion();});
}
void StatisticsPanel::setRecord(QJsonObject info){
    record=std::move(info);const auto current=selection->currentData();
    const QSignalBlocker blocker(selection);selection->clear();
    static const QMap<QString,QString> labels{{"L","亮度"},{"R","红"},{"G","绿"},{"B","蓝"}};
    for(auto band:record["channels"].toArray()){
        const auto id=band.toObject()["id"].toString();selection->addItem(labels.value(id,id),id);
    }
    selection->setCurrentIndex(std::max(0,selection->findData(current)));refresh();
}
