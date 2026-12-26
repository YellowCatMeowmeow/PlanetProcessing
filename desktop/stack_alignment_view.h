#pragma once
#include "catalog.h"
#include <QFutureWatcher>
#include <QImage>
#include <QPointer>
#include <QRegion>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <memory>

class ImageView;
class QLabel;
class QPushButton;
class QCheckBox;
class QComboBox;
class QToolButton;
class QUndoStack;
class QStackedWidget;
class ProgressPanel;
class StackReferenceJob;
namespace sms { struct Image; }

// One editor is embedded in the process panel. The optional detached preview
// uses the same editor and shares its running reference job and pixels.
class StackAlignmentView final : public QWidget {
public:
    explicit StackAlignmentView(QWidget* parent,QWidget* previewHost=nullptr);
    ~StackAlignmentView() override;
    void setRequest(const QString& source,ProcessStep step,bool available=true);
    void setHistory(QUndoStack* history);
    std::function<QString(const QVector<QRect>*)> saveAlignment;
    std::function<void(double)> setCenterThreshold;
    void clear();
protected:
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    bool eventFilter(QObject*,QEvent*) override;
private:
    struct Scan {
        std::shared_ptr<const sms::Image> reference;
        QVariantMap parameters;
        QVector<QRect> boxes;
        QRegion uncovered;
        double coverage=0;
        double suggestedThreshold=0;
        int suggestedCount=0;
        QString error;
    };
    void prepareReference();
    void presentReference();
    void scheduleScan();
    void scanPoints();
    void showMarkers(bool dragging=false);
    void setMetric(const char* key,const QVariant& value);
    void showMessage(const QString& text);
    void bindEditing();
    void densify(QRect area);
    void updatePointer(QPoint position);
    void clearPointer();
    void cancelEdit();
    void refreshHint();
    int pointAt(QPoint position) const;
    void saveEdit(const QVector<QRect>& before);
    void releaseReference();

    QWidget* host;
    QStackedWidget* pages;
    ImageView* view;
    QLabel *message,*count,*hint,*sampling;
    QPushButton *reset,*retry,*background;
    QCheckBox *outlines,*gaps;
    QComboBox* mode;
    QToolButton *undo,*redo,*original;
    QLabel* zoomLabel;
    QPointer<QUndoStack> history;
    bool deleteArea=false,selectingArea=false,saving=false;
    ProgressPanel* progress;
    QTimer debounce,refresh;
    QFutureWatcher<Scan> scanner;
    std::shared_ptr<StackReferenceJob> job;
    std::shared_ptr<const sms::Image> reference;
    QString path;
    ProcessStep recipe{};
    QVariantMap settings,parameters;
    bool pending=false,busy=false;
    QVector<QRect> boxes,beforeDrag;
    QVector<int> dragged;
    QPoint dragStart;
    QRegion uncovered;
};
