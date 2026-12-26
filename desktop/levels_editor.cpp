#include "levels_editor.h"
#include "parameter_control.h"
#include "preview_client.h"
#include <QtWidgets>
#include <array>
#include <cmath>

// The triangles, number boxes and serialized process fields share one value.
class LevelsEditor::Strip final : public QWidget {
public:
    QVector<double> bins;
    Strip(bool output,double scale,const std::array<ParameterControl*,5>& fields,QWidget* parent)
        :QWidget(parent),out(output),range(scale){
        setFixedHeight(out?31:88);setMinimumWidth(250);
        setObjectName(out?"outputLevelsStrip":"inputLevelsStrip");
        setMouseTracking(true);
        setToolTip(out?"拖动黑白三角调整输出范围，可交换两端反相。":"拖动黑场、灰场和白场三角。直方图按对数显示。");
        for(size_t i=0;i<fields.size();++i){
            controls[i]=fields[i]->findChild<QDoubleSpinBox*>();
            connect(fields[i],&ParameterControl::valueChanged,this,[this]{update();});
        }
    }
    void paintEvent(QPaintEvent*) override{
        QPainter p(this);
        const QRect graph(8,1,width()-16,height()-16);
        if(out){
            QLinearGradient ramp(graph.topLeft(),graph.topRight());
            ramp.setColorAt(0,Qt::black);ramp.setColorAt(1,Qt::white);
            p.fillRect(graph,ramp);
        }else{
            p.fillRect(graph,QColor(22,31,43));
            p.setPen(QColor(50,63,80));
            for(int i=1;i<4;i++){
                const int x=at(i*.25);p.drawLine(x,graph.top(),x,graph.bottom());
            }
            if(!bins.isEmpty()){
                const double peak=std::max(1.,*std::max_element(bins.cbegin(),bins.cend()));
                p.setPen(Qt::NoPen);p.setBrush(QColor(138,181,210));
                for(int i=0;i<bins.size();++i){
                    int x=at(double(i)/bins.size()),end=at(double(i+1)/bins.size());
                    const int h=qRound((graph.height()-1)*bins[i]/peak);
                    p.drawRect(x,graph.bottom()+1-h,std::max(1,end-x),h);
                }
            }
            const double a=pos(0),b=pos(2);
            if(a<b){
                QPainterPath curve;
                for(int i=0;i<graph.width();++i){
                    const double t=std::clamp((double(i)/(graph.width()-1)-a)/(b-a),0.,1.);
                    const auto v=std::lerp(pos(3),pos(4),std::pow(t,1./controls[1]->value()));
                    QPointF point(graph.left()+i,graph.bottom()-v*(graph.height()-1));
                    if(i)curve.lineTo(point);else curve.moveTo(point);
                }
                p.setRenderHint(QPainter::Antialiasing);p.setPen(QPen(QColor(255,184,82),1.5));
                p.setBrush(Qt::NoBrush);p.drawPath(curve);
            }else{
                p.setPen(QColor(255,163,132));p.drawText(graph,Qt::AlignCenter,"输入白场必须大于黑场");
            }
        }
        p.setRenderHint(QPainter::Antialiasing);
        for(int i=out?3:0;i<(out?5:3);i++){
            const int x=at(pos(i)),y=graph.bottom()+1;
            const QColor c=i==1?Qt::gray:i==0||i==3?Qt::black:Qt::white;
            p.setPen(QPen(i==active?QColor(255,158,36):QColor(125,131,138),1.4));p.setBrush(c);
            p.drawPolygon(QPolygon{{x,y},{x-6,y+10},{x+6,y+10}});
        }
    }
    void mousePressEvent(QMouseEvent* e) override{
        if(e->button()!=Qt::LeftButton)return;
        active=nearest(e->position().x());drag(e->position().x());
    }
    void mouseMoveEvent(QMouseEvent* e) override{
        if(active>=0&&(e->buttons()&Qt::LeftButton))drag(e->position().x());
        else setCursor(Qt::SizeHorCursor);
    }
    void mouseReleaseEvent(QMouseEvent*) override{active=-1;update();}
private:
    bool out;
    double range;
    std::array<QDoubleSpinBox*,5> controls;
    int active=-1;
    int at(double v)const{return 8+qRound(v*(width()-17));}
    double pos(int i)const{
        if(i!=1)return controls[i]->value()/range;
        return std::lerp(pos(0),pos(2),std::pow(.5,controls[1]->value()));
    }
    int nearest(double x)const{
        int best=out?3:0;
        for(int i=best+1;i<(out?5:3);++i)
            if(std::abs(x-at(pos(i)))<=std::abs(x-at(pos(best))))best=i;
        return best;
    }
    void drag(double x){
        const double v=std::clamp((x-8)/(width()-17),0.,1.);
        const double gap=range>1?1.:.0001;
        double level=v*range;
        if(active==0)level=std::min(level,pos(2)*range-gap);
        if(active==2)level=std::max(level,pos(0)*range+gap);
        if(active==1){
            if(pos(2)<=pos(0))return;
            level=-std::log2(std::clamp((v-pos(0))/(pos(2)-pos(0)),.0001,.9999));
        }
        controls[active]->setValue(level);update();
    }
};

LevelsEditor::LevelsEditor(const QMap<QString,ParameterControl*>& fields,bool mapping,PreviewClient* service,QWidget* parent)
    :QWidget(parent),client(service){
    setObjectName(mapping?"gradientLevels":"toneLevels");
    const auto key=mapping?QString("map-"):QString();
    const double scale=mapping?255:1;
    const std::array<ParameterControl*,5> fieldsInOrder{fields[key+"black"],fields[key+"gamma"],fields[key+"white"],
        fields[key+"out-black"],fields[key+"out-white"]};
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,2,0,3);layout->setSpacing(3);
    auto* title=new QHBoxLayout;layout->addLayout(title);
    title->addWidget(new QLabel(mapping?"上色色阶 · 0–255":"色阶 · 0–1"));
    caption=new QLabel;title->addWidget(caption,1,Qt::AlignCenter);
    if(mapping){
        match=new QPushButton("匹配日面");match->setObjectName("matchSolarDisk");
        match->setEnabled(false);title->addWidget(match);
        match->setToolTip("按当前帧估计日面亮度，重设上色色阶。暗片调中间调，亮片降低输出白场。整段共用。");
        auto* adaptive=fields["map-adapt"];
        auto* reference=fields["map-reference"];
        reference->setParent(this);
        reference->hide();
        adaptive->findChild<QCheckBox*>()->setText("日面自适应");
        adaptive->setToolTip("只测量日轮内侧的亮度分布。单张图像独立匹配，延时使用参考帧锁定整段配色。");
        auto* row=new QHBoxLayout;layout->addLayout(row);
        row->addWidget(adaptive);
        capture=new QPushButton("以当前日面为基准");
        capture->setObjectName("captureDiskTones");
        capture->setToolTip("记录上色前的日面暗部、中间调和亮部，保留当前色标与色阶。用步骤预设或程序预设一起保存。");
        row->addWidget(capture);
        auto* report=new QLabel;
        report->setObjectName("diskToneReport");
        row->addWidget(report,1);
        updateTones=[this,adaptive,reference,report]{
            const bool on=adaptive->value()=="1";
            auto target=QJsonDocument::fromJson(reference->value().toByteArray()).array();
            match->setVisible(!on);
            capture->setEnabled(tones.size()==3);
            auto mid=[](const QJsonArray& a){return QString::number(255*a.at(1).toDouble(),'f',1);};
            if(!property("histogramReady").toBool())report->setText("等待测光");
            else if(tones.isEmpty())report->setText(on?"未识别完整日面，沿用色阶":"未识别完整日面");
            else if(on&&target.size()!=3)report->setText("请先设定基准");
            else report->setText(on?"中位 "+mid(tones)+" → "+mid(target):"日面中位 "+mid(tones));
            report->setToolTip("日轮半径 82% 以内的第 10、50、90 百分位。直方图显示匹配前的原始亮度。");
        };
        connect(adaptive,&ParameterControl::valueChanged,this,updateTones);
        connect(reference,&ParameterControl::valueChanged,this,updateTones);
        connect(capture,&QPushButton::clicked,this,[this,adaptive,reference]{
            if(tones.size()!=3)return;
            reference->setValue(QString::fromUtf8(QJsonDocument(tones).toJson(QJsonDocument::Compact)));
            adaptive->setValue("1");
        });
        updateTones();
        connect(match,&QPushButton::clicked,this,[this,fieldsInOrder]{
            // Fit just this representative frame. Keep the shadow floor at zero
            // and avoid amplifying low-level noise in very dim captures.
            constexpr double target=.38;
            if(!(diskLevel>0&&diskLevel<1))return;
            const double gamma=std::clamp(std::log(diskLevel)/std::log(target),1.,2.);
            const int white=qRound(255*std::min(1.,target/diskLevel));
            const std::array<double,5> values{0,gamma,255,0,double(white)};
            for(size_t i=0;i<values.size();++i)fieldsInOrder[i]->setValue(values[i]);
        });
    }
    auto* reset=new QPushButton("重置色阶");reset->setObjectName("resetLevels");title->addWidget(reset);
    connect(reset,&QPushButton::clicked,this,[fieldsInOrder,scale]{
        const std::array<double,5> defaults{0,1,scale,0,scale};
        for(size_t i=0;i<defaults.size();++i)fieldsInOrder[i]->setValue(defaults[i]);
    });
    auto row=[&](bool output){
        auto* strip=new Strip(output,scale,fieldsInOrder,this);layout->addWidget(strip);
        if(mapping){
            auto* boxes=new QHBoxLayout;layout->addLayout(boxes);
            const std::array<const char*,5> labels{"输入黑场","中间调 γ","输入白场","输出黑场","输出白场"};
            for(int i=output?3:0;i<(output?5:3);++i){
                if(i>(output?3:0))boxes->addStretch();
                auto* c=fieldsInOrder[i];
                c->findChild<QSlider*>()->hide();
                auto* spin=c->findChild<QDoubleSpinBox*>();spin->setMinimumWidth(60);
                c->layout()->setContentsMargins(0,0,0,0);
                boxes->addWidget(new QLabel(QString::fromUtf8(labels[i])));boxes->addWidget(c);
            }
        }
        return strip;
    };
    input=row(false);row(true);
    delay=new QTimer(this);delay->setSingleShot(true);delay->setInterval(180);
    connect(delay,&QTimer::timeout,this,&LevelsEditor::query);
}
void LevelsEditor::showEvent(QShowEvent*){refresh();}
void LevelsEditor::hideEvent(QHideEvent*){delay->stop();client->cancel(token);token.clear();}
void LevelsEditor::refresh(){
    if(!isVisible())return;
    client->cancel(token);token.clear();delay->start();
    setProperty("histogramReady",false);
    tones={};
    if(updateTones)updateTones();
    if(match)match->setEnabled(false);
    input->bins.clear();input->update();caption->setText("读取直方图…");
}
void LevelsEditor::query(){
    if(!source||!isVisible())return;
    auto request=source();
    if(request["path"].toString().isEmpty()){caption->setText("请选择素材");return;}
    const int frame=request["frame"].toInt();
    const auto channel=request.take("histChannel").toString();
    request["op"]="preview";request["statistics"]=true;request["max_size"]=16;
    if(match)request["disk_tones"]=true;
    token=client->send(request,[self=QPointer<LevelsEditor>(this),frame,channel](QJsonObject response){
        if(!self)return;
        self->token.clear();
        for(auto c:response["statistics"].toObject()["channels"].toArray()){
            const auto band=c.toObject();
            if(band["id"].toString()!=channel)continue;
            const auto counts=band["bins"].toArray();
            for(auto count:counts)self->input->bins.append(std::log1p(count.toDouble()));
            if(self->match&&counts.size()==256){
                // Exclude the sky floor and saturated pixels from the disk median.
                double total=0;
                for(int i=8;i<255;++i)total+=counts[i].toDouble();
                double remaining=total*.5;
                for(int i=8;i<255&&total>0;++i){
                    remaining-=counts[i].toDouble();
                    if(remaining<=0){
                        self->diskLevel=(i+.5)/256.;
                        self->match->setEnabled(true);
                        break;
                    }
                }
            }
        }
        const bool ok=!self->input->bins.isEmpty();
        self->setProperty("histogramReady",ok);
        self->tones=response["disk_tones"].toArray();
        if(self->updateTones)self->updateTones();
        self->caption->setText(ok?QString("第 %1 帧 · %2 直方图").arg(frame+1).arg(channel):"直方图不可用");
        self->caption->setToolTip(response["error"].toString());
        self->input->update();
    });
}
