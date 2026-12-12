#pragma once
#include <QVariantMap>
#include <QWidget>
#include <memory>

class QLabel;
class QTableView;

class SolarFrameList final : public QWidget {
    Q_OBJECT
public:
    explicit SolarFrameList(QWidget* parent=nullptr);
    ~SolarFrameList() override;
    void setSource(const QString& path);
    void setManual(bool enabled);
    void followTimeline(int row);
    void undoReview(bool redo){undoSelection(redo);}
    void applyReview(const QBitArray&);
    void setSelection(const QVariantMap&);
    QVariantMap selection() const {return saved;}
signals:
    void selectionChanged();
    void cursorMoved(int row);
    void referenceRequested(int frame);
protected:
    void showEvent(QShowEvent*) override;
    bool eventFilter(QObject*,QEvent*) override;
private:
    void load();
    void restoreSelection();
    void publishSelection();
    void goToFrame(int row);
    void markSelection(bool excluded,bool advance=false);
    void seekExcluded(int direction);
    void setReference();
    void undoSelection(bool redo);
    void updateThumbnail();
    void resetThumbnails();
    class Frames;
    struct Thumbnails;
    Frames* frames;
    QTableView* table;
    QLabel* status;
    std::unique_ptr<Thumbnails> thumbs;
    QString source;
    QVariantMap saved;
    struct SelectionEdit {QVariantMap selection;int row;};
    QList<SelectionEdit> undo,redo;
    int revision=0;
    bool manual=false;
};
