#pragma once
#include <QWidget>
#include <QImage>
#include <QPointer>
#include <QTimer>
#include <QJsonArray>
#include <array>
class PreviewClient;
class ScriptImageView;

// A read-only view of one source frame. No processing file is run while browsing.
class ScriptPicture final : public QWidget {
    QPointer<PreviewClient> client;
    ScriptImageView* view;
    QImage picture;
    QTimer delay;
    QString pending,path,message,caption;
    int frame=0;
    bool frameQueued=false,readingFrame=false;
    quint64 ticket=0;
    bool histogram;
    std::array<int,128> bins{};
    void render();
    void viewChanged();
    void renderDetail();
    QRect imageArea() const;
public:
    ScriptPicture(PreviewClient*,bool showHistogram,QWidget* parent=nullptr);
    ~ScriptPicture() override;
    void setFrame(const QString&,int zeroBased=0,bool force=false);
protected:
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent*) override;
    void resizeEvent(QResizeEvent*) override;
};
