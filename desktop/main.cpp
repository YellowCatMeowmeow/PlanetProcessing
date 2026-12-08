#include "workspace.h"
#include "appearance.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>

int main(int argc,char** argv) {
    QApplication app(argc,argv);
    app.setOrganizationName("PlanetProcessing");
    app.setApplicationName("PlanetProcessing");
    app.setApplicationVersion(PP_VERSION_STRING);
    initializeWorkspaceAppearance(app);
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
        window.showMaximized();
        for(const auto& path : app.arguments().mid(1)) if(QFileInfo::exists(path)) window.openAsset(path);
    }
    return app.exec();
}
