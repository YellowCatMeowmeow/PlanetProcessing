#include "workspace.h"
#include "asset_input.h"
#include "process_drag.h"
#include <QtWidgets>
#include <limits>

namespace {
class ProfileChart final:public QWidget{
public:
    ProfileChart(const QJsonArray& rows,const QStringList& planes,QWidget* parent):QWidget(parent){
        setMinimumHeight(140);setObjectName("profileChart");
        for(const auto& key:planes){
            QPolygonF line;
            for(auto item:rows){
                const auto row=item.toObject();const double x=row["distance"].toDouble(),v=row[key].toDouble();
                line<<QPointF(x,v);low=std::min(low,v);high=std::max(high,v);
            }
            curves<<line;
        }
        length=curves.first().last().x();
    }
protected:
    void paintEvent(QPaintEvent*) override{
        QPainter painter(this);painter.setRenderHint(QPainter::Antialiasing);
        const auto base=palette().color(QPalette::Base),ink=palette().color(QPalette::Text);
        painter.fillRect(rect(),base);painter.setPen(ink);
        const auto label=[&](double v){return QString::number(v,'g',5);};
        const int margin=std::max(fontMetrics().horizontalAdvance(label(high)),fontMetrics().horizontalAdvance(label(low)))+12;
        const QRectF plot=QRectF(rect()).adjusted(margin,12,-12,-26);
        if(plot.width()<=0||plot.height()<=0)return;
        painter.drawLine(plot.bottomLeft(),plot.bottomRight());painter.drawLine(plot.topLeft(),plot.bottomLeft());
        painter.drawText(QPointF(3,plot.top()+fontMetrics().ascent()/2),label(high));
        painter.drawText(QPointF(3,plot.bottom()),label(low));
        painter.drawText(QPointF(plot.left(),height()-4),"0 px");
        const auto end=label(length)+" px";painter.drawText(QPointF(plot.right()-fontMetrics().horizontalAdvance(end),height()-4),end);
        const bool dark=base.lightness()<128;
        const QColor colors[]={dark?QColor("#ff888c"):QColor("#9c2630"),dark?QColor("#76da94"):QColor("#15703a"),dark?QColor("#89bbff"):QColor("#2159a8")};
        for(qsizetype c=0;c<curves.size();++c){
            QPolygonF line;
            for(QPointF point:curves[c])line<<QPointF(plot.left()+point.x()/length*plot.width(),high==low?plot.center().y():plot.bottom()-(point.y()-low)/(high-low)*plot.height());
            painter.setPen(QPen(curves.size()==1?ink:colors[c],1.5));painter.drawPolyline(line);
        }
    }
private:
    QVector<QPolygonF> curves;double length=0,low=std::numeric_limits<double>::max(),high=std::numeric_limits<double>::lowest();
};
}

void Workspace::showMeasurementTable(const QString& path){
    for(auto* w:workspaceWindows())if(w->property("measurementPath")==path){activateDocument(w);return;}
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)){note(file.errorString());return;}
    const auto data=QJsonDocument::fromJson(file.readAll()).object();
    const bool drift=data["format"]=="planetprocessing-drift-1",track=drift&&data["kind"]=="track";
    const bool offset=data["format"]=="planetprocessing-offset-1";
    const bool latitude=data["format"]=="planetprocessing-latitude-1",distance=data["format"]=="planetprocessing-distance-1";
    const bool rate=data["format"]=="planetprocessing-rate-1";
    const bool geometry=data["format"]=="planetprocessing-disk-calibration/1";
    const bool single=offset||latitude||distance||rate||geometry;
    const bool profile=data["format"]=="planetprocessing-profile-1";
    const auto channels=single?QJsonArray{data}:data[(drift||profile)?"rows":"channels"].toArray();
    if(channels.isEmpty()||(!drift&&!profile&&channels.size()!=1&&channels.size()!=3)||
       (profile&&(channels.size()<2||channels.size()>4096||channels.last().toObject()["distance"].toDouble()<=0))){
        note("无法读取测量记录  "+path);return;
    }
    const bool background=path.endsWith(".background.json",Qt::CaseInsensitive);
    const QString title=geometry?"盘面定标":profile?"两点间强度剖面":rate?"经度漂移与风速换算":latitude?"行星纬度换算":distance?"两点球面距离":offset?"卫星相对位置测量":drift?"经度漂移测量":background?"背景梯度测量":"双图差异测量";
    auto* pane=new QWidget;auto* box=new QVBoxLayout(pane);
    auto* caption=new QLabel(background?QString("%1 个背景取样框   ·   %2").arg(data["samples"].toArray().size()).arg(data["mode"].toString()):
        QString("参考图像  %1\n每通道 %2 个线性像素，统计量使用输入减去参考的原始差值。").arg(QFileInfo(data["reference"].toString()).fileName()).arg(data["samples_per_channel"].toInteger()));
    if(drift){
        QString summary=data["target"].toString()+" · 经度系统 "+data["system"].toString();
        if(track)summary+=QString("    拟合漂移 %1 °/日").arg(data["degrees_per_day"].toDouble(),0,'g',7);
        if(data["kind"]=="pair")summary+=QString("    图像间隔 %1 小时").arg(data["hours"].toDouble(),0,'g',7);
        caption->setText(summary);
    }
    if(offset)caption->setText(QString("参考点 (%1, %2)    卫星 (%3, %4)    像元尺度 %5 角秒/px")
        .arg(data["x1"].toDouble()).arg(data["y1"].toDouble()).arg(data["x2"].toDouble()).arg(data["y2"].toDouble()).arg(data["arcsec_per_pixel"].toDouble()));
    if(latitude)caption->setText("旋转椭球表面    北纬为正");
    if(profile)caption->setText(QString("剖面长 %1 px，共 %2 点。纵轴为线性像素强度。").arg(data["length_px"].toDouble(),0,'g',7).arg(channels.size()));
    if(rate)caption->setText(QString("地理纬度 %1°    经度系统周期 %2 h    经度递增方向：%3")
        .arg(data["latitude"].toDouble()).arg(data["reference_hours"].toDouble()).arg(data["longitude_positive"]=="prograde"?"顺自转":"逆自转"));
    if(distance)caption->setText(QString("起点 (%1°, %2°)    终点 (%3°, %4°)    纬度、经度").arg(data["lat1"].toDouble()).arg(data["lon1"].toDouble()).arg(data["lat2"].toDouble()).arg(data["lon2"].toDouble()));
    if(geometry){
        QStringList summary{data["body"].toString(),data["utc"].toString(),QFileInfo(data["source"].toString()).fileName()};
        summary.removeAll(QString{});
        if(data["axis_source"]=="cloud-belts")summary<<"轴线取自木星云带，北端按相机方向选取";
        if(data["axis_source"]=="camera-fallback")summary<<"云带证据不足，使用相机方向";
        if(data["grid_spacing_deg"].toDouble()>0)
            summary<<QString("%1，间隔 %2°").arg(data["grid_reference"]=="planetographic"?"观测时刻经纬网":"相对盘心经纬网")
                .arg(data["grid_spacing_deg"].toDouble());
        caption->setText(summary.join(" · "));
    }
    caption->setTextFormat(Qt::PlainText);caption->setWordWrap(true);box->addWidget(caption);
    QStringList columns{"通道"},keys;
    if(profile){
        const bool mono=data["planes"].toInt()==1;
        const QStringList planes=mono?QStringList{"mono"}:QStringList{"r","g","b"};
        columns=QStringList{"距起点（px）","X（px）","Y（px）"}+(mono?QStringList{"单色强度"}:QStringList{"R","G","B"});
        keys=QStringList{"distance","x","y"}+planes;
        box->addWidget(new ProfileChart(channels,planes,pane),1);
    }else if(geometry){
        columns={"圆心 X","圆心 Y","赤道半径 px","极半径 px","北向角 °","B₀ °","尺度 ″/px"};
        keys={"cx","cy","equatorial_radius_px","apparent_polar_radius_px","north_clockwise_deg","disk_center_latitude_deg","arcsec_per_px"};
    }else if(latitude){columns={"极半径 / 赤道半径","行星地理纬度（°）","行星地心纬度（°）"};keys={"polar_ratio","planetographic_deg","planetocentric_deg"};}
    else if(rate){columns={"经度漂移（°/日）","顺自转相对风速（m/s）","特征恒星周期（h）","纬圈半径（km）"};keys={"degrees_per_day","prograde_m_s","sidereal_hours","parallel_radius_km"};}
    else if(distance){columns={"中心角（°）","参考球半径（km）","大圆弧长（km）"};keys={"angular_distance_deg","reference_radius_km","arc_km"};}
    else if(offset){columns={"东向偏移（″）","北向偏移（″）","角距离（″）","位置角（北向东，°）"};keys={"east_arcsec","north_arcsec","separation_arcsec","position_angle_deg"};}
    else if(track){columns={"距参考时刻（h）","实测经度（°）","连续经度（°）","拟合经度（°）","残差（°）"};keys={"hours","longitude","unwrapped","fitted","residual"};}
    else if(drift){columns={"纬度（°）","漂移（°/日）","位移（°）","相关系数","观测对数","标准差（°/日）"};keys={"latitude","degrees_per_day","delta_deg","correlation","count","sd"};}
    else if(background){
        columns<< "中心背景"<<"X 斜率 / px"<<"Y 斜率 / px"<<"取样 RMS"<<"目标背景";
        keys<<"center"<<"slope_x_per_pixel"<<"slope_y_per_pixel"<<"sample_rms"<<"target";
    }else{
        columns<<"有符号均值"<<"绝对差均值"<<"均方根"<<"最大绝对差";
        keys<<"mean_signed"<<"mean_absolute"<<"rms"<<"max_absolute";
    }
    auto* table=new QTableWidget(int(channels.size()),int(columns.size()));table->setObjectName("measurementTable");
    table->setHorizontalHeaderLabels(columns);table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);table->horizontalHeader()->setStretchLastSection(true);
    table->verticalHeader()->hide();box->addWidget(table,1);
    QStringList rows{columns.join('\t')};
    for(int c=0;c<channels.size();++c){
        QStringList row;
        const auto values=channels[c].toObject();
        if(!drift&&!single&&!profile)row<< (channels.size()==1?QString("单色"):QStringList{"R","G","B"}[c]);
        for(const auto& key:keys){const auto value=values.value(key);row<<(value.isDouble()?QString::number(value.toDouble(),'g',9):QString("—"));}
        for(int i=0;i<row.size();++i)table->setItem(c,i,new QTableWidgetItem(row[i]));
        rows<<row.join('\t');
    }
    auto* actions=new QHBoxLayout;box->addLayout(actions);
    if(drift){
        auto* handle=new ProcessHandle(pane);actions->addWidget(handle);
        QStringList targets{"drift-chart"};if(data["kind"]=="pair")targets<<"drift-average";
        handle->setToolTip(targets.size()==2?"拖到经度漂移纬度图或多次观测平均窗口":"拖到经度漂移纬度图窗口");
        handle->snapshot=[=]{return new ParameterDrop(handle,targets,{{"report",path}});};
    }
    if(drift&&!track){
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        auto* use=new QPushButton("换算选中纬带的风速与周期");use->setObjectName("convertDriftRow");actions->addWidget(use);
        auto valid=[=]{const auto i=table->currentRow();use->setEnabled(i>=0&&channels[i].toObject()["latitude"].isDouble()&&channels[i].toObject()["degrees_per_day"].isDouble());};
        connect(table,&QTableWidget::itemSelectionChanged,pane,valid);valid();
        connect(use,&QPushButton::clicked,pane,[=,this]{
            const auto row=channels[table->currentRow()].toObject();const auto body=data["target"].toString(),system=data["system"].toString();
            const QMap<QString,double> rotations{{"I",877.90003539},{"II",870.27003539},{"III",870.536}};
            const bool jupiter=body=="木星"||body=="Jupiter";
            const QMap<QString,QPair<double,double>> radii{{"木星",{71492,66854}},{"土星",{60268,54364}},{"火星",{3396.19,3376.2}}};
            const auto radiiKm=radii.value(jupiter?QString("木星"):body);
            const auto sign=data["longitude_positive"].toString();
            const bool west=sign=="retrograde"||(sign.isEmpty()&&jupiter&&rotations.contains(system));
            QVariantMap args{{"target",body},{"system",system},{"latitude",row["latitude"].toDouble()},{"value",row["degrees_per_day"].toDouble()},
                {"direction",west?"逆自转（木星西经）":sign=="prograde"?"顺自转":"待确认"},{"equator-km",radiiKm.first},
                {"polar-ratio",radiiKm.first?radiiKm.second/radiiKm.first:0.},{"reference-hours",jupiter&&rotations.contains(system)?8640./rotations[system]:0.}};
            for(const auto& [key,field]:QList<QPair<QString,QString>>{{"reference_hours","reference-hours"},{"equator_km","equator-km"},{"polar_ratio","polar-ratio"}})
                if(data[key].isDouble()&&data[key].toDouble()>0)args[field]=data[key].toDouble();
            auto source=path.chopped(QString(".drift.json").size());
            if(!isImage(source))source=data["first"].toString();
            auto* w=openTool(*findTool("longitude-rate"),args,source);
            w->findChild<AssetInput*>("input")->setPath(source,true);
        });
    }
    if(geometry&&isImage(data["source"].toString())){
        for(const auto& id:{QString("panel-psf"),QString("satellite-offset")}){
            auto* use=new QPushButton(id=="panel-psf"?"用于衍射 PSF":"用于卫星测量");actions->addWidget(use);
            connect(use,&QPushButton::clicked,pane,[=,this]{
                auto* w=openLibraryTool(*findTool(id),data["source"].toString());
                if(auto* adopt=w->findChild<QPushButton*>("adoptDiskScale"))adopt->click();
            });
        }
    }
    if(geometry&&data["equatorial_radius_px"].toDouble()>0){
        auto* handle=new ProcessHandle(pane);actions->addWidget(handle);
        handle->setToolTip("拖到行星测量、圆柱投影或自转校正窗口，沿用盘面参数");
        const double radius=data["equatorial_radius_px"].toDouble();
        QVariantMap params{{"geometry-mode","manual"},{"cx",data["cx"].toDouble()},{"cy",data["cy"].toDouble()},{"radius",radius},
            {"ratio",data["apparent_polar_radius_px"].toDouble()/radius},{"pa",data["north_clockwise_deg"].toDouble()},
            {"latitude",data["disk_center_latitude_deg"].toDouble()}};
        if(data["central_meridian_west_deg"].isDouble())params["meridian"]=data["central_meridian_west_deg"].toDouble();
        handle->snapshot=[=]{return new ParameterDrop(handle,{"disk-calibration","diskgrid","diskmap","derotate","derotate-rgb","derotate-stack"},params);};
    }
    actions->addStretch();auto* copy=new QPushButton("复制测量表");actions->addWidget(copy);
    connect(copy,&QPushButton::clicked,pane,[rows]{QApplication::clipboard()->setText(rows.join('\n'));});
    auto* w=addWorkspaceWindow(pane);w->setAttribute(Qt::WA_DeleteOnClose);w->setProperty("measurementPath",path);
    w->setWindowTitle(title+" · "+QFileInfo(path).completeBaseName());w->resize(610,profile?450:275);w->show();
}
