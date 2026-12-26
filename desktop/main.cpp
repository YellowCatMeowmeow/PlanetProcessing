#include "display_font.h"
#include "workspace.h"
#include "appearance.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QMdiSubWindow>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <memory>

int main(int argc,char** argv) {
    QApplication app(argc,argv);
    app.setOrganizationName("PlanetProcessing");
    app.setApplicationName("PlanetProcessing");
    app.setApplicationVersion(PP_VERSION_STRING);
    if(QGuiApplication::platformName()=="offscreen")app.setFont(displayFont(9));
    applyWorkspaceTheme(app);
    const bool test = app.arguments().value(1)=="--smoke";
    std::unique_ptr<QTemporaryDir> testFiles;
    if(test){
        testFiles=std::make_unique<QTemporaryDir>();
        if(!testFiles->isValid())return 2;
    }
    const QString config = test ? testFiles->path() : QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(config);
    ProcessingSession session(QDir(config).filePath("workspace.ini"),test?QString():ProcessingSession::standardLogDirectory());
    if(!session.files.isValid()){
        if(!test)QMessageBox::critical(nullptr,"无法启动工作台","无法创建临时处理目录  "+session.files.errorString());
        return 2;
    }
    // A cancelled video worker may exit before it can delete its decoded SER.
    qputenv("PP_VIDEO_TEMP",session.files.path().toUtf8());
    Workspace window(session);
    if(test) {
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QTimer::singleShot(0,&window,[&]{window.smoke(testFiles->path());});
    } else {
        if(window.property("layoutRestored").toBool())window.show();else window.showMaximized();
        const auto args=app.arguments();
        if(args.value(1)=="--resume-solar"){
            const auto path=args.value(2);
            const auto* tool=findTool("script-solar-timelapse");
            if(tool&&accepts(*tool,path)){
                window.openAsset(path);
                if(auto* form=window.openTool(*tool,{},path)){
                    if(auto* resume=form->findChild<QPushButton*>("resumeSolarScript"))
                        QTimer::singleShot(0,resume,&QPushButton::click);
                }
            }
        }else for(const auto& path:args.mid(1))if(QFileInfo::exists(path))window.openAsset(path);
    }
    return app.exec();
}
