#pragma once
#include <QPointer>
#include <QProcess>
#include <QVector>
#include <deque>
#include <functional>

struct ProcessingTask {
    QString name,target;
    std::function<void()> cancelWhileWaiting;
    std::function<void()> cancelRunning;
};

struct ProcessingTaskInfo {
    quint64 id=0;
    QString name,target;
    bool running=false,canCancel=false;
};

class ProcessingQueue final : public QObject {
    Q_OBJECT
public:
    static ProcessingQueue& instance();
    QVector<ProcessingTaskInfo> tasks() const;
    void requestCancellation(quint64 id);
    bool busy() const;
    bool submit(QProcess&,const QString& program,const QStringList&,ProcessingTask);
    bool cancel(QProcess&);
signals:
    void tasksChanged();
private:
    struct Job {
        QPointer<QProcess> process;
        QString program;
        QStringList arguments;
        ProcessingTaskInfo info;
        std::function<void()> cancelWhileWaiting;
        std::function<void()> cancelRunning;
        QMetaObject::Connection discarded;
    };
    std::deque<Job> pending;
    QPointer<QProcess> active;
    ProcessingTaskInfo activeInfo;
    std::function<void()> cancelActive;
    quint64 serial=0;
    QMetaObject::Connection completed,failed,destroyed;
    void startNext();
    void release();
};

class QDockWidget;
class QMainWindow;
QDockWidget* createProcessingQueueDock(QMainWindow*);

// Heavy workers from all forms, containers and computed previews share a slot.
// Interactive image reads and the persistent preview protocol stay independent.
bool queueProcessing(QProcess& process,const QString& program,const QStringList& arguments,ProcessingTask task={});
bool cancelQueuedProcessing(QProcess& process);
bool processingQueuedOrRunning();
