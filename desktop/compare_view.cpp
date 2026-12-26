
#include "compare_view.h"
#include "image_view.h"
#include "preview_client.h"
#include <QtWidgets>
CompareView::CompareView(QVariantList rows,bool variants){
    setObjectName("compareView");
    auto* box=new QVBoxLayout(this);auto* tools=new QHBoxLayout;box->addLayout(tools);
    auto* mode=new QComboBox;mode->setObjectName("compareMode");mode->addItems({"并排联动","分割线","Blink 闪烁"});tools->addWidget(mode);
    auto* stf=new QComboBox;stf->addItems({"统一线性","统一自动 STF","各自自动 STF"});tools->addWidget(stf);
    stf->setObjectName("compareStf");
    if(variants){mode->setCurrentIndex(1);stf->removeItem(2);}
    auto* speed=new QSpinBox;speed->setRange(1,20);speed->setValue(3);speed->setSuffix(" Hz");tools->addWidget(speed);
    auto* play=new QPushButton("暂停");play->setObjectName("blinkPause");tools->addWidget(play);
    auto* native=new QCheckBox("原生 1:1");tools->addWidget(native);native->setChecked(variants);
    if(variants){native->setText("原生分辨率");native->setToolTip("使用原始分辨率渲染，滚轮调整显示比例");}
    auto* identity=new QCheckBox("标注 A/B");identity->setChecked(true);tools->addWidget(identity);
    auto* label=new QLabel;tools->addWidget(label,1);
    auto* grid=new QGridLayout;box->addLayout(grid,1);
    auto* client=new PreviewClient(this);auto* timer=new QTimer(this);timer->setInterval(333);
    struct State{QList<ImageView*> views;QList<QImage> frames;QList<QSize> sizes;QStringList pending;int current=0;bool sync=false;double fraction=.5;QRect roi;};
    auto state=std::make_shared<State>();
    for(int i=0;i<rows.size();++i){
        auto* v=new ImageView;v->setObjectName("comparison"+QString::number(i));grid->addWidget(v,i/2,i%2);
        state->views<<v;state->frames<<QImage();state->sizes<<QSize();
        if(variants){
            v->splitChanged=[state](double f){state->fraction=f;};
            v->regionSelected=[state,v](QRect roi){
                if(roi.width()<2||roi.height()<2)return;
                state->roi=roi;
                const auto size=state->sizes[0];
                QVariantMap view{{"fit",false},{"zoom",std::min(double(v->width())/roi.width(),double(v->height())/roi.height())},
                                 {"centerX",roi.toRectF().center().x()/size.width()},{"centerY",roi.toRectF().center().y()/size.height()}};
                state->sync=true;
                for(auto* other:state->views){other->setInspectionRegion(roi);other->restoreView(view);}
                state->sync=false;
            };
        }
        v->viewChanged=[=]{
            if(state->sync||mode->currentIndex()!=0)return;
            state->sync=true;auto source=v->viewState();
            for(auto* target:state->views)if(target!=v){
                auto s=source;
                if(!native->isChecked()&&s.contains("zoom")){
                    double ratio=double(state->sizes[state->views.indexOf(v)].width())/qMax(1,state->sizes[state->views.indexOf(target)].width());
                    s["zoom"]=s["zoom"].toDouble()*ratio;
                }
                target->restoreView(s);
            }
            state->sync=false;
        };
    }
    if(variants){
        auto* reset=new QPushButton("全图");tools->insertWidget(4,reset);
        connect(reset,&QPushButton::clicked,this,[state]{
            state->roi={};for(auto* view:state->views){view->setInspectionRegion({});view->fit();}
        });
    }
    auto display=[=,this]{
        for(const auto& image:state->frames)if(image.isNull())return;
        if(variants&&state->sizes[0]!=state->sizes[1]){
            label->setText("请将两套参数的输出尺寸设为一致");return;
        }
        const int index=mode->currentIndex()==2?state->current:0;
        state->sync=true;
        for(int i=0;i<rows.size();++i){
            auto* v=state->views[i];v->setVisible(!i||!mode->currentIndex());auto j=i?i:index;
            auto before=(variants?state->views[0]:v)->viewState();v->setFrame(state->frames[j],state->sizes[j]);v->restoreView(before);
            v->setComparison({},.5);
            if(variants)v->setInspectionRegion(state->roi);
        }
        if(mode->currentIndex()==1&&variants){
            auto* v=state->views[0];auto before=v->viewState();
            v->setFrame(state->frames[1],state->sizes[1]);v->restoreView(before);
            v->setInspectionRegion(state->roi);v->setComparison(state->frames[0],state->fraction);
        }else if(mode->currentIndex()==1){
            auto size=state->frames[0].size();QImage other(size,QImage::Format_RGB32);other.fill(Qt::black);
            QPainter p(&other);auto b=state->frames[1].scaled(size,Qt::KeepAspectRatio,Qt::SmoothTransformation);
            p.drawImage((other.rect().center()-b.rect().center()),b);p.end();state->views.first()->setComparison(other,.5);
        }
        label->setText(identity->isChecked()?QString(QChar('A'+index))+" · "+rows[index].toMap()["alias"].toString():QString());
        if(variants&&mode->currentIndex()!=2&&identity->isChecked())label->setText("左 A  ·  右 B");
        state->sync=false;setProperty("ready",true);
        if(readyChanged)readyChanged(true);
    };
    auto flip=[=]{state->current=(state->current+1)%2;display();};
    auto toggle=[=]{if(timer->isActive())timer->stop();else if(mode->currentIndex()==2)timer->start();play->setText(timer->isActive()?"暂停":"播放");};
    connect(play,&QPushButton::clicked,this,toggle);connect(timer,&QTimer::timeout,this,flip);
    connect(speed,&QSpinBox::valueChanged,this,[timer](int hz){timer->setInterval(1000/hz);});
    connect(identity,&QCheckBox::toggled,this,display);
    state->views.first()->togglePlay=toggle;
    state->views.first()->stepFrame=[=](int){if(mode->currentIndex()==2){timer->stop();play->setText("播放");flip();}};
    auto* esc=new QShortcut(QKeySequence(Qt::Key_Escape),this);esc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(esc,&QShortcut::activated,this,[this,variants]{if(variants){if(auto* d=qobject_cast<QDialog*>(window()))d->reject();return;}for(auto* p=parentWidget();p;p=p->parentWidget())if(auto* w=qobject_cast<QMdiSubWindow*>(p)){w->close();break;}});
    auto update=[=,this]{
        timer->stop();state->current=0;display();play->setEnabled(mode->currentIndex()==2);
        if(mode->currentIndex()==2&&property("ready").toBool())toggle();
        state->views.first()->setFocus();
    };
    connect(mode,&QComboBox::currentIndexChanged,this,update);
    auto load=[=,this]{
        setProperty("ready",false);if(readyChanged)readyChanged(false);timer->stop();label->setText("准备图像…");
        for(auto id:state->pending)client->cancel(id);state->pending.clear();
        state->frames.fill(QImage());
        auto request=[=](int i){
            auto r=rows[i].toMap();
            QJsonObject job{{"op","preview"},{"path",r["path"].toString()},{"frame",qMax(0,r["representativeFrame"].toInt()-1)},{"native",native->isChecked()}};
            if(!r["manifest"].toMap().isEmpty()){job["op"]="compose_layers";job["manifest"]=QJsonObject::fromVariantMap(r["manifest"].toMap());}
            if(variants){
                job["op"]="preview";job["steps"]=QJsonArray::fromVariantList(r["steps"].toList());
                job["solar_sequence"]=r["solar"].toBool();
            }
            return job;
        };
        auto show=[=,this](int i,const QJsonObject& reply){
            state->frames[i]=PreviewClient::decodeImage(reply);state->sizes[i]={reply["width"].toInt(),reply["height"].toInt()};
            if(state->frames[i].isNull()){label->setText(variants?QString("请检查 %1 的参数和输入").arg(i?"B":"A"):"无法读取第 "+QString::number(i+1)+" 项");return;}
            for(auto& f:state->frames)if(f.isNull())return;
            if(variants)setProperty("different",state->frames[0]!=state->frames[1]);
            update();if(native->isChecked()&&!variants)state->views[0]->actualSize();
        };
        auto first=request(0);first["stf_auto"]=stf->currentIndex()>0;
        state->pending<<client->send(first,[=](QJsonObject result){
            show(0,result);
            for(int i=1;i<rows.size();++i){
                auto next=request(i);
                if(stf->currentIndex()==2)next["stf_auto"]=true;
                if(stf->currentIndex()==1)for(auto key:{"stf_shadows","stf_midtones","stf_highlights"})next[key]=result[key];
                state->pending<<client->send(next,[=](QJsonObject reply){show(i,reply);});
            }
        });
    };
    connect(stf,&QComboBox::currentIndexChanged,this,load);connect(native,&QCheckBox::toggled,this,load);load();
}