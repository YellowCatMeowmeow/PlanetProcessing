#include "layers_dock.h"
#include "workspace.h"
#include "layer_preset.h"
#include "solar_layer_plan.h"
#include "image_view.h"
#include "tool_icon_registry.h"
#include "solar.hpp"
#include "core.h"
#include "thumbnail_scheduler.h"
#include <QtWidgets>
using Map=QVariantMap;
using List=QVariantList;
namespace {
QString fresh(){return Layers::unique();}
QString selected(AssetWindow* doc){return doc?doc->property("targetLayerId").toString():"";}
Map active(AssetWindow* doc){
    auto items=Layers::stack(doc);int i=Layers::index(items,selected(doc));
    return items.value(i<0?0:i).toMap();
}
auto modes=QStringList{"normal","screen","multiply","overlay","softlight","lighten","darken","add","difference","luminosity","color"};
auto names=QStringList{"正常","滤色","正片叠底","叠加","柔光","变亮","变暗","相加","差值","明度","颜色"};
auto maskTypes=QStringList{"white","black","file","radial-ellipse","brightness-range","disk","prominence","limb","highlights","shadows","detail"};
auto maskNames=QStringList{"全白","全黑","灰度文件","椭圆羽化","亮度范围","太阳盘面","日珥","行星盘缘","高光","阴影","细节"};
Map duplicate(Map layer){
    layer["id"]=fresh();
    if(layer["kind"]=="group"){
        List children;for(auto v:layer["layers"].toList())children<<duplicate(v.toMap());layer["layers"]=children;
    }
    return layer;
}
}
LayersDock::LayersDock(Workspace& owner):host(owner){
    auto* box=new QVBoxLayout(this);box->setContentsMargins(6,6,6,6);
    title=new QLabel;title->setWordWrap(true);box->addWidget(title);
    auto* options=new QHBoxLayout;box->addLayout(options);
    blend=new QComboBox;blend->setObjectName("blendModeCombo");blend->addItems(names);options->addWidget(blend);
    slider=new QSlider(Qt::Horizontal);slider->setRange(0,100);slider->setObjectName("opacitySlider");options->addWidget(slider,1);
    opacity=new QSpinBox;opacity->setObjectName("opacitySpin");opacity->setRange(0,100);opacity->setSuffix("%");options->addWidget(opacity);
    list=new QListWidget;list->setObjectName("layersList");list->setAlternatingRowColors(true);
    list->setDragDropMode(QAbstractItemView::InternalMove);list->setDefaultDropAction(Qt::MoveAction);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);list->setContextMenuPolicy(Qt::CustomContextMenu);
    list->setMinimumHeight(90);list->setIconSize({36,32});box->addWidget(list,1);
    auto* thumbs=new ThumbnailScheduler(this);thumbs->setObjectName("layerThumbs");
    thumbs->visible=[this](QString){return isVisible();};
    thumbs->ready=[this,thumbs](QString key,QJsonObject reply){
        if(!reply["ok"].toBool())return;
        const QSignalBlocker guard(list);
        for(int i=0;i<list->count();++i)if(list->item(i)->data(Qt::UserRole+1)==key)
            list->item(i)->setIcon(QIcon(thumbs->request(key,{})));
    };
    properties=new QWidget;box->addWidget(properties);auto* buttons=new QGridLayout(properties);buttons->setContentsMargins(0,0,0,0);
    auto button=[&](int n,QString id,QString text,auto call){
        auto* b=new QPushButton(text);b->setObjectName(id);buttons->addWidget(b,n/3,n%3);
        connect(b,&QPushButton::clicked,this,call);return b;
    };
    button(0,"addPixels","＋像素",[this]{
        auto files=QFileDialog::getOpenFileNames(this,"选择像素图层",{},mediaFileFilter());if(!files.isEmpty())host.importLayers(files);
    });
    button(1,"addAdjustment","＋调整…",[this]{
        QMenu m;QMap<QString,QMenu*> groups;
        for(const auto& t:catalog())if(Layers::compatible(t)){
            if(!groups.contains(t.group))groups[t.group]=m.addMenu(t.group);
            groups[t.group]->addAction(t.name,this,[this,tool=&t]{addAdjustment(current,*tool,{},true);});
        }
        m.exec(QCursor::pos());
    });
    button(2,"addMask","蒙版…",[this]{maskTools();});
    button(3,"duplicateLayer","复制",[this]{
        int i=index();if(i<0)return;auto items=Layers::stack(current);
        auto layer=duplicate(items[i].toMap());layer["name"]=layer["name"].toString()+" 副本";layer["locked"]=false;
        if(layer["kind"]=="pixel")layer["binding"]="static";
        items.insert(i+1,layer);write(items,layer["id"].toString(),"复制图层");
    });
    button(4,"mergeLayer","合并…",[this]{
        QMenu m;QStringList labels{"向下合并至背景","盖印可见","拼合","所选连续图层编组","解除编组"};
        for(int i=0;i<labels.size();++i)m.addAction(labels[i],this,[this,i]{merge(i);});m.exec(QCursor::pos());
    });
    button(5,"deleteLayer","删除",[this]{
        auto items=Layers::stack(current);int i=index();if(i<0||items.size()<2||active(current)["locked"].toBool())return;
        items.removeAt(i);write(items,items[qMax(0,i-1)].toMap()["id"].toString(),"删除图层");
    });
    button(6,"layerProperties","属性…",[this]{menu();});
    button(7,"layerPresets","配方…",[this]{showPresets();});
    button(8,"sendToSolar","用于序列",[this]{
        if(!current)return;
        auto p=recipe();auto plan=SolarLayerPlan::compile(p);
        if(!plan.problem.isEmpty()){message->setText(plan.problem);return;}
        if(QMessageBox::question(this,"应用到太阳序列","以下图层将替换对应阶段的传统参数，保留其他步骤。\n"+plan.labels.join(" → "))!=QMessageBox::Yes)return;
        auto callback=bindings.value(current->property("documentId").toString());
        if(callback)callback(p);else{
            Map params{{"layer-recipe",p}};
            for(int stage:plan.blocks.keys())params[QStringList{"enable-curve","enable-detail","enable-colorize"}[stage-3]]="1";
            host.openTool(*findTool("script-solar-timelapse"),params);
        }
    });
    view=new QComboBox;view->addItems({"查看合成","蒙版叠加","蒙版灰度"});view->setObjectName("maskViewMode");box->addWidget(view);
    actions=new QPushButton("提取当前帧编辑");box->addWidget(actions);
    connect(static_cast<QPushButton*>(actions),&QPushButton::clicked,this,[this]{
        if(current)host.openTool(*findTool("extract-frame"),{{"number",current->property("displayedFrame")}},current->property("asset").toString());
    });
    message=new QLabel;message->setWordWrap(true);message->setObjectName("layerStatus");box->addWidget(message);
    connect(slider,&QSlider::valueChanged,opacity,&QSpinBox::setValue);
    connect(opacity,&QSpinBox::valueChanged,this,[this](int x){slider->setValue(x);if(!updating)update("opacity",x/100.,true);});
    connect(blend,&QComboBox::currentIndexChanged,this,[this](int i){if(!updating&&i>=0)update("blend",modes[i]);});
    connect(view,&QComboBox::currentIndexChanged,this,[this](int n){
        if(!current||updating)return;current->setProperty("maskView",n?selected(current):QString());
        current->setProperty("viewMode",n==2?"gray":"overlay");current->refreshPixels();
    });
    connect(list,&QListWidget::currentItemChanged,this,[this](QListWidgetItem* item){
        if(!item||updating||!current)return;
        current->setProperty("targetLayerId",item->data(Qt::UserRole));controls();
        if(view->currentIndex())view->setCurrentIndex(0);
        if(overlay)overlay->deleteLater();
    });
    connect(list,&QListWidget::itemChanged,this,[this](QListWidgetItem* item){
        if(!current||updating)return;
        auto items=Layers::stack(current);QString id=item->data(Qt::UserRole).toString();
        int i=Layers::index(items,id);if(i<0)return;
        if(QApplication::keyboardModifiers()&Qt::AltModifier){
            auto original=current->property("soloVisibility").toMap();Map before;
            for(auto& v:items){auto l=v.toMap();auto k=l["id"].toString();before[k]=l.value("visible",true);
                l["visible"]=original.isEmpty()?k==id||k=="bg":original.value(k,true).toBool();v=l;}
            current->setProperty("soloVisibility",original.isEmpty()?before:Map{});
        }else{
            auto layer=items[i].toMap();layer["visible"]=item->checkState()==Qt::Checked;items[i]=layer;
        }
        write(items,id,"切换图层可见性");
    });
    connect(list,&QListWidget::itemDoubleClicked,this,[this]{if(active(current)["kind"]=="adjustment")editAdjustment(current,active(current));else menu();});
    connect(list,&QWidget::customContextMenuRequested,this,[this]{menu();});
    connect(list->model(),&QAbstractItemModel::rowsMoved,this,[this]{
        if(updating)return;
        auto items=Layers::stack(current);List changed;
        for(int i=list->count()-1;i>=0;--i){
            int k=Layers::index(items,list->item(i)->data(Qt::UserRole).toString());
            if(k<0||k!=changed.size()&&items[k].toMap()["locked"].toBool()){QTimer::singleShot(0,this,[this]{refresh();});return;}
            changed<<items[k];
        }
        if(changed.size()==items.size())write(changed,selected(current),"图层排序");
    });
    connect(&host,&Workspace::assetSelectionChanged,this,[this]{refresh();});
    connect(&host,&Workspace::documentPixelsChanged,this,[this]{
        host.updateHistoryActions();
        if(!current)return;
        auto info=current->property("geometryInfo").toMap();auto disk=info["disk"].toMap();
        if(!disk.isEmpty())message->setText(QString("%1  ·  半径 %2 px").arg(disk["source"].toString()).arg(disk["r"].toDouble(),0,'f',1));
        if(info.contains("warning"))message->setText(info["warning"].toString());
        if(current->property("layers")!=list->property("layers"))refresh();
    });
    host.importLayers=[this](QStringList paths){
        if(!current||!isImage(current->property("asset").toString())){message->setText("请先选择一张静态图像");return;}
        for(auto& path:paths)if(auto* doc=host.assetWindow(path);doc&&doc!=current&&doc->property("manifest").isValid()){
            path=host.visibleSource(doc);if(path.isEmpty())return;
        }
        Layers::addPixels(current,paths);host.activatePane("layers-dock");refresh();
    };
    host.visibleSource=[this](QMdiSubWindow* target){
        QString problem;auto path=Layers::materialize(dynamic_cast<AssetWindow*>(target),host.resultsDir,problem);
        if(!problem.isEmpty())host.note(problem);return path;
    };
    host.applyRecipe=[this](QMdiSubWindow* w,Map p){apply(dynamic_cast<AssetWindow*>(w),p);};
    refresh();
}

int LayersDock::index()const{return Layers::index(Layers::stack(current),selected(current));}
void LayersDock::refresh(){
    QScopedValueRollback guard(updating,true);auto* doc=dynamic_cast<AssetWindow*>(host.currentDocument());
    if(doc!=current){if(overlay)overlay->deleteLater();message->clear();current=doc;}
    bool still=doc&&isImage(doc->property("asset").toString());
    title->setText(!doc?"打开图像以编辑图层":doc->windowTitle());
    properties->setEnabled(still);actions->setVisible(doc&&!still);
    list->clear();list->setProperty("layers",doc?doc->property("layers"):QVariant{});
    if(still){
        auto items=Layers::stack(doc);
        if(index()<0)doc->setProperty("targetLayerId",items[0].toMap()["id"]);
        for(int i=int(items.size())-1;i>=0;--i){
            auto layer=items[i].toMap();bool locked=layer["locked"].toBool();
            auto* row=new QListWidgetItem(list);row->setData(Qt::UserRole,layer["id"]);
            row->setCheckState(layer.value("visible",true).toBool()?Qt::Checked:Qt::Unchecked);
            QString mask=maskNames.value(maskTypes.indexOf(layer["mask"].toMap()["kind"].toString()));
            QString name=layer["name"].toString();
            if(layer["kind"]=="group")name="组 · "+name+QString(" (%1)").arg(layer["layers"].toList().size());
            if(!mask.isEmpty())name+="  ["+mask+"]";
            if(locked){row->setFlags(row->flags()&~Qt::ItemIsDragEnabled);name+="  [锁定]";}
            row->setText(name+"    "+names.value(modes.indexOf(layer.value("blend","normal").toString()))+" "+QString::number(qRound(100*layer.value("opacity",1).toDouble()))+"%");
            row->setToolTip("双击编辑，右键查看属性，Alt + 勾选独显");
            if(layer["kind"]=="pixel"){
                auto path=layer["imagePath"].toString();
                if(!QFileInfo::exists(path)){row->setForeground(QColor("#dc7151"));row->setToolTip("文件已移动，右键重新定位或取消勾选");}
                else{
                    auto key=path+"|"+QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch());
                    row->setData(Qt::UserRole+1,key);
                    auto* thumbs=static_cast<ThumbnailScheduler*>(findChild<QObject*>("layerThumbs"));
                    auto pixmap=thumbs->request(key,{{"op","preview"},{"path",path},{"max_size",72},{"stf_auto",true}});
                    row->setIcon(pixmap.isNull()?style()->standardIcon(QStyle::SP_FileIcon):QIcon(pixmap));
                }
            }else if(auto* t=findTool(layer["toolId"].toString());t&&host.icons)row->setIcon(host.icons->render(*t));
            else row->setIcon(style()->standardIcon(QStyle::SP_DirIcon));
            if(layer["id"]==selected(doc))list->setCurrentItem(row);
        }
    }
    controls();
}
void LayersDock::controls(){
    QScopedValueRollback guard(updating,true);
    auto layer=active(current);bool edit=current&&!layer["locked"].toBool()&&list->count();
    slider->setEnabled(edit);opacity->setEnabled(edit);blend->setEnabled(edit);
    opacity->setValue(qRound(100*layer.value("opacity",1).toDouble()));
    blend->setCurrentIndex(modes.indexOf(layer.value("blend","normal").toString()));
    view->setEnabled(layer.contains("mask"));view->setCurrentIndex(!current||current->property("maskView").toString().isEmpty()?0:current->property("viewMode")=="gray"?2:1);
}
void LayersDock::write(List items,QString id,QString title,bool continuous){
    if(!current)return;
    Layers::change(current,items,id,title,continuous);host.updateHistoryActions();
    if(!continuous)QTimer::singleShot(0,this,[this]{refresh();});
}
void LayersDock::update(QString key,QVariant value,bool continuous){
    int i=index();if(i<0)return;auto items=Layers::stack(current);auto layer=items[i].toMap();
    if(layer["locked"].toBool()&&key!="locked"){message->setText("请先在属性中解锁图层");return;}
    if(value.isValid())layer[key]=value;else layer.remove(key);
    items[i]=layer;
    write(items,selected(current),key=="mask"?"编辑蒙版":key=="opacity"?"图层不透明度":"图层属性",continuous);
}
void LayersDock::addAdjustment(AssetWindow* doc,const Tool& tool,Map values,bool edit){
    if(!doc||!Layers::compatible(tool))return;
    auto items=Layers::stack(doc);auto layer=Layers::adjustment(tool,values);items<<layer;
    Layers::change(doc,items,layer["id"].toString(),"新增 "+tool.name);
    host.activatePane("layers-dock");refresh();host.updateHistoryActions();
    if(edit)editAdjustment(doc,layer);
}
void LayersDock::editAdjustment(AssetWindow* doc,Map layer){
    if(!doc||layer["locked"].toBool())return;
    auto params=layer["toolParams"].toMap();const auto* tool=restoreTool(layer["toolId"].toString(),params);
    if(!tool||!Layers::compatible(*tool))return;
    QPointer<AssetWindow> bound=doc;auto id=layer["id"].toString();
    auto commit=[bound,id](Map values){
        if(!bound)return;
        auto items=Layers::stack(bound);int i=Layers::index(items,id);if(i<0)return;
        auto layer=items[i].toMap();if(layer["locked"].toBool())return;
        values.remove("createCopy");layer["toolParams"]=values;items[i]=layer;
        Layers::change(bound,items,id,"调整 "+layer["name"].toString(),true);
    };
    auto* window=host.openTool(*tool,params,doc->property("asset").toString(),commit);
    window->setWindowTitle(doc->windowTitle()+" · "+layer["name"].toString());
    if(auto* b=window->findChild<QPushButton*>("run")){
        b->disconnect();b->setText("完成编辑");connect(b,&QPushButton::clicked,window,&QWidget::close);
    }
    auto* cancel=new QShortcut(QKeySequence(Qt::Key_Escape),window);
    connect(cancel,&QShortcut::activated,window,[=]{commit(params);window->close();});
}
void LayersDock::menu(){
    if(!current)return;
    auto layer=active(current);bool locked=layer["locked"].toBool();QMenu m;
    m.addAction(locked?"解锁":"锁定",this,[=,this]{update("locked",!locked);});
    if(!locked){
        m.addAction("重命名…",this,[=,this]{
            auto name=QInputDialog::getText(this,"图层名称","名称",QLineEdit::Normal,layer["name"].toString()).trimmed();
            if(!name.isEmpty())update("name",name);
        });
        if(layer["kind"]=="adjustment")m.addAction("编辑参数…",this,[this,layer]{editAdjustment(current,layer);});
        if(layer["kind"]=="group"){
            auto* switches=m.addMenu("成员可见性");
            const auto members=layer["layers"].toList();
            for(int i=int(members.size())-1;i>=0;--i){
                const auto child=members[i].toMap();
                auto* toggle=switches->addAction(child["name"].toString());
                toggle->setCheckable(true);toggle->setChecked(child.value("visible",true).toBool());
                toggle->setEnabled(!child["locked"].toBool());
                connect(toggle,&QAction::triggered,this,[this,id=layer["id"],member=child["id"].toString()](bool visible){
                    if(!current||selected(current)!=id.toString())return;
                    auto items=active(current)["layers"].toList();
                    int n=Layers::index(items,member);if(n<0)return;
                    auto item=items[n].toMap();item["visible"]=visible;items[n]=item;update("layers",items);
                });
            }
            m.addAction("穿透组",this,[this]{update("groupMode","pass");});
            m.addAction("隔离组",this,[this]{update("groupMode","isolate");});
            m.addAction("展开为独立图层",this,[this]{merge(4);});
        }
        if(layer["kind"]=="pixel"){
            m.addAction("重新定位…",this,[this]{
                auto file=QFileDialog::getOpenFileName(this,"选择图层文件",{},mediaFileFilter());if(isImage(file))update("imagePath",file);
            });
            if(layer["id"]!="bg"){
                auto* binding=m.addMenu("序列来源");
                auto bind=[this](QString type){
                    if(!current)return;auto items=Layers::stack(current);int row=index();if(row<0)return;
                    auto l=items[row].toMap();l["binding"]=type;l.remove("sync");
                    if(type=="time"||type=="ordered"){
                        const bool byTime=type=="time";
                        auto path=byTime?QFileDialog::getExistingDirectory(this,"选择拍摄时间一一对应的同步素材"):
                            QFileDialog::getOpenFileName(this,"按处理阶段的帧顺序逐行匹配",{},"有序清单 (*.smslist)");
                        if(path.isEmpty())return;
                        List frames;QSet<QString> times;
                        try{
                            for(auto& file:solar::sequenceImagePaths(path.toStdWString())){
                                QString utc;
                                if(byTime){
                                    const auto obs=sms::readObservation(file);
                                    utc=QString::fromStdString(obs.ticks?sms::utcString(obs.ticks):solar::captureTime(file,0).value_or(""));
                                    if(utc.isEmpty()||times.contains(utc)){message->setText("时间缺失或重复，请使用逐帧清单");return;}
                                    times<<utc;
                                }
                                frames<<Map{{"imagePath",QString::fromStdWString(file.wstring())},{"utc",utc}};
                            }
                        }catch(const std::exception&){message->setText("请检查同步素材目录和清单");return;}
                        if(frames.isEmpty())return;
                        if(QMessageBox::question(this,"绑定同步图像",QString("共 %1 张。").arg(frames.size())+
                            (byTime?"按相同拍摄时间配对，文件名时钟需使用同一时区。":"清单第 1 行对应进入本阶段的第 1 帧，筛帧或片段预览后请核对顺序。"))!=QMessageBox::Yes)return;
                        l["sync"]=frames;
                    }
                    items[row]=l;write(items,selected(current),"设置序列来源");
                };
                for(auto [key,label]:QMap<QString,QString>{{"static","仅当前图像"},{"fixed","固定参考"},{"time","按拍摄时间同步…"},{"ordered","按逐帧清单同步…"}}.asKeyValueRange()){
                    auto* action=binding->addAction(label,this,[=]{bind(key);});action->setCheckable(true);action->setChecked(layer.value("binding","static")==key);
                }
            }
            auto* fit=m.addMenu("适配画布");QStringList labels{"原尺寸居中","等比适应","填满裁边","对齐盘面"};
            for(int i=0;i<labels.size();++i)fit->addAction(labels[i],this,[this,i]{update("fit",QStringList{"native-center","fit","fill","disk"}[i]);});
            for(auto [key,label]:QMap<QString,QString>{{"dx","水平移动"},{"dy","垂直移动"},{"angle","顺时针角度"},{"scale","倍率"}}.asKeyValueRange()){
                m.addAction(label+"…",this,[=,this]{
                    auto t=layer["transform"].toMap();bool ok;
                    double x=QInputDialog::getDouble(this,label,label,t.value(key,key=="scale"?1:0).toDouble(),key=="scale"?.001:-100000,100000,4,&ok);
                    if(ok){t[key]=x;update("transform",t);}
                });
            }
        }
    }
    m.exec(QCursor::pos());
}
void LayersDock::merge(int action){
    if(!current)return;
    auto items=Layers::stack(current);int i=index();if(i<0)return;
    if(action==3){
        QList<int> rows;for(auto* row:list->selectedItems())rows<<int(items.size())-1-list->row(row);
        std::sort(rows.begin(),rows.end());
        if(rows.isEmpty()||rows.last()-rows.first()+1!=rows.size()){message->setText("请选择相邻的图层");return;}
        auto children=items.mid(rows.first(),rows.size());
        for(auto v:children)if(v.toMap()["locked"].toBool()){message->setText("请先解锁所选图层");return;}
        auto id=fresh();items.remove(rows.first(),rows.size());items.insert(rows.first(),Map{{"kind","group"},{"name","图层组"},{"id",id},{"layers",children}});
        write(items,id,"图层编组");return;
    }
    if(action==4){
        auto group=items[i].toMap();if(group["kind"]!="group"||group["locked"].toBool())return;
        auto children=group["layers"].toList();items.removeAt(i);for(auto v:children)items.insert(i++,v);
        write(items,children.last().toMap()["id"].toString(),"解除编组");return;
    }
    if(action==0&&i==0)return;
    QString error;auto file=Layers::materialize(current,host.resultsDir,error,action==0?items.mid(0,i+1):items);
    if(file.isEmpty()){message->setText(error);return;}
    if(action==1){Layers::addPixels(current,{file});refresh();return;}
    if(action==0)items=items.mid(i+1);else items.clear();
    auto id=fresh();items.prepend(Map{{"name","合并结果"},{"id",id},{"kind","pixel"},{"imagePath",file},{"binding","static"}});
    write(items,id,"拼合可见结果");
}
Map LayersDock::recipe(QString name)const{
    if(!current)return {};
    return Presets::create(Layers::stack(current),current->property("rasterSize").toSize(),name);
}
void LayersDock::apply(AssetWindow* doc,Map p){
    if(!doc)return;
    auto why=Presets::validate(p);if(!why.isEmpty()){message->setText(why);return;}
    auto items=Layers::stack(doc);
    for(auto v:p["layers"].toList())items<<duplicate(v.toMap());
    Layers::change(doc,items,items.last().toMap()["id"].toString(),"载入图层配方");
    host.activatePane("layers-dock");refresh();host.updateHistoryActions();
}
void LayersDock::loadRepresentative(QString path,Map p,std::function<void(Map)> back,bool prepared){
    host.openAsset(path,false,true);
    auto* doc=dynamic_cast<AssetWindow*>(host.currentDocument());if(!doc||doc->property("asset")!=path)return;
    QString id=doc->property("documentId").toString();bindings[id]=std::move(back);
    connect(doc,&QObject::destroyed,this,[this,id]{bindings.remove(id);});
    host.activatePane("layers-dock");refresh();if(!p.isEmpty())apply(doc,p);
    message->setText(prepared?"代表帧已按启用的序列步骤处理。编辑后点「用于序列」。":"原片快速编辑 · 未执行稳像与亮度匹配。完成后点「用于序列」。");
}
void LayersDock::showPresets(){
    if(!current)return;
    QMenu m;auto* examples=m.addMenu("示例");auto& settings=host.settings;
    for(auto p:Presets::examples())examples->addAction(p["name"].toString(),this,[this,p]{apply(current,p);});
    auto saved=settings.value("layers/presets").toMap();
    QString last=settings.value("layers/last","我的图层配方").toString();
    auto store=[this](Map presets,QString name){host.settings.setValue("layers/presets",presets);host.settings.setValue("layers/last",name);};
    for(auto key:saved.keys()){
        auto* menu=m.addMenu(key);auto p=saved[key].toMap();
        menu->addAction("载入",this,[=,this]{apply(current,p);store(saved,key);});
        menu->addAction("重命名…",this,[=,this]()mutable{
            auto name=QInputDialog::getText(this,"重命名配方","名称",QLineEdit::Normal,key).trimmed();
            if(name.isEmpty()||saved.contains(name))return;
            p["name"]=name;saved.remove(key);saved[name]=p;store(saved,name);
        });
        menu->addAction("删除…",this,[=,this]()mutable{
            if(QMessageBox::question(this,"删除配方","删除「"+key+"」？")==QMessageBox::Yes){saved.remove(key);store(saved,{});}
        });
    }
    m.addSeparator();
    for(bool only:{false,true})m.addAction(only?"保存所选图层…":"另存为配方…",this,[=,this]()mutable{
        auto name=QInputDialog::getText(this,"保存图层配方","名称",QLineEdit::Normal,last).trimmed();
        if(name.isEmpty()||!current)return;
        auto p=recipe(name);
        if(only){
            List values;for(int i=list->count()-1;i>=0;--i)if(list->item(i)->isSelected())values<<Layers::stack(current).at(list->count()-1-i);
            p=Presets::create(values,current->property("rasterSize").toSize(),name);
        }
        auto why=Presets::validate(p);if(!why.isEmpty()){message->setText(why);return;}
        if(saved.contains(name)&&QMessageBox::question(this,"保存配方","覆盖同名配方？")!=QMessageBox::Yes)return;
        saved[name]=p;store(saved,name);
    });
    m.addAction("导入配方…",this,[this]{
        auto path=QFileDialog::getOpenFileName(this,"载入图层配方",{},"图层配方 (*.pplayer.json)");if(path.isEmpty())return;
        QString why;auto p=Presets::load(path,why);if(why.isEmpty())apply(current,p);else message->setText(why);
    });
    m.addAction("导出配方…",this,[=,this]{
        auto path=QFileDialog::getSaveFileName(this,"导出图层配方",last+".pplayer.json","图层配方 (*.pplayer.json)");
        if(!path.isEmpty())message->setText(Presets::save(path,recipe(last)));
    });
    for(bool pin:{false,true})m.addAction(pin?"固定为桌面图标":"发送到程序容器",this,[=,this]{
        auto plan=SolarLayerPlan::compile(recipe(last));if(!plan.problem.isEmpty()){message->setText(plan.problem);return;}
        QVector<ProcessStep> chain;for(int stage:plan.blocks.keys())chain<<plan.process(stage);
        auto* t=findTool("process-container");Map values{{"steps",storeSteps(chain)}};
        if(pin)host.pin(*t,values,last);else host.openTool(*t,values);
    });
    m.exec(QCursor::pos());
}
namespace {
class MaskHandles final:public QWidget{
    ImageView& picture;
    QSize size;
    Map mask,before;
    QPointF center,radii;
    int grip=-1;
    double feather;
    List points;
    std::function<void(Map,bool)> apply;
    QPointF scale()const{auto r=picture.imageRect();return {r.width()/size.width(),r.height()/size.height()};}
    QPointF toScreen(QPointF p)const{auto s=scale();return picture.imageRect().topLeft()+QPointF((p.x()+.5)*s.x(),(p.y()+.5)*s.y());}
    QPointF toImage(QPointF p)const{auto s=scale();p-=picture.imageRect().topLeft();return {p.x()/s.x()-.5,p.y()/s.y()-.5};}
    QList<QPointF> handles()const{
        auto dx=QPointF(radii.x(),0),dy=QPointF(0,radii.y());return {center,center+dx,center-dx,center+dy,center-dy,center+dx+QPointF(feather+12,0)};
    }
public:
    MaskHandles(ImageView& view,QSize extent,Map m,std::function<void(Map,bool)> commit)
        :QWidget(&view),picture(view),size(extent),mask(m),before(m),apply(std::move(commit)){
        auto c=m["center"].toList(),r=m["radii"].toList();center={c.value(0).toDouble(),c.value(1).toDouble()};
        radii={r.value(0).toDouble(),r.value(1).toDouble()};feather=m["feather"].toDouble();
        setGeometry(view.rect());view.installEventFilter(this);setCursor(Qt::CrossCursor);
        setFocusPolicy(Qt::StrongFocus);show();raise();setFocus();
    }
    bool eventFilter(QObject*,QEvent* e)override{if(e->type()==QEvent::Resize)setGeometry(picture.rect());return false;}
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.setPen(QPen(QColor("#5ddae5"),1.5));
        auto s=scale();for(double f:{0.,feather/2,-feather/2}){
            p.drawEllipse(toScreen(center),qMax(.1,(radii.x()+f)*s.x()),qMax(.1,(radii.y()+f)*s.y()));
            p.setPen(QPen(QColor("#f9d286"),1,Qt::DashLine));
        }
        p.setBrush(Qt::white);for(auto h:handles())p.drawEllipse(toScreen(h),4,4);
    }
    void mousePressEvent(QMouseEvent* e)override{
        if(e->button()==Qt::RightButton){deleteLater();return;}
        before=mask;points.clear();grip=6;
        for(int k=0;k<6;++k)if(QLineF(e->position(),toScreen(handles()[k])).length()<=10){grip=k;break;}
        mouseMoveEvent(e);
    }
    void mouseMoveEvent(QMouseEvent* e)override{
        if(grip<0)return;auto p=toImage(e->position());
        if(grip==0)center=p;
        else if(grip<=2)radii.setX(qMax(1.,fabs(p.x()-center.x())));
        else if(grip<=4)radii.setY(qMax(1.,fabs(p.y()-center.y())));
        else if(grip==5)feather=qMax(0.,p.x()-center.x()-radii.x()-12);
        if(grip==6){
            points.append(QVariant(List{p.x(),p.y()}));
            auto strokes=before["strokes"].toList();
            strokes<<Map{{"mode",mask.value("brush","add")},{"points",points},{"radius",mask.value("radius",14)},
                         {"hardness",mask.value("hardness",.6)},{"flow",mask.value("flow",1)}};
            mask["strokes"]=strokes;
        }else{
            mask["center"]=List{center.x(),center.y()};mask["radii"]=List{radii.x(),radii.y()};mask["feather"]=feather;mask["space"]="canvas";
        }
        apply(mask,true);update();
    }
    void mouseReleaseEvent(QMouseEvent*)override{grip=-1;apply(mask,false);}
    void keyPressEvent(QKeyEvent* e)override{
        if(e->key()==Qt::Key_Escape){if(grip>=0)apply(before,false);deleteLater();}
        else if(e->key()==Qt::Key_Return)deleteLater();else QWidget::keyPressEvent(e);
    }
};
}
void LayersDock::drawMask(){
    if(!current)return;
    auto* picture=dynamic_cast<ImageView*>(current->findChild<QWidget*>("picture"));auto size=current->property("rasterSize").toSize();
    if(!picture||size.isEmpty())return;
    if(overlay)overlay->deleteLater();
    auto doc=current;QString id=selected(current);
    auto mask=active(doc)["mask"].toMap();auto d=current->property("geometryInfo").toMap()["disk"].toMap();
    if(mask["space"]=="disk"&&!d.isEmpty()){mask["center"]=List{d["x"],d["y"]};mask["radii"]=List{d["r"],d["r"]};}
    overlay=new MaskHandles(*picture,size,mask,[this,doc,id](Map m,bool moving){
        if(!doc||doc!=current||selected(doc)!=id)return;
        update("mask",m,true);if(!moving)doc->setProperty("gesture",{});
    });
    view->setCurrentIndex(1);message->setText("拖动圆心、四轴和羽化手柄，空白处画笔修补。右键结束，Esc 取消当前笔。");
}
void LayersDock::maskTools(){
    if(!current||active(current)["locked"].toBool()){message->setText("请先选择未锁定的图层");return;}
    QMenu m;auto mask=active(current)["mask"].toMap();auto size=current->property("rasterSize").toSize();
    for(int i=0;i<maskTypes.size();++i)m.addAction(maskNames[i],this,[=,this]{
        double r=qMin(size.width(),size.height())*.4;
        Map v{{"kind",maskTypes[i]},{"space",i>=5&&i<=7?"disk":"canvas"},{"feather",6},
            {"center",List{(size.width()-1)*.5,(size.height()-1)*.5}},{"radii",List{r,r}}};
        if(i==2){auto f=QFileDialog::getOpenFileName(this,"打开灰度蒙版",{},mediaFileFilter());if(!isImage(f))return;v["path"]=f;}
        update("mask",v);if(i==3)drawMask();
    });
    if(!mask.isEmpty()){
        m.addSeparator();m.addAction("画布编辑 / 画笔修补",this,[this]{drawMask();});
        auto change=[this,mask](QString k,QVariant value)mutable{mask[k]=value;update("mask",mask);};
        for(auto [k,label]:QMap<QString,QString>{{"inverted","反相"},{"enabled","启用蒙版"},{"brushEnabled","启用画笔"},{"fallback","识别失败时使用固定参考"}}.asKeyValueRange()){
            bool checked=mask.value(k,k=="enabled"||k=="brushEnabled").toBool();
            auto* a=m.addAction(label,this,[=]()mutable{change(k,!checked);});a->setCheckable(true);a->setChecked(checked);
        }
        auto* space=m.addMenu("坐标");for(auto [k,label]:QMap<QString,QString>{{"disk","跟随盘面"},{"layer","跟随图层"},{"canvas","固定画布"}}.asKeyValueRange())
            space->addAction(label,this,[=]()mutable{change("space",k);});
        auto* numeric=m.addMenu("参数");
        for(auto [k,label]:QMap<QString,QString>{{"low","亮度下限"},{"high","亮度上限"},{"angle","旋转角度"},{"expand","扩张 / 收缩"},{"band","盘缘宽度"},{"feather","羽化宽度"},{"radius","笔刷大小"},{"hardness","硬度 (0–1)"},{"flow","流量 (0–1)"}}.asKeyValueRange())
            numeric->addAction(label,this,[=,this]()mutable{
                bool ok;double v=QInputDialog::getDouble(this,label,label,mask.value(k,1).toDouble(),-10000,10000,3,&ok);
                if(ok)change(k,v);
            });
        for(auto [k,label]:QMap<QString,QString>{{"add","画笔增加"},{"subtract","画笔减去"},{"erase","擦除笔画"}}.asKeyValueRange())
            m.addAction(label,this,[=,this]()mutable{change("brush",k);drawMask();});
        m.addAction("设为盘面关键帧…",this,[=,this]()mutable{
            bool ok;int frame=QInputDialog::getInt(this,"关键帧","序列帧号",1,1,999999,1,&ok);if(!ok)return;
            auto c=mask["center"].toList();auto keys=mask["keyframes"].toList();
            keys<<Map{{"frame",frame-1},{"x",c.value(0)},{"y",c.value(1)},{"r",mask["radii"].toList().value(0)}};
            mask["space"]="disk";mask["keyframes"]=keys;update("mask",mask);
        });
        m.addAction("移除蒙版",this,[this]{view->setCurrentIndex(0);if(overlay)overlay->deleteLater();update("mask",{});});
    }
    m.exec(QCursor::pos());
}