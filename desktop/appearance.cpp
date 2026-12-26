#include "appearance.h"
#include "workspace_paths.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QFontDatabase>
#include <QProxyStyle>
#include <QStyleOption>
#include <cmath>
#include <QApplication>
#include <QPalette>
#include <QPainter>
#include <QIcon>
#include <QPixmap>

#ifdef Q_OS_MACOS
void setMacApplicationTheme(WorkspaceTheme);
#endif
namespace {
WorkspaceTheme activeTheme = WorkspaceTheme::Dark;
WorkspaceTheme startupTheme = WorkspaceTheme::Dark;

class WorkbenchStyle final : public QProxyStyle {
public:
    WorkbenchStyle():QProxyStyle("Fusion"){}
    int pixelMetric(PixelMetric metric,const QStyleOption* opt,const QWidget* widget) const override{
        const int value=QProxyStyle::pixelMetric(metric,opt,widget);
        if(metric==PM_TitleBarHeight){
            const int textHeight=opt?opt->fontMetrics.height():QFontMetrics(qApp->font()).height();
            return qMax(value,textHeight+4);
        }
        return value;
    }
};

QIcon workspaceIcon() {
    static const QIcon icon = [] {
        QPixmap px(64, 64);
        px.fill(Qt::transparent);
        QPainter p(&px);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(QColor("#243449"));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(1, 1, 62, 62, 13, 13);
        p.translate(32, 32);
        p.rotate(-22);
        p.setBrush(QColor("#98c5e6"));
        p.drawEllipse(QPointF(), 16, 16);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor("#e6bd82"), 3));
        p.drawEllipse(QPointF(), 26, 7);
        return QIcon(px);
    }();
    return icon;
}
}

WorkspaceTheme currentWorkspaceTheme(){return activeTheme;}

void AppearanceSettings::setPreset(const QString& name){
    preset=name;custom=false;
    auto set=[&](const char* key,const char* dark,const char* light,const char* night){
        colors[key]=QColor(name=="light"?light:name=="night"?night:dark);
    };
    set("windowBg","#1a222e","#e9eef4","#120507");
    set("panelBg","#1f2835","#f4f7fa","#1b080b");
    set("inputBg","#151c26","#ffffff","#0d0305");
    set("deskBg","#18212d","#dde5ee","#0a0203");
    set("textColor","#e8eff7","#182230","#e06666");
    set("mutedTextColor","#9bb0c7","#526478","#8c3b3e");
    set("accentColor","#2c68a0","#1d5ea8","#8f1d24");
    set("borderColor","#35465b","#b8c6d6","#4a161b");
}

double appearanceContrast(QColor a,QColor b){
    auto luminance=[](QColor c){
        auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
        return .2126*linear(c.redF())+.7152*linear(c.greenF())+.0722*linear(c.blueF());
    };
    const double x=luminance(a)+.05,y=luminance(b)+.05;
    return std::max(x,y)/std::min(x,y);
}
QColor readableInk(QColor preferred,QColor background){
    if(appearanceContrast(preferred,background)>=4.5)return preferred;
    return appearanceContrast(Qt::white,background)>appearanceContrast(Qt::black,background)?Qt::white:Qt::black;
}

namespace {
QJsonObject encode(const AppearanceSettings& s){
    QJsonObject colors;
    for(auto it=s.colors.cbegin();it!=s.colors.cend();++it)colors.insert(it.key(),it->name());
    return {{"version",1},{"preset",s.preset},{"custom",s.custom},{"colors",colors},
        {"fontFamily",s.fontFamily},{"fontSizePt",s.fontSizePt},{"density",s.density},{"iconScale",s.iconScale}};
}

bool decode(const QJsonObject& data,AppearanceSettings& out,bool strict){
    if(data["version"].toInt()!=1||!data["colors"].isObject())return false;
    AppearanceSettings s;
    const auto name=data["preset"].toString("dark");
    if(QStringList{"light","dark","night"}.contains(name))s.setPreset(name);
    else if(strict)return false;
    const auto colors=data["colors"].toObject();
    bool any=false;
    for(auto it=s.colors.begin();it!=s.colors.end();++it){
        if(!colors.contains(it.key()))continue;
        const auto hex=colors[it.key()].toString();
        const QColor c(hex);
        if(c.isValid()&&hex.size()==7&&hex.startsWith('#')){
            any=true;s.custom|=c!=it.value();it.value()=c;
        }else if(strict)return false;
    }
    if(!any&&strict)return false;
    s.custom|=data["custom"].toBool();
    s.fontFamily=data["fontFamily"].toString();
    if(!s.fontFamily.isEmpty()&&!QFontDatabase::families().contains(s.fontFamily))s.fontFamily.clear();
    auto number=[&](const char* key,double fallback,double min,double max,double step){
        if(!data.contains(key))return fallback;
        const double v=data[key].toDouble(-1);
        return v>=min&&v<=max&&std::round(v/step)==v/step?v:strict?-1.:fallback;
    };
    s.fontSizePt=number("fontSizePt",9.5,8,18,.5);
    s.density=int(number("density",1,0,2,1));s.iconScale=int(number("iconScale",1,0,2,1));
    if(s.fontSizePt<0||s.density<0||s.iconScale<0)return false;
    out=s;return true;
}
QJsonObject readTheme(const QString& path){
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly)||f.size()>256*1024)return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

QColor mix(QColor bg,QColor ink,double portion){
    return QColor::fromRgbF(bg.redF()*(1-portion)+ink.redF()*portion,
        bg.greenF()*(1-portion)+ink.greenF()*portion,bg.blueF()*(1-portion)+ink.blueF()*portion);
}
void paintTheme(QApplication& app,const AppearanceSettings& s){
    static const QFont baseFont=app.font();
    static const bool initialized=[&]{app.setWindowIcon(workspaceIcon());app.setStyle(new WorkbenchStyle);return true;}();
    Q_UNUSED(initialized)
    auto font=baseFont;
    if(!s.fontFamily.isEmpty())font.setFamily(s.fontFamily);
    font.setPointSizeF(s.fontSizePt);
    if(app.font()!=font){
        // A polished stylesheet retains the old font on existing children.
        if(!app.styleSheet().isEmpty())app.setStyleSheet({});
        app.setFont(font);
    }
    auto colors=s.colors;
    const auto panel=colors["panelBg"],ink=colors["textColor"],base=colors["inputBg"];
    const auto muted=colors["mutedTextColor"],accent=colors["accentColor"],border=colors["borderColor"];
    const bool dark=panel.lightnessF()<.5;
    activeTheme=dark?WorkspaceTheme::Dark:WorkspaceTheme::Light;
#ifdef Q_OS_MACOS
    setMacApplicationTheme(activeTheme);
#endif
    const auto button=mix(panel,ink,.065),alt=mix(base,panel,.55),highlight=readableInk(Qt::white,accent);
    const auto focus=dark?accent.lighter(140):accent.darker(120);
    colors["button"]=button;colors["hover"]=mix(button,ink,.08);colors["pressed"]=mix(button,accent,.36);
    colors["alternate"]=alt;colors["selectedInk"]=highlight;colors["focus"]=focus;
    colors["runHover"]=mix(accent,highlight,.1);
    colors["runInk"]=readableInk(highlight,colors["runHover"]);
    colors["drag"]=mix(panel,accent,.32);
    QPalette p;
    p.setColor(QPalette::Window,panel);p.setColor(QPalette::WindowText,ink);
    p.setColor(QPalette::Base,base);p.setColor(QPalette::AlternateBase,alt);
    p.setColor(QPalette::Text,ink);p.setColor(QPalette::Button,button);p.setColor(QPalette::ButtonText,ink);
    p.setColor(QPalette::Highlight,accent);p.setColor(QPalette::HighlightedText,highlight);
    p.setColor(QPalette::PlaceholderText,muted);p.setColor(QPalette::Link,readableInk(focus,panel));
    p.setColor(QPalette::LinkVisited,muted);p.setColor(QPalette::ToolTipBase,base);p.setColor(QPalette::ToolTipText,ink);
    p.setColor(QPalette::Light,button.lighter(125));p.setColor(QPalette::Midlight,button.lighter(110));
    p.setColor(QPalette::Mid,border);p.setColor(QPalette::Dark,button.darker(130));p.setColor(QPalette::Shadow,base.darker(145));
    p.setColor(QPalette::BrightText,highlight);
    for(auto role:{QPalette::WindowText,QPalette::Text,QPalette::ButtonText,QPalette::PlaceholderText})
        p.setColor(QPalette::Disabled,role,muted);
    p.setColor(QPalette::Disabled,QPalette::Button,panel);p.setColor(QPalette::Disabled,QPalette::Base,panel);
    app.setPalette(p);
    QString qss=QStringLiteral(R"(
      QMainWindow,QDockWidget,QMenuBar,QMenu,QToolBar,QStatusBar {background:@windowBg;color:@textColor;}
      QMenu {border:1px solid @borderColor;padding:3px;}
      QMenu::item {padding:@vpx 22px @vpx @hpx;border-radius:3px;}
      QMenu::item:selected,QMenuBar::item:selected,QMenuBar::item:pressed {background:@accentColor;color:@selectedInk;}
      QMenu::item:disabled {color:@mutedTextColor;}
      QMenu::separator {height:1px;background:@borderColor;margin:4px 8px;}
      QToolBar {spacing:4px;padding:4px 6px;border:0;border-bottom:1px solid @borderColor;}
      QToolBar::separator {width:1px;background:@borderColor;margin:4px 6px;}
      QDockWidget::title {padding:@vpx @hpx;background:@windowBg;border-bottom:1px solid @borderColor;font-weight:600;}
      QStatusBar {padding-left:8px;border-top:1px solid @borderColor;}
      QMdiSubWindow {background:@panelBg;color:@textColor;border:1px solid @borderColor;}
      QScrollArea {background:transparent;border:0;}
      QTabWidget::pane {border:1px solid @borderColor;background:@panelBg;border-radius:4px;}
      QTabBar::tab {background:@inputBg;color:@mutedTextColor;padding:@vpx @hpx;border:1px solid @borderColor;
          border-bottom:0;border-top-left-radius:4px;border-top-right-radius:4px;margin-right:2px;}
      QTabBar::tab:selected,QTabBar::tab:hover {background:@hover;color:@textColor;}
      QTreeWidget,QPlainTextEdit,QListWidget,QTableView {background:@inputBg;alternate-background-color:@alternate;
          color:@textColor;border:1px solid @borderColor;border-radius:4px;gridline-color:@borderColor;}
      QTreeWidget::item,QListWidget::item {padding:@vpx 4px;border-radius:3px;}
      QTreeWidget::item:hover,QListWidget::item:hover {background:@hover;}
      QTreeWidget::item:selected,QListWidget::item:selected,QTableView::item:selected {background:@accentColor;color:@selectedInk;}
      QHeaderView::section {background:@panelBg;color:@textColor;padding:@vpx 6px;border:0;border-right:1px solid @borderColor;border-bottom:1px solid @borderColor;}
      QComboBox,QLineEdit,QAbstractSpinBox,QComboBox QAbstractItemView {
          background-color:@inputBg;color:@textColor;border:1px solid @borderColor;border-radius:4px;padding:@fieldpx 6px;
          selection-background-color:@accentColor;selection-color:@selectedInk;}
      QComboBox:focus,QLineEdit:focus,QAbstractSpinBox:focus {border-color:@focus;}
      QComboBox:disabled,QLineEdit:disabled,QAbstractSpinBox:disabled {background-color:@panelBg;color:@mutedTextColor;}
      QAbstractSpinBox::up-button,QAbstractSpinBox::down-button {
          width:17px;background:@button;border-left:1px solid @borderColor;subcontrol-origin:padding;}
      QAbstractSpinBox::up-button {subcontrol-position:top right;border-top-right-radius:3px;}
      QAbstractSpinBox::down-button {subcontrol-position:bottom right;border-bottom-right-radius:3px;}
      QAbstractSpinBox::up-button:hover,QAbstractSpinBox::down-button:hover {background:@hover;}
      QAbstractSpinBox::up-button:pressed,QAbstractSpinBox::down-button:pressed {background:@pressed;}
      QAbstractSpinBox::up-arrow {image:url(:/controls/up-@arrow.svg);width:9px;height:6px;}
      QAbstractSpinBox::down-arrow {image:url(:/controls/down-@arrow.svg);width:9px;height:6px;}
      QPushButton,QToolButton {background:@button;color:@textColor;border:1px solid @borderColor;border-radius:4px;padding:@vpx @hpx;}
      QToolBar QToolButton {background:transparent;border-color:transparent;padding:@vpx 8px;}
      QWidget#assetPane QToolButton {padding:2px 5px;}
      QPushButton:hover,QToolButton:hover,QToolBar QToolButton:hover {background:@hover;border-color:@focus;}
      QPushButton:pressed,QToolButton:pressed {background:@pressed;}
      QPushButton:checked,QToolButton:checked,QToolBar QToolButton:checked,QPushButton#run {
          background:@accentColor;color:@selectedInk;border-color:@focus;}
      QPushButton#run {font-weight:600;}
      QPushButton#run:hover {background:@runHover;color:@runInk;}
      QToolButton#processDrag {background:@drag;color:@textColor;border:1px solid @focus;font-weight:600;}
      QToolButton#processDrag:hover {background:@pressed;}
      QToolButton#advancedToggle {background:transparent;border:0;padding:3px 2px;font-weight:600;text-align:left;}
      QPushButton:disabled,QToolButton:disabled,QPushButton#run:disabled,QToolButton#processDrag:disabled {
          background:@panelBg;color:@mutedTextColor;border-color:@borderColor;}
      QSlider::groove:horizontal {height:4px;background:@borderColor;border-radius:2px;}
      QSlider::sub-page:horizontal {background:@focus;border-radius:2px;}
      QSlider::handle:horizontal {width:12px;height:12px;margin:-4px 0;border-radius:6px;background:@textColor;border:1px solid @focus;}
      QProgressBar {background:@inputBg;border:1px solid @borderColor;border-radius:4px;text-align:center;color:@textColor;min-height:16px;}
      QProgressBar::chunk {background:@accentColor;border-radius:3px;}
      QToolTip {background:@inputBg;color:@textColor;border:1px solid @borderColor;padding:4px 6px;}
      QSplitter::handle {background:@borderColor;}
    )");
    qss.replace("@arrow",s.preset=="night"&&!s.custom?"night":button.lightnessF()<.5?"dark":"light");
    for(auto it=colors.cbegin();it!=colors.cend();++it)qss.replace("@"+it.key(),it->name());
    qss.replace("@vpx",QString::number(s.padV())+"px").replace("@hpx",QString::number(s.padH())+"px")
        .replace("@fieldpx",QString::number(s.padV()-1)+"px");
    if(app.styleSheet()!=qss)app.setStyleSheet(qss);
}
}

bool saveThemeFile(const QString& path,const AppearanceSettings& s,QString& error){
    return writeWorkspaceFile(path,QJsonDocument(encode(s)).toJson(),error);
}
bool loadThemeFile(const QString& path,AppearanceSettings& s,QString& error){
    if(decode(readTheme(path),s,true))return true;
    error="无法读取配色，请选择有效的版本 1 配色文件。";return false;
}
void applyWorkspaceTheme(QApplication& app,WorkspaceTheme theme){
    startupTheme=theme;
    AppearanceSettings s;s.setPreset(theme==WorkspaceTheme::Dark?"dark":"light");paintTheme(app,s);
}

AppearanceManager::AppearanceManager(QSettings& store,const QString& root,QObject* parent)
    :QObject(parent),settings(store),path(QDir(root).filePath("appearance.json")){
    const QString fallback=startupTheme==WorkspaceTheme::Light?"light":"dark";
    active.setPreset(settings.value("appearance/theme",fallback)=="light"?"light":"dark");
    const auto data=readTheme(path);
    decode(data,active,false);
    AppearanceSettings custom;
    if(active.custom)lastCustom=active;
    else if(decode(data["lastCustom"].toObject(),custom,true))lastCustom=custom;
    paintTheme(*qApp,active);
}
bool AppearanceManager::apply(const AppearanceSettings& s,bool persist,QString& error){
    if(persist){
        auto data=encode(s);
        if(!s.custom&&lastCustom)data["lastCustom"]=encode(*lastCustom);
        if(!writeWorkspaceFile(path,QJsonDocument(data).toJson(),error))return false;
        if(s.custom)lastCustom=s;
        settings.setValue("appearance/theme",s.colors["panelBg"].lightnessF()<.5?"dark":"light");
        settings.sync();
    }
    active=s;paintTheme(*qApp,active);emit changed(active);return true;
}
