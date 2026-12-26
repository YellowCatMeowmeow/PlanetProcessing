#include "gradient_map_control.h"
#include <QtWidgets>
#include <QSaveFile>
#include "workspace_paths.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <utility>

namespace {
using Gradient=std::vector<solar::GradientStop>;
const std::array<std::pair<const char*,Gradient>,8> builtins{{
    {"Hα 四点橙金",solar::haFourPointGradient()},
    {"Hα 绛红橙金",solar::haCrimsonGradient()},
    {"Hα 羲和号风格",solar::xiheGradient()},
    {"Hα 橙红",solar::paletteGradient(solar::Palette::Halpha)},
    {"金黄白光",solar::paletteGradient(solar::Palette::Gold)},
    {"炽红日珥",solar::paletteGradient(solar::Palette::Red)},
    {"CaK 蓝紫",solar::paletteGradient(solar::Palette::CaK)},
    {"黑白灰度",solar::paletteGradient(solar::Palette::Mono)}}};

QJsonObject library(const QString& path){
    QFile file(path);
    return file.open(QIODevice::ReadOnly)&&file.size()<1024*1024?QJsonDocument::fromJson(file.readAll()).object():QJsonObject{};
}
bool writeJson(const QString& path,const QByteArray& json){
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly)&&file.write(json)==json.size()&&file.commit();
}
bool saveLibrary(const QString& path,const QJsonObject& records){
    return QDir().mkpath(QFileInfo(path).absolutePath())&&writeJson(path,QJsonDocument(records).toJson());
}
QColor swatch(const std::array<double,3>& color){return QColor::fromRgbF(color[0],color[1],color[2]);}
class PresetChoice final : public QComboBox {
public:
    std::function<void()> refresh;
    void showPopup() override{if(refresh)refresh();QComboBox::showPopup();}
};
}

class GradientMapControl::Ramp final : public QWidget {
public:
    explicit Ramp(GradientMapControl& panel):QWidget(&panel),host(panel){
        setFixedHeight(73);setMinimumWidth(185);setFocusPolicy(Qt::StrongFocus);
        setObjectName("gradientRamp");setAccessibleName("渐变色标与过渡中点");
        setToolTip("点色带下方新增色标。双击色标选色。拖动菱形调整过渡中点。");
    }
protected:
    void paintEvent(QPaintEvent*) override{
        QPainter paint(this);paint.setRenderHint(QPainter::Antialiasing);
        for(int x=0;x<=extent();++x){
            paint.setPen(swatch(solar::gradientColor(host.stops,double(x)/extent())));
            paint.drawLine(x+12,7,x+12,27);
        }
        paint.setPen(palette().color(QPalette::Mid));paint.drawRect(QRect(11,6,extent()+2,22));
        for(int i=0;i<int(host.stops.size());++i){
            const auto& stop=host.stops[i];const int x=at(stop.position);
            paint.setBrush(swatch(stop.color));
            paint.setPen(QPen(palette().color(i==host.selected?QPalette::Highlight:QPalette::Text),i==host.selected?2:1));
            paint.drawPolygon(QPolygon{QPoint(x,29),QPoint(x+6,36),QPoint(x+6,46),QPoint(x-6,46),QPoint(x-6,36)});
            if(i+1<int(host.stops.size())){
                const int mid=at(midPosition(i));
                paint.setPen(QPen(palette().color(QPalette::Text),1));
                paint.setBrush(palette().color(QPalette::Base));
                paint.drawPolygon(QPolygon{QPoint(mid,12),QPoint(mid+5,17),QPoint(mid,22),QPoint(mid-5,17)});
            }
        }
        paint.setPen(palette().color(QPalette::Text));
        for(int i=0;i<=4;++i){
            const int x=at(i*.25);
            paint.drawLine(x,52,x,55);
            paint.drawText(QRect(x-15,55,30,17),Qt::AlignCenter,QString::number(i*25)+"%");
        }
    }
    void mousePressEvent(QMouseEvent* event) override{
        if(event->button()!=Qt::LeftButton)return;
        setFocus();
        dragging=stopAt(event->position());
        isMid=false;
        if(dragging>=0){host.selected=dragging;host.sync();return;}
        if(event->position().y()>=8&&event->position().y()<=27){
            for(int i=0;i+1<int(host.stops.size());++i)if(std::abs(event->position().x()-at(midPosition(i)))<=7){
                dragging=i;isMid=true;host.selected=i;host.sync();return;
            }
        }
        if(event->position().y()<28||event->position().y()>51||host.stops.size()>=64)return;
        const auto value=coordinate(event->position().x());
        const auto next=std::lower_bound(host.stops.begin(),host.stops.end(),value,
            [](const auto& stop,double p){return stop.position<p;});
        if((next!=host.stops.end()&&next->position-value<.0001)||
           (next!=host.stops.begin()&&value-(next-1)->position<.0001))return;
        host.selected=int(next-host.stops.begin());dragging=host.selected;
        host.stops.insert(next,{value,solar::gradientColor(host.stops,value),.5});
        host.edited();
    }
    void mouseMoveEvent(QMouseEvent* event) override{
        if(dragging<0||!(event->buttons()&Qt::LeftButton))return;
        const double pos=coordinate(event->position().x());
        if(isMid){
            const auto a=host.stops[dragging].position,b=host.stops[dragging+1].position;
            host.moveMidpoint(dragging,(pos-a)/(b-a));
        }else if(event->position().y()<height()+10)host.moveStop(pos);
    }
    void mouseReleaseEvent(QMouseEvent* event) override{
        if(dragging>=0&&!isMid&&event->position().y()>=height()+10)host.eraseStop();
        dragging=-1;
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override{
        const int index=stopAt(event->position());
        if(index>=0){host.selected=index;host.pickColor();}
        dragging=-1;
    }
    void keyPressEvent(QKeyEvent* event) override{
        if(event->key()==Qt::Key_Delete){host.eraseStop();event->accept();}
        else QWidget::keyPressEvent(event);
    }
private:
    int extent() const{return std::max(1,width()-24);}
    int at(double x) const{return 12+qRound(x*extent());}
    double coordinate(double x) const{return std::clamp((x-12)/extent(),0.,1.);}
    double midPosition(int i) const{
        const auto& a=host.stops[i];
        return std::lerp(a.position,host.stops[i+1].position,a.midpoint);
    }
    int stopAt(QPointF pos) const{
        if(pos.y()<27||pos.y()>51)return -1;
        int best=-1;double distance=8;
        for(int i=0;i<int(host.stops.size());++i){
            const auto d=std::abs(pos.x()-at(host.stops[i].position));
            if(d<distance){best=i;distance=d;}
        }
        return best;
    }
    GradientMapControl& host;
    int dragging=-1;
    bool isMid=false;
};

GradientMapControl::GradientMapControl(QWidget* parent):QWidget(parent),stops(builtins.front().second){
    setObjectName("gradientMapControl");
    auto* column=new QVBoxLayout(this);column->setContentsMargins(0,0,0,0);column->setSpacing(4);
    auto* top=new QHBoxLayout;
    libraryPath=workspaceResource(this,"solar_gradients.json");
    auto* choices=new PresetChoice;presets=choices;presets->setObjectName("gradientPresets");
    choices->refresh=[this]{loadLibrary(presets->currentText());};
    presets->setAccessibleName("渐变预设");top->addWidget(presets,1);
    auto* save=new QPushButton("保存…");deletePreset=new QPushButton("删除预设");auto* transfer=new QToolButton;
    save->setToolTip("保存当前渐变为自定义预设");
    transfer->setText("导入/导出");transfer->setPopupMode(QToolButton::InstantPopup);
    auto* menu=new QMenu(transfer);transfer->setMenu(menu);
    auto* read=menu->addAction("导入渐变 JSON…");auto* write=menu->addAction("导出当前渐变 JSON…");
    for(auto* button:{static_cast<QWidget*>(save),static_cast<QWidget*>(deletePreset),static_cast<QWidget*>(transfer)})top->addWidget(button);
    column->addLayout(top);ramp=new Ramp(*this);column->addWidget(ramp);
    auto* bottom=new QHBoxLayout;column->addLayout(bottom);
    color=new QPushButton("颜色…");remove=new QPushButton("删除色标");auto* reverse=new QPushButton("翻转");
    bottom->addWidget(color);
    auto numeric=[&](const QString& label,double low,double high){
        auto* box=new QDoubleSpinBox;box->setRange(low,high);box->setDecimals(2);box->setKeyboardTracking(false);
        box->setSuffix("%");box->setAccessibleName(label);box->setToolTip(label);
        bottom->addWidget(new QLabel(label));bottom->addWidget(box);
        return box;
    };
    position=numeric("位置",0,100);midpoint=numeric("中点",5,95);
    bottom->addWidget(remove);bottom->addWidget(reverse);
    connect(color,&QPushButton::clicked,this,&GradientMapControl::pickColor);
    connect(remove,&QPushButton::clicked,this,&GradientMapControl::eraseStop);
    connect(position,&QDoubleSpinBox::valueChanged,this,[=](double p){moveStop(p/100);});
    connect(midpoint,&QDoubleSpinBox::valueChanged,this,[=](double p){moveMidpoint(selected,p/100);});
    connect(reverse,&QPushButton::clicked,this,[this]{
        auto reversed=stops;
        for(size_t i=0;i<stops.size();++i){
            const auto index=stops.size()-1-i;
            reversed[i]={1-stops[index].position,stops[index].color,index?1-stops[index-1].midpoint:.5};
        }
        selected=int(stops.size())-1-selected;stops=std::move(reversed);edited();
    });
    connect(presets,&QComboBox::activated,this,[this](int index){
        if(index<=0)return;
        const auto serialized=presets->itemData(index).toString();
        setValue(serialized);loadLibrary(presets->itemText(index));
    });
    connect(save,&QPushButton::clicked,this,[this]{
        bool ok=false;const auto name=QInputDialog::getText(this,"保存渐变预设","名称",QLineEdit::Normal,{},&ok).trimmed();
        if(!ok||name.isEmpty())return;
        for(const auto& item:builtins)if(name==QString::fromUtf8(item.first)){
            QMessageBox::warning(this,"保存渐变预设","请选择与内置预设不同的名称。");return;
        }
        auto records=library(libraryPath);
        if(records.contains(name)&&QMessageBox::question(this,"覆盖渐变预设","用当前渐变覆盖此预设？")!=QMessageBox::Yes)return;
        records[name]=QJsonDocument::fromJson(value().toUtf8()).array();
        if(saveLibrary(libraryPath,records))loadLibrary(name);else QMessageBox::warning(this,"保存渐变预设","无法写入渐变预设库。");
    });
    connect(deletePreset,&QPushButton::clicked,this,[this]{
        if(presets->currentIndex()<=int(builtins.size()))return;
        const auto name=presets->currentText();
        if(QMessageBox::question(this,"删除渐变预设","删除自定义预设「"+name+"」？")!=QMessageBox::Yes)return;
        auto records=library(libraryPath);records.remove(name);
        if(saveLibrary(libraryPath,records))loadLibrary();else QMessageBox::warning(this,"删除渐变预设","无法写入渐变预设库。");
    });
    connect(read,&QAction::triggered,this,[this]{
        const auto path=QFileDialog::getOpenFileName(this,"导入渐变",{},"渐变 (*.json)");
        if(path.isEmpty())return;
        QFile file(path);
        try{
            if(!file.open(QIODevice::ReadOnly)||file.size()>65536)throw std::runtime_error("invalid gradient file");
            const auto json=file.readAll();
            auto imported=solar::parseGradient(json.toStdString());
            const auto base=QFileInfo(path).completeBaseName();
            auto name=base;auto records=library(libraryPath);
            const auto exists=[&](const QString& candidate){
                return records.contains(candidate)||std::any_of(builtins.begin(),builtins.end(),
                    [&](const auto& item){return candidate==QString::fromUtf8(item.first);});
            };
            for(int index=2;exists(name);++index)name=base+" ("+QString::number(index)+")";
            records[name]=QJsonDocument::fromJson(json).array();
            if(!saveLibrary(libraryPath,records))throw std::runtime_error("cannot save imported preset");
            stops=std::move(imported);selected=0;edited();loadLibrary(name);
        }catch(const std::exception&){QMessageBox::warning(this,"导入渐变","文件不是有效的渐变色标列表。");}
    });
    connect(write,&QAction::triggered,this,[this]{
        const auto path=QFileDialog::getSaveFileName(this,"导出渐变","gradient.json","渐变 (*.json)");
        if(!path.isEmpty()&&!writeJson(path,value().toUtf8()))QMessageBox::warning(this,"导出渐变","无法写入文件。");
    });
    loadLibrary(QString::fromUtf8(builtins.front().first));sync();
}

QString GradientMapControl::value() const{return QString::fromStdString(solar::gradientJson(stops));}

void GradientMapControl::setValue(const QString& json){
    try{
        auto parsed=json.isEmpty()?solar::paletteGradient(solar::Palette::Halpha):solar::parseGradient(json.toStdString());
        if(solar::gradientJson(parsed)==solar::gradientJson(stops))return;
        stops=std::move(parsed);selected=0;edited();
    }catch(const std::exception&){return;}
}
void GradientMapControl::loadLibrary(const QString& name){
    const QSignalBlocker block(presets);
    presets->clear();presets->addItem("当前渐变");
    for(const auto& item:builtins)
        presets->addItem(QString::fromUtf8(item.first),QString::fromStdString(solar::gradientJson(item.second)));
    const auto records=library(libraryPath);
    for(auto it=records.begin();it!=records.end();++it){
        const auto json=QJsonDocument(it.value().toArray()).toJson(QJsonDocument::Compact);
        try{solar::parseGradient(json.toStdString());presets->addItem(it.key(),QString::fromUtf8(json));}
        catch(const std::exception&){}
    }
    presets->setCurrentIndex(std::max(0,presets->findText(name)));
    deletePreset->setEnabled(presets->currentIndex()>int(builtins.size()));
}
void GradientMapControl::sync(){
    const auto& stop=stops[selected];
    const QSignalBlocker a(position),b(midpoint);
    position->setValue(100*stop.position);midpoint->setValue(100*stop.midpoint);
    midpoint->setEnabled(selected+1<int(stops.size()));remove->setEnabled(stops.size()>2);
    color->setIcon([&]{QPixmap icon(14,14);icon.fill(swatch(stop.color));return QIcon(icon);}());
    ramp->update();
}
void GradientMapControl::edited(){
    const int index=presets->findData(value());
    presets->setCurrentIndex(std::max(index,0));
    deletePreset->setEnabled(index>int(builtins.size()));
    sync();emit valueChanged();
}
void GradientMapControl::pickColor(){
    const auto picked=QColorDialog::getColor(swatch(stops[selected].color),this,"选取渐变色");
    if(picked.isValid()){stops[selected].color={picked.redF(),picked.greenF(),picked.blueF()};edited();}
}
void GradientMapControl::eraseStop(){
    if(stops.size()<=2)return;
    stops.erase(stops.begin()+selected);selected=std::min(selected,int(stops.size())-1);edited();
}
void GradientMapControl::moveStop(double value){
    const auto lo=selected?stops[selected-1].position+.000101:0.;
    const auto hi=selected+1<int(stops.size())?stops[selected+1].position-.000101:1.;
    if(lo>hi){sync();return;}
    const auto next=std::clamp(value,lo,hi);
    if(next!=stops[selected].position){stops[selected].position=next;edited();}else sync();
}
void GradientMapControl::moveMidpoint(int segment,double value){
    if(segment<0||segment+1>=int(stops.size()))return;
    const auto next=std::clamp(value,.05,.95);
    if(next!=stops[segment].midpoint){stops[segment].midpoint=next;edited();}else sync();
}
