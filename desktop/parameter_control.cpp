#include "parameter_control.h"
#include "gradient_map_control.h"
#include <QEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QtWidgets>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <algorithm>
#include <cmath>

namespace {
// Prevent mouse-wheel scrolling over a form's QScrollArea from accidentally
// changing unfocused sliders, spin boxes, or combo boxes.
class UnfocusedWheelFilter final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Wheel) {
            if (auto* w = qobject_cast<QWidget*>(watched); w && !w->hasFocus()) {
                event->ignore();
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }
};
void guardUnfocusedWheel(QWidget* widget) {
    widget->setFocusPolicy(Qt::StrongFocus);
    widget->installEventFilter(new UnfocusedWheelFilter(widget));
}
using CurvePoints=QList<QPair<double,double>>;
CurvePoints readCurve(const QString& json){
    CurvePoints result;
    for(const auto& node:QJsonDocument::fromJson(json.toUtf8()).array()){
        const auto pair=node.toArray();
        if(pair.size()==2&&pair[0].isDouble()&&pair[1].isDouble())result.append({pair[0].toDouble(),pair[1].toDouble()});
    }
    std::sort(result.begin(),result.end());
    return result;
}
QString writeCurve(const CurvePoints& points){
    if(points.size()<2||points.front().first!=0||points.back().first!=1)return {};
    QJsonArray result;
    double previous=-1;
    for(const auto& [x,y]:points){
        if(x<=previous||y<0||y>1)return {};
        result.append(QJsonArray{x,y});previous=x;
    }
    return QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
}
class ToneCurveCanvas final : public QWidget {
public:
    CurvePoints points;
    std::function<void(const CurvePoints&)> edited;
    std::function<void()> selectionChanged;
    ToneCurveCanvas(QWidget* parent=nullptr):QWidget(parent){
        setObjectName("toneCurveCanvas");
        setMinimumSize(270,250);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setToolTip("单击空白处加点，拖动调整。选择中间点后按 Delete 删除，也可右击删除。");
    }
    void setPoints(QList<QPair<double,double>> pts){
        points=std::move(pts);
        std::sort(points.begin(),points.end());
        if(active>=points.size())active=-1;
        update();
        if(selectionChanged)selectionChanged();
    }
    void setSmooth(bool value){smooth=value;update();}
    int selectedPoint() const{return active;}
    void selectPoint(int index){
        if(active==index)return;
        active=index;update();if(selectionChanged)selectionChanged();
    }
    bool canRemove() const{return active>0&&active+1<points.size();}
    void removeSelected(){
        if(!canRemove())return;
        points.removeAt(active);dragging=false;hovered=-1;
        selectPoint(-1);
        if(edited)edited(points);
    }
protected:
    QRectF plotRect() const {return QRectF(rect()).adjusted(26,12,-12,-24);}
    QPointF toScreen(QPair<double,double> pt) const {
        const auto r=plotRect();
        return {r.left()+pt.first*r.width(),r.bottom()-pt.second*r.height()};
    }
    QPair<double,double> fromScreen(QPointF pos) const {
        const auto r=plotRect();
        return {std::clamp((pos.x()-r.left())/std::max(1.,r.width()),0.,1.),
                std::clamp((r.bottom()-pos.y())/std::max(1.,r.height()),0.,1.)};
    }
    int hitPoint(QPointF pos) const {
        int best=-1;double bestDist=11.;
        for(int i=0;i<points.size();++i){
            const double d=QLineF(pos,toScreen(points[i])).length();
            if(d<bestDist){bestDist=d;best=i;}
        }
        return best;
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(),QColor("#111822"));
        const auto r=plotRect();
        p.fillRect(r,QColor("#16202d"));
        p.setPen(QColor("#2c3c4f"));
        for(int i=0;i<=4;++i){
            const double x=r.left()+r.width()*i/4.,y=r.top()+r.height()*i/4.;
            p.drawLine(QPointF(x,r.top()),QPointF(x,r.bottom()));
            p.drawLine(QPointF(r.left(),y),QPointF(r.right(),y));
        }
        p.setPen(QPen(QColor("#4a5d73"),1,Qt::DashLine));
        p.drawLine(r.bottomLeft(),r.topRight());
        if(points.size()>=2){
            QPainterPath curve;
            curve.moveTo(toScreen(points.front()));
            const int samples=128;
            for(int s=1;s<=samples;++s){
                const double x=double(s)/samples;
                int seg=0;
                while(seg+1<points.size()-1&&points[seg+1].first<x)++seg;
                const auto& p1=points[seg];
                const auto& p2=points[seg+1];
                const double dx=std::max(1e-9,p2.first-p1.first);
                const double t=std::clamp((x-p1.first)/dx,0.,1.);
                double y=p1.second+t*(p2.second-p1.second);
                if(smooth&&points.size()>=3){
                    auto secant=[this](int i){
                        return (points[i+1].second-points[i].second)/std::max(1e-9,points[i+1].first-points[i].first);
                    };
                    auto slope=[&](int i){
                        if(i==0)return secant(0);
                        if(i==points.size()-1)return secant(i-1);
                        const double left=secant(i-1),right=secant(i);
                        return left*right>0?2*left*right/(left+right):0.;
                    };
                    const double m1=slope(seg),m2=slope(seg+1);
                    const double t2=t*t,t3=t2*t;
                    y=(2*t3-3*t2+1)*p1.second+(t3-2*t2+t)*dx*m1+(-2*t3+3*t2)*p2.second+(t3-t2)*dx*m2;
                    y=std::clamp(y,0.,1.);
                }
                curve.lineTo(toScreen({x,y}));
            }
            p.setPen(QPen(QColor("#69c9ff"),2));
            p.drawPath(curve);
        }
        for(int i=0;i<points.size();++i){
            const auto pos=toScreen(points[i]);
            const bool hi=(i==active||i==hovered);
            p.setPen(QPen(hi?QColor("#ffffff"):QColor("#0f1720"),1.5));
            p.setBrush(hi?QColor("#ffd278"):QColor("#69c9ff"));
            p.drawEllipse(pos,hi?5.5:4.5,hi?5.5:4.5);
        }
        p.setPen(QColor("#9cb2c8"));
        p.drawText(QRectF(0,r.top()-4,22,14),Qt::AlignRight,"1");
        p.drawText(QRectF(0,r.bottom()-10,22,14),Qt::AlignRight,"0");
        p.drawText(QRectF(r.left(),r.bottom()+4,24,16),Qt::AlignLeft,"0");
        p.drawText(QRectF(r.right()-24,r.bottom()+4,24,16),Qt::AlignRight,"1");
        if(active>=0&&active<points.size()){
            p.setPen(QColor("#e8eff7"));
            p.drawText(QRectF(r.left()+4,r.top()+2,r.width()-8,18),Qt::AlignLeft,
                       QString("输入 %1 → 输出 %2").arg(points[active].first,0,'f',3).arg(points[active].second,0,'f',3));
        }
    }
    void mousePressEvent(QMouseEvent* e) override {
        const int hit=hitPoint(e->position());
        if(e->button()==Qt::RightButton){
            if(hit>=0){selectPoint(hit);removeSelected();}
            return;
        }
        if(e->button()==Qt::LeftButton){
            setFocus(Qt::MouseFocusReason);
            if(hit>=0){selectPoint(hit);dragging=true;return;}
            if(!plotRect().contains(e->position()))return;
            auto pt=fromScreen(e->position());
            pt.first=std::clamp(pt.first,0.005,0.995);
            for(const auto& existing:points)if(std::abs(existing.first-pt.first)<0.005-1e-9)return;
            points.append(pt);std::sort(points.begin(),points.end());
            selectPoint(int(points.indexOf(pt)));dragging=true;update();
            if(edited)edited(points);
        }
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if(!dragging||active<0||active>=points.size()){
            const int h=hitPoint(e->position());
            if(h!=hovered){hovered=h;setCursor(h>=0?Qt::PointingHandCursor:Qt::CrossCursor);update();}
            return;
        }
        auto pt=fromScreen(e->position());
        if(active==0)pt.first=0.;
        else if(active==points.size()-1)pt.first=1.;
        else{
            const double lo=points[active-1].first+0.005,hi=points[active+1].first-0.005;
            pt.first=lo<=hi?std::clamp(pt.first,lo,hi):points[active].first;
        }
        points[active]=pt;update();
        if(edited)edited(points);
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if(e->button()==Qt::LeftButton&&dragging){dragging=false;update();}
    }
    void keyPressEvent(QKeyEvent* e) override {
        if(e->key()==Qt::Key_Delete||e->key()==Qt::Key_Backspace){removeSelected();e->accept();}
        else QWidget::keyPressEvent(e);
    }
private:
    int active=-1,hovered=-1;
    bool dragging=false,smooth=false;
};
class ParameterSlider final : public QSlider {
public:
    using QSlider::QSlider;
    std::function<void()> reset;
protected:
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if(event->button()==Qt::LeftButton){reset();event->accept();}
        else QSlider::mouseDoubleClickEvent(event);
    }
};

// Long sequence ranges need useful slider travel for the first few hundred
// frames. Keep every integer available in the edit box, including end-frame -1.
QVector<qint64> coarseStops(qint64 lo,qint64 hi) {
    QVector<qint64> stops{lo,hi};
    if(hi-lo>1)stops<<lo+1<<hi-1;
    auto append=[&](qint64 limit,int sign){
        qint64 step=1;
        for(qint64 magnitude=0;magnitude<limit;magnitude+=step){
            const auto v=sign*magnitude;if(v>lo&&v<hi)stops<<v;
            if(magnitude>=100*step)step*=10;
        }
    };
    if(lo<0)append(-lo,-1);
    if(hi>0)append(hi,1);
    std::sort(stops.begin(),stops.end());stops.erase(std::unique(stops.begin(),stops.end()),stops.end());
    return stops;
}
}

ParameterControl::ParameterControl(const Field& field,const QVariant& initial,QWidget* parent,bool inlineCurve):QWidget(parent) {
    auto* layout=new QHBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(8);
    if(field.key=="more-records"){
        auto* stored=new QLineEdit(initial.toString(),this);stored->hide();stored->setObjectName("value_"+field.key);auto* pick=new QPushButton;layout->addWidget(pick);
        connect(stored,&QLineEdit::textChanged,this,&ParameterControl::valueChanged);
        auto* clear=new QPushButton("清空");layout->addWidget(clear);
        auto caption=[=]{pick->setText(QString("选择漂移记录…（已选 %1）").arg(QJsonDocument::fromJson(stored->text().toUtf8()).array().size()));};
        caption();connect(stored,&QLineEdit::textChanged,this,caption);connect(clear,&QPushButton::clicked,this,[stored]{stored->setText("[]");});
        connect(pick,&QPushButton::clicked,this,[stored,this]{
            const auto files=QFileDialog::getOpenFileNames(this,"选择其他图像对的漂移记录",{},"漂移记录 (*.drift.json)");
            if(!files.isEmpty())stored->setText(QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(files)).toJson(QJsonDocument::Compact)));
        });read=[stored]{return stored->text();};write=[stored](const QVariant& v){stored->setText(v.toString());};return;
    }
    if(field.key=="gradient-stops"){
        auto* editor=new GradientMapControl(this);
        editor->setValue(initial.toString());layout->addWidget(editor,1);
        connect(editor,&GradientMapControl::valueChanged,this,&ParameterControl::valueChanged);
        read=[editor]{return editor->value();};
        write=[editor](const QVariant& value){editor->setValue(value.toString());};
        return;
    }
    if(field.key=="curve-points"&&inlineCurve){
        auto* content=new QWidget(this);auto* column=new QVBoxLayout(content);column->setContentsMargins(0,0,0,0);
        auto* canvas=new ToneCurveCanvas(content);column->addWidget(canvas);
        auto* buttons=new QHBoxLayout;column->addLayout(buttons);
        buttons->addWidget(new QLabel("单击加点、拖动调整",content));buttons->addStretch();
        auto* remove=new QPushButton("删除选中点",content);remove->setObjectName("removeCurvePoint");buttons->addWidget(remove);
        layout->addWidget(content,1);
        canvas->selectionChanged=[=]{remove->setEnabled(canvas->canRemove());};
        canvas->edited=[this](const CurvePoints&){emit valueChanged();};
        connect(remove,&QPushButton::clicked,canvas,[=]{canvas->removeSelected();canvas->setFocus();});
        read=[canvas]{return writeCurve(canvas->points);};
        write=[this,canvas](const QVariant& value){
            auto points=readCurve(value.toString());
            if(writeCurve(points).isEmpty()||points==canvas->points)return;
            canvas->selectPoint(-1);canvas->setPoints(std::move(points));emit valueChanged();
        };
        curveSmooth=[canvas](bool smooth){canvas->setSmooth(smooth);};
        canvas->setPoints({{0,0},{1,1}});write(initial);
        return;
    }
    if(field.key=="curve-points"||field.key=="track-points"){
        const bool track=field.key=="track-points";
        if(!track)curveSmooth=[this](bool smooth){setProperty("smoothCurve",smooth);};
        auto* stored=new QLineEdit(initial.toString(),this);stored->hide();stored->setObjectName("value_"+field.key);
        connect(stored,&QLineEdit::textChanged,this,&ParameterControl::valueChanged);
        auto* edit=new QPushButton(this);layout->addWidget(edit);
        auto caption=[=]{edit->setText((track?QString("编辑观测 · %1 个测量点…"):QString("编辑曲线 · %1 个控制点…")).arg(QJsonDocument::fromJson(stored->text().toUtf8()).array().size()));};
        caption();connect(stored,&QLineEdit::textChanged,this,caption);
        connect(edit,&QPushButton::clicked,this,[=,this]{
            const auto previousValue=stored->text();
            QDialog dialog(this);dialog.setWindowTitle(track?"同一特征的时间与经度":"交互式色调曲线");dialog.resize(track?620:760,track?380:430);
            auto* column=new QVBoxLayout(&dialog);
            auto* body=new QHBoxLayout;column->addLayout(body,1);
            ToneCurveCanvas* canvas=nullptr;
            if(!track){
                auto* left=new QVBoxLayout;body->addLayout(left,1);
                canvas=new ToneCurveCanvas(&dialog);canvas->setSmooth(property("smoothCurve").toBool());left->addWidget(canvas,1);
                auto* presets=new QHBoxLayout;left->addLayout(presets);
                presets->setSpacing(4);
                canvas->setProperty("presetsLayout",QVariant::fromValue(static_cast<QObject*>(presets)));
            }
            auto* right=new QVBoxLayout;body->addLayout(right,1);
            auto* grid=new QTableWidget(0,2);right->addWidget(grid,1);
            grid->setSelectionBehavior(QAbstractItemView::SelectRows);
            grid->setHorizontalHeaderLabels(track?QStringList{"距参考时刻（小时）","经度（°）"}:QStringList{"输入","输出"});grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
            bool syncing=false;
            auto points=[&]{QList<QPair<double,double>> data;
                for(int i=0;i<grid->rowCount();++i)data.append({static_cast<ParameterControl*>(grid->cellWidget(i,0))->value().toDouble(),static_cast<ParameterControl*>(grid->cellWidget(i,1))->value().toDouble()});
                std::sort(data.begin(),data.end());return data;
            };
            auto publish=[&](const CurvePoints& pts){const auto json=writeCurve(pts);if(!json.isEmpty())stored->setText(json);};
            auto syncCanvas=[&]{if(canvas&&!syncing){const auto pts=points();canvas->setPoints(pts);publish(pts);}};
            auto addRow=[&](double x,double y){
                int row=grid->rowCount();grid->insertRow(row);
                for(int i=0;i<2;++i){
                    auto* ctrl=new ParameterControl({i?"y":"x",grid->horizontalHeaderItem(i)->text(),i?y:x,track&&i?-36000.:0.,track?(i?36000.:876000.):1.,4},i?y:x,grid);
                    grid->setCellWidget(row,i,ctrl);
                    connect(ctrl,&ParameterControl::valueChanged,&dialog,syncCanvas);
                }
            };
            auto loadPoints=[&](const QList<QPair<double,double>>& pts){
                syncing=true;
                grid->setRowCount(0);
                for(const auto& [x,y]:pts)addRow(x,y);
                syncing=false;
                if(canvas){canvas->setPoints(pts);publish(pts);}
            };
            loadPoints(readCurve(previousValue));
            if(canvas){
                canvas->edited=[&](const QList<QPair<double,double>>& pts){
                    syncing=true;
                    grid->setRowCount(0);
                    for(const auto& [x,y]:pts)addRow(x,y);
                    if(canvas->selectedPoint()>=0)grid->selectRow(canvas->selectedPoint());
                    syncing=false;
                    publish(pts);
                };
                if(auto* presets=qobject_cast<QHBoxLayout*>(canvas->property("presetsLayout").value<QObject*>())){
                    const QList<QPair<QString,QList<QPair<double,double>>>> builtIn{
                        {"线性",{{0,0},{1,1}}},
                        {"S 增强",{{0,0},{0.25,0.18},{0.5,0.5},{0.75,0.84},{1,1}}},
                        {"提亮暗部",{{0,0},{0.25,0.42},{0.6,0.76},{1,1}}},
                        {"日珥反转",{{0,0},{0.25,0.75},{0.55,0.22},{1,1}}}
                    };
                    for(const auto& [label,pts]:builtIn){
                        auto* b=new QPushButton(label,&dialog);presets->addWidget(b);
                        connect(b,&QPushButton::clicked,&dialog,[&loadPoints,pts]{loadPoints(pts);});
                    }
                }
            }
            auto* row=new QHBoxLayout;right->addLayout(row);
            auto* add=new QPushButton("添加点");auto* remove=new QPushButton("移除所选点");row->addWidget(add);row->addWidget(remove);
            if(canvas){
                auto selection=[&]{
                    if(syncing)return;
                    const QSignalBlocker block(grid);
                    if(canvas->selectedPoint()>=0)grid->selectRow(canvas->selectedPoint());
                    else grid->clearSelection();
                    remove->setEnabled(canvas->canRemove());
                };
                canvas->selectionChanged=selection;selection();
                connect(grid,&QTableWidget::currentCellChanged,&dialog,[&](int row,int,int,int){
                    if(syncing)return;
                    if(row<0){canvas->selectPoint(-1);return;}
                    auto* x=static_cast<ParameterControl*>(grid->cellWidget(row,0));
                    auto* y=static_cast<ParameterControl*>(grid->cellWidget(row,1));
                    if(x&&y)canvas->selectPoint(int(canvas->points.indexOf({x->value().toDouble(),y->value().toDouble()})));
                });
                connect(qApp,&QApplication::focusChanged,&dialog,[&](QWidget*,QWidget* focused){
                    if(!focused||syncing||!grid->isAncestorOf(focused))return;
                    for(int i=0;i<grid->rowCount();++i)
                        for(int j=0;j<2;++j)
                            if(auto* cell=grid->cellWidget(i,j);cell&&(cell==focused||cell->isAncestorOf(focused))){
                                grid->setCurrentCell(i,j);return;
                            }
                });
            }
            connect(add,&QPushButton::clicked,&dialog,[&]{
                auto data=points();double x=.5,y=.5,gap=0;
                for(int i=1;i<data.size();++i)if(data[i].first-data[i-1].first>gap){
                    gap=data[i].first-data[i-1].first;x=data[i-1].first+gap/2;y=(data[i].second+data[i-1].second)/2;
                }
                if(track){x=data.isEmpty()?0:data.last().first+1;y=data.isEmpty()?0:data.last().second;}
                addRow(x,y);grid->selectRow(grid->rowCount()-1);syncCanvas();
            });
            connect(remove,&QPushButton::clicked,&dialog,[&]{
                if(canvas)canvas->removeSelected();
                else if(grid->currentRow()>=0)grid->removeRow(grid->currentRow());
            });
            auto* error=new QLabel;column->addWidget(error);auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);column->addWidget(buttons);
            connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
            connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
                auto data=points();if(data.size()<2||(!track&&(data.front().first!=0||data.back().first!=1))){error->setText(track?"请至少输入两个不同时刻的测量。":"请保留横坐标 0 和 1 两个端点。");return;}
                QJsonArray result;double previous=-1;
                for(auto [x,y]:data){if(x==previous){error->setText("两个控制点不能使用相同的输入值。");return;}result.append(QJsonArray{x,y});previous=x;}
                stored->setText(QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));dialog.accept();
            });
            if(dialog.exec()==QDialog::Rejected&&!track)stored->setText(previousValue);
        });
        read=[stored]{return stored->text();};write=[stored](const QVariant& v){stored->setText(v.toString());};return;
    }
    if(field.multiple){
        auto* group=new QWidget(this);group->setObjectName("value_"+field.key);
        auto* options=new QHBoxLayout(group);options->setContentsMargins(0,0,0,0);options->setSpacing(8);
        const auto choices=field.choices;
        const auto separator=field.selectionSeparator;
        QList<QCheckBox*> boxes;
        for(int i=0;i<choices.size();++i){
            auto* box=new QCheckBox(field.choiceLabels.value(i,choices[i]),group);
            box->setAccessibleName(field.label+" · "+box->text());boxes.append(box);options->addWidget(box);
            connect(box,&QCheckBox::toggled,this,&ParameterControl::valueChanged);
        }
        options->addStretch();layout->addWidget(group,1);setFocusProxy(boxes.front());
        read=[boxes,choices,separator]{
            QStringList selected;
            for(int i=0;i<boxes.size();++i)if(boxes[i]->isChecked())selected<<choices[i];
            return selected.join(separator);
        };
        write=[this,boxes,choices,separator](const QVariant& value){
            const auto selected=value.toString().split(separator,Qt::SkipEmptyParts);
            bool changed=false;
            for(int i=0;i<boxes.size();++i){
                const bool checked=selected.contains(choices[i]);
                changed|=checked!=boxes[i]->isChecked();
                const QSignalBlocker block(boxes[i]);boxes[i]->setChecked(checked);
            }
            if(changed)emit valueChanged();
        };
        write(initial);return;
    }
    if(!field.choices.isEmpty()){
        const auto choices=field.choices;
        const int savedIndex=int(choices.indexOf(initial.toString()));
        const int defaultIndex=qMax(0,int(choices.indexOf(field.initial.toString())));
        const int currentIndex=savedIndex>=0?savedIndex:defaultIndex;
        if(field.switchFlag&&choices==QStringList{"0","1"}){
            auto* box=new QCheckBox(field.choiceLabels.value(1,"启用"),this);
            box->setObjectName("value_"+field.key);box->setAccessibleName(field.label);
            box->setChecked(currentIndex==1);layout->addWidget(box);setFocusProxy(box);
            connect(box,&QCheckBox::toggled,this,&ParameterControl::valueChanged);
            read=[box]{return QString(box->isChecked()?"1":"0");};
            write=[box](const QVariant& value){box->setChecked(value.toString()=="1");};
            return;
        }
        if(choices.size()<=4){
            auto* group=new QButtonGroup(this);
            group->setObjectName("value_"+field.key);
            for(int row=0;row<choices.size();++row){
                const auto label=field.choiceLabels.value(row,choices[row]);
                auto* radio=new QRadioButton(label,this);
                radio->setAccessibleName(field.label+" · "+label);
                if(label!=choices[row])radio->setToolTip(choices[row]);
                group->addButton(radio,row);layout->addWidget(radio);
            }
            layout->addStretch();
            group->button(currentIndex)->setChecked(true);
            setFocusProxy(group->checkedButton());
            connect(group,&QButtonGroup::idToggled,this,[this,group](int id,bool checked){
                if(checked){setFocusProxy(group->button(id));emit valueChanged();}
            });
            read=[group,choices]{return choices.value(group->checkedId());};
            write=[group,choices](const QVariant& value){
                if(auto* option=group->button(int(choices.indexOf(value.toString()))))option->setChecked(true);
            };
            return;
        }
        auto* box=new QComboBox(this);
        guardUnfocusedWheel(box);
        box->setObjectName("value_"+field.key);box->setAccessibleName(field.label);
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(8);
        for(qsizetype row=0;row<field.choices.size();++row){
            const auto& value=field.choices[row];
            box->addItem(field.choiceLabels.value(row,value),value);
        }
        box->setCurrentIndex(currentIndex);
        box->setToolTip(box->currentText());
        connect(box,&QComboBox::currentTextChanged,box,&QComboBox::setToolTip);
        connect(box,&QComboBox::currentIndexChanged,this,&ParameterControl::valueChanged);
        layout->addWidget(box);setFocusProxy(box);
        read=[box]{return box->currentData();};
        write=[box](const QVariant& value){
            const int row=box->findData(value.toString());
            if(row>=0)box->setCurrentIndex(row);
        };
        return;
    }
    if(field.initial.metaType().id()==QMetaType::QString){
        auto* edit=new QLineEdit(initial.toString(),this);
        edit->setObjectName("value_"+field.key);edit->setAccessibleName(field.label);
        if(field.key=="utc")edit->setPlaceholderText("YYYY-MM-DDThh:mm:ssZ");
        layout->addWidget(edit);setFocusProxy(edit);
        connect(edit,&QLineEdit::textChanged,this,&ParameterControl::valueChanged);
        read=[edit]{return edit->text();};
        write=[edit](const QVariant& value){edit->setText(value.toString());};
        return;
    }
    auto* slider=new ParameterSlider(Qt::Horizontal,this);
    guardUnfocusedWheel(slider);
    slider->setObjectName("slider_"+field.key);slider->setAccessibleName(field.label);
    slider->setMinimumWidth(80);slider->setToolTip("双击滑条恢复默认值");layout->addWidget(slider,1);
    auto* box=new QDoubleSpinBox;
    guardUnfocusedWheel(box);
    box->setObjectName("value_"+field.key);box->setAccessibleName(field.label);
    box->setDecimals(field.decimals);box->setRange(field.minimum,field.maximum);
    const int units=int(std::pow(10,field.decimals));
    box->setSingleStep(1./units);box->setKeyboardTracking(false);box->setMinimumWidth(92);
    box->setValue(initial.toDouble());
    const qint64 lo=qRound64(field.minimum*units),hi=qRound64(field.maximum*units);
    const bool coarse=hi-lo>INT_MAX||(field.decimals==0&&hi-lo>10000);
    const auto stops=coarse?coarseStops(lo,hi):QVector<qint64>{};
    slider->setRange(0,stops.isEmpty()?int(hi-lo):int(stops.size())-1);
    auto sync=[slider,units,lo,stops](double v){
        const auto tick=qRound64(v*units);
        int index;
        if(stops.isEmpty())index=int(tick-lo);
        else{
            auto next=std::lower_bound(stops.begin(),stops.end(),tick);
            if(next!=stops.begin() && (next==stops.end() || tick-*(next-1)<=*next-tick))--next;
            index=int(next-stops.begin());
        }
        const QSignalBlocker guard(slider);slider->setValue(index);
    };
    connect(slider,&QSlider::valueChanged,box,[box,lo,units,stops](int index){
        box->setValue(double(stops.isEmpty()?lo+index:stops[index])/units);
    });
    connect(box,&QDoubleSpinBox::valueChanged,slider,sync);sync(box->value());
    connect(box,&QDoubleSpinBox::valueChanged,this,&ParameterControl::valueChanged);
    slider->reset=[box,def=field.initial.toDouble()]{box->setValue(def);};
    layout->addWidget(box);setFocusProxy(box);
    read=[box]{box->interpretText();return box->value();};
    write=[box](const QVariant& v){box->setValue(v.toDouble());};
}
