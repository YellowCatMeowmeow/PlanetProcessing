#include "workspace.h"
#include "workspace_state.h"
#include "parameter_control.h"
#include "job_progress.h"
#include "observing.h"
#include <QtWidgets>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace {
using namespace pp::observing;

QString utcText(const QDateTime& utc){return utc.isValid()?utc.toUTC().toString(Qt::ISODate):QString{};}

QTableWidget* observingTable(const QStringList& headers,QWidget* parent){
    auto* table=new QTableWidget(0,int(headers.size()),parent);
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    return table;
}

void writeRows(QTableWidget* table,const QVector<QStringList>& rows){
    QSignalBlocker guard(table);
    table->setUpdatesEnabled(false);
    table->setRowCount(int(rows.size()));
    for(int i=0;i<rows.size();++i)for(int j=0;j<rows[i].size();++j)
        table->setItem(i,j,new QTableWidgetItem(rows[i][j]));
    if(!rows.isEmpty())table->selectRow(0);
    table->setUpdatesEnabled(true);
}

bool exportCsv(QWidget* pane,const QString& suggested,const QStringList& columns,const QVector<QStringList>& rows,QString& error){
    const auto path=QFileDialog::getSaveFileName(pane,"导出 CSV",suggested,"CSV (*.csv)");
    if(path.isEmpty())return false;
    QSaveFile file(path);
    if(!file.open(QIODevice::WriteOnly)){error=file.errorString();return false;}
    QByteArray bytes=QByteArray::fromHex("efbbbf");
    auto add=[&](QStringList cells){
        for(auto& cell:cells){cell.replace('"',"\"\"");cell.prepend('"');cell.append('"');}
        bytes+=cells.join(',').toUtf8()+"\r\n";
    };
    add(columns);for(const auto& row:rows)add(row);
    if(file.write(bytes)!=bytes.size()||!file.commit()){error=file.errorString();return false;}
    return true;
}

class DiskSketch final : public QWidget{
public:
    using QWidget::QWidget;
    Disk disk;
    QString body;
    QVector<Feature> features;
    QVector<Satellite> satellites;
    int selected=-1;
    bool available=false,satelliteScale=false,grid=true;
protected:
    void paintEvent(QPaintEvent*) override{
        QPainter p(this);p.fillRect(rect(),QColor("#151e2a"));p.setRenderHint(QPainter::Antialiasing);
        if(!available){
            p.setPen(QColor("#c9d7e2"));p.drawText(rect(),Qt::AlignCenter,"此天体提供坐标目录");return;
        }
        const auto center=QPointF(width()/2.,height()/2.);
        double span=body=="Saturn"?2.5:body=="Uranus"?2.2:1.20;
        if(satelliteScale)for(const auto& m:satellites)span=std::max(span,std::abs(m.x)+2.5);
        const double r=std::max(1.,std::min(width()/(2*span+1.),height()/(body=="Saturn"?3.5:2.35)));
        const auto xy=[&](QPointF uv){return center+QPointF(r*uv.x(),-r*uv.y());};
        const QRectF ellipse(center.x()-r,center.y()-r*disk.aspect,2*r,2*r*disk.aspect);
        const auto aspect=std::abs(std::sin(disk.latitude*std::acos(-1.)/180));
        const auto annulus=[&](double inner,double outer,QColor color,bool front){
            p.save();
            const bool lower=front==(disk.latitude>=0);
            p.setClipRect(lower?QRectF(0,center.y(),width(),height()-center.y()):QRectF(0,0,width(),center.y()));
            QPainterPath path;
            for(double scale:{inner,outer})path.addEllipse(center,r*scale,r*scale*std::max(.009,aspect));
            p.fillPath(path,color);p.restore();
        };
        const auto rings=[&](bool front){
            if(body=="Saturn"){
                annulus(1.24,1.52,QColor("#6e6557"),front);
                annulus(1.52,1.95,QColor("#c3b28f"),front);
                annulus(2.02,2.27,QColor("#a79c87"),front);
            }else if(body=="Uranus")annulus(1.95,2.05,QColor("#58656c"),front);
        };
        rings(false);
        p.setPen(QColor("#a2bccc"));p.setBrush(body=="Sun"?QColor("#d5a345"):QColor("#596d82"));p.drawEllipse(ellipse);
        if(disk.phase>1&&r>5){
            const double rad=std::acos(-1.)/180, direction=(disk.sunAngle-disk.poleAngle)*rad;
            const double sx=-std::sin(direction)*std::sin(disk.phase*rad),sy=std::cos(direction)*std::sin(disk.phase*rad);
            const double sz=std::cos(disk.phase*rad);
            const int size=std::clamp(qRound(2*r),16,480);
            QImage shade(size,size,QImage::Format_ARGB32_Premultiplied);shade.fill(Qt::transparent);
            for(int y=0;y<size;++y)for(int x=0;x<size;++x){
                const double u=(2*x+1.)/size-1,v=1-(2*y+1.)/size,d2=1-u*u-v*v;
                if(d2>0&&sx*u+sy*v+sz*std::sqrt(d2)<0)shade.setPixelColor(x,y,QColor(14,23,35,210));
            }
            p.drawImage(ellipse,shade);
        }
        rings(true);
        auto line=[&](const Feature& feature,QColor color,double thickness){
            QPainterPath path;bool continuing=false;
            auto point=feature;
            for(const auto& coordinate:feature.outline){
                point.east=coordinate.x();point.latitude=coordinate.y();
                bool visible=false;const auto loc=xy(project(point,disk,&visible));
                if(!visible){continuing=false;continue;}
                if(continuing)path.lineTo(loc);else path.moveTo(loc);
                continuing=true;
            }
            p.setPen(QPen(color,thickness));p.setBrush(Qt::NoBrush);p.drawPath(path);
        };
        if(grid&&r>15){
            for(int lat:{-60,-30,0,30,60}){
                Feature f;
                for(int lon=0;lon<=360;lon+=3)f.outline.append({double(lon),double(lat)});
                line(f,QColor(196,215,226,62),1);
            }
            for(int lon=0;lon<360;lon+=30){
                Feature f;
                for(int lat=-90;lat<=90;lat+=3)f.outline.append({double(lon),double(lat)});
                line(f,QColor(196,215,226,62),1);
            }
        }
        for(const auto& f:features)if(!f.outline.isEmpty())line(f,QColor("#8ad3c3"),1.3);
        if(selected>=0&&selected<features.size()){
            const auto& f=features[selected];
            if(!f.outline.isEmpty())line(f,QColor("#ffd280"),2);
            if(f.positioned){
                bool visible=false;const auto point=xy(project(f,disk,&visible));
                if(visible){
                    p.setBrush(Qt::NoBrush);p.setPen(QPen(QColor("#ffd280"),2));p.drawEllipse(point,5,5);
                    p.drawText(QPointF(std::clamp(point.x()+8.,5.,double(width()-155)),std::clamp(point.y(),17.,double(height()-7))),f.name);
                }
            }
        }
        for(const auto& m:satellites){
            if(m.hasShadow){p.setPen(Qt::NoPen);p.setBrush(Qt::black);p.drawEllipse(xy(m.shadow),std::max(2.,r*m.radius),std::max(2.,r*m.radius));}
            const auto point=xy({m.x,m.y});
            if(!rect().contains(point.toPoint()))continue;
            p.setPen(m.visible&&m.illuminated?QColor("#f4dc9d"):QColor("#8b9bac"));
            p.setBrush(m.visible&&m.illuminated?QBrush(QColor("#f4dc9d")):QBrush(Qt::NoBrush));
            p.drawEllipse(point,std::max(3.,m.radius*r),std::max(3.,m.radius*r));
            if(satelliteScale)p.drawText(point+QPointF(4,-7),m.name);
        }
        p.setPen(QColor("#c9d7e2"));
        p.drawText(QRect(8,4,width()-16,22),Qt::AlignLeft,"盘面北向上 · 盘面东向左");
        if(satelliteScale)p.drawText(QRect(8,height()-26,width()-16,22),Qt::AlignLeft,"卫星标记已放大 · 位置以星历表为准");
    }
};

QDateTime inputUtc(const QVariantMap& preset){
    const auto configured=QDateTime::fromString(preset.value("utc").toString().left(19)+"Z",Qt::ISODate);
    return configured.isValid()?configured:QDateTime::currentDateTimeUtc();
}
struct PlanResult {QVector<Event> events;QString error;};
}

QMdiSubWindow* Workspace::openObserving(const Tool& tool,const QVariantMap& preset,const QString& target){
    using namespace pp::observing;
    const bool planning=tool.id=="observation-planner",satellite=tool.id=="satellite-view";
    auto* pane=new QWidget;
    auto* layout=new QVBoxLayout(pane);
    auto* form=new QFormLayout;layout->addLayout(form);
    auto* body=new QComboBox;body->setObjectName("observingBody");
    const auto ids=satellite?satelliteBodies():planning?bodies():featureBodies();
    for(const auto& id:ids)body->addItem(bodyLabel(id),id);
    const auto asset=target.isEmpty()?selectedAsset():target;
    auto seed=preset;
    if(const auto* doc=assetWindow(asset)){
        if(!seed.contains("utc"))seed["utc"]=doc->property("frameUtc");
        if(!seed.contains("body"))seed["body"]=observationBody(doc->property("observedObject").toString()+" "+asset);
    }
    const int bodyIndex=body->findData(seed.value("body"));
    if(bodyIndex>=0)body->setCurrentIndex(bodyIndex);
    else body->setCurrentIndex(body->findData(planning?"Jupiter":satellite?"Jupiter":"Moon"));
    form->addRow("天体",body);
    auto* utc=new QDateTimeEdit;utc->setTimeZone(QTimeZone::utc());utc->setDisplayFormat("yyyy-MM-dd HH:mm:ss");
    utc->setCalendarPopup(true);utc->setDateTime(inputUtc(seed));utc->setObjectName("observingUtc");
    form->addRow(planning?"开始 UTC":"观测 UTC",utc);
    auto* station=new QWidget(pane);auto* coordinates=new QHBoxLayout(station);coordinates->setContentsMargins(0,0,0,0);
    auto* lon=new ParameterControl({"longitude","东经（°）",0.,-180,180,4},seed.value("longitude",settings.value("observing/longitude",0)),station);
    auto* lat=new ParameterControl({"latitude","北纬（°）",0.,-90,90,4},seed.value("latitude",settings.value("observing/latitude",0)),station);
    auto* height=new ParameterControl({"height","海拔（m）",0.,-500,10000},seed.value("height",settings.value("observing/height",0)),station);
    coordinates->addWidget(new QLabel("东经"));coordinates->addWidget(lon,1);
    coordinates->addWidget(new QLabel("北纬"));coordinates->addWidget(lat,1);
    coordinates->addWidget(new QLabel("海拔 m"));coordinates->addWidget(height,1);
    auto* saveSite=new QPushButton("保存观测站");coordinates->addWidget(saveSite);
    connect(saveSite,&QPushButton::clicked,pane,[=,this]{
        settings.setValue("observing/longitude",lon->value());settings.setValue("observing/latitude",lat->value());
        settings.setValue("observing/height",height->value());note("已保存观测站");
    });
    form->addRow("观测站",station);
    const auto site=[=]{return Site{lon->value().toDouble(),lat->value().toDouble(),height->value().toDouble()};};
    const auto capture=[=]{
        return QVariantMap{{"body",body->currentData()},{"utc",utcText(utc->dateTime())},
            {"longitude",lon->value()},{"latitude",lat->value()},{"height",height->value()}};
    };
    auto* state=new QLabel;state->setTextFormat(Qt::PlainText);state->setWordWrap(true);
    auto* doc=addWorkspaceWindow(pane);doc->setAttribute(Qt::WA_DeleteOnClose);doc->setWindowTitle(tool.name);
    auto rows=std::make_shared<QVector<QStringList>>();
    auto* buttons=new QHBoxLayout;
    auto* csv=new QPushButton("导出 CSV…");csv->setEnabled(false);
    QStringList columns;
    if(planning){
        auto* mode=new QComboBox;mode->setObjectName("observingMode");
        mode->addItems({"升起、上中天与落下","曙暮光","月相","日月食与行星凌日","卫星过盘、掩食与影过盘"});
        mode->setCurrentIndex(std::clamp(seed.value("mode",0).toInt(),0,4));form->addRow("天象",mode);
        auto* end=new QDateTimeEdit;end->setTimeZone(QTimeZone::utc());end->setDisplayFormat(utc->displayFormat());
        end->setCalendarPopup(true);end->setObjectName("observingEnd");
        const auto saved=QDateTime::fromString(seed.value("end").toString(),Qt::ISODate);
        end->setDateTime(saved.isValid()?saved:utc->dateTime().addDays(2));form->addRow("结束 UTC",end);
        columns={"开始 UTC","时刻 / 食甚 UTC","结束 UTC","目标","天象","说明"};
        auto* table=observingTable(columns,pane);table->setObjectName("observingEvents");layout->addWidget(table,1);
        auto* progress=new ProgressPanel(pane);layout->addWidget(progress);
        auto* stop=new QPushButton("停止");stop->setEnabled(false);
        auto* run=new QPushButton("搜索");run->setObjectName("observingRun");
        buttons->addWidget(csv);buttons->addStretch();buttons->addWidget(stop);buttons->addWidget(run);
        auto isCanceled=std::make_shared<std::atomic_bool>(false);
        auto submitted=std::make_shared<QVariantMap>();
        auto* task=new QFutureWatcher<PlanResult>(pane);
        connect(pane,&QObject::destroyed,[isCanceled]{*isCanceled=true;});
        connect(stop,&QPushButton::clicked,pane,[=]{*isCanceled=true;});
        connect(mode,&QComboBox::currentIndexChanged,pane,[=](int index){
            body->setEnabled(index==0||index==4);
            if(index==4&&!satelliteBodies().contains(body->currentData().toString()))body->setCurrentIndex(body->findData("Jupiter"));
        });
        body->setEnabled(mode->currentIndex()==0||mode->currentIndex()==4);
        if(mode->currentIndex()==4&&!satelliteBodies().contains(body->currentData().toString()))body->setCurrentIndex(body->findData("Jupiter"));
        connect(run,&QPushButton::clicked,pane,[=]{
            const auto first=utc->dateTime(),last=end->dateTime();
            const auto target=body->currentData().toString();const auto location=site();const auto planMode=Plan(mode->currentIndex());
            *submitted=capture();(*submitted)["mode"]=mode->currentIndex();
            run->setEnabled(false);stop->setEnabled(true);progress->start();*isCanceled=false;csv->setEnabled(false);
            state->setText("正在计算天象…");
            auto counts=std::make_shared<std::atomic<quint64>>(0);
            auto* timer=new QTimer(task);timer->setInterval(200);
            connect(timer,&QTimer::timeout,pane,[=]{
                const auto n=counts->load();progress->updateProgress({"搜索天象",n>>32,n&0xffffffff});
            });
            connect(task,&QFutureWatcherBase::finished,timer,&QObject::deleteLater);
            timer->start();
            task->setFuture(QtConcurrent::run([=]{
                try{return PlanResult{plan(planMode,target,first,last,location,[=](int done,int total){
                    *counts=(quint64(done)<<32)|quint32(total);return !*isCanceled;
                }),{}};}
                catch(const std::exception& e){return PlanResult{{},QString::fromUtf8(e.what())};}
            }));
        });
        auto events=std::make_shared<QVector<Event>>();
        connect(task,&QFutureWatcherBase::finished,pane,[=]{
            const auto result=task->result();*events=result.events;rows->clear();
            for(const auto& event:*events)rows->append({utcText(event.start),utcText(event.peak),utcText(event.end),event.target,event.kind,event.details});
            writeRows(table,*rows);csv->setEnabled(!rows->isEmpty());run->setEnabled(true);stop->setEnabled(false);
            progress->finish(result.error.isEmpty(),*isCanceled);
            state->setText(result.error.isEmpty()?QString("找到 %1 项天象 · 双击记录查看星历").arg(rows->size()):result.error);
        });
        connect(table,&QTableWidget::cellDoubleClicked,pane,[=,this](int row,int){
            if(row<0||row>=events->size())return;
            const auto ev=events->at(row);
            auto params=*submitted;
            params["utc"]=utcText(ev.peak.isValid()?ev.peak:ev.start);
            if(params["mode"].toInt()==4){openTool(*findTool("satellite-view"),params);return;}
            if(params["mode"].toInt()==1||ev.target=="太阳"||ev.kind=="行星凌日")params["body"]="Sun";
            else if(ev.target=="月球")params["body"]="Moon";
            openEphemeris(params);
        });
        new FormState(doc,tool.id,[=]{auto p=capture();p["end"]=utcText(end->dateTime());p["mode"]=mode->currentIndex();return p;});
        doc->resize(850,543);
    }else{
        auto* sketch=new DiskSketch(pane);sketch->setMinimumSize(290,250);sketch->satelliteScale=satellite;
        auto* split=new QSplitter(pane);split->addWidget(sketch);layout->addWidget(split,1);
        auto* information=new QWidget;auto* right=new QVBoxLayout(information);right->setContentsMargins(4,0,0,0);
        auto* search=new QLineEdit;search->setPlaceholderText("搜索名称、类型或来源");search->setObjectName("observingFeatureSearch");
        if(!satellite)right->addWidget(search);else search->hide();
        columns=satellite?QStringList{"卫星","盘面西向 R","盘面北向 R","朝向地球 R","状态"}:
                          QStringList{"标准名称","类型","经度（东为正）","纬度（北为正）","直径 km","来源"};
        auto* table=observingTable(columns,pane);table->setObjectName(satellite?"observingMoons":"observingFeatures");
        right->addWidget(table,1);split->addWidget(information);split->setStretchFactor(0,2);split->setStretchFactor(1,3);
        auto* overlay=new QCheckBox("经纬网");overlay->setChecked(seed.value("grid",true).toBool());
        auto* regions=new QPushButton("导入 NOAA 活动区…");
        auto* stepBack=new QPushButton("-1 小时");auto* stepForward=new QPushButton("+1 小时");
        buttons->addWidget(overlay);buttons->addWidget(regions);buttons->addStretch();
        buttons->addWidget(stepBack);buttons->addWidget(stepForward);buttons->addWidget(csv);
        const auto solar=std::make_shared<QVector<Feature>>();
        auto update=[=]{
            const auto id=body->currentData().toString();const auto moment=utc->dateTime();
            sketch->available=bodies().contains(id);sketch->body=id;sketch->features.clear();sketch->satellites.clear();
            sketch->selected=-1;sketch->grid=overlay->isChecked();rows->clear();
            regions->setVisible(!satellite&&id=="Sun");
            QString detail;
            try{
                if(sketch->available){
                    sketch->disk=disk(id,moment,site());const auto& d=sketch->disk;
                    detail=QString("视直径 %1″ · P %2° · B₀ %3° · 照明 %4% · 视高度 %5°")
                        .arg(d.diameter,0,'f',2).arg(d.poleAngle,0,'f',2).arg(d.latitude,0,'f',2).arg(100*d.light,0,'f',1).arg(d.altitude,0,'f',1);
                    if(satellite){
                        sketch->satellites=satellites(id,moment,site());
                        for(const auto& m:sketch->satellites){
                            QStringList status;
                            if(!m.visible)status<<"被掩";if(!m.illuminated)status<<"在行星影中";if(m.hasShadow)status<<"影过盘";
                            rows->append({m.name,QString::number(m.x,'f',3),QString::number(m.y,'f',3),QString::number(m.front,'f',3),status.isEmpty()?"可见":status.join("、")});
                        }
                        detail+=" · 卫星位置为地心几何";
                    }
                }
                if(!satellite){
                    auto records=features(id,moment);
                    if(id=="Sun")records+=*solar;
                    const auto query=search->text().trimmed();
                    for(const auto& f:records){
                        if(!query.isEmpty()&&!(f.name+" "+f.type+" "+f.source).contains(query,Qt::CaseInsensitive))continue;
                        sketch->features.append(f);
                        const double east=std::remainder(f.east,360.);
                        rows->append({f.name,f.type,f.positioned?QString::number(east,'f',3):QString(),
                            f.positioned||f.type=="parallel"?QString::number(f.latitude,'f',3):QString(),
                            f.diameter>0?QString::number(f.diameter,'f',2):QString(),f.source});
                    }
                    detail+=QString(" · %1 项特征").arg(rows->size());
                    if(id=="Sun"&&solar->isEmpty())detail+=" · 可导入同日 NOAA SRS 活动区";
                }
            }catch(const std::exception& e){sketch->available=false;detail=QString::fromUtf8(e.what());}
            writeRows(table,*rows);sketch->selected=satellite?-1:table->currentRow();sketch->update();
            csv->setEnabled(!rows->isEmpty());state->setText(detail.trimmed());
        };
        auto* delay=new QTimer(pane);delay->setSingleShot(true);delay->setInterval(65);
        connect(delay,&QTimer::timeout,pane,update);
        const auto schedule=[=]{delay->start();};
        connect(body,&QComboBox::currentIndexChanged,pane,schedule);
        connect(utc,&QDateTimeEdit::dateTimeChanged,pane,schedule);
        for(auto* control:{lon,lat,height})connect(control,&ParameterControl::valueChanged,pane,schedule);
        connect(search,&QLineEdit::textChanged,pane,schedule);
        connect(overlay,&QCheckBox::toggled,pane,schedule);
        connect(stepBack,&QPushButton::clicked,pane,[=]{utc->setDateTime(utc->dateTime().addSecs(-3600));});
        connect(stepForward,&QPushButton::clicked,pane,[=]{utc->setDateTime(utc->dateTime().addSecs(3600));});
        connect(table,&QTableWidget::currentCellChanged,pane,[=](int row,int,int,int){sketch->selected=satellite?-1:row;sketch->update();});
        connect(regions,&QPushButton::clicked,pane,[=]{
            const auto path=QFileDialog::getOpenFileName(pane,"导入观测日 NOAA SRS 公报",{},"文本公报 (*.txt *.srs);;所有文件 (*)");
            if(path.isEmpty())return;
            QFile file(path);
            if(!file.open(QIODevice::ReadOnly)||file.size()>1024*1024){state->setText("无法读取 NOAA SRS 公报");return;}
            const auto parsed=solarRegions(file.readAll());
            if(parsed.isEmpty()){state->setText("公报第 I 节没有可投影的活动区");return;}
            *solar=parsed;update();
        });
        new FormState(doc,tool.id,[=]{auto p=capture();p["grid"]=overlay->isChecked();return p;});
        doc->resize(982,553);schedule();
    }
    connect(csv,&QPushButton::clicked,pane,[=]{
        QString error;exportCsv(pane,tool.id+".csv",columns,*rows,error);
        if(!error.isEmpty())state->setText(error);
    });
    layout->addWidget(state);layout->addLayout(buttons);
    doc->show();return doc;
}
