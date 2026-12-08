#include "appearance.h"
#include "workspace_icons.h"

#include <QApplication>
#include <QIcon>
#include <QMdiSubWindow>
#include <QPainter>
#include <QPalette>
#include <QProxyStyle>
#include <QStyleOptionTitleBar>

namespace {
WorkspaceTheme activeTheme = WorkspaceTheme::Dark;

QIcon workspaceIcon() {
    static const QIcon icon = [] {
        QPixmap image(64,64);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#242127"));
        painter.drawRoundedRect(1,1,62,62,14,14);
        painter.translate(32,32);
        painter.rotate(-24);
        painter.setBrush(QColor("#edb18b"));
        painter.drawEllipse(QPointF(),15,15);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor("#f4dbcb"),2.8));
        painter.drawEllipse(QPointF(),25,6.5);
        return QIcon(image);
    }();
    return icon;
}

class WorkspaceStyle final : public QProxyStyle {
public:
    WorkspaceStyle() : QProxyStyle("Fusion") {}

    int pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const override {
        const int base=QProxyStyle::pixelMetric(metric,option,widget);
        if (metric==PM_TitleBarHeight&&qobject_cast<const QMdiSubWindow*>(widget))
            return qMax(base,widget->fontMetrics().height()+12);
        return base;
    }

    void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option,
                            QPainter* painter, const QWidget* widget) const override {
        const auto* title=qstyleoption_cast<const QStyleOptionTitleBar*>(option);
        if (control!=CC_TitleBar||!title||!qobject_cast<const QMdiSubWindow*>(widget)) {
            QProxyStyle::drawComplexControl(control,option,painter,widget);
            return;
        }
        const bool active=title->titleBarState&Qt::WindowActive;
        const auto& colors=title->palette;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->fillRect(title->rect,colors.color(active?QPalette::Button:QPalette::Window));
        painter->setPen(colors.color(QPalette::Mid));
        painter->drawLine(title->rect.bottomLeft(),title->rect.bottomRight());
        if (active) painter->fillRect(QRect(title->rect.topLeft()+QPoint(0,4),QSize(2,title->rect.height()-8)),colors.link());
        if (title->subControls.testFlag(SC_TitleBarLabel)) {
            const auto label=subControlRect(CC_TitleBar,title,SC_TitleBarLabel,widget).adjusted(5,0,-3,0);
            auto font=widget->font();
            font.setWeight(active?QFont::DemiBold:QFont::Normal);
            painter->setFont(font);
            painter->setPen(colors.color(active?QPalette::WindowText:QPalette::PlaceholderText));
            painter->drawText(label,Qt::AlignLeft|Qt::AlignVCenter,QFontMetrics(font).elidedText(title->text,Qt::ElideMiddle,label.width()));
        }
        using I=WorkspaceIcon;
        const auto drawButton=[&](SubControl button,I icon){
            if (!title->subControls.testFlag(button)) return;
            const auto bounds=subControlRect(CC_TitleBar,title,button,widget);
            if (!bounds.isValid()) return;
            if (title->activeSubControls.testFlag(button)&&(title->state&(State_MouseOver|State_Sunken))) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(colors.midlight());
                painter->drawRoundedRect(bounds.adjusted(1,1,-1,-1),4,4);
            }
            const auto side=qMin(18,qMin(bounds.width(),bounds.height()));
            const auto target=QRect(bounds.topLeft()+QPoint((bounds.width()-side)/2,(bounds.height()-side)/2),QSize(side,side));
            workspaceSymbol(icon,active?QPalette::WindowText:QPalette::PlaceholderText)
                .paint(painter,target,Qt::AlignCenter,QIcon::Normal,QIcon::Off);
        };
        const auto icon=widget->property("asset").toString().isEmpty()?I::Tool:I::Image;
        drawButton(SC_TitleBarSysMenu,icon);
        drawButton(SC_TitleBarShadeButton,I::Shade);
        drawButton(SC_TitleBarUnshadeButton,I::Unshade);
        drawButton(SC_TitleBarMaxButton,I::Maximize);
        drawButton(SC_TitleBarNormalButton,I::Restore);
        drawButton(SC_TitleBarCloseButton,I::Close);
        painter->restore();
    }

};

void refreshWorkspaceStyle(QApplication& app) {
    const int pixels = app.font().pixelSize();
    QString style = pixels > 0 ? QString("QWidget { font-size:%1px; }\n").arg(pixels) : QString();
    style += QStringLiteral(R"(
        QMainWindow, QDialog, QMenuBar, QMenu, QDockWidget, QStatusBar {
            background:palette(window); color:palette(window-text);
        }
        QMenu { border:1px solid palette(mid); padding:4px; }
        QMenu::item { padding:6px 24px 6px 12px; border-radius:5px; }
        QMenu::item:selected, QMenuBar::item:selected, QMenuBar::item:pressed {
            background:palette(midlight); color:palette(window-text);
        }
        QMenu::item:disabled { color:palette(placeholder-text); }
        QMenu::separator { height:1px; background:palette(mid); margin:4px 8px; }

        QToolBar#workspaceToolbar {
            background:palette(window); spacing:5px; padding:7px 10px;
            border:0; border-bottom:1px solid palette(mid);
        }
        QToolBar#workspaceToolbar::separator {
            width:1px; background:palette(mid); margin:6px 6px;
        }
        QToolBar#workspaceToolbar QToolButton {
            min-height:20px; padding:5px 9px; color:palette(window-text);
            background:transparent; border:1px solid transparent; border-radius:6px;
        }
        QToolBar#workspaceToolbar QToolButton:hover, QToolBar#workspaceToolbar QToolButton:checked {
            background:palette(midlight); border-color:palette(mid);
        }
        QToolBar#workspaceToolbar QToolButton:disabled { color:palette(placeholder-text); }
        QToolBar#workspaceToolbar QToolButton#openMediaButton, QPushButton#run {
            background:palette(highlight); color:palette(highlighted-text);
            border:1px solid palette(highlight); border-radius:6px; font-weight:600;
        }
        QToolBar#workspaceToolbar QToolButton#openMediaButton:hover,
        QPushButton#run:hover { border-color:palette(highlighted-text); }
        QToolBar#workspaceToolbar QToolButton:focus,
        QToolBar#workspaceToolbar QToolButton#openMediaButton:focus { border-color:palette(link); }
        QPushButton#run:disabled {
            background:palette(button); color:palette(placeholder-text); border-color:palette(mid);
        }

        QWidget#windowStrip {
            background:palette(window); border-bottom:1px solid palette(mid);
        }
        QLabel#windowStripLabel { color:palette(placeholder-text); padding:4px 7px; font-weight:600; }
        QTabBar#windowTabs::tab {
            background:transparent; color:palette(placeholder-text); padding:5px 10px;
            border:1px solid transparent; border-radius:5px; margin-right:3px;
            min-height:18px; max-width:210px;
        }
        QTabBar#windowTabs::tab:selected {
            background:palette(midlight); color:palette(window-text); border-color:palette(mid);
            border-bottom:2px solid palette(link);
        }
        QTabBar#windowTabs::tab:hover:!selected { background:palette(button); color:palette(window-text); }
        QTabBar#windowTabs QToolButton { padding:2px; }
        QTabBar#windowTabs QToolButton#windowTabClose {
            background:transparent; border:1px solid transparent; border-radius:4px; padding:1px;
            min-width:15px; min-height:15px;
        }
        QTabBar#windowTabs QToolButton#windowTabClose:hover { background:palette(button); border-color:palette(mid); }

        QDockWidget::title {
            padding:10px 10px; background:palette(window);
            border-bottom:1px solid palette(mid); font-weight:600;
        }
        QWidget#programPanel { background:palette(window); }
        QLineEdit#processSearch {
            background:palette(base); padding:5px 7px; border:1px solid palette(mid); border-radius:6px;
        }
        QLabel#processSearchHint, QLabel#toolListEmpty {
            color:palette(placeholder-text); padding:3px 5px;
        }
        QTabWidget#libraryTabs::pane { background:palette(window); border:0; }
        QTabWidget#libraryTabs QTabBar::tab {
            background:transparent; color:palette(placeholder-text);
            padding:5px 9px; border:0; border-bottom:2px solid transparent; border-radius:0;
            margin-right:2px; min-height:18px;
        }
        QTabWidget#libraryTabs QTabBar::tab:selected {
            color:palette(window-text); border-bottom-color:palette(link); font-weight:600;
        }
        QTabWidget#libraryTabs QTabBar::tab:hover:!selected { background:palette(button); color:palette(window-text); }
        QTreeWidget#processLibrary, QListWidget#favoritePrograms, QListWidget#recentPrograms {
            background:palette(window); color:palette(window-text); border:0; outline:0;
        }
        QTreeWidget#processLibrary::item, QListWidget#favoritePrograms::item, QListWidget#recentPrograms::item {
            padding:2px 6px; border:1px solid transparent; border-radius:5px;
        }
        QTreeWidget#processLibrary::item:hover, QListWidget#favoritePrograms::item:hover, QListWidget#recentPrograms::item:hover {
            background:palette(button);
        }
        QTreeWidget#processLibrary::item:selected, QListWidget#favoritePrograms::item:selected,
        QListWidget#recentPrograms::item:selected {
            background:palette(midlight); color:palette(window-text); border-color:palette(mid);
        }

        QToolButton[desktopShortcut="true"] {
            background:palette(window); color:palette(window-text);
            border:1px solid palette(mid); border-radius:9px; padding:4px;
        }
        QToolButton[desktopShortcut="true"]:hover, QToolButton[desktopShortcut="true"]:focus {
            background:palette(midlight); border-color:palette(link);
        }
        QToolButton[desktopShortcut="true"]:pressed { background:palette(base); }

        QStatusBar { padding-left:9px; border-top:1px solid palette(mid); }
        QStatusBar::item { border:0; }
        QLabel#workspaceMediaCount { color:palette(placeholder-text); padding:0 9px; }
        QMdiSubWindow {
            background:palette(window); color:palette(window-text); border:1px solid palette(mid);
        }
        QMdiSubWindow QLabel, QMdiSubWindow QCheckBox, QMdiSubWindow QRadioButton { color:palette(window-text); }
        QMdiSubWindow QCheckBox:disabled, QMdiSubWindow QRadioButton:disabled, QMdiSubWindow QLabel:disabled {
            color:palette(placeholder-text);
        }
        QFrame#processActions { border-top:1px solid palette(mid); }
        QLabel#processState { color:palette(placeholder-text); }
        QPlainTextEdit { background:palette(base); color:palette(text); border:0; }
        QScrollArea { background:transparent; border:0; }
        QTabWidget::pane { border:1px solid palette(mid); background:palette(window); border-radius:5px; }
        QTabBar::tab {
            background:palette(button); color:palette(window-text); padding:6px 11px; border:1px solid palette(mid);
            border-top-left-radius:5px; border-top-right-radius:5px; margin-right:2px;
        }
        QTabBar::tab:selected { background:palette(window); border-top-color:palette(link); }
        QTabBar::tab:hover:!selected { background:palette(midlight); }
        QListWidget#containerList, QListWidget#containerResults, QTableWidget, QTableView {
            background:palette(base); alternate-background-color:palette(alternate-base); color:palette(text);
            border:1px solid palette(mid); border-radius:5px; gridline-color:palette(mid);
        }
        QListWidget#containerList::item:selected, QListWidget#containerResults::item:selected,
        QTableWidget::item:selected, QTableView::item:selected {
            background:palette(highlight); color:palette(highlighted-text);
        }
        QHeaderView::section {
            background:palette(button); color:palette(button-text); padding:5px 7px; border:0;
            border-right:1px solid palette(mid); border-bottom:1px solid palette(mid);
        }
        QComboBox, QLineEdit, QAbstractSpinBox, QDateTimeEdit, QComboBox QAbstractItemView {
            background-color:palette(base); color:palette(text); border:1px solid palette(mid);
            border-radius:5px; padding:3px 7px;
            selection-background-color:palette(highlight); selection-color:palette(highlighted-text);
        }
        QComboBox:focus, QLineEdit:focus, QLineEdit#processSearch:focus, QAbstractSpinBox:focus, QDateTimeEdit:focus {
            border-color:palette(link);
        }
        QComboBox:disabled, QLineEdit:disabled, QAbstractSpinBox:disabled {
            background-color:palette(alternate-base); color:palette(placeholder-text);
        }
        QPushButton, QToolButton {
            background:palette(button); color:palette(button-text);
            border:1px solid palette(mid); border-radius:5px; padding:4px 10px;
        }
        QWidget#assetPane QToolButton { padding:3px 6px; }
        QWidget#assetPane QToolButton:checked, QPushButton#previewButton:checked, QPushButton#previewChain:checked {
            background:palette(midlight); color:palette(window-text); border-color:palette(link);
        }
        QPushButton[stackView="true"]:checked {
            background:palette(midlight); color:palette(window-text); border-color:palette(link);
        }
        QPushButton:hover, QToolButton:hover { background:palette(midlight); border-color:palette(dark); }
        QPushButton:focus, QToolButton:focus { border-color:palette(link); }
        QPushButton:pressed, QToolButton:pressed { background:palette(alternate-base); }
        QPushButton:disabled, QToolButton:disabled {
            background:palette(button); color:palette(placeholder-text); border-color:palette(mid);
        }
        QToolButton#processDrag {
            padding:4px 10px; background:palette(button); color:palette(link);
            border:1px solid palette(mid); border-radius:5px; font-weight:600;
        }
        QToolButton#processDrag:hover { background:palette(midlight); border-color:palette(link); }
        QToolButton#processDrag:disabled { color:palette(placeholder-text); }
        QToolButton#advancedToggle {
            background:transparent; border:0; color:palette(link); padding:4px 2px; font-weight:600; text-align:left;
        }
        QToolButton#advancedToggle:hover { color:palette(window-text); }
        QSlider::groove:horizontal { height:4px; background:palette(mid); border-radius:2px; }
        QSlider::sub-page:horizontal { background:palette(link); border-radius:2px; }
        QSlider::handle:horizontal {
            width:12px; height:12px; margin:-4px 0; border-radius:6px;
            background:palette(window-text); border:1px solid palette(mid);
        }
        QSlider::handle:horizontal:hover { border-color:palette(link); }
        QScrollBar:vertical { width:11px; margin:0; background:transparent; }
        QScrollBar:horizontal { height:11px; margin:0; background:transparent; }
        QScrollBar::handle {
            background:palette(dark); border:2px solid palette(window); border-radius:5px;
            min-height:22px; min-width:22px;
        }
        QScrollBar::add-line, QScrollBar::sub-line { width:0; height:0; }
        QScrollBar::add-page, QScrollBar::sub-page { background:transparent; }
        QProgressBar {
            background:palette(base); border:1px solid palette(mid); border-radius:4px; text-align:center;
            color:palette(text); min-height:16px;
        }
        QProgressBar::chunk { background:palette(link); border-radius:3px; }
        QToolTip {
            background:palette(tooltip-base); color:palette(tooltip-text); border:1px solid palette(mid); padding:4px 6px;
        }
        QSplitter::handle { background:palette(mid); }
    )");
    app.setStyleSheet(style);
}

QPalette workspacePalette(WorkspaceTheme theme) {
    const bool light = theme == WorkspaceTheme::Light;
    const auto color = [light](const char* darkColor, const char* lightColor) {
        return QColor(light ? lightColor : darkColor);
    };
    QPalette palette;
    const auto ink = color("#f0ebea","#26232a");
    const auto muted = color("#aea6ac","#635b65");
    palette.setColor(QPalette::Window,color("#211f24","#f8f5f1"));
    palette.setColor(QPalette::WindowText,ink);
    palette.setColor(QPalette::Base,color("#19181c","#fffcf8"));
    palette.setColor(QPalette::AlternateBase,color("#151419","#ede8e4"));
    palette.setColor(QPalette::Text,ink);
    palette.setColor(QPalette::Button,color("#2a272e","#eee9e5"));
    palette.setColor(QPalette::ButtonText,ink);
    palette.setColor(QPalette::Highlight,color("#eeb48f","#95482e"));
    palette.setColor(QPalette::HighlightedText,color("#291b17","#fffaf5"));
    palette.setColor(QPalette::PlaceholderText,muted);
    palette.setColor(QPalette::Link,color("#eab08e","#9e4c33"));
    palette.setColor(QPalette::LinkVisited,color("#c8acdf","#75538a"));
    palette.setColor(QPalette::ToolTipBase,color("#27242b","#312b34"));
    palette.setColor(QPalette::ToolTipText,Qt::white);
    palette.setColor(QPalette::Light,color("#434049","#fffdfa"));
    palette.setColor(QPalette::Midlight,color("#362e35","#eadfd8"));
    palette.setColor(QPalette::Mid,color("#3b363f","#d8ccc6"));
    palette.setColor(QPalette::Dark,color("#67606c","#a69aa3"));
    palette.setColor(QPalette::Shadow,color("#131115","#3a333d"));
    palette.setColor(QPalette::BrightText,Qt::white);
    for (const auto role : {QPalette::WindowText,QPalette::Text,QPalette::ButtonText,QPalette::PlaceholderText})
        palette.setColor(QPalette::Disabled,role,muted);
    palette.setColor(QPalette::Disabled,QPalette::Button,color("#252229","#eee9e5"));
    palette.setColor(QPalette::Disabled,QPalette::Base,color("#1d1b20","#f1ebe7"));
    return palette;
}
}

WorkspaceTheme currentWorkspaceTheme() {
    return activeTheme;
}

int automaticWorkspaceFontPixels(QSize available) {
    if (available.isEmpty())
        return 14;
    // Qt already expresses screen geometry in device-independent pixels.
    const int room = qMin(available.height(), available.width()*2/3);
    return qBound(13,13+(room-600)/200,18);
}

void initializeWorkspaceAppearance(QApplication& app, WorkspaceTheme theme) {
    app.setWindowIcon(workspaceIcon());
    app.setStyle(new WorkspaceStyle);
    applyWorkspaceTheme(app,theme);
}

void applyWorkspaceTheme(QApplication& app, WorkspaceTheme theme) {
    activeTheme = theme;
    app.setPalette(workspacePalette(theme));
    refreshWorkspaceStyle(app);
}

void applyWorkspaceFont(QApplication& app, const QFont& font) {
    if (app.font() == font)
        return;
    app.setFont(font);
    refreshWorkspaceStyle(app);
}
