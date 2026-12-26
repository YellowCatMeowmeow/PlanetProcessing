#include "asset_input.h"
#include <QAction>
#include <QDir>
#include <QDropEvent>
#include <QFileInfo>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMimeData>
#include <QSignalBlocker>
#include <QStylePainter>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace {
QString pastedPath(QString path){
    path=path.trimmed();
    if(path.size()>=2&&path.startsWith('"')&&path.endsWith('"'))path=path.mid(1,path.size()-2);
    if(path.startsWith("file:",Qt::CaseInsensitive)&&QUrl(path).isLocalFile())path=QUrl(path).toLocalFile();
    return QDir::fromNativeSeparators(path);
}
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
    setFocusPolicy(Qt::StrongFocus);
    setContextMenuPolicy(Qt::ActionsContextMenu);
    binding=new QAction(this);binding->setCheckable(true);
    connect(binding,&QAction::triggered,this,[this](bool on){setPath(on?path():active,on);});
    updateBinding();
    auto* byPath=new QAction("输入素材路径…",this);byPath->setObjectName("enterAssetPath");addAction(byPath);
    connect(byPath,&QAction::triggered,this,[this]{
        QDialog dialog(this);dialog.setWindowTitle("输入素材路径");dialog.setMinimumWidth(420);
        auto* layout=new QVBoxLayout(&dialog);
        layout->addWidget(new QLabel("图像、录像或序列目录"));
        auto* edit=new QLineEdit(QDir::toNativeSeparators(path()));edit->selectAll();layout->addWidget(edit);
        auto* message=new QLabel;message->setWordWrap(true);layout->addWidget(message);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);layout->addWidget(buttons);
        connect(edit,&QLineEdit::textChanged,message,&QLabel::clear);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
            const auto file=pastedPath(edit->text());
            if(file.isEmpty()||!QFileInfo::exists(file))message->setText("找不到文件或目录，请检查路径。");
            else if(!accepts(this->tool,QFileInfo(file).absoluteFilePath()))message->setText("素材类型与当前程序不兼容，请选择其他素材。");
            else{dialog.accept();return;}
            edit->setFocus();
        });
        if(dialog.exec()==QDialog::Accepted)setPath(QFileInfo(pastedPath(edit->text())).absoluteFilePath(),true);
    });
    connect(this,&QComboBox::activated,this,[this](int row){
        const auto value=itemData(row).toString();
        setPath(value.isEmpty()?active:value,!value.isEmpty());
    });
    connect(this,&QComboBox::currentIndexChanged,this,[this]{
        updateBinding();emit pathChanged(path());
    });
}
void AssetInput::paintEvent(QPaintEvent* event){
    if(currentIndex()<0||isEditable()){QComboBox::paintEvent(event);return;}
    QStyleOptionComboBox option;initStyleOption(&option);
    const int width=style()->subControlRect(QStyle::CC_ComboBox,&option,QStyle::SC_ComboBoxEditField,this).width();
    // Keep both the observation date and the output/channel suffix visible.
    // Only elide the painted label, never the value, popup rows or accessibility text.
    option.currentText=option.fontMetrics.elidedText(option.currentText,Qt::ElideMiddle,qMax(0,width-8));
    QStylePainter painter(this);
    painter.drawComplexControl(QStyle::CC_ComboBox,option);
    painter.drawControl(QStyle::CE_ComboBoxLabel,option);
}
void AssetInput::wheelEvent(QWheelEvent* event){
    if(!hasFocus()){event->ignore();return;}
    QComboBox::wheelEvent(event);
}
void AssetInput::changeEvent(QEvent* event){
    QComboBox::changeEvent(event);
    if(binding&&event->type()==QEvent::EnabledChange)updateBinding();
}
void AssetInput::updateBinding(){
    binding->setText(held?"已固定":"跟随");
    binding->setChecked(held);
    binding->setEnabled(isEnabled()&&(held||!path().isEmpty()));
    const QString hint=held?"已固定输入，切换窗口不会更换素材。点击恢复跟随。":
        "跟随当前选中的兼容素材。点击固定当前输入。";
    binding->setToolTip(hint);
    setToolTip(path().isEmpty()?hint:hint+"\n"+QDir::toNativeSeparators(path()));
}
void AssetInput::populate(const QString& selected){
    const auto before=path();
    {
        const QSignalBlocker block(this);
        clear();
        if(held)addItem("跟随当前素材");
        auto add=[this](const QString& path){
            const auto title=held&&document&&document->property("asset").toString()==path?
                document->property("windowTitle").toString():QString();
            addItem(title.isEmpty()?displayName(path):title,path);setItemData(count()-1,path,Qt::ToolTipRole);
        };
        for(const auto& path:paths)add(path);
        if(!selected.isEmpty()&&findData(selected)<0)add(selected);
        setCurrentIndex(selected.isEmpty()?-1:findData(selected));
        updateBinding();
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
        // Qt undo restores the short label, so keep its path until a new file is bound.
        setToolTip(text()==boundLabel?boundPath:QString());
        emit pathChanged();
    });
}
QString FileParameter::path() const{return text()==boundLabel?boundPath:pastedPath(text());}
void FileParameter::setPath(const QString& path){
    const auto before=this->path();
    boundPath=path.trimmed();boundLabel=boundPath.isEmpty()?QString():displayName(boundPath);
    {const QSignalBlocker block(this);setText(boundLabel);}
    setToolTip(boundPath);
    if(before!=boundPath)emit pathChanged();
}
void FileParameter::refreshName(){
    if(!boundPath.isEmpty()&&text()==boundLabel&&displayName(boundPath)!=boundLabel)setPath(boundPath);
}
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
