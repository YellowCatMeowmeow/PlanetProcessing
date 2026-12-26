#pragma once
#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QThread>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QTemporaryDir;
class QWidget;

class PreviewPlayback final : public QObject {
public:
    explicit PreviewPlayback(QWidget* parent);
    ~PreviewPlayback() override;
    QWidget* controls() const {return row;}
    void open(const QString& path,int initialFrame,std::shared_ptr<QTemporaryDir> lease={},double animationFps=0,bool exportedMovie=false,std::optional<int> previewColor={});
    bool matches(const QString& path) const;
    bool active() const {return bool(session);}
    void seek(int index);
    void togglePlay();
    void seek(int index,std::optional<int> previewColor);
    void configure(bool inspect,QRect region,bool native);
    void close();
    std::function<void(QImage,QSize,int,const QJsonObject&)> frameReady;
    std::function<void(const QString&)> failed;
private:
    struct Session;
    struct Request {
        int index=0;
        bool native=false,inspect=false;
        QRect region;
        std::optional<int> color;
        bool operator==(const Request&) const=default;
    };
    void updatePosition(int index);
    void decode();
    void pause();
    void refreshControls();
    void scheduleNext();
    QWidget* row;
    QPushButton *play,*previous,*next;
    QSlider* slider;
    QSpinBox* number;
    QLabel* total;
    QThread decoderThread;
    QObject* decoderWorker;
    QTimer tick;
    QElapsedTimer frameClock;
    std::shared_ptr<Session> session;
    quint64 generation=0;
    std::optional<Request> presented;
    std::optional<int> color;
    int desired=0,count=0,delayMs=67;
    double animationFps=0;
    bool playing=false,busy=false,inspect=false,native=false;
    QRect region;
};
