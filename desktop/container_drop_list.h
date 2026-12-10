#pragma once
#include <QListWidget>
#include <QDragEnterEvent>
#include <QPainter>
#include <functional>

class DropList final : public QListWidget {
    bool dropReady=false;
public:
    std::function<bool(const QMimeData*,bool)> externalDrop;
    DropList(){
        setObjectName("containerList");setAcceptDrops(true);setAlternatingRowColors(true);
    }
protected:
    void dragEnterEvent(QDragEnterEvent* e) override {
        if(e->source()==this){QListWidget::dragEnterEvent(e);return;}
        dropReady=externalDrop(e->mimeData(),false);viewport()->update();
        if(dropReady){e->setDropAction(Qt::CopyAction);e->accept();}else e->ignore();
    }
    void dragMoveEvent(QDragMoveEvent* e) override {
        if(e->source()==this){QListWidget::dragMoveEvent(e);return;}
        dropReady=externalDrop(e->mimeData(),false);viewport()->update();
        if(dropReady){e->setDropAction(Qt::CopyAction);e->accept();}else e->ignore();
    }
    void dropEvent(QDropEvent* e) override {
        dropReady=false;viewport()->update();
        if(e->source()==this){QListWidget::dropEvent(e);return;}
        if(externalDrop(e->mimeData(),true)){e->setDropAction(Qt::CopyAction);e->accept();}else e->ignore();
    }
    void dragLeaveEvent(QDragLeaveEvent* e) override {dropReady=false;viewport()->update();QListWidget::dragLeaveEvent(e);}
    void paintEvent(QPaintEvent* e) override {
        QListWidget::paintEvent(e);
        if(dropReady){QPainter p(viewport());p.setPen(QPen(QColor("#267cb4"),3));p.drawRect(viewport()->rect().adjusted(1,1,-2,-2));}
    }
};
