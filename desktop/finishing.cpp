#include "workspace.h"
#include "stack_alignment_view.h"
#include "asset_input.h"
#include "catalog_consolidation.h"
#include "image_editor.h"
#include "image_geometry.h"
#include "tone_curve.h"
#include "image_view.h"
#include <cmath>
#include "parameter_control.h"
#include "preview_client.h"
#include "preview_window.h"
#include "process_drag.h"
#include "process_job.h"
#include "workspace_state.h"
#include <QtWidgets>

namespace {
struct Stage {
    ProcessStep step;
    bool enabled=true;
    bool kernelEditor=false;
    QVariantMap modes;
    bool suggested=false;
};
bool requiresRgb(const QString& id){
    return QStringList{"rgbalign","rgb-shift","menu-rgb-gain","menu-saturation","chroma","color-calibrate","lrgb"}.contains(id);
}

class RecipePanel final : public QWidget {
public:
    std::function<void()> changed;
    std::function<void(const Tool&)> standalone;
    std::function<QJsonObject()> calibration;
    PreviewWindow* canvas=nullptr;
    QString inspectMode,regionTarget;
    void applyRegion(QRect r){
        if(regionTarget.isEmpty()||regionTarget=="point"||index()<0)return;
        if(regionTarget=="crop"&&stages[index()].step.values.value("shape")=="控制点")stages[index()].step.values["shape"]="矩形";
        const auto prefix=std::exchange(regionTarget,{});
        auto& v=stages[index()].step.values;
        v[prefix+"-x"]=r.x();v[prefix+"-y"]=r.y();v[prefix+"-width"]=r.width();v[prefix+"-height"]=r.height();
        stages[index()].enabled=true;rebuild(index());
    }
    void addConfigured(QString id,QVariantMap values){
        stages.append({{findTool(id),values},true,false,{},true});rebuild(stages.size()-1);
    }
    bool inspecting() const{return !inspectMode.isEmpty()||!regionTarget.isEmpty();}
    QVector<ProcessStep> before() const{
        QVector<ProcessStep> v;
        for(int i=0;i<index();++i)if(stages[i].enabled&&available(stages[i]))v<<stages[i].step;
        return resolveRecipeKernels(v);
    }
    QVariantList effects(const QVector<ProcessStep>& steps) const{
        QVariantList out;
        for(const auto& step:steps){
            QVariantMap args;for(const auto& f:step.tool->fields)args[f.key]=fieldValue(f,step.values);
            out<<QVariantMap{{"id",step.tool->command},{"name",step.tool->name},{"values",args}};
        }
        return out;
    }
    QVariantList displayEffects() const{
        if(!inspecting())return effects(recipe());
        auto out=effects(before());
        if(!regionTarget.isEmpty()||index()<0)return out;
        auto current=single().value(0,stages[index()].step);
        if(inspectMode.startsWith("layer")){
            const int n=inspectMode.mid(5).toInt();
            for(int i=1;i<=6;++i)if(i!=n){
                current.values["layer-"+QString::number(i)]=0;current.values["enabled-"+QString::number(i)]="关闭";
            }
        }
        auto entry=effects({current}).first().toMap();
        if(inspectMode.startsWith("layer")){
            auto values=entry["values"].toMap();values["inspection-layer"]=inspectMode.mid(5).toInt();entry["values"]=values;
        }
        if(inspectMode=="mask"){entry["id"]="preview-local-mask";entry["name"]="实际混合蒙版";}
        out<<entry;return out;
    }
    void histogram(){
        auto* curve=fields?fields->findChild<ToneCurve*>():nullptr;
        if(!curve||!canvas||input->path().isEmpty())return;
        QJsonObject req{{"op","preview"},{"path",input->path()},{"steps",QJsonArray::fromVariantList(effects(before()))},{"statistics_only",true}};
        const auto r=canvas->inspectionRegion();if(!r.isEmpty())req["stats_roi"]=QJsonArray{r.x(),r.y(),r.width(),r.height()};
        const auto key=QJsonDocument(req).toJson(QJsonDocument::Compact);
        if(curve->property("histogramRequest")==key)return;
        curve->setProperty("histogramRequest",key);curve->setHistogram({});
        service->send(req,[guard=QPointer<ToneCurve>(curve),key](const QJsonObject& reply){
            if(!guard||guard->property("histogramRequest")!=key)return;
            const auto channels=reply["statistics"].toObject()["channels"].toArray();if(channels.isEmpty())return;
            QVector<double> bins;for(auto v:channels.first().toObject()["bins"].toArray())bins<<v.toDouble();
            guard->setHistogram(bins);guard->setToolTip("曲线输入亮度分布 · 包含上游步骤与当前试算选区");
        });
    }
    RecipePanel(Workspace& host,AssetInput* input,PreviewClient* service):
        host(host),input(input),service(service),layout(new QVBoxLayout(this)),list(new QListWidget),mode(new QComboBox),kernel(new KernelView(service)){
        setObjectName("recipePanel");
        layout->setContentsMargins(0,0,0,0);
        auto* heading=new QHBoxLayout;
        heading->addWidget(new QLabel("处理步骤"));heading->addStretch();
        auto* add=new QToolButton;
        add->setText("添加步骤");add->setPopupMode(QToolButton::InstantPopup);
        auto* menu=new QMenu(add);
        QMap<QString,QMenu*> groups;
        for(const auto& tool:catalog()){
            if(!isImageEditorTool(tool)||isCompatibilityTool(tool.id))continue;
            if(!groups.contains(tool.group))groups[tool.group]=menu->addMenu(tool.group);
            groups[tool.group]->addAction(tool.name,this,[this,t=&tool]{select(*t,true);});
        }
        add->setMenu(menu);heading->addWidget(add);
        auto action=[&](QString text,QString hint,auto handler){
            auto* b=new QToolButton;b->setText(text);b->setToolTip(hint);b->setAccessibleName(hint);
            heading->addWidget(b);connect(b,&QToolButton::clicked,this,handler);return b;
        };
        up=action("↑","上移步骤",[this]{move(-1);});
        down=action("↓","下移步骤",[this]{move(1);});
        remove=action("−","移除步骤",[this]{
            if(index()<0)return;
            const int i=index();stages.removeAt(i);rebuild(qMin(i,int(stages.size())-1));
        });
        layout->addLayout(heading);
        auto* overview=new QHBoxLayout;
        list->setObjectName("recipeSteps");
        list->setMinimumHeight(55);list->setMaximumHeight(136);
        list->setToolTip("按列表顺序处理。勾选启用步骤，点击名称编辑参数。");
        overview->addWidget(list,1);overview->addWidget(kernel);
        layout->addLayout(overview);
        auto* quick=new QToolButton;quick->setObjectName("jointDetailControls");quick->setText("联调 PSF、细节与降噪");quick->setCheckable(true);layout->addWidget(quick);
        auto* strip=new QWidget;auto* grid=new QGridLayout(strip);grid->setContentsMargins(0,0,0,0);grid->setSpacing(3);
        auto control=[this,grid](int cell,QString title,QString tool,QString key){
            const auto row=cell/2,col=(cell%2)*2;auto* spin=new QDoubleSpinBox;
            auto* label=new QLabel(title);spin->setObjectName("quick_"+key);spin->setKeyboardTracking(false);
            grid->addWidget(label,row,col);grid->addWidget(spin,row,col+1);quickControls.append({spin,label,title,tool,key});
            connect(spin,&QDoubleSpinBox::valueChanged,this,[this,spin,tool](double value){
                int i=spin->property("stage").toInt();
                if(i<0){i=stages.size();stages.append({{findTool(tool),{}},true});}
                auto& stage=stages[i];const auto field=spin->property("field").toString();
                if(field=="iterations")stage.kernelEditor=false;
                if(!stage.kernelEditor||field!="aperture")stage.enabled=true;
                stage.step.values[field]=value;
                if(field=="aperture"){stage.step.values["psf-source"]="diffraction";stage.step.values.remove("link-previous-psf");}
                rebuild(index()<0?i:index());
            });
        };
        control(0,"口径 mm","rl","aperture");control(1,"RL 迭代","rl","iterations");
        control(2,"高频 %","wavelet","hfGain");control(3,"抑噪 %","wavelet","noise");
        layout->addWidget(strip);strip->hide();connect(quick,&QToolButton::toggled,strip,&QWidget::setVisible);
        mode->setObjectName("processMode");
        mode->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        mode->setAccessibleName("处理模式");
        layout->addWidget(mode);
        connect(list,&QListWidget::currentRowChanged,this,[this]{edit();});
        connect(list,&QListWidget::itemChanged,this,[this](QListWidgetItem* item){
            stages[list->row(item)].enabled=item->checkState()==Qt::Checked;
            notify();
        });
        connect(mode,&QComboBox::activated,this,[this](int row){
            const auto* t=findTool(mode->itemData(row).toString());
            if(!t||index()<0)return;
            if(!isImageEditorTool(*t)){standalone(*t);edit();return;}
            auto& stage=stages[index()];
            stage.modes[stage.step.tool->id]=stage.step.values;
            auto params=stage.modes.value(t->id).toMap();
            if(t->id=="panel-psf"){select(*t);return;}
            if(stage.kernelEditor&&t->id=="panel-psf-apply"){
                const auto kernelSettings=stage.step.values;select(*t);
                stages[index()].step.values.insert(kernelSettings);rebuild(index());return;
            }
            stage={ProcessStep{t,params},true,false,stage.modes};
            rebuild(index());
        });
    }
    void restore(const QVariantMap& preset,const Tool* initial){
        stages.clear();
        if(preset.contains("steps")){
            for(const auto& entry:preset.value("steps").toList()){
                const auto row=entry.toMap();
                const auto steps=restoreSteps({entry});
                if(steps.size()!=1||!isImageEditorTool(*steps[0].tool))continue;
                if(steps[0].tool->id=="panel-psf"){
                    stages.append({{findTool("rl"),steps[0].values},false,true});
                    stages.back().step.values["psf-source"]="diffraction";
                }else stages.append({steps[0],row.value("enabled",true).toBool(),row.value("kernelEditor").toBool(),row.value("modes").toMap(),row.value("suggested").toBool()});
            }
        }else{
            // Import the original finishing workspace in its execution order, including bypassed settings.
            for(const auto* id:{"rgbalign","rl","wavelet-layers","stretch","imppg-points","menu-rgb-gain","menu-saturation"}){
                if(!preset.contains(id))continue;
                const auto saved=preset.value(id).toMap();
                stages.append({{findTool(id),saved.value("values").toMap()},saved.value("enabled").toBool()});
            }
        }
        if(stages.isEmpty()&&initial){select(*initial);return;}
        if(stages.isEmpty()&&!preset.contains("steps"))stages.append({{findTool("wavelet-layers"),{}},false});
        rebuild(stages.isEmpty()?-1:qBound(0,preset.value("selected").toInt(),int(stages.size())-1));
    }
    void select(const Tool& tool,bool append=false,const QVariantMap& parameters={}){
        if(!isEnabled())return;
        const bool psf=tool.id=="panel-psf";
        int row=-1;
        if(!append)for(int i=0;i<stages.size();++i){
            if(stages[i].step.tool==&tool||(psf&&stages[i].step.tool->id=="rl")){row=i;break;}
        }
        if(row<0){
            row=stages.size();stages.append({{psf?findTool("rl"):&tool,{}},!psf});
        }
        auto& stage=stages[row];
        stage.step.values.insert(parameters);
        stage.kernelEditor=psf;
        if(psf)stage.step.values["psf-source"]="diffraction";
        rebuild(row);
    }
    QVariantMap settings() const{
        QVariantList rows;
        for(const auto& stage:stages){
            auto step=stage.step;
            if(requiresRgb(step.tool->id))step.values["skip-on-monochrome"]=true;
            auto row=storeSteps({step}).first().toMap();
            row["enabled"]=stage.enabled;row["kernelEditor"]=stage.kernelEditor;row["modes"]=stage.modes;row["suggested"]=stage.suggested;
            rows<<row;
        }
        return {{"steps",rows},{"selected",index()}};
    }
    QVector<ProcessStep> recipe() const{
        QVector<ProcessStep> steps;
        for(const auto& s:stages)if(s.enabled&&available(s))steps.append(s.step);
        return resolveRecipeKernels(steps);
    }
    QVector<ProcessStep> single() const{
        if(index()<0||!available(stages[index()]))return {};
        const auto& stage=stages[index()];
        auto steps=before();steps<<stage.step;auto selected=resolveRecipeKernels(steps).back();
        if(stage.kernelEditor)selected.tool=findTool("panel-psf");return {selected};
    }
    void refreshFields(){edit();}
    bool setMonochrome(bool value){
        if(mono==value)return false;
        mono=value;auto callback=std::move(changed);rebuild(index());changed=std::move(callback);return true;
    }
    bool sameGridBeforeSelection() const{
        for(int i=0;i<index();++i)if(stages[i].enabled&&available(stages[i])&&!preservesImageGeometry(stages[i].step.tool->command))return false;
        return true;
    }
    void updateKernel(){
        auto selected=single();int row=index();
        if(selected.isEmpty()||!QStringList{"panel-psf","rl","local-enhance","panel-psf-apply"}.contains(selected.first().tool->id)){
            row=relatedStage("rl");
            if(row>=0){
                QVector<ProcessStep> linked;
                for(int i=0;i<=row;++i)if(stages[i].enabled||i==row)linked<<stages[i].step;
                selected={resolveRecipeKernels(linked).last()};if(stages[row].kernelEditor)selected.first().tool=findTool("panel-psf");
            }else selected.clear();
        }
        kernel->request(input->path(),selected.isEmpty()?nullptr:selected.first().tool,selected.isEmpty()?QVariantMap{}:selected.first().values,
                        row>=0&&!stages[row].enabled&&!stages[row].kernelEditor);
    }
private:
    Workspace& host;
    AssetInput* input;
    PreviewClient* service;
    QVBoxLayout* layout;
    QListWidget* list;
    QComboBox* mode;
    KernelView* kernel;
    QToolButton *up,*down,*remove;
    QWidget* fields=nullptr;
    struct Quick {QDoubleSpinBox* spin;QLabel* label;QString title,tool,key;};
    QVector<Quick> quickControls;
    QVector<Stage> stages;
    bool mono=false;
    int index() const{return list->currentRow();}
    bool available(const Stage& s) const{return !mono||!requiresRgb(s.step.tool->id);}
    int relatedStage(const QString& tool) const{
        auto matches=[&](const Stage& s){
            const auto id=s.step.tool->id;
            return id==tool||(tool=="rl"&&id=="local-enhance")||(tool=="wavelet"&&id=="wavelet-layers");
        };
        for(int i=index();i>=0;--i)if(matches(stages[i]))return i;
        for(int i=index()+1;i<stages.size();++i)if(matches(stages[i]))return i;
        return -1;
    }
    void notify(){
        for(const auto& q:quickControls){
            const int i=relatedStage(q.tool);
            const auto& t=i<0?*findTool(q.tool):*stages[i].step.tool;
            const auto v=i<0?QVariantMap{}:stages[i].step.values;
            auto key=q.key,title=q.title;
            if(t.id=="wavelet-layers"){
                const bool rwv=v.value("wavelet-mode")=="rwv";
                if(key=="hfGain"){key=rwv?"gain-1":"layer-1";title=rwv?"首层增益":"首层 %";}
                else if(rwv){key="denoise-1";title="降噪 px";}
            }
            const auto f=std::find_if(t.fields.cbegin(),t.fields.cend(),[&](const Field& f){return f.key==key;});
            if(f==t.fields.cend())continue;
            const QSignalBlocker b(q.spin);q.spin->setProperty("stage",i);q.spin->setProperty("field",key);
            q.spin->setDecimals(f->decimals);q.spin->setRange(f->minimum,f->maximum);
            q.spin->setSingleStep(key=="denoise-1"||key=="gain-1"?.1:1);q.spin->setValue(fieldValue(*f,v).toDouble());
            q.spin->setEnabled(!(t.id=="wavelet-layers"&&v.value("wavelet-mode")=="rwv"&&!v.value("rwv").toString().isEmpty()));
            q.label->setText(title);q.spin->setToolTip(t.name+" · "+f->label);
        }
        updateKernel();if(changed)changed();
    }
    void move(int delta){
        const auto row=index(),dest=row+delta;
        if(row<0||dest<0||dest>=stages.size())return;
        stages.move(row,dest);rebuild(dest);
    }
    void rebuild(int current){
        {
            const QSignalBlocker lock(list);
            list->clear();
            for(const auto& s:stages){
                auto* item=new QListWidgetItem(s.step.tool->name+(s.suggested?QString(" · 自动建议"):QString{}),list);
                item->setData(Qt::UserRole,s.step.tool->id);
                item->setCheckState(s.enabled?Qt::Checked:Qt::Unchecked);
                if(!available(s)){
                    item->setFlags(item->flags()&~Qt::ItemIsEnabled);
                    item->setToolTip("此步骤需要 RGB 彩色图像");
                }
            }
            list->setCurrentRow(current);
        }
        edit();
    }
    void edit(){
        regionTarget.clear();inspectMode.clear();
        if(canvas)if(auto* image=dynamic_cast<ImageView*>(canvas->findChild<QWidget*>("previewPicture")))image->circleSelected={};
        if(fields){fields->hide();layout->removeWidget(fields);fields->setParent(nullptr);fields->deleteLater();fields=nullptr;}
        const int row=index();
        mode->clear();mode->setVisible(row>=0);
        up->setEnabled(row>0);down->setEnabled(row>=0&&row+1<stages.size());remove->setEnabled(row>=0);
        if(row<0){notify();return;}
        auto& stage=stages[row];
        const Tool& tool=stage.kernelEditor?*findTool("panel-psf"):*stage.step.tool;
        const auto* family=modesFor(tool.id);
        for(const auto& id:family?family->ids:QStringList{tool.id})if(const auto* t=findTool(id))mode->addItem(t->name,id);
        mode->setCurrentIndex(mode->findData(tool.id));
        setProperty("activeTool",tool.id);
        fields=new QWidget;
        auto* page=new QVBoxLayout(fields);
        page->setContentsMargins(0,0,0,0);
        if(stage.kernelEditor){
            auto* handoff=new QPushButton("使用此核反卷积");
            handoff->setObjectName("useKernelForRl");
            page->addWidget(handoff);
            connect(handoff,&QPushButton::clicked,this,[this,row]{
                stages[row].enabled=true;stages[row].kernelEditor=false;rebuild(row);
            });
        }

        auto* inspect=new QComboBox;inspect->setObjectName("inspectStage");inspect->addItem("查看整链效果","");
        inspect->addItem("查看至此步骤（含上游）","stage");
        if(tool.id=="menu-median"||tool.id=="wavelet-layers"){
            auto* scope=new QPushButton("框选此步的正式作用范围…");scope->setObjectName("limitStepRegion");page->addWidget(scope);
            connect(scope,&QPushButton::clicked,this,[this]{regionTarget="scope";notify();});
            if(stage.step.values.value("scope-width").toInt()>0&&stage.step.values.value("scope-height").toInt()>0){
                auto* clear=new QPushButton("恢复此步作用于全图");page->addWidget(clear);
                connect(clear,&QPushButton::clicked,this,[this,row]{auto& v=stages[row].step.values;v["scope-width"]=0;v["scope-height"]=0;rebuild(row);});
            }
        }
        if(tool.id=="wavelet-layers")for(int i=1;i<=6;++i)inspect->addItem(QString("仅看第 %1 层增强（含上游）").arg(i),"layer"+QString::number(i));
        if(tool.id=="local-enhance"){
            const auto prior=before();
            const bool upstream=std::any_of(prior.begin(),prior.end(),[](const auto& s){return s.tool->id=="rl"||s.tool->id=="local-enhance";});
            if(upstream||stage.step.values.value("link-previous-psf").toBool()){
                auto* linked=new QCheckBox(upstream?"沿用上游反卷积的 PSF":"沿用上游 PSF（上游已旁路或移除）");linked->setObjectName("linkUpstreamPsf");linked->setChecked(stage.step.values.value("link-previous-psf").toBool());page->addWidget(linked);
                connect(linked,&QCheckBox::toggled,this,[this,row](bool on){stages[row].step.values["link-previous-psf"]=on;notify();});
            }
            inspect->addItem("查看实际混合蒙版","mask");
            auto* place=new QPushButton("在图上放控制点并拉出半径");place->setObjectName("placeControlPoint");page->addWidget(place);
            connect(place,&QPushButton::clicked,this,[this,row]{
                auto* image=dynamic_cast<ImageView*>(canvas->findChild<QWidget*>("previewPicture"));
                regionTarget="point";notify();
                image->circleSelected=[this,row](QPoint a,QPoint b){
                    if(row!=index())return;
                    auto& v=stages[row].step.values;
                    v["shape"]="控制点";v["point-x"]=a.x();v["point-y"]=a.y();v["point-radius"]=std::max(1.,QLineF(a,b).length());
                    stages[row].enabled=true;rebuild(row);
                };
            });
        }
        if(!stage.kernelEditor){page->addWidget(inspect);connect(inspect,&QComboBox::currentIndexChanged,this,[this,inspect]{inspectMode=inspect->currentData().toString();notify();});}
        else delete inspect;
        ImageStepForm form{input,[this](QString prefix){regionTarget=prefix;notify();}};
        const auto pageWidget=fields;
        host.openTool(tool,stage.step.values,input->path(),[this,row,pageWidget](QVariantMap values){
            if(fields!=pageWidget||row!=index())return;
            auto& stage=stages[row];
            stage.step.values.insert(values);
            if(!stage.kernelEditor&&!stage.enabled){
                stage.enabled=true;
                const QSignalBlocker lock(list);
                list->item(row)->setCheckState(Qt::Checked);
            }
            notify();
        },&form);
        stage.step.values.insert(form.values());
        if(stage.kernelEditor||tool.id=="rl"||tool.id=="local-enhance"){
            const auto record=calibration?calibration():QJsonObject{};
            auto* adopt=new QPushButton;adopt->setObjectName("adoptDiskScale");page->addWidget(adopt);
            auto present=[guard=QPointer<QPushButton>(adopt)](const QJsonObject& r){
                if(!guard)return;
                const double scale=r["arcsec_per_px"].toDouble();
                guard->setProperty("sampling",scale);guard->setEnabled(scale>=.01&&scale<=10);
                guard->setText(guard->isEnabled()?QString("采用同图定标 %1 ″/px · %2").arg(scale,0,'f',3).arg(QFileInfo(r["record_path"].toString()).completeBaseName().left(18)):
                    r.contains("invalidated_by")?"几何已变化 · 需重新定标或手填尺度":"无适用角尺度 · 可手动填写");
                guard->setToolTip(r["record_path"].toString());
            };
            present(sameGridBeforeSelection()?record:QJsonObject{});
            if(!record.isEmpty()&&!sameGridBeforeSelection()){
                service->send({{"op","preview"},{"path",input->path()},{"geometry_only",true},{"disk_context",record},
                    {"steps",QJsonArray::fromVariantList(effects(before()))}},[present](const QJsonObject& reply){present(reply["geometry"].toObject());});
            }
            connect(adopt,&QPushButton::clicked,form.widget,[w=form.widget,adopt]{
                if(auto* spin=w->findChild<QDoubleSpinBox*>("value_sampling"))spin->setValue(adopt->property("sampling").toDouble());
            });
        }
        page->addWidget(form.widget,1);
        fields->setEnabled(available(stage));
        layout->addWidget(fields,1);
        notify();
    }
};
}

QMdiSubWindow* Workspace::openLibraryTool(const Tool& tool,const QString& target){
    auto* active=currentDesk()->activeSubWindow();
    auto source=target.isEmpty()?selectedAsset():target;
    if(target.isEmpty()&&active&&active->property("finishingWorkspace").toBool())
        source=active->findChild<AssetInput*>("input")->path();
    if(isImageEditorTool(tool)&&isImage(source)){rememberRecent("recentTools",tool.id);return openFinishing(source,{},&tool);}
    return openTool(tool,{},source);
}

QMdiSubWindow* Workspace::openFinishing(const QString& target,const QVariantMap& preset,const Tool* select){
    auto source=target.isEmpty()&&preset.isEmpty()?selectedAsset():target;
    if(target.isEmpty()&&preset.isEmpty()){
        auto* active=currentDesk()->activeSubWindow();
        if(active&&active->property("finishingWorkspace").toBool())source=active->findChild<AssetInput*>("input")->path();
    }
    source=isImage(source)?QFileInfo(source).absoluteFilePath():QString();
    if(select||preset.isEmpty()||preset.value("reuseEditor").toBool()){
        for(auto* other:workspaceWindows()){
            if(!other->property("finishingWorkspace").toBool())continue;
            if(other->findChild<AssetInput*>("input")->path()==source){
                if(preset.value("reuseEditor").toBool()){
                    if(auto* panel=dynamic_cast<RecipePanel*>(other->findChild<QWidget*>("recipePanel")))panel->restore(preset,select);
                }else if(select){
                    for(auto* w:other->findChildren<QWidget*>("recipePanel"))
                        if(auto* panel=dynamic_cast<RecipePanel*>(w))panel->select(*select,false,preset.value("stepParameters").toMap());
                }
                revealWindow(other);
                activateDocument(other);
                return other;
            }
        }
    }

    auto* split=new EditorSplit;
    split->setChildrenCollapsible(false);
    auto* view=new PreviewWindow(previewClient);
    view->setObjectName("finishingPreview");
    view->embedForEditing();
    view->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    view->assetName=[this](const QString& path){return assetName(path);};
    split->addWidget(view);
    auto* panel=new QWidget;
    auto* layout=new QVBoxLayout(panel);
    auto* row=new QHBoxLayout;
    layout->addLayout(row);
    static const Tool stillInput{"finishing","图像精修",{},{},Input::Image,Engine::Image,{},{}};
    auto* input=new AssetInput(stillInput,[this](const QString& p){return assetName(p);});
    input->setAccessibleName("精修图像");
    input->setMinimumContentsLength(8);
    row->addWidget(input,1);
    auto* browse=new QPushButton("打开图像…");
    row->addWidget(browse);
    auto* controls=new RecipePanel(*this,input,previewClient);
    auto* parameterScroll=new QScrollArea;parameterScroll->setObjectName("recipeScroll");parameterScroll->setWidgetResizable(true);
    parameterScroll->setFrameShape(QFrame::NoFrame);parameterScroll->setMinimumSize(0,0);parameterScroll->setWidget(controls);
    layout->addWidget(parameterScroll,1);
    auto* progress=new ProgressPanel(panel);
    layout->addWidget(progress);
    auto* status=new QLabel;
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* actions=new QHBoxLayout;
    layout->addLayout(actions);
    auto* cancel=new QPushButton("停止");
    actions->addWidget(cancel);
    cancel->hide();
    auto* copy=new QCheckBox("生成副本");
    copy->setObjectName("createCopy");copy->setChecked(preset.value("createCopy",true).toBool());
    actions->addWidget(copy);actions->addStretch();
    auto* apply=new QPushButton("应用整链到全图");
    apply->setObjectName("applyFinishing");
    auto* save=new QPushButton("导出结果…");
    save->setObjectName("exportFinishing");
    actions->addWidget(apply);
    auto* more=new QToolButton;
    more->setText("更多");more->setPopupMode(QToolButton::InstantPopup);
    auto* menu=new QMenu(more);more->setMenu(menu);
    auto* independent=menu->addAction("在独立处理窗口打开此工具…");
    connect(independent,&QAction::triggered,panel,[=,this]{const auto steps=controls->single();if(!steps.isEmpty())openTool(*steps[0].tool,steps[0].values,input->path());});
    auto* single=menu->addAction("仅应用当前步骤");single->setObjectName("applySingleStep");
    auto* saveRecipe=menu->addAction("另存精修配方…");auto* loadRecipe=menu->addAction("载入精修配方…");
    saveRecipe->setObjectName("saveImageRecipe");loadRecipe->setObjectName("loadImageRecipe");
    auto* batch=menu->addAction("用当前配方处理多张图…");batch->setObjectName("queueRecipe");
    auto* suggest=menu->addAction("根据当前图像建议细节参数");suggest->setObjectName("suggestDetail");
    auto* restack=menu->addAction("返回叠加并检查对齐点");restack->setObjectName("revisitAlignment");
    auto* compareStack=menu->addAction("与上次叠加按当前配方对照");compareStack->setObjectName("compareRestacked");
    auto* container=menu->addAction("将当前配方送至程序容器");container->setObjectName("sendRecipe");
    auto* join=new QPushButton("联合预览");
    join->setObjectName("previewChain");
    menu->addAction("加入／退出跨窗口联合预览",join,&QPushButton::click);
    join->setParent(panel);join->hide();
    auto jointParams=[controls]{return QVariantMap{{"recipe",controls->settings()["steps"]}};};
    bindPreviewButton(join,*findTool("process-container"),input,jointParams);
    actions->addWidget(more);
    save->setParent(panel);save->hide();
    auto* exportAction=menu->addAction("导出已应用结果…",save,&QPushButton::click);
    panel->setMinimumSize(0,0);panel->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    split->addWidget(panel);
    split->setSizes({700,410});
    split->setStretchFactor(0,2);
    split->setStretchFactor(1,1);
    auto* window=openSubWindow(split,"图像精修",currentDesk()->viewport()->size().boundedTo({1320,840}));
    window->move(0,0);
    window->setObjectName("finishingWindow");
    window->setProperty("finishingWorkspace",true);
    const auto previousStack=preset.value("previousStack").toString();
    new FormState(window,"finishing",[controls,copy,view,input,previousStack,source]{
        auto settings=controls->settings();settings["createCopy"]=copy->isChecked();settings["view"]=view->viewportState();
        if(!previousStack.isEmpty()&&input->path()==source)settings["previousStack"]=previousStack;
        return settings;
    });
    controls->canvas=view;
    view->regionChanged=[controls](QRect r){controls->applyRegion(r);controls->histogram();};
    controls->standalone=[this,input](const Tool& tool){openTool(tool,{},input->path());};
    controls->calibration=[this,input]{return calibrationFor(input->path());};

    auto* run=new ContainerRun(panel);
    run->setProgressPanel(progress);
    auto updateActions=[=]{
        independent->setEnabled(!controls->single().isEmpty());
        const bool idle=!run->busy();
        const bool valid=isImage(input->path());
        controls->setEnabled(idle);
        input->setEnabled(idle);
        browse->setEnabled(idle);
        cancel->setVisible(!idle);
        apply->setEnabled(!controls->inspecting()&&idle&&valid&&view->property("loaded").toBool()&&!controls->recipe().isEmpty());
        apply->setToolTip(controls->inspecting()?"切回查看整链效果后应用":"将启用的全部步骤应用于全幅原始像素");
        more->setEnabled(idle);copy->setEnabled(idle);
        single->setEnabled(valid&&!controls->single().isEmpty());
        single->setText(controls->property("activeTool")=="panel-psf"?"单独生成 PSF 核图像":"仅应用当前步骤");
        container->setEnabled(!controls->settings()["steps"].toList().isEmpty());
        exportAction->setEnabled(isImage(window->property("exportPath").toString()));
        save->setEnabled(idle&&isImage(window->property("exportPath").toString()));
    };
    struct RenderedRecipe {QString path; QVariantList steps;};
    auto last=std::make_shared<RenderedRecipe>();
    auto refresh=[=,this](bool debounce,bool invalidateOutput=true){
        const auto recipe=controls->recipe();
        controls->updateKernel();
        if(join->isChecked())updatePreviewStep(join,jointParams());
        controls->histogram();
        auto effects=controls->displayEffects();
        bool branches=false;
        for(const auto& step:recipe){
            branches|=hasMultipleChannelOutputs(*step.tool,step.values);
        }
        if(controls->inspecting())branches=false;
        if(effects.isEmpty())effects<<QVariantMap{{"id","convert"},{"name","原图"},{"values",QVariantMap{}}};
        if(last->path!=input->path()||last->steps!=effects){
            if(invalidateOutput){window->setProperty("exportPath",{});status->clear();progress->reset();}
            *last={input->path(),effects};
            if(branches)view->requestJob(input->path(),recipe,panel,debounce);
            else view->request(input->path(),findTool("process-container"),{{"steps",effects}},panel,debounce);
        }
        updateActions();
    };
    controls->changed=[refresh,window,controls,input,this]{
        const auto* active=findTool(controls->property("activeTool").toString());
        window->setWindowTitle(QString("图像精修 · ")+assetName(input->path())+(active?" · "+active->name:QString{}));
        refresh(true);
    };
    view->renderFinished=[updateActions](bool){updateActions();};
    auto loadSource=[=,this](const QString& path){

        const auto* doc=assetWindow(path);
        const int channels=doc&&doc->property("loaded").toBool()?doc->property("channels").toInt():0;
        if(!controls->setMonochrome(channels==1))controls->refreshFields();
        refresh(false);
        if(!path.isEmpty()&&!channels){
            QPointer<RecipePanel> guard(controls);
            previewClient->send({{"op","inspect"},{"kind","pixel"},{"path",path},{"x",0},{"y",0},{"radius",0}},
                [guard,input,path,refresh](const QJsonObject& reply){
                    if(guard&&input->path()==path&&reply["ok"].toBool()&&guard->setMonochrome(reply["channels"].toInt()==1))
                        refresh(false,false);
                });
        }
    };
    input->updateAssets(assets(),source);
    input->setPath(source,!source.isEmpty());
    connect(input,&AssetInput::pathChanged,panel,loadSource);
    connect(this,&Workspace::assetSelectionChanged,input,&AssetInput::updateAssets);
    connect(browse,&QPushButton::clicked,panel,[=,this]{
        const auto path=QFileDialog::getOpenFileName(panel,"打开精修图像",QFileInfo(input->path()).absolutePath(),
                                                     "图像 (*.fits *.fit *.fts *.tif *.tiff *.png *.bmp *.jpg *.jpeg)");
        if(!path.isEmpty()){
            input->setPath(path,true);
            openAsset(path);
            activateDocument(window);
        }
    });
    run->progress=[=,this](const QString& message){status->setText(message);note(message);};
    run->publish=[=,this](const JobTarget& target,const Tool& step,const QString& output,const QByteArray& bytes,bool copy){
        addResult(step,output,bytes,target.destination(),target.path,copy);
        window->setProperty("exportPath",productPaths(step,output,bytes).value(0));
        activateDocument(window);
    };
    run->finished=[=](int,int failed,bool stopped){
        if(stopped)status->setText("已停止");
        else if(!failed)status->setText("全图处理完成，可以导出结果。");
        updateActions();
    };
    connect(cancel,&QPushButton::clicked,run,&ContainerRun::cancel);
    connect(save,&QPushButton::clicked,panel,[=,this]{exportImagePath(window->property("exportPath").toString());});
    connect(container,&QAction::triggered,panel,[=,this]{
        openContainer(*findTool("process-container"),{{"steps",controls->settings()["steps"]},{"createCopy",copy->isChecked()},{"source",input->path()}},input->path());
    });
    auto execute=[=,this](QVector<ProcessStep> steps){
        const auto path=input->path();
        if(!isImage(path)||run->busy())return;
        input->setPath(path,true);
        const bool kernelProduct=steps.size()==1&&steps.first().tool->id=="panel-psf";
        run->start({{path,assetWindow(path)}},std::move(steps),kernelProduct||copy->isChecked(),resultsDir);
        updateActions();
    };
    connect(apply,&QPushButton::clicked,panel,[=]{execute(controls->recipe());});
    connect(single,&QAction::triggered,panel,[=]{execute(controls->single());});
    connect(saveRecipe,&QAction::triggered,panel,[=]{
        const auto path=QFileDialog::getSaveFileName(panel,"另存精修配方",{},"精修配方 (*.pprecipe)");
        if(path.isEmpty())return;
        auto data=controls->settings();data["format"]="planetprocessing-recipe/1";
        QSaveFile f(path);const auto bytes=QJsonDocument::fromVariant(data).toJson();
        status->setText(f.open(QIODevice::WriteOnly)&&f.write(bytes)==bytes.size()&&f.commit()?"已保存配方":f.errorString());
    });
    connect(loadRecipe,&QAction::triggered,panel,[=]{
        const auto path=QFileDialog::getOpenFileName(panel,"载入精修配方",{},"精修配方 (*.pprecipe)");
        if(path.isEmpty())return;
        QFile f(path);if(!f.open(QIODevice::ReadOnly)){status->setText(f.errorString());return;}
        const auto data=QJsonDocument::fromJson(f.readAll()).object();
        if(data["format"]!="planetprocessing-recipe/1"||!data["steps"].isArray()){status->setText("精修配方格式无效");return;}
        const auto rows=data["steps"].toArray().toVariantList();const auto steps=restoreSteps(rows);
        if(steps.size()!=rows.size()||!std::all_of(steps.begin(),steps.end(),[](auto& s){return isImageEditorTool(*s.tool);})){status->setText("配方含不支持的步骤");return;}
        controls->restore(data.toVariantMap(),nullptr);
    });
    auto stackJob=[=]{
        const auto path=input->path();const auto job=imageProducingJob(path);
        const auto* t=findTool(job["tool"].toString());
        if(!t||t->command!="stack"||t->engine!=Engine::Stack)return QJsonObject{};
        if(!isSequence(job["input"].toString())){
            QFile f(path+".stack-workspace.json");if(!f.open(QIODevice::ReadOnly))return QJsonObject{};
            const auto o=QJsonDocument::fromJson(f.readAll()).object();if(o["product"]!=path||!isSequence(o["source"].toString()))return QJsonObject{};
        }
        return job;
    };
    connect(compareStack,&QAction::triggered,panel,[=,this]{
        auto recipe=controls->settings();recipe["view"]=view->viewportState();recipe["comparisonEffects"]=controls->effects(controls->recipe());
        compareStackResults(previousStack,input->path(),recipe);
    });
    auto updateOrigin=[=]{
        compareStack->setVisible(input->path()==source&&isImage(previousStack)&&previousStack!=source);
        const bool known=!stackJob().isEmpty();
        restack->setEnabled(known);restack->setText(known?"返回叠加并检查对齐点":"无可追溯的叠加任务");
    };
    connect(input,&AssetInput::pathChanged,panel,updateOrigin);updateOrigin();
    connect(restack,&QAction::triggered,panel,[=,this]{
        const auto job=stackJob();if(job.isEmpty())return;
        const auto path=input->path();const QFileInfo image(path);
        QFile report(image.dir().filePath(image.completeBaseName()+".json"));QJsonObject data;
        if(report.open(QIODevice::ReadOnly))data=QJsonDocument::fromJson(report.readAll()).object();
        const auto recorded=data["ap_boxes"];auto parameters=job["parameters"].toObject().toVariantMap();
        auto origin=job["input"].toString();auto tool=job["tool"].toString();
        QFile original(path+".stack-workspace.json");
        if(original.open(QIODevice::ReadOnly)){
            const auto o=QJsonDocument::fromJson(original.readAll()).object();
            if(o["product"]==path&&isSequence(o["source"].toString())&&o["parameters"].isObject()){
                origin=o["source"].toString();tool="script-as4";parameters=o["parameters"].toObject().toVariantMap();
            }
        }
        auto* w=openTool(*findTool(tool),parameters,origin);
        w->findChild<AssetInput*>("input")->setPath(origin,true);
        const auto reference=image.dir().filePath("reference.tif");
        auto recipe=controls->settings();recipe["previousStack"]=path;recipe["view"]=view->viewportState();recipe["createCopy"]=true;w->widget()->setProperty("returnRecipe",recipe);
        if(recorded.isArray()){
            QVector<QRect> boxes;
            for(auto item:recorded.toArray()){const auto a=item.toArray();if(a.size()==3)boxes<<QRect(a[0].toInt()-a[2].toInt()/2,a[1].toInt()-a[2].toInt()/2,a[2].toInt(),a[2].toInt());}
            if(!boxes.isEmpty())if(auto* file=w->findChild<FileParameter*>("file_aps")){
                const auto error=storeAlignmentPoints(file,&boxes);if(!error.isEmpty()){status->setText(error);return;}
            }
        }else if(parameters.value("aps").toString().isEmpty())note("旧叠加记录未保存 AP 坐标，将按该次设置重新估计。");
        if(auto* stages=w->findChild<QListWidget*>("stackWorkflowSteps")){
            stages->setCurrentRow(2);
            if(auto* ap=dynamic_cast<StackAlignmentView*>(w->findChild<QWidget*>("stackAlignmentView")))
                ap->useStackReference(reference);
        }else if(auto* b=w->findChild<QPushButton*>("previewAutomaticAp"))b->click();
    });
    connect(batch,&QAction::triggered,panel,[=,this]{
        auto data=controls->settings();data["images"]=QVariantList{QVariantMap{{"path",input->path()}}};openContainer(*findTool("image-container"),data,{});
    });
    connect(suggest,&QAction::triggered,panel,[=,this]{
        const auto path=input->path();if(!isImage(path))return;
        previewClient->send({{"op","inspect"},{"path",path},{"kind","detail-estimate"}},[=,guard=QPointer<QWidget>(panel)](const QJsonObject& reply){
            if(!guard||input->path()!=path)return;
            if(!reply["ok"].toBool()){status->setText(reply["error"].toString());return;}
            const double noise=reply["noise"].toDouble(),gradient=reply["gradient"].toDouble();
            QStringList items;
            if(noise>.007){controls->addConfigured("menu-median",{{"radius",1}});items<<"中值半径 1 px";}
            if(gradient>.002){const double gain=noise>.007?12:25;controls->addConfigured("wavelet-layers",{{"layer-1",gain},{"noise",noise>.007?35:10}});items<<QString("小波第 1 层 %1%").arg(gain);}
            status->setText(QString("自动建议 · 中间调残差噪声 %1，梯度 P80 %2。%3").arg(noise,0,'f',4).arg(gradient,0,'f',4).arg(items.isEmpty()?"无建议新增步骤":"已添加 "+items.join("、")));
        });
    });
    controls->restore(preset,select);
    if(select&&preset.contains("stepParameters"))controls->select(*select,false,preset.value("stepParameters").toMap());
    loadSource(source);
    if(preset.contains("view"))view->restoreViewport(preset.value("view").toMap());
    const auto savedOutput=preset.value("output").toString();
    if(isImage(savedOutput)){
        window->setProperty("exportPath",savedOutput);
        updateActions();
    }
    return window;
}
