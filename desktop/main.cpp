#include "workspace.h"
#include "appearance.h"
#include "display_font.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QMdiSubWindow>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>

int main(int argc,char** argv) {
    QApplication app(argc,argv);
    app.setOrganizationName("PlanetProcessing");
    app.setApplicationName("PlanetProcessing");
    app.setApplicationVersion(PP_VERSION_STRING);
    if(QGuiApplication::platformName()=="offscreen")app.setFont(displayFont(9));
    applyWorkspaceTheme(app);
    const bool test = app.arguments().value(1)=="--smoke";
    QTemporaryDir temporary;
    if(test && !temporary.isValid()) return 2;
    const QString config = test ? temporary.path() : QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(config);
    Workspace window(QDir(config).filePath("workspace.ini"));
    if(test) {
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QTimer::singleShot(0,&window,[&]{window.smoke(temporary.path());});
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
