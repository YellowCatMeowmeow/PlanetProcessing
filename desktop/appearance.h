#pragma once
#include <QColor>
#include <QMap>
#include <QObject>
#include <optional>
class QApplication;
class QSettings;
enum class WorkspaceTheme { Dark, Light };
void applyWorkspaceTheme(QApplication&,WorkspaceTheme theme=WorkspaceTheme::Dark);
WorkspaceTheme currentWorkspaceTheme();

struct AppearanceSettings {
    QString preset="dark",fontFamily;
    bool custom=false;
    QMap<QString,QColor> colors;
    double fontSizePt=9.5;
    int density=1,iconScale=1;
    AppearanceSettings(){setPreset("dark");}
    void setPreset(const QString& name);
    int desktopSize() const {return iconScale==0?32:iconScale==1?40:52;}
    int treeSize() const {return iconScale==0?18:iconScale==1?22:28;}
    int padV() const {return density==0?2:density==1?4:7;}
    int padH() const {return density==0?6:density==1?10:14;}
    bool operator==(const AppearanceSettings&) const=default;
};

bool saveThemeFile(const QString&,const AppearanceSettings&,QString& error);
bool loadThemeFile(const QString&,AppearanceSettings&,QString& error);
double appearanceContrast(QColor a,QColor b);
QColor readableInk(QColor preferred,QColor background);
class AppearanceManager final : public QObject {
    Q_OBJECT
public:
    AppearanceManager(QSettings& store,const QString& directory,QObject* parent);
    const AppearanceSettings& current() const {return active;}
    const std::optional<AppearanceSettings>& savedCustom() const {return lastCustom;}
    bool apply(const AppearanceSettings&,bool persist,QString& error);
signals:
    void changed(const AppearanceSettings&);
private:
    QSettings& settings;
    QString path;
    AppearanceSettings active;
    std::optional<AppearanceSettings> lastCustom;
};
