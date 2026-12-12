#include "derotation_frames.h"
#include "asset_input.h"
#include "parameter_control.h"
#include "derotation_timing.h"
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

class WeightSpinBox final : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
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
        spin->setRange(0,1e9);spin->setDecimals(12);spin->setSingleStep(.1);spin->setKeyboardTracking(false);
        return spin;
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
    auto* table=new QTableView;table->setObjectName("derotationFrames");layout->addWidget(table);
    auto* model=new FrameWeights(table);table->setModel(model);
    QObject::connect(selectAll,&QToolButton::clicked,model,[model]{model->setAllEnabled(true);});
    QObject::connect(selectNone,&QToolButton::clicked,model,[model]{model->setAllEnabled(false);});
    QObject::connect(resetWeights,&QToolButton::clicked,model,[model]{model->resetWeights();});
    table->setItemDelegateForColumn(FrameWeights::Weight,new WeightEditor(table));
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::DoubleClicked|QAbstractItemView::EditKeyPressed);
    table->verticalHeader()->hide();table->verticalHeader()->setDefaultSectionSize(24);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(FrameWeights::Name,QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(54);
    table->setMinimumHeight(85);table->setMaximumHeight(164);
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
        model->setFrames({});table->hide();commands->hide();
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
            model->setFrames(result.rows);reflect();table->show();commands->show();
        });
        watcher->setFuture(QtConcurrent::run(readFrames,path,cancel));
    };
    QObject::connect(panel,&QObject::destroyed,[pending]{if(*pending)(*pending)->store(true);});
    QObject::connect(input,&AssetInput::pathChanged,panel,load);
    load(input->path());
    return panel;
}
