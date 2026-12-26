#include "workspace.h"
#include "parameter_compare.h"
#include "solar_layer_plan.h"
#include "container_drop_list.h"
#include "effect_controls.h"
#include "workspace_state.h"
#include "process_drag.h"
#include "process_job.h"
#include "preview_window.h"
#include "asset_input.h"
#include "tool_icon_registry.h"
#include <QtWidgets>
#include <algorithm>

namespace {
enum RowRole { Path=Qt::UserRole, Step, RowId };
QPushButton* button(QHBoxLayout* row,const QString& name,const QString& text){
    auto* b=new QPushButton(text);b->setObjectName(name);row->addWidget(b);return b;
}
}

class ContainerPanel : public QWidget {
protected:
    Workspace& host;
    const Tool& type;
    DropList* list=new DropList;
    QLabel* state=new QLabel("就绪");
    QVBoxLayout* layout=new QVBoxLayout(this);
    QHBoxLayout* tools=new QHBoxLayout;
    QHBoxLayout* actions=new QHBoxLayout;
    ContainerRun* runner=new ContainerRun(this);
    QPushButton* stop;
    int skipped=0;
    virtual QVariantMap preset() const=0;
    virtual void updateButtons()=0;
    void start(QVector<JobTarget> targets,QVector<ProcessStep> steps,bool copy){
        if(runner->busy() || targets.isEmpty() || steps.isEmpty())return;
        for(auto& t:targets)if(t.window&&t.window->property("manifest").isValid()){
            t.path=host.visibleSource(t.window);if(t.path.isEmpty())return;
            copy=true;
        }
        setProperty("completed",false);stop->setEnabled(true);
        runner->start(std::move(targets),std::move(steps),copy,host.resultsDir);
        updateButtons();
    }
public:
    QVariantMap currentPreset() const{return preset();}
    ContainerPanel(Workspace& host,const Tool& type,const QString& hint):host(host),type(type){
        auto* help=new QLabel(hint);help->setWordWrap(true);
        layout->addWidget(help);layout->addLayout(tools);layout->addWidget(list,1);
        state->setObjectName("containerState");state->setTextFormat(Qt::PlainText);state->setWordWrap(true);
        layout->addWidget(state);
        auto* jobProgress=new ProgressPanel(this);
        layout->addWidget(jobProgress);
        runner->setProgressPanel(jobProgress);
        layout->addLayout(actions);
        auto* save=button(actions,"pinContainer","保存为桌面图标…");actions->addStretch();
        stop=button(actions,"stop","停止");stop->setEnabled(false);
        connect(stop,&QPushButton::clicked,runner,&ContainerRun::cancel);
        connect(save,&QPushButton::clicked,this,[this]{
            bool ok=false;auto name=QInputDialog::getText(this,"保存容器","图标名称",QLineEdit::Normal,this->type.name,&ok);
            if(ok&&!name.trimmed().isEmpty())this->host.pin(this->type,preset(),name.trimmed());
        });
        runner->progress=[this](const QString& message){state->setText(message);this->host.note(message);};
        runner->finished=[this](int ok,int failed,bool stopped){
            auto summary=QString("%1 · 成功 %2，失败 %3").arg(stopped?"已停止":"完成").arg(ok).arg(failed);
            if(failed)summary+="（详见处理记录）";
            if(skipped)summary+=QString("，跳过 %1 项（输入不兼容）").arg(skipped);
            skipped=0;
            state->setText(summary);this->host.note(summary);stop->setEnabled(false);setProperty("completed",!stopped&&!failed);
            updateButtons();
        };
    }
};

class ImageContainer final : public ContainerPanel {
    ProcessHandle* handle=new ProcessHandle(this);
    QTabWidget* tabs=new QTabWidget;
    ContainerMediaList* results=new ContainerMediaList;
    QPushButton *files,*opened,*openSelected,*remove,*asSequence,*previewSelected;
    QCheckBox* onlySelected=new QCheckBox("仅处理所选");
    QLabel* scope=new QLabel;
    QPushButton* reuse=new QPushButton("继续处理所选");
    QToolButton* undoRemoval=new QToolButton;
    struct RemovedMedia {int index;QString path,label;};
    QVector<RemovedMedia> removed;
    ContainerMediaList* removedFrom=nullptr;
    QTimer navigation;
    bool importing=false;
    ContainerMediaList* currentList() const{return tabs->currentIndex()==0?list:results;}
    static QListWidgetItem* findPath(const QListWidget& rows,const QString& path){
        for(int i=0;i<rows.count();++i)if(rows.item(i)->data(Path).toString().compare(path,Qt::CaseInsensitive)==0)return rows.item(i);
        return nullptr;
    }
    void setMedia(QListWidgetItem* row,const QString& path,const QString& label){
        row->setData(Path,path);row->setText(label.isEmpty()?host.assetName(path):label);row->setToolTip(path);
        row->setSizeHint({1,list->fontMetrics().height()+10});
    }
    void append(QListWidget& rows,const QString& file,const QString& label={}){
        const auto path=QFileInfo(file).absoluteFilePath();
        if((isImage(path)||isSequence(path))&&!findPath(rows,path))insertMedia(rows,path,label);
    }
    void insertMedia(QListWidget& rows,const QString& path,const QString& label={}){
        auto* row=new QListWidgetItem;
        setMedia(row,path,label);rows.addItem(row);
    }
    void previewMedia(QListWidget* rows,QListWidgetItem* row,bool keepFocus=false){
        navigation.stop();
        if(!row)return;
        const auto path=row->data(Path).toString();
        host.showPreview(path,nullptr,{},rows,false,host.frameForPreview(path));
        if(keepFocus){
            host.activateDocument(qobject_cast<QMdiSubWindow*>(parentWidget()));
            rows->setFocus();
        }
    }
    bool eventFilter(QObject* obj,QEvent* event) override{
        if(event->type()==QEvent::FocusOut)navigation.stop();
        if(obj==currentList()&&(event->type()==QEvent::KeyPress||event->type()==QEvent::ShortcutOverride)){
            auto* key=static_cast<QKeyEvent*>(event);
            const auto code=key->key();
            const auto modifiers=key->modifiers()&~Qt::KeypadModifier;
            QAbstractButton* action=nullptr;
            if(key->matches(QKeySequence::Undo)&&removedFrom==obj&&undoRemoval->isEnabled())action=undoRemoval;
            if(modifiers==Qt::NoModifier){
                if(code==Qt::Key_Delete)action=remove;
                if(code==Qt::Key_Space)action=previewSelected;
                if(code==Qt::Key_Return||code==Qt::Key_Enter)action=openSelected;
            }
            if(action){
                key->accept();
                if(event->type()==QEvent::KeyPress&&!key->isAutoRepeat()){navigation.stop();action->click();}
                return true;
            }
            if(event->type()!=QEvent::KeyPress)return false;
            if(code==Qt::Key_Up||code==Qt::Key_Down||code==Qt::Key_PageUp||code==Qt::Key_PageDown||
               code==Qt::Key_Home||code==Qt::Key_End)navigation.start();
        }
        return ContainerPanel::eventFilter(obj,event);
    }
    void removeSelection(){
        auto* rows=currentList();
        const auto items=selectedInOrder(*rows);
        if(items.isEmpty()||runner->busy())return;
        navigation.stop();removed.clear();removedFrom=rows;
        for(auto* row:items)removed.append({rows->row(row),row->data(Path).toString(),row->text()});
        {
            const QScopedValueRollback<bool> block(importing,true);
            for(auto i=items.crbegin();i!=items.crend();++i)delete *i;
            rows->clearSelection();
        }
        state->setText(QString("从列表移除 %1 项，磁盘文件已保留。").arg(removed.size()));
        updateButtons();
    }
    void restoreRemoved(){
        if(!removedFrom||runner->busy()||currentList()!=removedFrom)return;
        auto* rows=removedFrom;
        int restored=0;
        {
            const QScopedValueRollback<bool> block(importing,true);
            QSet<QString> known;
            for(int i=0;i<rows->count();++i)known.insert(rows->item(i)->data(Path).toString().toCaseFolded());
            rows->clearSelection();
            for(const auto& entry:std::as_const(removed)){
                if(known.contains(entry.path.toCaseFolded()))continue;
                auto* item=new QListWidgetItem;
                setMedia(item,entry.path,entry.label);
                rows->insertItem(qMin(entry.index,rows->count()),item);
                item->setSelected(true);
                if(!restored)rows->setCurrentItem(item,QItemSelectionModel::NoUpdate);
                ++restored;
            }
        }
        state->setText(QString("恢复 %1 项，跳过重复的 %2 项。").arg(restored).arg(removed.size()-restored));
        removed.clear();removedFrom=nullptr;updateButtons();rows->setFocus();
    }
    void reuseResults(){
        if(runner->busy()||currentList()!=results)return;
        const auto selected=selectedInOrder(*results);
        QHash<QString,QListWidgetItem*> existing;
        for(int i=0;i<list->count();++i)existing.insert(list->item(i)->data(Path).toString().toCaseFolded(),list->item(i));
        QList<QListWidgetItem*> targets;
        {
            const QScopedValueRollback<bool> block(importing,true);
            for(auto* item:selected){
                const auto path=item->data(Path).toString();
                if(!isImage(path)&&!isSequence(path))continue;
                auto*& row=existing[path.toCaseFolded()];
                if(!row){
                    row=item->clone();
                    list->addItem(row);
                }
                targets<<row;
            }
            if(targets.isEmpty()){state->setText("选中的结果均不可用，请检查文件是否存在。");return;}
            list->clearSelection();
            for(auto* item:targets)item->setSelected(true);
            list->setCurrentItem(targets.first(),QItemSelectionModel::NoUpdate);
            onlySelected->setChecked(true);
        }
        tabs->setCurrentIndex(0);
        list->scrollToItem(targets.first());
        list->setFocus();
        auto info=QString("已选中 %1 项，原结果仍保留在处理结果页。").arg(targets.size());
        if(targets.size()<selected.size())info+=QString("跳过 %1 个不可用文件。").arg(selected.size()-targets.size());
        state->setText(info);
    }
    void openMedia(const QList<QListWidgetItem*>& items){
        QStringList paths;
        for(auto* row:items)paths<<row->data(Path).toString();
        int missing=0;
        for(const auto& path:paths){
            if(isImage(path)||isSequence(path))host.openAsset(path);
            else ++missing;
        }
        if(missing)state->setText(QString("有 %1 个所选素材无法打开").arg(missing));
    }
    static QList<QListWidgetItem*> selectedInOrder(QListWidget& rows){
        auto selected=rows.selectedItems();
        std::sort(selected.begin(),selected.end(),[&](auto* a,auto* b){return rows.row(a)<rows.row(b);});
        return selected;
    }
    void moveSelection(QListWidget& from,QListWidget& to){
        if(runner->busy())return;
        int moved=0,duplicates=0;
        QSet<QString> known;
        for(int i=0;i<to.count();++i)known.insert(to.item(i)->data(Path).toString().toCaseFolded());
        {
            const QScopedValueRollback<bool> block(importing,true);
            for(auto* item:selectedInOrder(from)){
                const auto path=item->data(Path).toString().toCaseFolded();
                if(known.contains(path)){++duplicates;continue;}
                known.insert(path);
                to.addItem(from.takeItem(from.row(item)));++moved;
            }
        }
        updateButtons();
        state->setText(QString("已移动 %1 项，重复的 %2 项保留在原列表。").arg(moved).arg(duplicates));
    }
    QStringList readList(const QString& path){
        QFile f(path);if(!f.open(QIODevice::ReadOnly)){state->setText(f.errorString());return {};}
        const auto base=QFileInfo(path).absoluteDir();QStringList paths;bool first=true;
        while(!f.atEnd()){
            auto line=f.readLine();if(first&&line.startsWith("\xEF\xBB\xBF"))line.remove(0,3);first=false;
            if(line.endsWith('\n'))line.chop(1);if(line.endsWith('\r'))line.chop(1);
            if(line.isEmpty()||line.startsWith('#'))continue;
            const auto file=base.absoluteFilePath(QString::fromUtf8(line));if(!isImage(file)){state->setText("列表中有无法打开的图像  "+file);return {};}
            paths<<file;
        }
        return paths;
    }
    void addFiles(const QStringList& paths,bool expandLists){
        if(paths.isEmpty())return;
        // Deduplicate once per import. Keep a workbench sequence as one item;
        // an external .smslist is validated in full before expanding its rows.
        QSet<QString> known;
        for(int i=0;i<list->count();++i)known.insert(list->item(i)->data(Path).toString().toCaseFolded());
        auto insert=[&](const QString& path){
            const auto key=path.toCaseFolded();if(known.contains(key))return;
            known.insert(key);insertMedia(*list,path);
        };
        {
            const QScopedValueRollback<bool> block(importing,true);
            for(const auto& file:paths){
                const auto path=QFileInfo(file).absoluteFilePath();
                if(expandLists&&path.endsWith(".smslist",Qt::CaseInsensitive)&&QFileInfo(path).isFile()){
                    for(const auto& item:readList(path))insert(item);
                }else if(isImage(path)||isSequence(path))insert(path);
            }
        }
        updateButtons();
    }
    void openSequence(bool selectedOnly=false){
        if(runner->busy())return;
        auto* rows=currentList();QStringList stills;
        for(int i=0;i<rows->count();++i){
            auto* item=rows->item(i);
            if(selectedOnly&&!item->isSelected())continue;
            const auto path=item->data(Path).toString();
            if(isImage(path))stills<<path;
            else if(selectedOnly){
                state->setText("所选项目包含录像、序列或缺失的文件，请仅选择可用的静态图像。");
                return;
            }
        }
        if(stills.isEmpty())return;
        const auto folder=QDir(QDir(host.resultsDir).filePath("image-lists"));if(!folder.mkpath(".")){state->setText("无法创建图像列表目录");return;}
        const auto base=QFileInfo(stills.front()).completeBaseName().left(50);
        const auto path=folder.filePath(base+QString("-%1幅-").arg(stills.size())+QUuid::createUuid().toString(QUuid::Id128).left(8)+".smslist");
        QSaveFile f(path);if(!f.open(QIODevice::WriteOnly)){state->setText(f.errorString());return;}
        for(const auto& p:stills){
            const auto line=p.toUtf8()+'\n';if(f.write(line)!=line.size()){state->setText(f.errorString());return;}
        }
        if(!f.commit()){state->setText(f.errorString());return;}
        host.openAsset(path);state->setText(QString("已按列表顺序打开 %1 幅静态图像").arg(stills.size()));
    }
    static QVariantList storeMedia(const QListWidget& rows,bool recordSelection=false){
        QVariantList items;for(int i=0;i<rows.count();++i){
            auto* row=rows.item(i);QVariantMap item{{"path",row->data(Path)},{"label",row->text()}};
            if(recordSelection&&row->isSelected())item["selected"]=true;
            items<<item;
        }
        return items;
    }
    void restoreMedia(QListWidget& rows,const QVariantList& items){
        const QScopedValueRollback<bool> block(importing,true);
        QSet<QString> restored;
        for(const auto& item:items){
            const auto entry=item.toMap();const auto path=entry["path"].toString();
            const auto key=path.toCaseFolded();if(path.isEmpty()||restored.contains(key))continue;restored.insert(key);
            insertMedia(rows,path,entry["label"].toString());
            if(entry.value("selected").toBool())rows.item(rows.count()-1)->setSelected(true);
        }
    }
    QVariantMap preset() const override{
        return {{"images",storeMedia(*list,onlySelected->isChecked())},{"results",storeMedia(*results)},
                {"onlySelected",onlySelected->isChecked()},{"showResults",currentList()==results}};
    }
    bool applyRecipe(const QVector<ProcessStep>& steps,bool copy,bool submit){
        if(runner->busy()||currentList()!=list||steps.isEmpty()||!list->count())return false;
        for(const auto& step:steps)if(!parameterProblem(*step.tool,step.values).isEmpty())return false;
        QVector<JobTarget> inputs;
        int incompatible=0;
        bool compatible=false;
        for(int i=0;i<list->count();++i){
            if(onlySelected->isChecked()&&!list->item(i)->isSelected())continue;
            const auto path=list->item(i)->data(Path).toString();
            auto* window=host.assetWindow(path);
            // Only the first step sees the original. Stacking, for example, turns a movie into a still.
            if(!host.targetProblem(*steps.front().tool,path,window).isEmpty()){
                if(!submit)continue;
                if(QFileInfo::exists(path)){++incompatible;continue;}
                // Missing inputs still belong in the per-file error report.
            }else{
                if(!submit)return true;
                compatible=true;
            }
            inputs<<JobTarget{path,window};
        }
        if(!compatible)return false;
        skipped=incompatible;
        start(std::move(inputs),steps,copy);
        return true;
    }
    void updateButtons() override{
        if(importing)return;
        const bool idle=!runner->busy();
        const auto* rows=currentList();const bool onInputs=rows==list;
        const int count=rows->selectedItems().size();
        const bool selected=count>0;
        const bool limited=onlySelected->isChecked();
        undoRemoval->setVisible(removedFrom==rows);undoRemoval->setEnabled(idle&&removedFrom==rows);
        onlySelected->setVisible(onInputs);onlySelected->setEnabled(idle);
        reuse->setVisible(!onInputs);reuse->setEnabled(idle&&!onInputs&&selected);
        files->setVisible(onInputs);opened->setVisible(onInputs);
        const auto range=limited?QString("所选 %1 项").arg(count):QString("全部 %1 项").arg(rows->count());
        scope->setText(!onInputs?QString("已选 %1 / %2 项").arg(count).arg(rows->count()):
            !idle?QString("正在处理，选择变化不影响本次任务"):
            limited&&!selected?QString("请先选中素材"):QString("批处理范围 · %1").arg(range));
        handle->setToolTip("拖到处理窗口或程序容器，将处理"+range);
        files->setEnabled(idle&&onInputs);opened->setEnabled(idle&&onInputs);remove->setEnabled(idle&&selected);
        bool hasStill=false;
        for(int i=0;idle&&!hasStill&&i<rows->count();++i)hasStill=isImage(rows->item(i)->data(Path).toString());
        asSequence->setEnabled(hasStill);list->setDragEnabled(idle);
        handle->setEnabled(idle&&onInputs&&list->count()>0&&(!limited||selected));
        previewSelected->setEnabled(selected||rows->currentItem());openSelected->setEnabled(selected);
        tabs->setTabText(0,list->count()?QString("素材 (%1)").arg(list->count()):QString("素材"));
        tabs->setTabText(1,results->count()?QString("处理结果 (%1)").arg(results->count()):QString("处理结果"));
    }
public:
    ImageContainer(Workspace& host,const Tool& type,const QVariantMap& saved):ContainerPanel(host,type,
        "拖入程序批量处理。单击或 ↑↓ 预览，双击或回车打开。"){
        tabs->setObjectName("imageContainerTabs");results->setObjectName("containerResults");
        results->dragId=QUuid::createUuid().toByteArray();
        results->setDragDropMode(QAbstractItemView::DragOnly);
        results->setDefaultDropAction(Qt::CopyAction);
        results->setAlternatingRowColors(true);
        delete layout->replaceWidget(list,tabs);
        tabs->addTab(list,"素材");tabs->addTab(results,"处理结果");
        files=button(tools,"addFiles","添加素材…");opened=button(tools,"addOpen","加入已打开素材");tools->addStretch();
        reuse->setObjectName("reuseResults");tools->insertWidget(2,reuse);
        reuse->setToolTip("保留原结果，加入素材列表并切换到仅处理所选。已存在的素材不会重复加入。");
        connect(reuse,&QPushButton::clicked,this,&ImageContainer::reuseResults);
        auto* rangeRow=new QHBoxLayout;
        layout->insertLayout(layout->indexOf(tabs),rangeRow);
        onlySelected->setObjectName("onlySelected");scope->setObjectName("batchScope");
        onlySelected->setToolTip("同时影响拖入程序和拖出容器。用 Ctrl 或 Shift 多选，空选时禁止批处理。");
        onlySelected->setChecked(saved.value("onlySelected").toBool());
        undoRemoval->setObjectName("undoRemoval");undoRemoval->setText("撤销移除");
        undoRemoval->setToolTip("恢复上一次移除的条目（Ctrl+Z）");
        connect(undoRemoval,&QToolButton::clicked,this,&ImageContainer::restoreRemoved);
        rangeRow->addWidget(onlySelected);rangeRow->addWidget(undoRemoval);rangeRow->addStretch();rangeRow->addWidget(scope);
        connect(onlySelected,&QCheckBox::toggled,this,[this]{updateButtons();});
        openSelected=button(tools,"openSelected","打开所选");previewSelected=button(tools,"previewSelected","预览");remove=button(tools,"remove","移除");
        asSequence=button(actions,"openSequence","按列表打开图像序列");
        actions->insertWidget(0,handle);
        handle->snapshot=[this]{
            auto* batch=new ImageBatchDrop(handle);
            batch->apply=[this](const QVector<ProcessStep>& steps,bool copy,bool submit){return applyRecipe(steps,copy,submit);};
            return batch;
        };
        asSequence->setToolTip("按列表顺序打开当前页全部静态图像。仅使用所选图像时，在列表中按 Ctrl+Enter。");
        connect(asSequence,&QPushButton::clicked,this,[this]{openSequence();});
        list->setDragDropMode(QAbstractItemView::InternalMove);list->setDefaultDropAction(Qt::MoveAction);
        navigation.setSingleShot(true);navigation.setInterval(90);
        connect(&navigation,&QTimer::timeout,this,[this]{
            auto* rows=currentList();
            previewMedia(rows,rows->currentItem(),true);
        });
        for(auto* rows:{static_cast<ContainerMediaList*>(list),results}){
            rows->installEventFilter(this);
            rows->setDragEnabled(true);
            rows->setSelectionMode(QAbstractItemView::ExtendedSelection);
            rows->setProperty("containerPreview",true);
            connect(rows->model(),&QAbstractItemModel::rowsInserted,this,[this]{updateButtons();});
            connect(rows->model(),&QAbstractItemModel::rowsRemoved,this,[this]{updateButtons();});
            connect(rows,&QListWidget::itemSelectionChanged,this,[this]{updateButtons();});
            connect(rows,&QListWidget::currentItemChanged,this,[this]{updateButtons();});
            connect(rows,&QListWidget::itemClicked,this,[this,rows](QListWidgetItem* row){
                if(rows->selectedItems().size()==1&&row->isSelected()&&
                   !(QApplication::keyboardModifiers()&(Qt::ControlModifier|Qt::ShiftModifier)))previewMedia(rows,row,true);
            });
            connect(rows,&QListWidget::itemDoubleClicked,this,[this](QListWidgetItem* row){openMedia({row});});
            auto* sequence=new QAction("按所选图像打开序列",rows);
            sequence->setObjectName("openSelectedSequence");rows->addAction(sequence);
            sequence->setShortcuts({QKeySequence(Qt::CTRL|Qt::Key_Return),QKeySequence(Qt::CTRL|Qt::Key_Enter)});
            sequence->setShortcutContext(Qt::WidgetShortcut);
            connect(sequence,&QAction::triggered,this,[this,rows]{if(currentList()==rows)openSequence(true);});
            rows->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(rows,&QListWidget::customContextMenuRequested,this,[this,rows,sequence](QPoint pos){
                if(rows->selectedItems().isEmpty())return;
                QMenu menu;auto* open=menu.addAction("打开所选");
                menu.addAction("预览当前项    Space",previewSelected,&QPushButton::click);
                menu.addAction(sequence);
                if(rows==results)menu.addAction(reuse->text(),reuse,&QPushButton::click)->setEnabled(reuse->isEnabled());
                menu.addSeparator();
                auto* move=menu.addAction(rows==list?"移到处理结果":"移到素材");move->setEnabled(!runner->busy());
                menu.addAction("从列表移除    Delete",remove,&QPushButton::click)->setEnabled(remove->isEnabled());
                const auto* action=menu.exec(rows->viewport()->mapToGlobal(pos));
                if(action==open)openMedia(selectedInOrder(*rows));
                else if(action==move)moveSelection(*rows,rows==list?*results:*list);
            });
        }
        connect(tabs,&QTabWidget::currentChanged,this,[this]{navigation.stop();updateButtons();});
        connect(files,&QPushButton::clicked,this,[this]{
            addFiles(QFileDialog::getOpenFileNames(this,"添加图像、录像或序列",{},mediaFileFilter()),true);
        });
        connect(opened,&QPushButton::clicked,this,[this]{addFiles(this->host.assets(),false);});
        remove->setToolTip("从当前列表移除所选项（Delete），磁盘文件会保留。");
        connect(remove,&QPushButton::clicked,this,&ImageContainer::removeSelection);
        connect(openSelected,&QPushButton::clicked,this,[this]{openMedia(selectedInOrder(*currentList()));});
        connect(previewSelected,&QPushButton::clicked,this,[this]{
            auto* rows=currentList();auto* row=rows->currentItem();
            if(!row||!row->isSelected()){
                const auto items=selectedInOrder(*rows);
                if(!items.isEmpty())row=items.first();
            }
            previewMedia(rows,row,true);
        });
        list->externalDrop=[this](const QMimeData* mime,bool submit){
            if(runner->busy()||currentList()!=list)return false;
            if(mime->hasUrls()){
                if(mime->data(assetDragMime)==results->dragId)return false;
                QStringList paths;
                for(const auto& url:mime->urls())if(url.isLocalFile()){
                    const auto f=url.toLocalFile();
                    if(!isImage(f)&&!isSequence(f))continue;
                    if(!submit)return true;
                    paths<<f;
                }
                if(paths.isEmpty())return false;
                addFiles(paths,!mime->hasFormat(assetDragMime));
                return true;
            }
            bool copy=true;auto steps=this->host.droppedSteps(mime,copy);
            return applyRecipe(steps,copy,submit);
        };
        runner->publish=[this](const JobTarget& source,const Tool& tool,const QString& output,const QByteArray& reply,bool copy){
            auto* row=findPath(*list,source.path);if(!row&&!copy)return;
            const auto paths=tool.id=="segment-export"?exportedSegments(output,reply):productPaths(tool,output,reply);
            const auto title=(row?row->text():QFileInfo(source.path).fileName())+" · "+tool.name;
            if(paths.isEmpty()){this->host.addResult(tool,output,reply,source.destination(),source.path,copy);return;}
            if(!copy&&source.window)this->host.addResult(tool,output,reply,source.destination(),source.path,false);
            for(int i=0;i<paths.size();++i){
                const auto& path=paths[i];
                if(copy||i>0||tool.id=="segment-export")append(*results,path,paths.size()>1?QFileInfo(path).fileName():title);
                else{
                    setMedia(row,path,title);
                    if(list->currentItem()==row && this->host.preview && this->host.preview->follows(list))
                        previewMedia(list,row);
                }
            }
        };
        restoreMedia(*list,saved.value("images").toList());
        restoreMedia(*results,saved.value("results").toList());
        tabs->setCurrentIndex(saved.value("showResults",false).toBool()?1:0);
        updateButtons();
    }
};

class ProgramContainer final : public ContainerPanel {
    QCheckBox* copy=new QCheckBox("生成副本");
    ProcessHandle* handle=new ProcessHandle(this);
    QPushButton *up,*down,*remove,*apply,*previewChain,*exportSteps;
    QTimer refreshPreview;
    QMap<QString,QPointer<QMdiSubWindow>> editors;
    QCheckBox* bypass=new QCheckBox("旁路全部");
    QComboBox* previewRange=new QComboBox;
    QLabel* stepCount=new QLabel;
    QVariantList stored() const{
        QVariantList items;
        for(int i=0;i<list->count();++i){
            auto* row=list->item(i);auto data=row->data(Step).toMap();
            if(row->checkState()!=Qt::Checked)data["enabled"]=false;
            if(!row->data(effectLabelRole).toString().isEmpty())data["label"]=row->data(effectLabelRole);
            items<<data;
        }
        return items;
    }
    QVector<ProcessStep> effective() const{return bypass->isChecked()?QVector<ProcessStep>{}:activeSteps(stored());}
    QVariantMap preset() const override{return {{"steps",stored()},{"bypass",bypass->isChecked()},{"createCopy",copy->isChecked()}};}
    bool canExportSteps(const QVector<ProcessStep>& steps) const{
        return !steps.isEmpty()&&std::all_of(steps.begin(),steps.end(),[](const auto& step){
            return step.tool->engine==Engine::Image&&step.tool->input==Input::Image;
        });
    }
    QVariantMap previewParameters() const{
        auto steps=stored();
        if(previewRange->currentIndex()==1)steps=steps.mid(0,list->currentRow()+1);
        return {{"recipe",bypass->isChecked()?QVariantList{}:storeSteps(activeSteps(steps))}};
    }
    QVariantList singleImageEffects() const{
        const auto steps=effective();
        QVariantList effects;
        if(canExportSteps(steps)){
            for(const auto& step:steps){
                QVariantMap params;
                for(const auto& field:step.tool->fields)params[field.key]=step.values.value(field.key,field.initial);
                effects<<QVariantMap{{"id",step.tool->command},{"name",step.tool->name},{"values",params}};
            }
        }
        return effects;
    }
    void updateButtons() override{
        const int row=list->currentRow();const bool idle=!runner->busy();
        up->setEnabled(idle&&row>0);down->setEnabled(idle&&row>=0&&row+1<list->count());
        const auto steps=effective();
        remove->setEnabled(idle&&row>=0);handle->setEnabled(idle&&!steps.isEmpty());apply->setEnabled(handle->isEnabled());
        if(!list->count())previewChain->setChecked(false);
        previewRange->setEnabled(list->count()>0);
        previewChain->setEnabled(previewChain->isChecked()||(!steps.isEmpty()&&(!previewRange->currentIndex()||row>=0)));
        QString summary=bypass->isChecked()?QString("已旁路全部步骤"):QString("启用 %1 / %2 步").arg(steps.size()).arg(list->count());
        if(previewRange->currentIndex()&&row>=0)summary+=QString("  ·  预览至第 %1 步").arg(row+1);
        if(steps.isEmpty()&&list->count())summary+="  ·  当前无效果";
        stepCount->setText(summary);
        exportSteps->setEnabled(canExportSteps(steps));
        exportSteps->setToolTip(steps.isEmpty()?"请先启用要导出的程序":exportSteps->isEnabled()?
            "导出全部已启用步骤，预览范围不影响导出":"只能导出由单图处理程序组成的流程");
        list->setDragEnabled(idle);
    }
    void append(const ProcessStep& step,bool enabled=true,QString label={}){
        auto* row=new QListWidgetItem(host.icons->render(*step.tool),step.tool->name,list);
        row->setSizeHint({1,list->fontMetrics().height()+10});
        row->setCheckState(enabled?Qt::Checked:Qt::Unchecked);
        if(!label.isEmpty())row->setData(effectLabelRole,label);
        updateStep(row,step);row->setData(RowId,QUuid::createUuid().toString());
    }
    static void updateStep(QListWidgetItem* row,const ProcessStep& step){
        row->setData(Step,storeSteps({step}).front());
        if(step.tool->id!="layer-recipe"){
            describeEffectStep(row,*step.tool,step.values,true);
            return;
        }
        QStringList names;
        const auto layers=QJsonDocument::fromJson(step.values.value("manifest").toString().toUtf8()).object()["layers"].toArray();
        for(auto v:layers)if(v.toObject()["id"]!="bg"&&v.toObject()["visible"].toBool(true))names<<v.toObject()["name"].toString();
        row->setToolTip(names.join(" → "));
        row->setText(step.tool->name+"    "+row->toolTip());
    }
    void edit(QListWidgetItem* row){
        const auto id=row->data(RowId).toString();
        if(auto editor=editors.value(id)){editor->showNormal();this->host.activateDocument(editor);return;}
        const auto step=restoreSteps({row->data(Step)}).front();
        if(step.tool->id=="layer-recipe"){
            state->setText("在图层面板载入配方可编辑图层，当前节点可独立开关和排序。");return;
        }
        auto params=step.values;params["createCopy"]=step.copy;
        auto writeBack=[rows=QPointer<QListWidget>(list),id,tool=step.tool](QVariantMap values){
            if(!rows)return;
            for(int i=0;i<rows->count();++i){
                auto* item=rows->item(i);if(item->data(RowId).toString()!=id)continue;
                const bool copy=values.take("createCopy").toBool();updateStep(item,{tool,values,copy});return;
            }
        };
        auto* editor=this->host.openTool(*step.tool,params,{},writeBack);
        editor->setWindowTitle("程序容器 · "+step.tool->name);editors.insert(id,editor);
    }
    void moveRow(int offset){
        const int row=list->currentRow(),to=row+offset;
        if(row<0||to<0||to>=list->count())return;
        auto* item=list->takeItem(row);list->insertItem(to,item);list->setCurrentItem(item);
    }
    bool eventFilter(QObject* obj,QEvent* event) override{
        if(obj!=list||!list->currentItem()||(event->type()!=QEvent::KeyPress&&event->type()!=QEvent::ShortcutOverride))
            return ContainerPanel::eventFilter(obj,event);
        auto* key=static_cast<QKeyEvent*>(event);
        const auto mods=key->modifiers()&~Qt::KeypadModifier;
        if((key->key()!=Qt::Key_Return&&key->key()!=Qt::Key_Enter)||
           (mods!=Qt::NoModifier&&mods!=Qt::ControlModifier))return false;
        key->accept();
        if(event->type()==QEvent::ShortcutOverride||key->isAutoRepeat())return true;
        if(mods==Qt::NoModifier)edit(list->currentItem());
        else if(!effective().isEmpty()){
            previewRange->setCurrentIndex(1);
            previewChain->setChecked(true);
            host.activateDocument(qobject_cast<QMdiSubWindow*>(parentWidget()));
            list->setFocus();
        }
        return true;
    }
    void applyTo(QMdiSubWindow* target,QVector<ProcessStep> steps,bool makeCopy){
        if(!target){state->setText("请先选择目标图像或序列");return;}
        start({{target->property("asset").toString(),target}},std::move(steps),makeCopy);
    }
public:
    ProgramContainer(Workspace& host,const Tool& type,const QVariantMap& saved):ContainerPanel(host,type,
        "单击或回车编辑，S 独显，Ctrl+回车预览至选中项。"){
        connect(host.icons,&ToolIconRegistry::iconsChanged,this,[this](const QString& changed){
            for(int i=0;i<list->count();++i){
                auto* row=list->item(i);
                const auto id=row->data(Step).toMap().value("id").toString();
                if(!changed.isEmpty()&&changed!=id)continue;
                if(auto* tool=findTool(id))row->setIcon(this->host.icons->render(*tool));
            }
        });
        list->setDragDropMode(QAbstractItemView::InternalMove);list->setDefaultDropAction(Qt::MoveAction);
        bypass->setObjectName("bypassEffects");bypass->setChecked(saved.value("bypass").toBool());tools->addWidget(bypass);
        up=button(tools,"up","上移");down=button(tools,"down","下移");tools->addStretch();remove=button(tools,"remove","移除");
        auto* runRow=new QHBoxLayout;layout->insertLayout(layout->indexOf(actions),runRow);runRow->addWidget(handle);runRow->addStretch();runRow->addWidget(copy);
        runRow->insertWidget(1,parameterCompare(this,host,type,[this]{return this->host.selectedAsset();},[this]{return preset();},[this](QVariantMap p){
            for(auto editor:editors)if(editor)editor->close();
            editors.clear();list->clear();bypass->setChecked(p.value("bypass").toBool());
            for(const auto& value:p.value("steps").toList()){
                auto entry=value.toMap();
                for(const auto& step:restoreSteps({entry}))append(step,entry.value("enabled",true).toBool(),entry["label"].toString());
            }
            updateButtons();
        }));
        runRow->insertWidget(1,attachEffectControls(list,RowId,up,down,remove,bypass));
        handle->setIcon(style()->standardIcon(QStyle::SP_MediaPlay));handle->setToolTip("拖到图像、序列或图像容器，依次执行已启用的步骤");
        copy->setObjectName("createCopy");copy->setChecked(saved.value("createCopy",true).toBool());
        copy->setToolTip("勾选时生成最终结果的副本；取消时更新目标图像");
        apply=button(actions,"run","应用到当前图像");
        previewChain=button(actions,"previewChain","预览");
        auto* rangeRow=new QHBoxLayout;
        layout->insertLayout(layout->indexOf(runRow),rangeRow);
        stepCount->setObjectName("programStepCount");rangeRow->addWidget(stepCount);rangeRow->addStretch();
        previewRange->setObjectName("programPreviewRange");
        previewRange->addItems({"整条流程","至选中项"});
        previewRange->setToolTip("预览至选中项时，可用 ↑↓ 逐步对比。正式运行、拖拽和导出仍使用全部勾选项。");
        rangeRow->addWidget(new QLabel("预览范围"));rangeRow->addWidget(previewRange);
        auto* addPreset=button(tools,"importLayerPreset","图层配方…");
        connect(addPreset,&QPushButton::clicked,this,[this]{
            auto path=QFileDialog::getOpenFileName(this,"加入图层配方",{},"图层配方 (*.pplayer.json)");
            if(path.isEmpty())return;
            QString error;auto p=Presets::load(path,error);
            auto plan=SolarLayerPlan::compile(p);
            if(error.isEmpty())error=plan.problem;
            if(!error.isEmpty()){state->setText(error);return;}
            for(int stage:plan.blocks.keys())append(plan.process(stage));
            updateButtons();
        });
        exportSteps=button(tools,"exportSteps","导出流程…");
        connect(exportSteps,&QPushButton::clicked,this,[this]{
            const auto path=QFileDialog::getSaveFileName(this,"导出单图处理流程",{},"处理流程 (*.json)");
            if(path.isEmpty())return;
            const auto bytes=QJsonDocument::fromVariant(singleImageEffects()).toJson();
            QSaveFile file(path);
            if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())state->setText(file.errorString());
            else state->setText("已导出流程  "+path);
        });
        host.bindPreviewButton(previewChain,type,nullptr,[this]{return previewParameters();});
        refreshPreview.setSingleShot(true);refreshPreview.setInterval(0);
        connect(&refreshPreview,&QTimer::timeout,this,[this]{updateButtons();if(previewChain->isChecked())this->host.updatePreviewStep(previewChain,previewParameters());});
        auto changed=[this]{refreshPreview.start();};
        connect(previewRange,&QComboBox::currentIndexChanged,this,[this,changed]{updateButtons();changed();});
        connect(previewChain,&QPushButton::toggled,this,changed);
        list->installEventFilter(this);
        connect(bypass,&QCheckBox::toggled,this,changed);
        connect(list->model(),&QAbstractItemModel::rowsInserted,this,changed);
        connect(list->model(),&QAbstractItemModel::rowsRemoved,this,changed);
        connect(list->model(),&QAbstractItemModel::rowsMoved,this,changed);
        connect(list->model(),&QAbstractItemModel::dataChanged,this,[changed](auto,auto,const QList<int>& roles){
            if(roles.isEmpty()||roles.contains(Qt::CheckStateRole)||roles.contains(Step))changed();
        });
        connect(apply,&QPushButton::clicked,this,[this]{
            auto* w=this->host.assetWindow(this->host.selectedAsset());
            applyTo(w,effective(),copy->isChecked());
        });
        connect(up,&QPushButton::clicked,this,[this]{moveRow(-1);});connect(down,&QPushButton::clicked,this,[this]{moveRow(1);});
        connect(remove,&QPushButton::clicked,this,[this]{
            if(auto* item=list->currentItem()){auto editor=editors.take(item->data(RowId).toString());if(editor)editor->close();delete item;}
            updateButtons();
        });
        connect(list,&QListWidget::currentRowChanged,this,[this,changed]{
            updateButtons();
            if(previewRange->currentIndex()==1)changed();
        });
        connect(list->model(),&QAbstractItemModel::rowsMoved,this,[this]{updateButtons();});
        connect(list,&QListWidget::itemClicked,this,[this](QListWidgetItem* row){
            if(!list->checkboxPress)edit(row);
        });
        list->externalDrop=[this](const QMimeData* mime,bool submit){
            if(runner->busy())return false;
            if(auto* batch=dynamic_cast<const ImageBatchDrop*>(ApplyDrop::from(mime))){
                if(!batch->availableIn(&this->host)||!handle->isEnabled())return false;
                const auto steps=effective();if(steps.isEmpty())return false;
                return batch->apply(steps,copy->isChecked(),submit);
            }
            if(auto* drop=ProcessDrop::from(mime);drop&&drop->handle==handle)return false;
            bool makeCopy=true;auto steps=this->host.droppedSteps(mime,makeCopy);
            if(steps.isEmpty())return false;
            if(submit){for(const auto& step:steps)append(step);updateButtons();}
            return true;
        };
        handle->snapshot=[this]()->ProcessDrop*{
            auto steps=effective();if(steps.isEmpty())return nullptr;
            auto* payload=new ProcessDrop(steps,handle,copy->isChecked());
            payload->run=[this,steps](QMdiSubWindow* target,const QVariantMap&,bool copy){applyTo(target,steps,copy);};
            return payload;
        };
        runner->publish=[this](const JobTarget& input,const Tool& tool,const QString& output,const QByteArray& reply,bool copy){
            this->host.addResult(tool,output,reply,input.destination(),input.path,copy);
        };
        const auto items=saved.value("steps").toList();int i=0;
        for(const auto& step:restoreSteps(items)){
            auto entry=items[i++].toMap();
            append(step,entry.value("enabled",true).toBool(),entry["label"].toString());
        }
        updateButtons();
    }
};

QMdiSubWindow* Workspace::openContainer(const Tool& tool,const QVariantMap& preset,const QString& target){
    ContainerPanel* pane;
    if(tool.id=="image-container")pane=new ImageContainer(*this,tool,preset);
    else{
        if(auto* doc=assetWindow(target))activateDocument(doc);
        pane=new ProgramContainer(*this,tool,preset);
    }
    pane->setObjectName(tool.id);auto* w=addWorkspaceWindow(pane);w->setAttribute(Qt::WA_DeleteOnClose);
    new FormState(w,tool.id,[pane]{return pane->currentPreset();});
    w->setWindowTitle(tool.name);w->resize(485,370);w->show();return w;
}
