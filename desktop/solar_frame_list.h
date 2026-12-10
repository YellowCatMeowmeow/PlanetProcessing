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
    void setSelection(const QVariantMap&);
    QVariantMap selection() const {return saved;}
signals:
    void selectionChanged();
protected:
    void showEvent(QShowEvent*) override;
private:
    void load();
    void restoreSelection();
    void publishSelection();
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
    int revision=0;
    bool manual=false;
};
