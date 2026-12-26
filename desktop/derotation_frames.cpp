#include "derotation_frames.h"
#include "asset_input.h"
#include "parameter_control.h"
#include "derotation_timing.h"
#include "preview_pixels.h"
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QtWidgets>
#include <atomic>

namespace {
struct Frame {QString path;uint64_t ticks=0;QString basis;};
struct FrameList {QVector<Frame> rows;QString error;};

FrameList readFrames(const QString& source,const std::shared_ptr<std::atomic_bool>& cancelled){
    FrameList list;
    try{
        const sms::SerReader sequence(source.toStdWString(),nullptr,sms::SequenceMetadata::Preview);
        for(uint32_t i=0;i<sequence.info.frames&&!cancelled->load();++i){
            const auto path=sequence.imagePath(i);
            if(path.empty())break;
            const auto name=QFileInfo(QString::fromStdWString(path.wstring())).absoluteFilePath();
            uint64_t ticks=0;
            QString basis;
            try{
                auto time=derotationObservation(name,sms::readObservation(path));
                ticks=time.ticks;basis=QString::fromStdString(time.basis);
                if(basis=="capture midpoint")basis="采集记录中点";
                if(ticks&&basis.isEmpty())basis="图像头时间";
            }
            catch(const std::exception&){}
            list.rows.push_back({name,ticks,basis});
        }
    }catch(const std::exception& error){list.error=QString::fromUtf8(error.what());}
    return list;
}

class FrameWeights final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    enum Columns {Enabled,Name,Utc,Offset,Weight,Source,ColumnCount};
    std::function<void(const QString&)> changed;
    int rowCount(const QModelIndex& parent={}) const override{return parent.isValid()?0:int(rows.size());}
    int columnCount(const QModelIndex& parent={}) const override{return parent.isValid()?0:ColumnCount;}
    QVariant headerData(int column,Qt::Orientation orientation,int role) const override{
        if(orientation!=Qt::Horizontal||role!=Qt::DisplayRole)return {};
        return QStringList{"启用","文件名","UTC","时差（分钟）","权重","时间来源"}.value(column);
    }
    Qt::ItemFlags flags(const QModelIndex& index) const override{
        auto flags=QAbstractTableModel::flags(index);
        if(index.column()==Enabled)flags|=Qt::ItemIsUserCheckable;
        if(index.column()==Weight)flags|=Qt::ItemIsEditable;
        return flags;
    }
    QVariant data(const QModelIndex& index,int role) const override{
        if(!index.isValid())return {};
        const auto& entry=rows[index.row()];
        const auto column=index.column();
        if(role==Qt::ForegroundRole&&!entry.frame.ticks&&entry.enabled)return QColor("#dd8844");
        if(role==Qt::DisplayRole&&column==Source)return entry.frame.ticks?entry.frame.basis:QString("待确认");
        if(role==Qt::ToolTipRole&&column==Name)return entry.frame.path;
        if(role==Qt::CheckStateRole&&column==Enabled)return entry.enabled?Qt::Checked:Qt::Unchecked;
        if(role==Qt::EditRole&&column==Weight)return entry.enabled?entry.weight:0.;
        if(role!=Qt::DisplayRole)return {};
        if(column==Name)return QFileInfo(entry.frame.path).fileName();
        if(column==Utc)return entry.frame.ticks?QString::fromStdString(sms::utcString(entry.frame.ticks))+"Z":QString("缺少 UTC");
        if(column==Weight)return QString::number(entry.enabled?entry.weight:0.,'g',10);
        if(column==Offset&&reference&&entry.frame.ticks){
            const double minutes=double(qint64(entry.frame.ticks)-qint64(reference))/600000000.;
            return QString(minutes>0?"+":"")+QString::number(minutes,'f',3);
        }
        return column==Offset?QVariant("—"):QVariant{};
    }
    bool setData(const QModelIndex& index,const QVariant& value,int role) override{
        if(!index.isValid())return false;
        auto& row=rows[index.row()];
        if(index.column()==Enabled&&role==Qt::CheckStateRole){
            row.enabled=value.toInt()==Qt::Checked;
        }else if(index.column()==Weight&&role==Qt::EditRole){
            bool ok=false;const auto weight=value.toDouble(&ok);
            if(!ok||!std::isfinite(weight)||weight<0||weight>1e9)return false;
            row.enabled=weight>0;
            if(row.enabled)row.weight=weight;
        }else return false;
        publishWeights(index.row(),index.row());
        return true;
    }
    void setAllEnabled(bool enabled){
        for(auto& row:rows)row.enabled=enabled;
        publishWeights(0,rowCount()-1);
    }
    void resetWeights(){
        for(auto& row:rows)row.weight=1.;
        publishWeights(0,rowCount()-1);
    }
    void setFrames(const QVector<Frame>& frames){
        beginResetModel();
        rows.clear();rows.reserve(frames.size());
        for(const auto& frame:frames)rows.push_back({frame,1,true});
        endResetModel();
        updateOffsets();
    }
    bool setWeights(const QString& text){
        const auto values=text.split(QRegularExpression("[,，;\\s]+"),Qt::SkipEmptyParts);
        if(!values.isEmpty()&&values.size()!=rows.size())return false;
        QVector<double> parsed;
        for(const auto& value:values){
            bool ok=false;const auto weight=value.toDouble(&ok);
            if(!ok||!std::isfinite(weight)||weight<0||weight>1e9)return false;
            parsed.push_back(weight);
        }
        for(int i=0;i<rows.size();++i){
            const auto weight=parsed.value(i,1.);
            rows[i].enabled=weight>0;
            rows[i].weight=weight>0?weight:1.;
        }
        if(!rows.isEmpty())notifyWeights(0,rowCount()-1);
        updateOffsets();
        return true;
    }
    void setReference(const QString& utc){explicitUtc=utc;updateOffsets();}
    QString pathAt(int row) const{return rows.at(row).frame.path;}
    double weightAt(int row) const{return rows.at(row).enabled?rows.at(row).weight:0.;}
    uint64_t referenceTime() const{return reference;}
private:
    struct Row {Frame frame;double weight;bool enabled;};
    QVector<Row> rows;
    QString explicitUtc;
    uint64_t reference=0;
    void notifyWeights(int first,int last){
        emit dataChanged(index(first,Enabled),index(last,Weight),{Qt::DisplayRole,Qt::EditRole,Qt::CheckStateRole});
    }
    void publishWeights(int first,int last){
        if(rows.isEmpty())return;
        notifyWeights(first,last);
        updateOffsets();
        QStringList weights;
        for(const auto& entry:rows)weights<<QString::number(entry.enabled?entry.weight:0.,'g',17);
        changed(weights.join(','));
    }
    void updateOffsets(){
        std::vector<uint64_t> ticks;
        std::vector<double> weights;
        ticks.reserve(rows.size());weights.reserve(rows.size());
        for(const auto& row:rows){ticks.push_back(row.frame.ticks);weights.push_back(row.enabled?row.weight:0.);}
        reference=derotationReference(ticks,weights,explicitUtc);
        if(!rows.isEmpty())emit dataChanged(index(0,Offset),index(int(rows.size())-1,Offset),{Qt::DisplayRole});
    }
};

class WeightPlot final : public QWidget {
public:
    WeightPlot(FrameWeights* model,QTableView* table):model(model),table(table){
        setObjectName("derotationWeightPlot");setAccessibleName("各图权重与参考时间");
        setMinimumWidth(180);setFixedHeight(104);setMouseTracking(true);setCursor(Qt::PointingHandCursor);
        connect(model,&QAbstractItemModel::modelReset,this,[this]{refresh();});
        connect(model,&QAbstractItemModel::dataChanged,this,[this]{refresh();});
        connect(table->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this]{update();});
    }
private:
    FrameWeights* model;
    QTableView* table;
    int active=0;
    double maximum=0;
    void refresh(){
        active=0;maximum=0;
        for(int i=0;i<model->rowCount();++i){
            const double weight=model->weightAt(i);
            if(weight>0)++active;
            maximum=qMax(maximum,weight);
        }
        setProperty("activeCount",active);setProperty("maximumWeight",maximum);
        update();
    }
    int indexAt(double x) const {
        return qBound(0,int((x-10)*model->rowCount()/qMax(1,width()-20)),model->rowCount()-1);
    }
    void mousePressEvent(QMouseEvent* event) override{
        if(event->button()!=Qt::LeftButton||!model->rowCount())return;
        const int row=indexAt(event->position().x());
        table->setCurrentIndex(model->index(row,FrameWeights::Name));
        if(event->modifiers().testFlag(Qt::ShiftModifier))
            model->setData(model->index(row,FrameWeights::Enabled),model->weightAt(row)>0?Qt::Unchecked:Qt::Checked,Qt::CheckStateRole);
    }
    void mouseMoveEvent(QMouseEvent* event) override{
        if(!model->rowCount())return;
        const int i=indexAt(event->position().x());
        if(event->buttons().testFlag(Qt::LeftButton)){
            table->setCurrentIndex(model->index(i,FrameWeights::Name));return;
        }
        QToolTip::showText(event->globalPosition().toPoint(),QString("第 %1 张 · 权重 %2\n%3\n横向拖动查看，Shift + 单击切换启用状态")
            .arg(i+1).arg(model->weightAt(i)).arg(QFileInfo(model->pathAt(i)).fileName()),this);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.fillRect(rect(),QColor("#121e2a"));
        const int n=model->rowCount();
        if(!n)return;
        const int row=table->currentIndex().row();
        const auto reference=model->referenceTime();
        auto utc=reference?QString::fromStdString(sms::utcString(reference)).mid(11,8)+" UTC":QString("待确认");
        p.setPen(QColor("#d4e6f5"));
        const auto heading=QString("启用 %1 / %2 张   ·   参考 %3").arg(active).arg(n).arg(utc);
        p.drawText(10,18,fontMetrics().elidedText(heading,Qt::ElideRight,width()-20));
        const double step=double(width()-20)/n;
        for(int y:{30,54,78}){
            p.setPen(QColor("#33485c"));p.drawLine(10,y,width()-10,y);
        }
        for(int i=0;i<n;++i){
            const double weight=model->weightAt(i),h=maximum>0?48*weight/maximum:0;
            const double bar=qBound(1.,.75*step,38.);
            p.fillRect(QRectF(10+(i+.5)*step-bar/2,78-qMax(2.,h),bar,qMax(2.,h)),
                       row==i?QColor("#ffbd66"):weight>0?QColor("#56cbbf"):QColor("#6a7a8c"));
        }
        p.setPen(QColor("#d4e6f5"));
        const auto detail=row>=0&&row<n?QString("第 %1 张   ·   权重 %2").arg(row+1).arg(model->weightAt(row)):
                                        QString("点击柱形查看对应图像");
        p.drawText(10,96,fontMetrics().elidedText(detail,Qt::ElideRight,width()-20));
    }
};

class FrameThumbnail final : public QLabel {
public:
    std::function<void()> open;
    std::function<void(int)> moveRow;
    FrameThumbnail(){
        setCursor(Qt::PointingHandCursor);setFocusPolicy(Qt::StrongFocus);
        setAccessibleName("选中图像，单击查看原图，滚轮切换图像");
    }
private:
    void mouseReleaseEvent(QMouseEvent* event) override{
        if(event->button()==Qt::LeftButton&&rect().contains(event->pos())&&open)open();
    }
    void wheelEvent(QWheelEvent* event) override{
        if(!moveRow||!event->angleDelta().y()){event->ignore();return;}
        moveRow(event->angleDelta().y()>0?-1:1);event->accept();
    }
    void keyPressEvent(QKeyEvent* event) override{
        switch(event->key()){
        case Qt::Key_Left:case Qt::Key_Up:moveRow(-1);break;
        case Qt::Key_Right:case Qt::Key_Down:moveRow(1);break;
        case Qt::Key_Space:case Qt::Key_Return:open();break;
        default:QLabel::keyPressEvent(event);return;
        }
        event->accept();
    }
};

QImage readThumbnail(const QString& path){
    try{
        sms::RasterSize original;
        const auto im=sms::readImageSampled(path.toStdWString(),nullptr,{272,208},original);
        return previewPixels(im,{im.w,im.h});
    }catch(const std::exception&){return {};}
}

class WeightSpinBox final : public QDoubleSpinBox {
public:
    explicit WeightSpinBox(QWidget* parent=nullptr):QDoubleSpinBox(parent){
        setRange(0,1e9);setDecimals(12);setSingleStep(.1);setKeyboardTracking(false);
    }
protected:
    QString textFromValue(double value) const override{
        auto text=QDoubleSpinBox::textFromValue(value);
        const auto decimal=locale().decimalPoint();
        const auto zero=locale().zeroDigit();
        if(text.contains(decimal)){
            while(text.endsWith(zero))text.chop(zero.size());
            if(text.endsWith(decimal))text.chop(decimal.size());
        }
        return text;
    }
};

class WeightEditor final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget* createEditor(QWidget* parent,const QStyleOptionViewItem&,const QModelIndex&) const override{
        auto* spin=new WeightSpinBox(parent);spin->setObjectName("derotationWeight");
        return spin;
    }
};

class FrameTable final : public QTableView {
public:
    FrameTable(){updateRowSize();}
protected:
    void changeEvent(QEvent* event) override {
        QTableView::changeEvent(event);
        if(event->type()==QEvent::FontChange)updateRowSize();
    }
private:
    void updateRowSize(){
        const int row=qMax(24,fontMetrics().height()+6);
        verticalHeader()->setDefaultSectionSize(row);
        setMinimumHeight(85+2*(row-24));
        setMaximumHeight(164+4*(row-24));
    }
};
}

QWidget* createDerotationFrames(AssetInput* input,ParameterControl* weights,ParameterControl* reference,
                                std::function<void(const QString&)> preview){
    auto* panel=new QWidget;panel->setObjectName("derotationFramePanel");panel->hide();
    auto* layout=new QVBoxLayout(panel);layout->setContentsMargins(0,0,0,0);layout->setSpacing(3);
    auto* hint=new QLabel;hint->setWordWrap(true);hint->setTextFormat(Qt::PlainText);layout->addWidget(hint);
    auto* commands=new QWidget(panel);commands->hide();layout->addWidget(commands);
    auto* buttons=new QHBoxLayout(commands);buttons->setContentsMargins(0,0,0,0);buttons->setSpacing(4);
    auto* selectAll=new QToolButton;selectAll->setText("全选");selectAll->setObjectName("derotationSelectAll");
    auto* selectNone=new QToolButton;selectNone->setText("全不选");selectNone->setObjectName("derotationSelectNone");
    auto* resetWeights=new QToolButton;resetWeights->setText("权重重置为 1");resetWeights->setObjectName("derotationResetWeights");
    resetWeights->setToolTip("保留勾选状态。未勾选的图像仍写入 0，重新勾选后权重为 1。");
    buttons->addWidget(selectAll);buttons->addWidget(selectNone);buttons->addWidget(resetWeights);buttons->addStretch();
    auto* table=new FrameTable;table->setObjectName("derotationFrames");layout->addWidget(table);
    auto* model=new FrameWeights(table);table->setModel(model);
    auto* chart=new QHBoxLayout;layout->insertLayout(layout->indexOf(table),chart);
    auto* thumbnail=new FrameThumbnail;thumbnail->setObjectName("derotationFrameThumbnail");
    thumbnail->setAlignment(Qt::AlignCenter);thumbnail->setFixedSize(136,104);
    thumbnail->setStyleSheet("background:#121e2a;color:#d4e6f5;");
    auto* plot=new WeightPlot(model,table);chart->addWidget(thumbnail);chart->addWidget(plot,1);
    auto* current=new QWidget;layout->insertWidget(layout->indexOf(table),current);
    auto* controls=new QHBoxLayout(current);controls->setContentsMargins(0,0,0,0);controls->setSpacing(4);
    auto arrow=[controls](const QString& name,Qt::ArrowType direction,const QString& title){
        auto* item=new QToolButton;item->setObjectName(name);item->setArrowType(direction);
        item->setAutoRepeat(true);item->setToolTip(title);item->setAccessibleName(title);controls->addWidget(item);
        return item;
    };
    auto* previous=arrow("derotationPrevious",Qt::LeftArrow,"上一张");
    auto* next=arrow("derotationNext",Qt::RightArrow,"下一张");
    auto* enabled=new QCheckBox("启用当前图");enabled->setObjectName("derotationCurrentEnabled");controls->addWidget(enabled);
    controls->addStretch(1);controls->addWidget(new QLabel("权重"));
    auto* weight=new WeightSpinBox;weight->setObjectName("derotationCurrentWeight");weight->setAccessibleName("选中图像的权重");
    weight->setMinimumWidth(84);weight->setMaximumWidth(135);controls->addWidget(weight);
    weight->setToolTip("输入正数启用当前图，0 表示停用。重新勾选可恢复上次的正权重。");
    auto move=[table,model](int delta){
        const int i=table->currentIndex().row()+delta;
        if(i>=0&&i<model->rowCount())table->setCurrentIndex(model->index(i,FrameWeights::Name));
    };
    thumbnail->moveRow=move;
    thumbnail->open=[table,model,preview]{
        const auto row=table->currentIndex().row();
        if(row>=0&&row<model->rowCount()&&preview)preview(model->pathAt(row));
    };
    QObject::connect(previous,&QToolButton::clicked,table,[move]{move(-1);});
    QObject::connect(next,&QToolButton::clicked,table,[move]{move(1);});
    auto refresh=[=]{
        const int i=table->currentIndex().row();
        const bool valid=i>=0&&i<model->rowCount();
        current->setEnabled(valid);
        previous->setEnabled(i>0);next->setEnabled(i+1<model->rowCount());
        const QSignalBlocker blockEnabled(enabled),blockWeight(weight);
        const auto value=valid?model->weightAt(i):0.;
        enabled->setChecked(value>0);weight->setValue(value);
    };
    QObject::connect(table->selectionModel(),&QItemSelectionModel::currentRowChanged,current,refresh);
    QObject::connect(model,&QAbstractItemModel::dataChanged,current,refresh);
    QObject::connect(enabled,&QCheckBox::toggled,model,[table,model](bool on){
        model->setData(model->index(table->currentIndex().row(),FrameWeights::Enabled),on?Qt::Checked:Qt::Unchecked,Qt::CheckStateRole);
    });
    QObject::connect(weight,&QDoubleSpinBox::valueChanged,model,[table,model](double value){
        model->setData(model->index(table->currentIndex().row(),FrameWeights::Weight),value,Qt::EditRole);
    });
    auto* timer=new QTimer(thumbnail);timer->setSingleShot(true);
    auto* decoder=new QFutureWatcher<QImage>(thumbnail);
    QObject::connect(table->selectionModel(),&QItemSelectionModel::currentRowChanged,thumbnail,[=](const QModelIndex& index){
        timer->stop();thumbnail->clear();thumbnail->setProperty("currentFile",{});thumbnail->setToolTip({});
        if(!index.isValid())return;
        const auto path=model->pathAt(index.row());
        thumbnail->setProperty("currentFile",path);thumbnail->setToolTip(QFileInfo(path).fileName()+"\n单击预览原图，滚轮切换图像");
        thumbnail->setText("读取中…");timer->start(40);
    });
    QObject::connect(timer,&QTimer::timeout,thumbnail,[=]{
        const auto path=thumbnail->property("currentFile").toString();
        if(path.isEmpty()||decoder->isRunning())return;
        decoder->setProperty("requestedFile",path);
        decoder->setFuture(QtConcurrent::run(readThumbnail,path));
    });
    QObject::connect(decoder,&QFutureWatcher<QImage>::finished,thumbnail,[=]{
        if(thumbnail->property("currentFile")!=decoder->property("requestedFile")){timer->start(0);return;}
        const auto image=decoder->result();
        if(image.isNull())thumbnail->setText("无法读取");
        else thumbnail->setPixmap(QPixmap::fromImage(image).scaled(thumbnail->size(),Qt::KeepAspectRatio,Qt::SmoothTransformation));
    });
    QObject::connect(selectAll,&QToolButton::clicked,model,[model]{model->setAllEnabled(true);});
    QObject::connect(selectNone,&QToolButton::clicked,model,[model]{model->setAllEnabled(false);});
    QObject::connect(resetWeights,&QToolButton::clicked,model,[model]{model->resetWeights();});
    table->setItemDelegateForColumn(FrameWeights::Weight,new WeightEditor(table));
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::DoubleClicked|QAbstractItemView::EditKeyPressed);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(FrameWeights::Name,QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(54);
    table->setMinimumHeight(85);
    auto pending=std::make_shared<std::shared_ptr<std::atomic_bool>>();
    auto feedback=std::make_shared<bool>(false);
    auto reflect=[=]{
        if(*feedback)return;
        if(model->setWeights(weights->value().toString()))hint->hide();
        else{hint->setText("权重数量或数值有误。可直接编辑清单。");hint->show();}
    };
    model->changed=[=](const QString& text){
        *feedback=true;weights->setValue(text);*feedback=false;hint->hide();
    };
    QObject::connect(weights,&ParameterControl::valueChanged,panel,[=]{if(model->rowCount())reflect();});
    auto updateTime=[=]{model->setReference(reference->value().toString());};
    QObject::connect(reference,&ParameterControl::valueChanged,panel,updateTime);updateTime();
    QObject::connect(table,&QTableView::clicked,panel,[table,model,preview=std::move(preview)](const QModelIndex& index){
        if(index.column()==FrameWeights::Weight)table->edit(index);
        else if(index.column()!=FrameWeights::Enabled)preview(model->pathAt(index.row()));
    });
    auto load=[=](const QString& path){
        if(*pending)(*pending)->store(true);
        timer->stop();thumbnail->setProperty("currentFile",{});thumbnail->clear();
        model->setFrames({});table->hide();commands->hide();thumbnail->hide();plot->hide();current->hide();
        if(path.isEmpty()){panel->hide();return;}
        panel->show();hint->setText("正在读取图像时间…");hint->show();
        auto cancel=*pending=std::make_shared<std::atomic_bool>(false);
        auto* watcher=new QFutureWatcher<FrameList>(panel);
        QObject::connect(watcher,&QFutureWatcher<FrameList>::finished,panel,[=]{
            const auto result=watcher->result();watcher->deleteLater();
            if(cancel->load())return;
            if(result.rows.isEmpty()){
                hint->setText(result.error.isEmpty()?"请选择包含图像的目录或清单。":result.error);
                return;
            }
            model->setFrames(result.rows);reflect();table->show();commands->show();thumbnail->show();plot->show();
            table->setCurrentIndex(model->index(0,FrameWeights::Name));current->show();refresh();
        });
        watcher->setFuture(QtConcurrent::run(readFrames,path,cancel));
    };
    QObject::connect(panel,&QObject::destroyed,[pending]{if(*pending)(*pending)->store(true);});
    QObject::connect(input,&AssetInput::pathChanged,panel,load);
    load(input->path());
    return panel;
}
