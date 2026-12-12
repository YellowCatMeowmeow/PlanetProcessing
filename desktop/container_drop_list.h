#pragma once
#include <QListWidget>
#include <QDragEnterEvent>
#include <QPainter>
#include <QMimeData>
#include <functional>

class DropList final : public QListWidget {
    bool dropReady=false;
public:
    std::function<bool(const QMimeData*,bool)> externalDrop;
    bool checkboxPress=false;
    DropList(){
        setObjectName("containerList");setAcceptDrops(true);setAlternatingRowColors(true);
    }
protected:
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override{
        auto* data=QListWidget::mimeData(items);QList<QUrl> urls;
        for(auto* item:items){
            auto path=item->data(Qt::UserRole).toString();if(!path.isEmpty())urls<<QUrl::fromLocalFile(path);
        }
        if(!urls.isEmpty()){data->setUrls(urls);data->setData("application/x-planetprocessing-asset","1");}
        return data;
    }
    void mousePressEvent(QMouseEvent* event) override {
        checkboxPress=event->pos().x()<=26;
        QListWidget::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        QListWidget::mouseReleaseEvent(event);
        checkboxPress=false;
    }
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
