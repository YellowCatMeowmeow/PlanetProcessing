#include "asset_input.h"
#include <QAction>
#include <QDir>
#include <QDropEvent>
#include <QFileInfo>
#include <QInputDialog>
#include <QMimeData>
#include <QSignalBlocker>
#include <QToolTip>

namespace {
QString localPath(const QMimeData* mime){
    const auto urls=mime->urls();
    if(urls.size()!=1||!urls.front().isLocalFile())return {};
    return QFileInfo(urls.front().toLocalFile()).absoluteFilePath();
}

// A file input stores a reference. Acknowledging MoveAction can make Qt
// remove the original item from a list that also supports internal sorting.
bool acceptReference(QDropEvent* event,const QString& path){
    const auto actions=event->possibleActions();
    if(path.isEmpty()||!(actions&(Qt::CopyAction|Qt::LinkAction))){event->ignore();return false;}
    event->setDropAction(actions.testFlag(Qt::CopyAction)?Qt::CopyAction:Qt::LinkAction);
    event->accept();return true;
}
}

AssetInput::AssetInput(const Tool& tool,std::function<QString(const QString&)> name):tool(tool),displayName(std::move(name)){
    setObjectName("input");setProperty("tool",tool.id);setAcceptDrops(true);
    setPlaceholderText("选择或拖入素材");setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    setMinimumContentsLength(16);
    setContextMenuPolicy(Qt::ActionsContextMenu);
    auto* byPath=new QAction("输入素材路径…",this);addAction(byPath);
    connect(byPath,&QAction::triggered,this,[this]{
        bool accepted=false;
        const auto value=QInputDialog::getText(this,"输入素材路径","图像、录像或序列目录",QLineEdit::Normal,path(),&accepted).trimmed();
        if(!accepted||value.isEmpty())return;
        const auto absolute=QFileInfo(value).absoluteFilePath();
        if(accepts(this->tool,absolute))setPath(absolute,true);
        else QToolTip::showText(mapToGlobal(rect().bottomLeft()),"路径无效或素材类型不兼容",this);
    });
    connect(this,&QComboBox::activated,this,[this](int row){
        const auto value=itemData(row).toString();
        held=!value.isEmpty();document=held&&resolveDocument?resolveDocument(value):nullptr;populate(held?value:active);
    });
    connect(this,&QComboBox::currentIndexChanged,this,[this]{
        setToolTip(path());emit pathChanged(path());
    });
}
void AssetInput::populate(const QString& selected){
    const auto before=path();
    {
        const QSignalBlocker block(this);
        clear();
        if(held)addItem("跟随当前素材");
        auto add=[this](const QString& path){
            addItem(displayName(path),path);setItemData(count()-1,path,Qt::ToolTipRole);
        };
        for(const auto& path:paths)add(path);
        if(!selected.isEmpty()&&findData(selected)<0)add(selected);
        setCurrentIndex(selected.isEmpty()?-1:findData(selected));
        setToolTip(selected);
    }
    if(before!=path())emit pathChanged(path());
}
void AssetInput::setPath(const QString& path,bool hold){
    held=hold;document=hold&&resolveDocument?resolveDocument(path):nullptr;populate(path);
}
void AssetInput::updateAssets(const QStringList& open,const QString& selected){
    paths.clear();for(const auto& path:open)if(accepts(tool,path))paths<<path;
    active=accepts(tool,selected)?selected:QString();
    const auto current=path();
    const auto bound=document?document->property("asset").toString():QString();
    populate(held?(bound.isEmpty()?current:bound):active.isEmpty()&&tool.id=="analyze"&&accepts(tool,current)?current:active);
}
QString AssetInput::droppedPath(const QMimeData* mime) const{
    const auto path=localPath(mime);return !path.isEmpty()&&accepts(tool,path)?path:QString();
}
void AssetInput::dragEnterEvent(QDragEnterEvent* event){
    acceptReference(event,droppedPath(event->mimeData()));
}
void AssetInput::dragMoveEvent(QDragMoveEvent* event){
    acceptReference(event,droppedPath(event->mimeData()));
}
void AssetInput::dropEvent(QDropEvent* event){
    const auto path=droppedPath(event->mimeData());
    if(acceptReference(event,path))setPath(path,true);
}

FileParameter::FileParameter(const Field& spec,std::function<QString(const QString&)> name):field(spec),displayName(std::move(name)){
    setAcceptDrops(true);setClearButtonEnabled(true);setObjectName("file_"+field.key);
    setPlaceholderText(field.fileFilter.isEmpty()?(field.sequenceFile?"拖入图像或录像":"拖入图像或选择文件"):"拖入记录或选择文件");
    connect(this,&QLineEdit::textChanged,this,[this]{
        if(text()!=boundLabel){boundLabel.clear();boundPath.clear();setToolTip({});}
        emit pathChanged();
    });
}
QString FileParameter::path() const{return text()==boundLabel?boundPath:text().trimmed();}
void FileParameter::setPath(const QString& path){
    const auto before=this->path();
    boundPath=path.trimmed();boundLabel=boundPath.isEmpty()?QString():displayName(boundPath);
    {const QSignalBlocker block(this);setText(boundLabel);}
    setToolTip(boundPath);
    if(before!=boundPath)emit pathChanged();
}
void FileParameter::refreshName(){if(!boundPath.isEmpty())setPath(boundPath);}
QString FileParameter::droppedPath(const QMimeData* mime) const{
    const auto path=localPath(mime);
    if(path.isEmpty()||!acceptsFile(field,path))return {};
    return path;
}
void FileParameter::dragEnterEvent(QDragEnterEvent* event){
    if(!event->mimeData()->hasUrls()){QLineEdit::dragEnterEvent(event);return;}
    acceptReference(event,droppedPath(event->mimeData()));
}
void FileParameter::dragMoveEvent(QDragMoveEvent* event){
    if(!event->mimeData()->hasUrls()){QLineEdit::dragMoveEvent(event);return;}
    acceptReference(event,droppedPath(event->mimeData()));
}
void FileParameter::dropEvent(QDropEvent* event){
    if(!event->mimeData()->hasUrls()){QLineEdit::dropEvent(event);return;}
    const auto path=droppedPath(event->mimeData());
    if(acceptReference(event,path))setPath(path);
}
