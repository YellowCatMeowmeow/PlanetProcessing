#include "workspace.h"
#include "asset_input.h"
#include "preview_window.h"
#include "parameter_control.h"
#include <QtWidgets>
#include <cmath>
#include <numbers>

namespace {
QRect boxAt(QPoint center,int size){return {center-QPoint(size/2,size/2),QSize(size,size)};}
QPoint centerOf(QRect r){return r.topLeft()+QPoint(r.width()/2,r.height()/2);}
bool fitsBox(QSize image,QPoint p,int size){
    const int half=size/2;
    return size>=8&&size<=1024&&p.x()>=half&&p.y()>=half&&p.x()+half<image.width()&&p.y()+half<image.height();
}
QString writePointList(const QDir& folder,const QVector<QRect>& boxes,QString& error){
    if(!folder.mkpath(".")){error="无法创建取样文件目录";return {};}
    const auto path=folder.filePath(QUuid::createUuid().toString(QUuid::Id128)+".csv");
    QByteArray contents="# x,y,size (zero-based source pixels)\n";
    for(auto box:boxes){
        const auto p=centerOf(box);
        contents+=QByteArray::number(p.x())+','+QByteArray::number(p.y())+','+QByteArray::number(box.width())+'\n';
    }
    QSaveFile file(path);
    if(!file.open(QIODevice::WriteOnly)||file.write(contents)!=contents.size()||!file.commit()){
        error=file.errorString();return {};
    }
    return path;
}
class SampleEditor final : public QWidget {
public:
    std::function<void(const QString&,int)> showImage;
    QPointer<PreviewWindow> preview;
    QString source,reference;
    int frame=0;
    QVector<QRect> boxes;
    SampleEditor(const QString& outputRoot,FileParameter* destination,int initial,bool background,ParameterControl* edgePoints)
        :root(outputRoot),destination(destination),background(background),edgePoints(edgePoints){
        auto* layout=new QVBoxLayout(this);
        auto* instructions=new QLabel(background?"在不同方向的空白天空左击取样，至少选三个不共线的方框。避开星体、光晕和叠加黑边。右击框内可删除。":"在预览中左击添加对齐点，右击框内删除。拖动画面可平移，滚轮可放大。");
        if (edgePoints) instructions->setText(instructions->text() + " 启用「边缘对齐点」时，跨边方框只使用画面内的像素。");
        instructions->setWordWrap(true);layout->addWidget(instructions);
        auto* form=new QFormLayout;layout->addLayout(form);size=new ParameterControl({"point-size","方框尺寸（px）",48.,8,1024},initial,this);
        form->addRow("新取样框尺寸（px）",size);
        auto* row=new QHBoxLayout;layout->addLayout(row);
        auto* current=new QPushButton("显示录像帧");row->addWidget(current);
        auto* use=new QPushButton("选择分析参考图…");row->addWidget(use);
        if(background){current->hide();use->hide();}
        auto* show=new QPushButton("继续选点");show->setObjectName("resumePoints");row->addWidget(show);
        connect(show,&QPushButton::clicked,this,[this]{showCurrent();});
        connect(current,&QPushButton::clicked,this,[this]{reference.clear();showCurrent();});
        connect(use,&QPushButton::clicked,this,[this]{
            const auto f=QFileDialog::getOpenFileName(this,"选择质量分析生成的参考图",reference,"图像 (*.tif *.tiff *.fit *.fits *.fts *.png *.bmp *.jpg *.jpeg)");
            if(!f.isEmpty()){reference=f;showCurrent();}
        });
        list=new QListWidget;list->setObjectName("alignmentList");layout->addWidget(list,1);
        state=new QLabel;state->setWordWrap(true);state->setTextFormat(Qt::PlainText);layout->addWidget(state);
        row=new QHBoxLayout;layout->addLayout(row);auto* remove=new QPushButton("删除所选点");row->addWidget(remove);row->addStretch();
        auto* apply=new QPushButton(background?"应用到背景校正":"应用到叠加参数");apply->setObjectName("applyPoints");row->addWidget(apply);
        connect(remove,&QPushButton::clicked,this,[this]{const int i=list->currentRow();if(i>=0){boxes.removeAt(i);refresh();}});
        connect(apply,&QPushButton::clicked,this,[this]{save();});
        if(!destination->path().isEmpty())load(destination->path());
        refresh();
    }
    void showCurrent(){
        showImage(reference.isEmpty()?source:reference,reference.isEmpty()?frame:-1);updateOverlay();
    }
private:
    QString root;QPointer<FileParameter> destination;bool background;
    QPointer<ParameterControl> edgePoints;
    ParameterControl* size;QListWidget* list;QLabel* state;QSize lastSize;
    bool allowsBox(QPoint center,int side) const {
        if (edgePoints && edgePoints->value() == "启用") {
            return side >= 8 && side <= 1024 && QRect(QPoint(),lastSize).contains(center);
        }
        return fitsBox(lastSize,center,side);
    }
    void load(const QString& file){
        QFile input(file);if(!input.open(QIODevice::ReadOnly)){state->setText(input.errorString());return;}
        QVector<QRect> parsed;
        while(!input.atEnd()){
            const auto line=input.readLine().trimmed();if(line.isEmpty()||line.startsWith('#'))continue;
            const auto values=line.split(',');bool vx=false,vy=false,vs=false;
            const int x=values.value(0).toInt(&vx),y=values.value(1).toInt(&vy),s=values.value(2).toInt(&vs);
            if(values.size()!=3||!vx||!vy||!vs||x<0||y<0||s<8||s>1024){state->setText("取样 CSV 中含无效坐标或尺寸");return;}
            parsed<<boxAt({x,y},s);
        }
        boxes=std::move(parsed);
    }
    void updateOverlay(){
        if(!preview||!preview->follows(this))return;
        preview->editPoints(this,boxes,[this](QPoint p,Qt::MouseButton button){
            lastSize=preview->imageSize();
            if(button==Qt::RightButton){
                int closest=-1;double distance=std::numeric_limits<double>::infinity();
                for(int i=0;i<boxes.size();++i)if(boxes[i].contains(p)){
                    const auto d=QLineF(p,centerOf(boxes[i])).length();if(d<distance){closest=i;distance=d;}
                }
                if(closest>=0)boxes.removeAt(closest);
            }else{
                const int side=size->value().toInt();
                if(!allowsBox(p,side)){state->setText(edgePoints?"方框超过画面边缘，请启用「边缘对齐点」或移动中心":"方框超过画面边缘，请缩小尺寸或移动中心");return;}
                if(std::any_of(boxes.begin(),boxes.end(),[p](QRect b){return centerOf(b)==p;}))return;
                boxes<<boxAt(p,side);
            }
            state->clear();refresh();
        });
    }
    void refresh(){
        int selected=list->currentRow();list->clear();
        for(auto box:boxes){const auto p=centerOf(box);list->addItem(QString("中心 (%1, %2)     尺寸 %3 px").arg(p.x()).arg(p.y()).arg(box.width()));}
        list->setCurrentRow(std::min(selected,int(boxes.size())-1));updateOverlay();
    }
    void save(){
        if(!destination)return;
        if(background&&boxes.size()<3){state->setText("请至少选择三个背景取样框");return;}
        if(boxes.isEmpty()){destination->setPath({});state->setText("已切换为自动布点");return;}
        if(preview&&preview->follows(this))lastSize=preview->imageSize();
        if(!lastSize.isValid()){state->setText("请先显示参考图，等待图像读取完成");return;}
        for(auto box:boxes)if(!allowsBox(centerOf(box),box.width())){state->setText("列表中有超出有效范围的方框");return;}
        QString error;
        const auto path=writePointList(QDir(QDir(root).filePath(background?"background-samples":"alignment-points")),boxes,error);
        if(path.isEmpty()){state->setText(error);return;}
        destination->setPath(path);state->setText(QString(background?"已应用 %1 个背景取样框":"已将 %1 个对齐点应用到叠加参数").arg(boxes.size()));
    }
};
}

QString Workspace::storeAlignmentPoints(FileParameter* destination,const QVector<QRect>* boxes){
    // Each edit already has a unique CSV. Reuse those files for undo, including
    // the empty path that denotes automatic placement, across both editors.
    struct Change final : QUndoCommand {
        FileParameter* field;
        QUndoStack* history;
        QString before,after;
        Change(FileParameter* f,QUndoStack* h,const QString& next):field(f),history(h),before(f->path()),after(next){}
        void apply(const QString& path){
            history->setProperty("applyingEdit",true);
            field->setPath(path);
            history->setProperty("applyingEdit",false);
        }
        void undo() override {apply(before);}
        void redo() override {apply(after);}
    };
    QString error,path;
    if(boxes){
        path=writePointList(QDir(QDir(resultsDir).filePath("alignment-points")),*boxes,error);
        if(path.isEmpty())return error;
    }
    if(auto* history=destination->findChild<QUndoStack*>("alignmentHistory"))
        history->push(new Change(destination,history,path));
    else destination->setPath(path);
    return {};
}

void Workspace::editSamplePoints(const QString& source,int size,FileParameter* destination,bool background,ParameterControl* edgePoints){
    auto* editor=new SampleEditor(resultsDir,destination,size,background,edgePoints);editor->source=source;editor->setObjectName(background?"backgroundSampleEditor":"pointEditor");
    editor->frame=frameForPreview(source);
    auto* w=addWorkspaceWindow(editor);w->setAttribute(Qt::WA_DeleteOnClose);w->setWindowTitle(background?"背景取样":"手工对齐点");w->resize(420,345);w->show();
    connect(destination,&QObject::destroyed,w,&QWidget::close);
    editor->showImage=[this,editor](const QString& p,int frame){showPreview(p,nullptr,{},editor,false,frame);editor->preview=preview;};
    editor->showCurrent();
}

void Workspace::measureDisk(QWidget* pane,AssetInput* input,QLabel* state,const QString& prefix){
    const auto selected=[pane,input,prefix]{return prefix=="d2-"?pane->findChild<FileParameter*>("file_second")->path():input->path();};
    const auto path=selected();
    const bool sequence=accepts(*findTool("extract-frame"),path);
    if(!sequence&&!isImage(path)){state->setText("请先选择行星图像或录像");return;}
    int frame=0;if(auto* doc=assetWindow(path))frame=doc->findChild<QSpinBox*>("frameNumber")->value()-1;
    showPreview(path,nullptr,{},pane,false,sequence?frame:-1);
    state->setText("请在预览中点击赤道两端，然后点击可见椭圆的北极端点。右击可撤回上一个点。");
    auto points=std::make_shared<QVector<QPoint>>();
    // The preview owns this handler until another tool or image takes over.
    auto click=[this,pane,selected,prefix,path,state,points](QPoint p,Qt::MouseButton button){
        if(selected()!=path){state->setText("输入已改变，请重新开始三点测量");return;}
        if(button==Qt::RightButton){if(!points->isEmpty())points->removeLast();}
        else{if(points->size()==3)points->clear();points->push_back(p);}
        QVector<QRect> marks;for(auto pt:*points)marks<<QRect(pt,QSize(1,1));
        preview->setPointMarkers(pane,marks);
        if(points->size()<3){
            const QStringList prompts{"点击赤道的第一端","点击赤道的另一端","点击可见椭圆的北极端点"};
            state->setText(prompts[points->size()]);return;
        }
        const QPointF a=points->at(0),b=points->at(1),north=points->at(2),center=(a+b)/2.;
        const auto equator=b-a;const double diameter=std::hypot(equator.x(),equator.y()),radius=diameter/2.;
        if(radius<1.){points->removeLast();points->removeLast();preview->setPointMarkers(pane,{QRect(points->first(),QSize(1,1))});state->setText("赤道半径太小，请重新选择第二端");return;}
        QPointF axis(equator.y()/diameter,-equator.x()/diameter);
        double polar=QPointF::dotProduct(north-center,axis);if(polar<0){polar=-polar;axis=-axis;}
        const double ratio=polar/radius;
        if(ratio<.5||ratio>1.005){points->removeLast();marks.removeLast();preview->setPointMarkers(pane,marks);state->setText("极径与赤道径比超出 0.5–1，请重选北极端点");return;}
        auto set=[pane,prefix](QString name,double v){pane->findChild<QDoubleSpinBox*>("value_"+prefix+name)->setValue(v);};
        pane->setProperty("measuringGeometry",true);
          if(auto* mode=pane->findChild<QButtonGroup*>("value_geometry-mode"))
              if(auto* control=dynamic_cast<ParameterControl*>(mode->parent()))control->setValue("manual");
        set("cx",center.x());set("cy",center.y());set("radius",radius);set("ratio",std::min(1.,ratio));
        set("pa",std::atan2(axis.x(),-axis.y())*180./std::numbers::pi);
        pane->setProperty("measuringGeometry",false);
        state->setText(QString("已更新圆心 (%1, %2)、赤道半径 %3 px、极径比和北向角。").arg(center.x(),0,'f',1).arg(center.y(),0,'f',1).arg(radius,0,'f',1));
    };
    preview->editPoints(pane,{},click);
}
