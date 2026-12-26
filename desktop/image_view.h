#pragma once
#include <QImage>
#include <QRegion>
#include <QWidget>
#include <QVariantMap>
#include <functional>

class ImageView : public QWidget {
public:
    ImageView();
    void setFrame(QImage frame,QSize originalSize);
    void setComparison(QImage original,double fraction);
    void setInspectionRegion(QRect value);
    std::function<void(QRect)> regionSelected;
    void setLoupe(bool value){loupe=value;update();}
    std::function<void(QPoint,QPoint)> circleSelected;
    bool needsDetail() const;
    double zoom() const;
    QRectF imageRect() const;
    void zoomBy(double factor,QPointF anchor);
    void actualSize();
    void fit();
    QVariantMap viewState() const;
    void restoreView(const QVariantMap& state);
    void setUncoveredRegion(QRegion r){uncovered=std::move(r);update();}
    void setLandmarks(QVector<QRect> boxes,bool compact=false);
    void setLandmarkFocus(QRect box,bool prospective=false);
    void setOverlayHidden(bool hidden){overlayHidden=hidden;update();}
    void cancelPointerAction();
    std::function<bool(Qt::KeyboardModifiers)> startRegion;
    std::function<bool()> panOnly;
    std::function<void(QPoint,Qt::MouseButton)> pointPicked;
    std::function<bool(QPoint)> beginPointDrag;
    std::function<void(QPoint,bool)> movePointDrag;
    void clearPointInteraction();
    bool fitting() const {return fitToWindow;}
    const QImage& currentFrame() const {return image;}
    std::function<void()> viewChanged;
    std::function<void(double)> splitChanged;
    std::function<void(int)> stepFrame;
    std::function<void()> togglePlay;
    std::function<void(QPoint)> pointerMoved;
    std::function<void()> pointerLeft;
protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void keyReleaseEvent(QKeyEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
private:
    QImage image,comparison;
    double split=.5;
    bool holdOriginal=false;
    QSize sourceSize;
    bool fitToWindow=true;
    double manualZoom=1;
    QPointF pan,press;
    QRect region;
    bool loupe=false,drawingCircle=false;
    QPoint hoverPixel,circleStart,circleEnd;
    QPoint regionStart;
    bool selecting=false;
    QRegion uncovered;
    QVector<QRect> landmarks;
    bool compactLandmarks=false;
    QRect focusBox;
    bool prospectiveBox=false,overlayHidden=false,middlePan=false;
    QPointF pointOrigin;
    bool pointArmed=false;
    bool draggingPoint=false;
    bool draggingSplit=false;
    bool nearSplitDivider(QPointF position) const;
    QPoint sourcePixel(QPointF position) const;
    void setZoom(double value,QPointF anchor);
    void constrainPan();
    void refresh();
};
