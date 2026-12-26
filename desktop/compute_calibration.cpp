#include "compute_calibration.h"
#include "processing_queue.h"
#include <QtWidgets>

namespace {
class Calibration final : public QDialog {
    QProcess worker;
    QMainWindow* host;
    QTableWidget* table=new QTableWidget(0,6);
    QLabel* summary=new QLabel;
    QLabel* status=new QLabel;
    QPushButton* run=new QPushButton("重新测速");
    QProgressBar* progress=new QProgressBar;
    QTimer automatic;
    QStringList devices;
    QString backend=qEnvironmentVariable("PP_COMPUTE_BACKEND").trimmed().toLower();
    bool cached=false;
    int threads=0;
    QList<QStringList> timings;
    bool autoMode()const{return backend!="cpu"&&backend!="gpu";}

    void receive(){
        while(worker.canReadLine()){
            auto fields=QString::fromUtf8(worker.readLine()).trimmed().split('\t');
            if(fields.size()==3&&fields[0]=="progress"){
                progress->setRange(0,fields[2].toInt());
                progress->setValue(fields[1].toInt());
                if(!isVisible())host->statusBar()->showMessage(
                    QString("正在后台检测 CPU / GPU 性能  %1 / %2").arg(fields[1],fields[2]),5000);
            }else if(fields.size()==3&&fields[0]=="profile"){
                cached=fields[1]=="cached";
                threads=fields[2].toInt();
            }else if(fields.size()==3&&fields[0]=="adapter"){
                const auto name=fields[1]+" · "+fields[2];
                if(!devices.contains(name))devices.append(name);
            }else if(fields.size()==8&&fields[0]=="timing")timings.append(fields);
        }
    }
    void finish(bool ok,int code){
        receive();
        progress->hide();
        run->setEnabled(true);
        if(!ok||timings.size()!=10){
            const auto reason=code==2?"另一个窗口正在检测本机性能，请稍后重试。":
                                      "未完成性能检测，原有设置保持不变。可在空闲时重试。";
            status->setText(reason);
            if(!isVisible()&&code!=2)host->statusBar()->showMessage(reason,6000);
            return;
        }
        static const QMap<QString,QString> names{{"wavelet","六层小波"},{"unsharp","反锐化掩模"},
            {"wiener","Wiener 反卷积"},{"rl","RL 反卷积 · 10 次"},{"derotate","去自转 · 4 帧"}};
        summary->setText(QString("CPU · %1 个计算线程    %2").arg(threads)
            .arg(devices.isEmpty()?"未检测到兼容显卡":devices.join("    ")));
        table->setRowCount(timings.size());
        for(int i=0;i<timings.size();++i){
            const auto& v=timings[i];
            auto ms=[](const QString& s){return QString::number(s.toDouble(),'f',2);};
            const bool valid=v[4].toDouble()>0;
            QStringList text{names.value(v[1],v[1]),v[2]+" × "+v[2],valid?ms(v[3]):"—",valid?ms(v[4]):"—",v[6],v[7]};
            for(int j=0;j<text.size();++j){
                auto* item=new QTableWidgetItem(text[j]);
                if(j)item->setTextAlignment(Qt::AlignCenter);
                item->setToolTip(valid?QString("首次启用显卡的额外耗时约 %1 ms，已计入首次选择。").arg(ms(v[5])):
                                     "显卡不可用、执行失败或像素误差超限，本项采用 CPU。");
                table->setItem(i,j,item);
            }
        }
        status->setText(!autoMode()?QString("环境变量指定了 %1。下表展示自动模式的建议。").arg(backend.toUpper()):
            cached?"已载入本机测速结果。更换设备、驱动或线程数后将自动重新检测。":
                   "已更新本机测速结果，自动模式会按算法、像素数和帧数选择。");
        if(!cached&&!isVisible())host->statusBar()->showMessage("性能检测完成。可在「帮助 → 本机性能与自动加速」查看结果。",8000);
    }
    void start(bool force){
        if(worker.state()!=QProcess::NotRunning)return;
        if(ProcessingQueue::instance().busy()){
            status->setText("请在处理队列空闲时测速，以免其他任务影响结果。");
            if(!force)automatic.start();
            return;
        }
        automatic.stop();
        timings.clear();devices.clear();cached=false;threads=0;
        status->setText("正在使用合成图像检测本机性能，可关闭窗口继续操作。");
        progress->setRange(0,0);progress->show();run->setEnabled(false);
        QStringList args{"--calibrate-compute"};
        if(force)args<<"--force";
        worker.start(QDir(QCoreApplication::applicationDirPath()).filePath("pp_image.exe"),args);
    }
public:
    explicit Calibration(QMainWindow* window):QDialog(window),host(window){
        setWindowTitle("本机性能与自动加速");setObjectName("computeCalibration");
        auto* layout=new QVBoxLayout(this);
        summary->setTextFormat(Qt::PlainText);summary->setWordWrap(true);
        layout->addWidget(summary);
        layout->addWidget(status);
        progress->setFormat("检测 %v / %m  ·  %p%");progress->hide();layout->addWidget(progress);
        table->setObjectName("computeTimings");
        table->setHorizontalHeaderLabels({"处理程序","单色尺寸","CPU (ms)","GPU (ms)","首次","已预热"});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setAlternatingRowColors(true);
        table->verticalHeader()->hide();table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
        layout->addWidget(table,1);
        auto* hint=new QLabel("表中为 3 次运算耗时的中位数，不含文件读写。首次选择计入显卡初始化，连续处理可分摊这项开销。"
                              "显卡预计至少快 10% 且通过像素校验时才推荐使用。破折号表示没有可靠的对比结果。");
        hint->setWordWrap(true);layout->addWidget(hint);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close);
        buttons->button(QDialogButtonBox::Close)->setText("关闭");
        run->setObjectName("rerunCalibration");buttons->addButton(run,QDialogButtonBox::ActionRole);layout->addWidget(buttons);
        resize(755,table->verticalHeader()->defaultSectionSize()*10+245);
        connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
        connect(run,&QPushButton::clicked,this,[this]{start(true);});
        connect(&worker,&QProcess::readyReadStandardOutput,this,[this]{receive();});
        connect(&worker,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){
            if(e==QProcess::FailedToStart)finish(false,-1);
        });
        connect(&worker,&QProcess::finished,this,[this](int code,QProcess::ExitStatus state){
            finish(code==0&&state==QProcess::NormalExit,code);
        });
        automatic.setSingleShot(true);automatic.setInterval(5000);
        connect(&automatic,&QTimer::timeout,this,[this]{start(false);});
        if(QCoreApplication::applicationName()=="PlanetProcessing"&&!QCoreApplication::arguments().contains("--smoke")
           &&autoMode())automatic.start();
    }
    ~Calibration()override{
        worker.disconnect(this);
        if(worker.state()!=QProcess::NotRunning){worker.kill();worker.waitForFinished(1000);}
    }
    void present(){
        show();raise();activateWindow();
        if(!table->rowCount())start(false);
    }
};
}
void installComputeCalibration(QMainWindow* host,QMenu* help){
    auto* dialog=new Calibration(host);
    help->addAction("本机性能与自动加速…",dialog,[dialog]{dialog->present();})->setObjectName("calibrateCompute");
}
