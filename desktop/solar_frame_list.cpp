#include "solar_frame_list.h"
#include "core.h"
#include "preview_pixels.h"
#include "solar.hpp"
#include "solar_frame_selection.h"
#include <QBitArray>
#include <QCache>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QtWidgets>
#include <algorithm>
#include <atomic>
#include <limits>

namespace {
struct SequenceRows {
    QStringList files;
    int count=0;
    QString error;
};
SequenceRows listFrames(const QString& source){
    SequenceRows rows;
    try{
        const auto path=std::filesystem::canonical(source.toStdWString());
        if(QFileInfo(source).suffix().compare("ser",Qt::CaseInsensitive)==0){
            const sms::SerReader reader(path,nullptr,sms::SequenceMetadata::Preview);
            if(reader.info.frames>std::numeric_limits<int>::max())throw std::runtime_error("录像帧数超出列表范围");
            rows.count=int(reader.info.frames);
        }else{
            for(const auto& file:solar::sequenceImagePaths(path))rows.files<<QString::fromStdWString(file.wstring());
            rows.count=int(rows.files.size());
        }
        if(!rows.count)rows.error="素材没有可列出的帧";
    }catch(const std::exception& error){rows.error=QString::fromUtf8(error.what());}
    return rows;
}

struct Thumbnail {
    QImage image;
    QString error;
};
struct ThumbnailSource {
    std::unique_ptr<sms::SerReader> recording;
    std::atomic_bool cancelled=false;
    Thumbnail read(const QString& file,int serFrame){
        try{
            if(cancelled)return {};
            constexpr sms::RasterSize limit{480,384};
            sms::Image pixels;
            if(serFrame>=0){
                if(!recording)recording=std::make_unique<sms::SerReader>(file.toStdWString(),&cancelled,sms::SequenceMetadata::Preview);
                const auto size=sms::RasterSize{recording->info.w,recording->info.h}.fit(limit);
                pixels=recording->sampledFrame(uint32_t(serFrame),size.w,size.h);
            }else{
                sms::RasterSize original;
                pixels=sms::readImageSampled(file.toStdWString(),nullptr,limit,original);
            }
            return {previewPixels(pixels,{pixels.w,pixels.h},{},&cancelled),{}};
        }catch(const std::exception& error){return {{},QString::fromUtf8(error.what())};}
    }
};

class ScreeningPicture final : public QWidget {
public:
    explicit ScreeningPicture(QWidget* parent):QWidget(parent){
        setObjectName("solarScreenPicture");
        setAccessibleName("原帧预览");
        setToolTip("滚轮逐帧查看");
        setMinimumSize(140,152);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }
    std::function<void(int)> step;
    void showFrame(int index,const Thumbnail& thumbnail={}){
        if(frame==index&&image.cacheKey()==thumbnail.image.cacheKey()&&error==thumbnail.error)return;
        frame=index;
        setProperty("previewedFrame",thumbnail.image.isNull()?0:index+1);
        image=thumbnail.image;error=thumbnail.error;update();
    }
protected:
    void paintEvent(QPaintEvent*) override{
        QPainter painter(this);
        painter.fillRect(rect(),palette().base());
        painter.setPen(palette().text().color());
        auto area=rect().adjusted(6,6,-6,-6);
        if(image.isNull()){
            const auto text=error.isEmpty()?QString("原帧预览"):QString("第 %1 帧预览失败\n%2").arg(frame+1).arg(error);
            painter.drawText(area,Qt::AlignCenter|Qt::TextWordWrap,text);
            return;
        }
        const int banner=fontMetrics().height()+4;
        auto fit=image.size();fit.scale(area.width(),qMax(1,area.height()-banner),Qt::KeepAspectRatio);
        const QRect target(QPoint(area.x()+(area.width()-fit.width())/2,
            area.y()+(area.height()-banner-fit.height())/2),fit);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target,image);
        painter.drawText(area.adjusted(0,area.height()-banner,0,0),Qt::AlignCenter,QString("原帧 %1").arg(frame+1));
    }
    void wheelEvent(QWheelEvent* event) override{
        const int amount=event->angleDelta().y()?event->angleDelta().y():event->pixelDelta().y()*3;
        if(!amount){QWidget::wheelEvent(event);return;}
        wheel+=amount;
        const int delta=wheel/120;wheel%=120;
        if(delta)step(-delta);
        event->accept();
    }
private:
    QImage image;
    QString error;
    int frame=-1,wheel=0;
};
}

class SolarFrameList::Frames final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    QBitArray excluded;
    QString source;
    QStringList files;
    std::function<void()> changed;
    int rowCount(const QModelIndex& parent={}) const override{return parent.isValid()?0:int(excluded.size());}
    int columnCount(const QModelIndex& parent={}) const override{return parent.isValid()?0:3;}
    QVariant headerData(int column,Qt::Orientation orientation,int role) const override{
        if(orientation!=Qt::Horizontal||role!=Qt::DisplayRole)return {};
        return QStringList{"保留","原帧号","文件名"}.value(column);
    }
    Qt::ItemFlags flags(const QModelIndex& index) const override{
        auto result=QAbstractTableModel::flags(index);
        if(index.isValid()&&index.column()==0)result|=Qt::ItemIsUserCheckable;
        return result;
    }
    QVariant data(const QModelIndex& index,int role) const override{
        if(!index.isValid())return {};
        if(index.column()==0&&role==Qt::CheckStateRole)return excluded.testBit(index.row())?Qt::Unchecked:Qt::Checked;
        const auto file=files.isEmpty()?source:files.at(index.row());
        if(role==Qt::ToolTipRole)return file;
        if(role!=Qt::DisplayRole)return {};
        if(index.column()==1)return index.row()+1;
        if(index.column()==2)return QFileInfo(file).fileName();
        return {};
    }
    bool setData(const QModelIndex& index,const QVariant& value,int role) override{
        if(!index.isValid()||index.column()!=0||role!=Qt::CheckStateRole)return false;
        excluded.setBit(index.row(),value.toInt()!=Qt::Checked);
        emit dataChanged(index,index,{Qt::CheckStateRole});
        changed();return true;
    }
    void reset(const QString& path,SequenceRows rows={}){
        beginResetModel();
        source=path;files=std::move(rows.files);excluded=QBitArray(rows.count);
        endResetModel();
    }
    void updateChecks(){
        if(rowCount()>0)emit dataChanged(index(0,0),index(rowCount()-1,0),{Qt::CheckStateRole});
    }
};

struct SolarFrameList::Thumbnails {
    explicit Thumbnails(QWidget* parent):picture(new ScreeningPicture(parent)){}
    ScreeningPicture* picture;
    QCache<int,Thumbnail> cache{32*1024*1024};
    QFutureWatcher<Thumbnail> request;
    std::shared_ptr<ThumbnailSource> source,inFlight;
    int row=-1,desired=-1,direction=1;
};

SolarFrameList::SolarFrameList(QWidget* parent):QWidget(parent),frames(new Frames(this)),
    table(new QTableView(this)),status(new QLabel(this)),thumbs(std::make_unique<Thumbnails>(this)){
    setObjectName("solarFrameSelection");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(4);
    table->setObjectName("solarScreenFrames");
    table->setModel(frames);table->setMinimumSize(205,158);table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Stretch);
    table->verticalHeader()->hide();
    auto* content=new QHBoxLayout;layout->addLayout(content,1);
    content->addWidget(table,3);content->addWidget(thumbs->picture,2);
    auto* row=new QHBoxLayout;layout->addLayout(row);
    auto button=[row](const QString& label,const QString& name){
        auto* b=new QPushButton(label);b->setObjectName(name);row->addWidget(b);return b;
    };
    auto* drop=button("排除所选","solarExcludeFrames");
    auto* keep=button("恢复所选","solarRestoreFrames");
    auto* all=button("全部保留","solarKeepAllFrames");
    row->addStretch();
    status->setTextFormat(Qt::PlainText);status->setWordWrap(true);layout->addWidget(status);
    auto buttons=[=,this]{
        const bool selected=table->selectionModel()->hasSelection();
        drop->setEnabled(selected);keep->setEnabled(selected);all->setEnabled(frames->rowCount()>0);
    };
    connect(table->selectionModel(),&QItemSelectionModel::selectionChanged,this,buttons);
    connect(frames,&QAbstractItemModel::modelReset,this,buttons);
    auto changeSelected=[this](bool excluded){
        for(const auto& index:table->selectionModel()->selectedRows())frames->excluded.setBit(index.row(),excluded);
        frames->updateChecks();publishSelection();
    };
    connect(drop,&QPushButton::clicked,this,[changeSelected]{changeSelected(true);});
    connect(keep,&QPushButton::clicked,this,[changeSelected]{changeSelected(false);});
    connect(all,&QPushButton::clicked,this,[this]{
        frames->excluded.fill(false);frames->updateChecks();publishSelection();
    });
    connect(table->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this](const QModelIndex& current){
        thumbs->direction=current.row()<thumbs->desired?-1:1;
        thumbs->desired=current.row();
        updateThumbnail();
    });
    thumbs->picture->step=[this](int delta){
        if(!frames->rowCount())return;
        const int row=int(std::clamp(qint64(table->currentIndex().row())+delta,qint64(0),qint64(frames->rowCount()-1)));
        table->setCurrentIndex(frames->index(row,1));
    };
    connect(&thumbs->request,&QFutureWatcher<Thumbnail>::finished,this,[this]{
        auto thumbnail=thumbs->request.result();
        if(thumbs->source==thumbs->inFlight){
            const auto cost=qMax<qsizetype>(1,thumbnail.image.sizeInBytes());
            thumbs->cache.insert(thumbs->row,new Thumbnail(std::move(thumbnail)),cost);
        }
        thumbs->inFlight.reset();thumbs->row=-1;
        updateThumbnail();
    });
    frames->changed=[this]{publishSelection();};
    buttons();
}
SolarFrameList::~SolarFrameList(){
    if(thumbs->source)thumbs->source->cancelled=true;
}
void SolarFrameList::showEvent(QShowEvent* event){
    QWidget::showEvent(event);
    updateThumbnail();
}
void SolarFrameList::resetThumbnails(){
    if(thumbs->source)thumbs->source->cancelled=true;
    thumbs->source.reset();
    thumbs->cache.clear();thumbs->desired=-1;thumbs->picture->showFrame(-1);
}
void SolarFrameList::setSource(const QString& path){
    const auto resolved=QFileInfo(path).canonicalFilePath();
    if(source==resolved)return;
    source=resolved;++revision;resetThumbnails();frames->reset(source);
    if(manual)load();
}
void SolarFrameList::setManual(bool enabled){
    if(manual==enabled)return;
    manual=enabled;++revision;
    if(manual)load();
    else resetThumbnails();
}
void SolarFrameList::load(){
    if(source.isEmpty()){status->setText("请选择要筛选的图像序列或 SER");return;}
    status->setText("正在读取帧清单…");
    auto* watcher=new QFutureWatcher<SequenceRows>(this);
    const int request=revision;
    connect(watcher,&QFutureWatcher<SequenceRows>::finished,this,[this,watcher,request]{
        auto rows=watcher->result();watcher->deleteLater();
        if(request!=revision)return;
        if(!rows.error.isEmpty()){frames->reset(source);status->setText(rows.error);return;}
        resetThumbnails();
        frames->reset(source,std::move(rows));restoreSelection();
        thumbs->source=std::make_shared<ThumbnailSource>();
        table->setCurrentIndex(frames->index(0,1));
        updateThumbnail();
    });
    watcher->setFuture(QtConcurrent::run(listFrames,source));
}
void SolarFrameList::setSelection(const QVariantMap& value){
    if(saved==value)return;
    saved=value;restoreSelection();emit selectionChanged();
}
void SolarFrameList::restoreSelection(){
    const auto count=frames->rowCount();
    if(!count)return;
    frames->excluded.fill(false);
    QString error;
    if(QFileInfo(saved.value("source").toString()).canonicalFilePath().compare(source,Qt::CaseInsensitive)==0){
        try{
            if(saved.value("count").toInt()!=count)
                throw std::runtime_error("素材帧数已变更，请重新确认手动筛帧清单");
            for(const auto& [first,last]:pp::parseSolarFrameRanges(saved.value("excluded").toString().toStdString(),count))
                frames->excluded.fill(true,qsizetype(first),qsizetype(last));
        }catch(const std::exception& problem){error=QString::fromUtf8(problem.what());}
    }
    frames->updateChecks();
    const auto removed=frames->excluded.count(true);
    status->setText(error.isEmpty()?QString("保留 %1 / %2 帧 · 排除 %3").arg(count-removed).arg(count).arg(removed):error);
}
void SolarFrameList::publishSelection(){
    QStringList ranges;
    const auto count=frames->rowCount();
    for(int i=0;i<count;){
        if(!frames->excluded.testBit(i)){++i;continue;}
        const int first=++i;
        while(i<count&&frames->excluded.testBit(i))++i;
        ranges<<(first==i?QString::number(first):QString("%1-%2").arg(first).arg(i));
    }
    const auto removed=frames->excluded.count(true);
    status->setText(removed==count?"请至少保留一帧":QString("保留 %1 / %2 帧 · 排除 %3").arg(count-removed).arg(count).arg(removed));
    const QVariantMap value=ranges.isEmpty()?QVariantMap{}:QVariantMap{{"source",source},{"count",count},{"excluded",ranges.join(',')}};
    if(saved!=value){saved=value;emit selectionChanged();}
}
void SolarFrameList::updateThumbnail(){
    const int desired=thumbs->desired,count=frames->rowCount();
    if(!isVisible()||!thumbs->source||desired<0||desired>=count)return;
    auto* cached=thumbs->cache.object(desired);
    if(cached)thumbs->picture->showFrame(desired,*cached);
    if(thumbs->inFlight)return;
    int next=cached?-1:desired;
    // Warm nearby frames in the direction of browsing, one decode at a time.
    for(int distance=1;cached&&next<0&&distance<=6;++distance){
        for(const int sign:{thumbs->direction,-thumbs->direction}){
            const auto candidate=qint64(desired)+sign*distance;
            if(candidate>=0&&candidate<count&&!thumbs->cache.contains(int(candidate))){next=int(candidate);break;}
        }
    }
    if(next<0)return;
    thumbs->row=next;thumbs->inFlight=thumbs->source;
    const bool ser=frames->files.isEmpty();
    thumbs->request.setFuture(QtConcurrent::run([decoder=thumbs->source,file=ser?source:frames->files.at(next),ser,next]{
        return decoder->read(file,ser?next:-1);
    }));
}
