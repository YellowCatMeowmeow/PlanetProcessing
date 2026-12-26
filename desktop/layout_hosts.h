#pragma once
#include <QtWidgets>

class SplitDockWorkspace final : public QWidget {
public:
    explicit SplitDockWorkspace(QWidget* parent):QWidget(parent){
        setObjectName("splitDockWorkspace");
        auto* box=new QVBoxLayout(this);box->setContentsMargins(0,0,0,0);box->setSpacing(0);
        setMinimumSize(180,100);
    }
    void clear(){
        if(auto* item=layout()->takeAt(0)){
            item->widget()->hide();item->widget()->deleteLater();delete item;
        }
    }
};
class FloatingDockFrame final : public QWidget {
public:
    std::function<void()> bringBack;
    explicit FloatingDockFrame(QWidget* parent):QWidget(parent,Qt::Window){
        setObjectName("floatingDockFrame");setWindowTitle("PlanetProcessing · 浮动工作台");
        auto* box=new QVBoxLayout(this);box->setContentsMargins(0,0,0,0);box->setSpacing(0);
    }
protected:
    void closeEvent(QCloseEvent* event) override{
        event->ignore();if(bringBack)bringBack();
    }
};
