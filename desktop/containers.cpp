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
            if(failed)summary+="（详见处理日志）";
            state->setText(summary);this->host.note(summary);stop->setEnabled(false);setProperty("completed",!stopped&&!failed);
            updateButtons();
        };
    }
};

class ImageContainer final : public ContainerPanel {
    QVariantList recipeRows;
    QPushButton* runRecipe=nullptr;
    ProcessHandle* handle=new ProcessHandle(this);
    QTabWidget* tabs=new QTabWidget;
    ContainerMediaList* results=new ContainerMediaList;
    QPushButton *files,*opened,*openSelected,*remove,*asSequence,*previewSelected;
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
    void previewMedia(QListWidget* rows,QListWidgetItem* row){
        if(!row)return;
        const auto path=row->data(Path).toString();
        host.showPreview(path,nullptr,{},rows,false,host.frameForPreview(path));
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
        for(auto* item:selectedInOrder(from)){
            auto* moved=from.takeItem(from.row(item));
            if(findPath(to,moved->data(Path).toString()))delete moved;
            else to.addItem(moved);
        }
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
    static QVariantList storeMedia(const QListWidget& rows){
        QVariantList items;for(int i=0;i<rows.count();++i){
            auto* row=rows.item(i);items<<QVariantMap{{"path",row->data(Path)},{"label",row->text()}};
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
        }
    }
    QVariantMap preset() const override{
        return {{"steps",recipeRows},{"images",storeMedia(*list)},{"results",storeMedia(*results)},{"showResults",currentList()==results}};
    }
    bool applyRecipe(const QVector<ProcessStep>& steps,bool copy,bool submit){
        if(runner->busy()||steps.isEmpty()||!list->count())return false;
        for(const auto& step:steps)if(!parameterProblem(*step.tool,step.values).isEmpty())return false;
        QVector<JobTarget> inputs;
        bool compatible=false;
        for(int i=0;i<list->count();++i){
            const auto path=list->item(i)->data(Path).toString();
            auto* window=host.assetWindow(path);
            if(!compatible&&host.targetProblem(*steps.front().tool,path,window).isEmpty()){
                compatible=true;if(!submit)return true;
            }
            if(submit)inputs<<JobTarget{path,window};
        }
        if(compatible&&submit)start(std::move(inputs),steps,copy);
        return compatible;
    }
    void updateButtons() override{
        if(importing)return;
        const bool idle=!runner->busy();
        const auto* rows=currentList();const bool onInputs=rows==list;
        const bool selected=!rows->selectedItems().isEmpty();
        files->setEnabled(idle&&onInputs);opened->setEnabled(idle&&onInputs);remove->setEnabled(idle&&selected);
        bool hasStill=false;
        for(int i=0;idle&&!hasStill&&i<rows->count();++i)hasStill=isImage(rows->item(i)->data(Path).toString());
        if(runRecipe)runRecipe->setEnabled(idle&&onInputs&&list->count());
        asSequence->setEnabled(hasStill);list->setDragEnabled(idle);
        handle->setEnabled(idle&&onInputs&&list->count()>0);
        previewSelected->setEnabled(rows->currentItem()!=nullptr);openSelected->setEnabled(selected);
        tabs->setTabText(0,list->count()?QString("素材 (%1)").arg(list->count()):QString("素材"));
        tabs->setTabText(1,results->count()?QString("处理结果 (%1)").arg(results->count()):QString("处理结果"));
    }
public:
    ImageContainer(Workspace& host,const Tool& type,const QVariantMap& saved):ContainerPanel(host,type,
        "将处理程序拖到素材列表批量处理。单击预览，双击打开。结果可拖到程序输入框或其他图像容器。"){
        tabs->setObjectName("imageContainerTabs");results->setObjectName("containerResults");
        results->dragId=QUuid::createUuid().toByteArray();
        results->setDragDropMode(QAbstractItemView::DragOnly);
        results->setDefaultDropAction(Qt::CopyAction);
        results->setAlternatingRowColors(true);
        delete layout->replaceWidget(list,tabs);
        tabs->addTab(list,"素材");tabs->addTab(results,"处理结果");
        files=button(tools,"addFiles","添加素材…");opened=button(tools,"addOpen","加入已打开素材");tools->addStretch();
        openSelected=button(tools,"openSelected","打开所选");previewSelected=button(tools,"previewSelected","预览");remove=button(tools,"remove","移除");
        asSequence=button(actions,"openSequence","按列表打开图像序列");
        recipeRows=saved.value("steps").toList();
        if(!recipeRows.isEmpty()){
            QVector<ProcessStep> steps;QStringList names,details;
            for(auto& row:recipeRows)if(row.toMap().value("enabled",true).toBool()){
                const auto one=restoreSteps({row});if(one.isEmpty())continue;
                steps<<one[0];names<<one[0].tool->name;
                details<<one[0].tool->name+" "+QString::fromUtf8(QJsonDocument::fromVariant(one[0].values).toJson(QJsonDocument::Compact));
            }
            auto* label=new QLabel(names.join(" → "));label->setWordWrap(true);label->setToolTip(details.join("\n"));layout->insertWidget(0,label);
            runRecipe=button(actions,"runBatchRecipe","运行配方队列");connect(runRecipe,&QPushButton::clicked,this,[this,steps]{if(!applyRecipe(resolveRecipeKernels(steps),true,true))state->setText("请检查配方参数和队列素材");});
        }
        actions->insertWidget(0,handle);
        handle->setToolTip("拖到处理窗口或程序容器列表，按其中的参数处理本容器内的素材");
        handle->snapshot=[this]{
            auto* batch=new ImageBatchDrop(handle);
            batch->apply=[this](const QVector<ProcessStep>& steps,bool copy,bool submit){return applyRecipe(steps,copy,submit);};
            return batch;
        };
        asSequence->setToolTip("按列表顺序打开当前页全部静态图像。仅使用所选图像时，在列表中按 Ctrl+Enter。");
        connect(asSequence,&QPushButton::clicked,this,[this]{openSequence();});
        list->setDragDropMode(QAbstractItemView::InternalMove);list->setDefaultDropAction(Qt::MoveAction);
        for(auto* rows:{static_cast<ContainerMediaList*>(list),results}){
            rows->setDragEnabled(true);
            rows->setSelectionMode(QAbstractItemView::ExtendedSelection);
            rows->setProperty("containerPreview",true);
            connect(rows->model(),&QAbstractItemModel::rowsInserted,this,[this]{updateButtons();});
            connect(rows->model(),&QAbstractItemModel::rowsRemoved,this,[this]{updateButtons();});
            connect(rows,&QListWidget::itemSelectionChanged,this,[this]{updateButtons();});
            connect(rows,&QListWidget::currentItemChanged,this,[this]{updateButtons();});
            connect(rows,&QListWidget::itemClicked,this,[this,rows](QListWidgetItem* row){previewMedia(rows,row);});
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
                menu.addAction(sequence);
                auto* move=menu.addAction(rows==list?"移到处理结果":"移到素材");move->setEnabled(!runner->busy());
                const auto* action=menu.exec(rows->viewport()->mapToGlobal(pos));
                if(action==open)openMedia(selectedInOrder(*rows));
                else if(action==move)moveSelection(*rows,rows==list?*results:*list);
            });
        }
        connect(tabs,&QTabWidget::currentChanged,this,[this]{updateButtons();});
        connect(files,&QPushButton::clicked,this,[this]{
            addFiles(QFileDialog::getOpenFileNames(this,"添加图像、录像或序列",{},mediaFileFilter()),true);
        });
        connect(opened,&QPushButton::clicked,this,[this]{addFiles(this->host.assets(),false);});
        connect(remove,&QPushButton::clicked,this,[this]{for(auto* row:currentList()->selectedItems())delete row;updateButtons();});
        connect(openSelected,&QPushButton::clicked,this,[this]{openMedia(selectedInOrder(*currentList()));});
        connect(previewSelected,&QPushButton::clicked,this,[this]{auto* rows=currentList();previewMedia(rows,rows->currentItem());});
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
    QString source;
    QPushButton* finish;
    QCheckBox* copy=new QCheckBox("生成副本");
    ProcessHandle* handle=new ProcessHandle(this);
    QPushButton *up,*down,*remove,*apply,*previewChain,*exportSteps;
    QTimer refreshPreview;
    QMap<QString,QPointer<QMdiSubWindow>> editors;
    QCheckBox* bypass=new QCheckBox("旁路全部");
    QVariantList stored() const{
        QVariantList items;
        for(int i=0;i<list->count();++i){
            auto* row=list->item(i);auto data=row->data(Step).toMap();
            if(data.contains("enabled")||row->checkState()!=Qt::Checked)data["enabled"]=row->checkState()==Qt::Checked;
            if(!row->data(effectLabelRole).toString().isEmpty())data["label"]=row->data(effectLabelRole);
            items<<data;
        }
        return items;
    }
    QVector<ProcessStep> effective() const{return bypass->isChecked()?QVector<ProcessStep>{}:resolveRecipeKernels(activeSteps(stored()));}
    QVariantMap preset() const override{return {{"steps",stored()},{"source",source},{"bypass",bypass->isChecked()},{"createCopy",copy->isChecked()}};}
    bool canExportSteps(const QVector<ProcessStep>& steps) const{
        return !steps.isEmpty()&&std::all_of(steps.begin(),steps.end(),[](const auto& step){
            return step.tool->engine==Engine::Image&&step.tool->input==Input::Image;
        });
    }
    QVariantMap previewParameters() const{
        return {{"recipe",storeSteps(effective())}};
    }
    QVariantList singleImageEffects() const{
        const auto steps=effective();
        QVariantList effects;
        if(canExportSteps(steps)){
            for(const auto& step:steps){
                QVariantMap params;
                for(const auto& field:step.tool->fields)params[field.key]=fieldValue(field,step.values);
                effects<<QVariantMap{{"id",step.tool->command},{"name",step.tool->name},{"values",params}};
            }
        }
        return effects;
    }
    void updateButtons() override{
        const int row=list->currentRow();const bool idle=!runner->busy();
        up->setEnabled(idle&&row>0);down->setEnabled(idle&&row>=0&&row+1<list->count());
        remove->setEnabled(idle&&row>=0);handle->setEnabled(idle&&!effective().isEmpty());apply->setEnabled(handle->isEnabled());
        const auto steps=effective();
        if(!list->count())previewChain->setChecked(false);
        previewChain->setEnabled(list->count());
        exportSteps->setEnabled(canExportSteps(steps));
        const auto editable=restoreSteps(stored());
        finish->setEnabled(idle&&!editable.isEmpty()&&std::all_of(editable.cbegin(),editable.cend(),[](const ProcessStep& s){return isImageEditorTool(*s.tool);}));

        list->setDragEnabled(idle);
    }
    void append(const ProcessStep& step,const QVariantMap& entry={}){
        auto* row=new QListWidgetItem(host.icons->render(*step.tool),step.tool->name,list);
        row->setSizeHint({1,list->fontMetrics().height()+10});
        row->setCheckState(entry.value("enabled",true).toBool()?Qt::Checked:Qt::Unchecked);
        const auto label=entry.value("label").toString();
        if(!label.isEmpty())row->setData(effectLabelRole,label);
        row->setData(Step,entry);
        updateStep(row,step);row->setData(RowId,QUuid::createUuid().toString());
    }
    static void updateStep(QListWidgetItem* row,const ProcessStep& step){
        QStringList fields;
        for(const auto& f:step.tool->fields){
            const auto value=step.values.value(f.key,f.initial).toString();
            if(!value.isEmpty())fields<<f.label+" "+(f.file?QFileInfo(value).fileName():value);
        }
        // Keep the finishing editor's per-mode settings when switching to a container.
        auto data=row->data(Step).toMap();
        data.remove("label");
        data.insert(storeSteps({step}).front().toMap());
        row->setData(Step,data);
        if(step.tool->id=="layer-recipe"){
            QStringList names;
            auto layers=QJsonDocument::fromJson(step.values.value("manifest").toString().toUtf8()).object()["layers"].toArray();
            for(auto v:layers)if(v.toObject()["id"]!="bg"&&v.toObject()["visible"].toBool(true))names<<v.toObject()["name"].toString();
            fields={names.join(" → ")};
        }
        row->setToolTip(fields.join('\n'));
        row->setText(fields.isEmpty()?step.tool->name:step.tool->name+"    "+fields.first());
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
    void applyTo(QMdiSubWindow* target,QVector<ProcessStep> steps,bool makeCopy){
        if(!target){state->setText("请先选择目标图像或序列");return;}
        start({{target->property("asset").toString(),target}},std::move(steps),makeCopy);
    }
public:
    ProgramContainer(Workspace& host,const Tool& type,const QVariantMap& saved):ContainerPanel(host,type,
        "勾选启用效果，单击名称编辑。右键查看更多操作，按 S 独显或恢复。"){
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
                for(const auto& step:restoreSteps({entry}))append(step,entry);
            }
            updateButtons();
        }));
        runRow->insertWidget(1,attachEffectControls(list,RowId,up,down,remove,bypass));
        handle->setIcon(style()->standardIcon(QStyle::SP_MediaPlay));handle->setToolTip("拖到图像、序列或图像容器，依次执行已启用的步骤");
        copy->setObjectName("createCopy");copy->setChecked(saved.value("createCopy",true).toBool());
        copy->setToolTip("勾选时生成最终结果的副本；取消时更新目标图像");
        apply=button(actions,"run","应用到当前图像");
        source=saved.value("source").toString();
        finish=button(tools,"editAsRecipe","在图像中精修");
        connect(finish,&QPushButton::clicked,this,[this]{
            auto data=preset();data["reuseEditor"]=true;
            this->host.openFinishing(source.isEmpty()?this->host.selectedAsset():source,data);
        });
        previewChain=button(actions,"previewChain","预览整条流程");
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
        previewChain->setToolTip("在当前图像或序列上预览整条流程");
        AssetInput* targetInput=nullptr;
        if(!source.isEmpty()){
            targetInput=new AssetInput(*findTool("convert"),[&host](const QString& p){return host.assetName(p);});
            targetInput->setParent(this);targetInput->setPath(source,true);targetInput->hide();
        }
        host.bindPreviewButton(previewChain,type,targetInput,[this]{return previewParameters();});
        refreshPreview.setSingleShot(true);refreshPreview.setInterval(0);
        connect(&refreshPreview,&QTimer::timeout,this,[this]{updateButtons();if(previewChain->isChecked())this->host.updatePreviewStep(previewChain,previewParameters());});
        auto changed=[this]{refreshPreview.start();};
        connect(bypass,&QCheckBox::toggled,this,changed);
        connect(list->model(),&QAbstractItemModel::rowsInserted,this,changed);
        connect(list->model(),&QAbstractItemModel::rowsRemoved,this,changed);
        connect(list->model(),&QAbstractItemModel::rowsMoved,this,changed);
        connect(list->model(),&QAbstractItemModel::dataChanged,this,[changed](auto,auto,const QList<int>& roles){
            if(roles.isEmpty()||roles.contains(Qt::CheckStateRole)||roles.contains(Step))changed();
        });
        connect(apply,&QPushButton::clicked,this,[this]{
            auto* w=this->host.assetWindow(source.isEmpty()?this->host.selectedAsset():source);
            applyTo(w,effective(),copy->isChecked());
        });
        connect(up,&QPushButton::clicked,this,[this]{moveRow(-1);});connect(down,&QPushButton::clicked,this,[this]{moveRow(1);});
        connect(remove,&QPushButton::clicked,this,[this]{
            if(auto* item=list->currentItem()){auto editor=editors.take(item->data(RowId).toString());if(editor)editor->close();delete item;}
            updateButtons();
        });
        connect(list,&QListWidget::currentRowChanged,this,[this]{updateButtons();});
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
            append(step,entry);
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
