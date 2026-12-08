#include "workspace_icons.h"

#include <QApplication>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>

namespace {
class SymbolEngine final : public QIconEngine {
public:
    SymbolEngine(WorkspaceIcon symbol, QPalette::ColorRole role) : symbol(symbol), role(role) {}

    QIconEngine* clone() const override { return new SymbolEngine(symbol, role); }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap pixels(size);
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        paint(&painter, pixels.rect(), mode, state);
        return pixels;
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override {
        const auto side = qMin(rect.width(), rect.height());
        const auto palette = QApplication::palette();
        const auto color = palette.color(mode == QIcon::Disabled ? QPalette::Disabled : QPalette::Active, role);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->translate(rect.x() + (rect.width()-side)/2., rect.y() + (rect.height()-side)/2.);
        painter->scale(side/20., side/20.);
        painter->setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);
        using I = WorkspaceIcon;
        switch (symbol) {
        case I::Open:
        case I::Folder:
            painter->drawPolyline(QPolygonF{{2.5,15.5},{2.5,4.5},{8,4.5},{10,7},{17.5,7},{17.5,9}});
            if (symbol == I::Open) {
                painter->drawPolyline(QPolygonF{{2.5,15.5},{5,9},{18,9},{16,15.5},{2.5,15.5}});
            } else {
                painter->drawPolyline(QPolygonF{{17.5,9},{17.5,15.5},{2.5,15.5}});
            }
            break;
        case I::Sequence:
            painter->drawRoundedRect(QRectF(5.5,5.5,12,12),2,2);
            painter->drawPolyline(QPolygonF{{2.5,13.5},{2.5,2.5},{13.5,2.5}});
            painter->drawLine(QPointF(9,11.5),QPointF(14,11.5));
            break;
        case I::Save:
            painter->drawPolyline(QPolygonF{{3,17},{3,3},{14.5,3},{17,5.5},{17,17},{3,17}});
            painter->drawPolyline(QPolygonF{{6.5,3},{6.5,8},{13,8},{13,3}});
            painter->drawPolyline(QPolygonF{{6,17},{6,11.5},{14,11.5},{14,17}});
            break;
        case I::Undo:
        case I::Redo: {
            if (symbol == I::Redo) { painter->translate(20,0); painter->scale(-1,1); }
            painter->drawPolyline(QPolygonF{{6.5,3.5},{2.8,7.4},{6.5,11}});
            QPainterPath curve(QPointF(3,7.4));
            curve.lineTo(11.5,7.4);
            curve.cubicTo(19,7.4,19,16,12.5,16);
            curve.lineTo(9.5,16);
            painter->drawPath(curve);
            break;
        }
        case I::Sidebar:
        case I::Tile:
            painter->drawRoundedRect(QRectF(2.5,3.5,15,13),2,2);
            painter->drawLine(QPointF(8,3.5),QPointF(8,16.5));
            if (symbol == I::Tile) painter->drawLine(QPointF(8,10),QPointF(17.5,10));
            break;
        case I::Sun:
            painter->drawEllipse(QPointF(10,10),3.1,3.1);
            for (int i=0;i<8;++i) {
                painter->drawLine(QPointF(10,3),QPointF(10,4.2));
                painter->translate(10,10);
                painter->rotate(45);
                painter->translate(-10,-10);
            }
            break;
        case I::Moon: {
            QPainterPath crescent(QPointF(12,2.9));
            crescent.cubicTo(5.8,1.6,2.3,6.5,3.6,11.7);
            crescent.cubicTo(4.7,16.9,11.7,19.2,16.6,13.4);
            crescent.cubicTo(10.2,14.3,7.6,7.1,12,2.9);
            painter->drawPath(crescent);
            break;
        }
        case I::Search:
            painter->drawEllipse(QPointF(8.6,8.6),4.6,4.6);
            painter->drawLine(QPointF(12,12),QPointF(16.2,16.2));
            break;
        case I::Image:
            painter->drawRoundedRect(QRectF(2.7,3.5,14.6,13),2,2);
            painter->drawEllipse(QPointF(7,7.7),1,1);
            painter->drawPolyline(QPolygonF{{4,15.5},{9,10.7},{11.4,13.2},{13.7,10.9},{17,14.2}});
            break;
        case I::Tool:
            painter->drawLine(QPointF(3,5),QPointF(17,5));
            painter->drawLine(QPointF(3,10),QPointF(17,10));
            painter->drawLine(QPointF(3,15),QPointF(17,15));
            painter->drawLine(QPointF(7,3),QPointF(7,7));
            painter->drawLine(QPointF(13,8),QPointF(13,12));
            painter->drawLine(QPointF(8.5,13),QPointF(8.5,17));
            break;
        case I::Close:
            painter->drawLine(QPointF(5,5),QPointF(15,15));
            painter->drawLine(QPointF(15,5),QPointF(5,15));
            break;
        case I::Maximize:
            painter->drawRoundedRect(QRectF(4,4,12,12),1.5,1.5);
            break;
        case I::Restore:
            painter->drawPolyline(QPolygonF{{7,3.5},{16.5,3.5},{16.5,13}});
            painter->drawRoundedRect(QRectF(3.5,7,9.5,9.5),1.5,1.5);
            break;
        case I::Shade:
        case I::Unshade:
            if (symbol == I::Unshade) { painter->translate(0,20); painter->scale(1,-1); }
            painter->drawPolyline(QPolygonF{{5,12},{10,7.5},{15,12}});
            break;
        }
        painter->restore();
    }

private:
    WorkspaceIcon symbol;
    QPalette::ColorRole role;
};
}

QIcon workspaceSymbol(WorkspaceIcon symbol, QPalette::ColorRole role) {
    return QIcon(new SymbolEngine(symbol, role));
}
