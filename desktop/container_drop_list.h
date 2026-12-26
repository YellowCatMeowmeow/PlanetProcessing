#pragma once
#include "asset_input.h"
#include <QListWidget>
#include <QDragEnterEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QMimeData>
#include <algorithm>
#include <functional>

// Keep Qt's private item data for internal reordering. Processing windows and
// other containers use the local URLs, in visible order even for Ctrl+click.
class ContainerMediaList : public QListWidget {
public:
    QByteArray dragId="1";
protected:
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override{
        auto* data=QListWidget::mimeData(items);
        if(!data)return nullptr;
        auto ordered=items;
        std::sort(ordered.begin(),ordered.end(),[this](auto* a,auto* b){return row(a)<row(b);});
        QList<QUrl> urls;
        for(auto* item:ordered){
            auto path=item->data(Qt::UserRole).toString();if(!path.isEmpty())urls<<QUrl::fromLocalFile(path);
        }
        if(!urls.isEmpty()){data->setUrls(urls);data->setData(assetDragMime,dragId);}
        return data;
    }
};

class DropList final : public ContainerMediaList {
    bool dropReady=false;
    void receiveExternal(QDropEvent* event,bool submit){
        // The source list may support MoveAction for its own sorting only.
        const bool accepted=event->possibleActions().testFlag(Qt::CopyAction)&&externalDrop&&externalDrop(event->mimeData(),submit);
        dropReady=accepted&&!submit;viewport()->update();
        if(accepted){event->setDropAction(Qt::CopyAction);event->accept();}else event->ignore();
    }
public:
    std::function<bool(const QMimeData*,bool)> externalDrop;
    bool checkboxPress=false;
    DropList(){
        setObjectName("containerList");setAcceptDrops(true);setAlternatingRowColors(true);
    }
protected:
    void mousePressEvent(QMouseEvent* event) override {
        checkboxPress=false;
        const auto index=indexAt(event->pos());
        const auto checked=index.data(Qt::CheckStateRole);
        if(checked.isValid()){
            QStyleOptionViewItem option;
            initViewItemOption(&option);
            option.rect=visualRect(index);
            option.features|=QStyleOptionViewItem::HasCheckIndicator;
            option.checkState=static_cast<Qt::CheckState>(checked.toInt());
            checkboxPress=style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,&option,this).contains(event->pos());
        }
        QListWidget::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        QListWidget::mouseReleaseEvent(event);
        checkboxPress=false;
    }
    void dragEnterEvent(QDragEnterEvent* e) override {
        if(e->source()==this){QListWidget::dragEnterEvent(e);return;}
        receiveExternal(e,false);
    }
    void dragMoveEvent(QDragMoveEvent* e) override {
        if(e->source()==this){QListWidget::dragMoveEvent(e);return;}
        receiveExternal(e,false);
    }
    void dropEvent(QDropEvent* e) override {
        if(e->source()==this){QListWidget::dropEvent(e);return;}
        receiveExternal(e,true);
    }
    void dragLeaveEvent(QDragLeaveEvent* e) override {dropReady=false;viewport()->update();QListWidget::dragLeaveEvent(e);}
    void paintEvent(QPaintEvent* e) override {
        QListWidget::paintEvent(e);
        if(dropReady){QPainter p(viewport());p.setPen(QPen(QColor("#267cb4"),3));p.drawRect(viewport()->rect().adjusted(1,1,-2,-2));}
    }
};
