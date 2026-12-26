#include "processing_queue.h"
#include <QFileInfo>
#include <QTimer>
#include <algorithm>

ProcessingQueue& ProcessingQueue::instance(){
    static ProcessingQueue queue;
    return queue;
}

QVector<ProcessingTaskInfo> ProcessingQueue::tasks() const{
    QVector<ProcessingTaskInfo> result;
    if(active)result<<activeInfo;
    for(const auto& job:pending)if(job.process)result<<job.info;
    return result;
}

void ProcessingQueue::release(){
    disconnect(completed);disconnect(failed);disconnect(destroyed);
    active.clear();activeInfo={};cancelActive={};
    emit tasksChanged();
    QTimer::singleShot(0,this,&ProcessingQueue::startNext);
}

void ProcessingQueue::startNext(){
    if(active)return;
    while(!pending.empty()){
        auto job=std::move(pending.front());
        pending.pop_front();disconnect(job.discarded);
        if(!job.process)continue;
        auto* process=job.process.data();
        active=process;activeInfo=job.info;activeInfo.running=true;
        cancelActive=std::move(job.cancelRunning);activeInfo.canCancel=true;
        completed=connect(process,&QProcess::finished,this,[this]{release();});
        failed=connect(process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)release();
        });
        destroyed=connect(process,&QObject::destroyed,this,[this]{release();});
        process->start(job.program,job.arguments);
        emit tasksChanged();
        return;
    }
}

bool ProcessingQueue::busy() const{
    return active||std::any_of(pending.begin(),pending.end(),[](const auto& job){return !job.process.isNull();});
}

bool ProcessingQueue::submit(QProcess& process,const QString& program,const QStringList& arguments,ProcessingTask task){
    const bool waiting=busy();
    const auto id=++serial;
    ProcessingTaskInfo info{id,task.name.isEmpty()?QFileInfo(program).completeBaseName():std::move(task.name),
        std::move(task.target),false,true};
    const auto discarded=connect(&process,&QObject::destroyed,this,[this,id]{
        if(std::erase_if(pending,[=](const auto& job){return job.info.id==id;}))emit tasksChanged();
    });
    pending.push_back({&process,program,arguments,std::move(info),std::move(task.cancelWhileWaiting),std::move(task.cancelRunning),discarded});
    emit tasksChanged();
    QTimer::singleShot(0,this,&ProcessingQueue::startNext);
    return waiting;
}

bool ProcessingQueue::cancel(QProcess& process){
    const bool removed=std::erase_if(pending,[&](const auto& job){
        if(job.process!=&process)return false;
        disconnect(job.discarded);return true;
    })>0;
    if(removed)emit tasksChanged();
    return removed;
}

void ProcessingQueue::requestCancellation(quint64 id){
    if(active&&activeInfo.id==id){
        if(!activeInfo.canCancel)return;
        auto cancel=std::move(cancelActive);
        const auto process=active;
        activeInfo.canCancel=false;
        emit tasksChanged();
        if(cancel)cancel();
        else if(process)process->kill();
        return;
    }
    const auto it=std::find_if(pending.begin(),pending.end(),[=](const auto& job){return job.process&&job.info.id==id;});
    if(it==pending.end())return;
    const auto cancel=it->cancelWhileWaiting;
    if(cancel)cancel();
    else this->cancel(*it->process);
}

bool queueProcessing(QProcess& process,const QString& program,const QStringList& arguments,ProcessingTask task){
    return ProcessingQueue::instance().submit(process,program,arguments,std::move(task));
}
bool cancelQueuedProcessing(QProcess& process){return ProcessingQueue::instance().cancel(process);}
bool processingQueuedOrRunning(){return ProcessingQueue::instance().busy();}
