#include "workspace.h"
#include <QtWidgets>

void Workspace::locateByUtc(QMdiSubWindow* document){
    const QString path=document->property("asset").toString();
    for(auto* window:workspaceWindows())if(window->property("utcLookupSource")==path){activateDocument(window);return;}
    auto* pane=new QWidget;auto* layout=new QVBoxLayout(pane);auto* form=new QFormLayout;layout->addLayout(form);
    auto* input=new QLineEdit(document->property("frameUtc").toString());input->setObjectName("lookupUtc");
    input->setPlaceholderText("2026-12-01T22:15:06.1234567Z");form->addRow("拍摄 UTC",input);
    auto* mode=new QComboBox;mode->setObjectName("lookupDirection");
    mode->addItem("最接近的帧","nearest");mode->addItem("该时刻或之前","before");mode->addItem("该时刻或之后","after");form->addRow("查找方式",mode);
    auto* status=new QLabel(QFileInfo(path).fileName());status->setTextFormat(Qt::PlainText);status->setWordWrap(true);status->setTextInteractionFlags(Qt::TextSelectableByMouse);layout->addWidget(status);
    auto* search=new QPushButton("跳到匹配帧");search->setObjectName("lookupRun");layout->addWidget(search);
    auto* w=addWorkspaceWindow(pane);w->setAttribute(Qt::WA_DeleteOnClose);w->setProperty("utcLookupSource",path);
    w->setWindowTitle("按拍摄 UTC 跳帧");w->resize(425,185);w->show();
    auto* process=new QProcess(pane);connect(document,&QObject::destroyed,w,&QWidget::close);
    auto enable=[=](bool on){input->setEnabled(on);mode->setEnabled(on);search->setEnabled(on);};
    const QPointer<QMdiSubWindow> owner=document;
    connect(search,&QPushButton::clicked,pane,[=]{
        if(!owner||owner->property("asset")!=path){status->setText("原图像窗口的素材已切换，请从对应录像重新打开");return;}
        if(input->text().trimmed().isEmpty()){status->setText("请输入拍摄 UTC");return;}
        enable(false);w->setProperty("matchedFrame",0);status->setText("正在读取逐帧 UTC…");
        process->start(QDir(QCoreApplication::applicationDirPath()).filePath("sms_cli.exe"),{"locate-time",path,input->text().trimmed(),mode->currentData().toString()});
    });
    connect(input,&QLineEdit::returnPressed,search,&QPushButton::click);
    connect(process,&QProcess::errorOccurred,pane,[=](QProcess::ProcessError e){
        if(e==QProcess::FailedToStart){enable(true);status->setText(process->errorString());}
    });
    connect(process,&QProcess::finished,pane,[=](int code,QProcess::ExitStatus exit){
        enable(true);const auto errors=QString::fromUtf8(process->readAllStandardError()).trimmed();
        const auto data=QJsonDocument::fromJson(process->readAllStandardOutput()).object();
        if(code||exit!=QProcess::NormalExit||data.isEmpty()){status->setText(errors.isEmpty()?"时间查找失败":errors);return;}
        if(!owner||owner->property("asset")!=path){status->setText("原图像窗口的素材已切换");return;}
        const int n=data["frame_zero_based"].toInt()+1;
        owner->findChild<QSpinBox*>("frameNumber")->setValue(n);w->setProperty("matchedFrame",n);
        auto message=QString("第 %1 帧   %2 UTC\n与请求时刻相差 %3 秒").arg(n).arg(data["utc"].toString()).arg(double(data["delta_ticks"].toInteger())/10000000.,0,'f',7);
        const auto ties=data["equally_close"].toInteger();if(ties>1)message+=QString("，%1 帧距离相等，已选原片中的第一帧").arg(ties);
        if(data["outside_range"].toBool())message+="。请求时间在录像时段以外";
        status->setText(message);
    });
    input->setFocus();input->selectAll();
}
