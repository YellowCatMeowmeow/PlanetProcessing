#include "workspace.h"
#include "frame_time_lookup.h"
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QtWidgets>

namespace {
struct LookupResult {
    sms::FrameTimeMatch match;
    QString error;
};
}

void Workspace::locateByUtc(QMdiSubWindow* document){
    const QString path=document->property("asset").toString();
    for(auto* window:workspaceWindows())if(window->property("utcLookupSource")==path){activateDocument(window);return;}
    auto* pane=new QWidget;auto* layout=new QVBoxLayout(pane);auto* form=new QFormLayout;layout->addLayout(form);
    auto* input=new QLineEdit(document->property("frameUtc").toString());input->setObjectName("lookupUtc");
    input->setPlaceholderText("2026-12-01T22:15:06.1234567Z");form->addRow("拍摄 UTC",input);
    auto* mode=new QComboBox;mode->setObjectName("lookupDirection");
    mode->addItem("最接近的帧","nearest");mode->addItem("该时刻或之前","before");mode->addItem("该时刻或之后","after");form->addRow("查找方式",mode);
    auto* status=new QLabel(QFileInfo(path).fileName());status->setTextFormat(Qt::PlainText);status->setWordWrap(true);status->setTextInteractionFlags(Qt::TextSelectableByMouse);layout->addWidget(status);
    auto* actions=new QHBoxLayout;layout->addLayout(actions);
    auto* refresh=new QPushButton("重读时间并跳帧");refresh->setObjectName("lookupRefresh");actions->addWidget(refresh);
    refresh->setToolTip("如已修改 FITS 文件的时间信息，重新读取各帧的文件头");
    refresh->setVisible(QFileInfo(path).suffix().compare("ser",Qt::CaseInsensitive)!=0);
    auto* search=new QPushButton("跳到匹配帧");search->setObjectName("lookupRun");actions->addWidget(search);
    auto* w=addWorkspaceWindow(pane);w->setAttribute(Qt::WA_DeleteOnClose);w->setProperty("utcLookupSource",path);
    w->setWindowTitle("按拍摄 UTC 跳帧");w->resize(425,185);w->show();
    connect(document,&QObject::destroyed,w,&QWidget::close);
    const auto lookup=std::make_shared<sms::FrameTimeLookup>(path.toStdWString());
    const auto cancelled=std::make_shared<std::atomic_bool>(false);
    connect(pane,&QObject::destroyed,[cancelled]{cancelled->store(true);});
    auto* watcher=new QFutureWatcher<LookupResult>(pane);
    auto enable=[=](bool on){input->setEnabled(on);mode->setEnabled(on);search->setEnabled(on);refresh->setEnabled(on);};
    const QPointer<QMdiSubWindow> owner=document;
    const auto run=[=](bool reload){
        if(!owner||owner->property("asset")!=path){status->setText("原图像窗口的素材已切换，请从对应窗口重新打开");return;}
        if(input->text().trimmed().isEmpty()){status->setText("请输入拍摄 UTC");return;}
        enable(false);w->setProperty("matchedFrame",0);status->setText("正在读取逐帧 UTC…");
        const auto utc=input->text().trimmed().toStdString(),direction=mode->currentData().toString().toStdString();
        watcher->setFuture(QtConcurrent::run([=]{
            LookupResult result;
            try{result.match=lookup->find(utc,direction,reload,cancelled.get());}
            catch(const std::exception& e){result.error=QString::fromUtf8(e.what());}
            return result;
        }));
    };
    connect(search,&QPushButton::clicked,pane,[=]{run(false);});
    connect(refresh,&QPushButton::clicked,pane,[=]{run(true);});
    connect(input,&QLineEdit::returnPressed,search,&QPushButton::click);
    connect(watcher,&QFutureWatcherBase::finished,pane,[=]{
        enable(true);const auto result=watcher->result();
        if(!result.error.isEmpty()){status->setText(result.error);return;}
        if(!owner||owner->property("asset")!=path){status->setText("原图像窗口的素材已切换");return;}
        const auto match=result.match;
        auto* frame=owner->findChild<QSpinBox*>("frameNumber");
        if(!frame||match.frames!=uint32_t(frame->maximum())){status->setText("帧数已变化，请重新打开素材");return;}
        const int n=int(match.frame)+1;
        frame->setValue(n);w->setProperty("matchedFrame",n);
        auto message=QString("第 %1 帧   %2 UTC\n与请求时刻相差 %3 秒").arg(n)
            .arg(QString::fromStdString(sms::utcString(match.ticks))).arg(double(match.delta)/10000000.,0,'f',7);
        if(match.ties>1)message+=QString("，%1 帧距离相等，已选顺序最前的帧").arg(match.ties);
        if(match.outside)message+="。请求时间在素材时段以外";
        if(match.valid<match.frames)message+=QString("。跳过 %1 帧无效或缺失的 UTC").arg(match.frames-match.valid);
        status->setText(message);
    });
    input->setFocus();input->selectAll();
}
