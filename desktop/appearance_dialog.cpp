#include "appearance_dialog.h"
#include "appearance.h"
#include "tool_icon_dialog.h"
#include <QtWidgets>

bool editAppearance(QWidget* parent,AppearanceManager& manager,ToolIconRegistry& registry){
    QDialog dialog(parent);dialog.setObjectName("appearanceDialog");dialog.setWindowTitle("个性化外观");
    const auto initial=manager.current();auto draft=initial;
    auto* layout=new QVBoxLayout(&dialog);auto* tabs=new QTabWidget;
    layout->addWidget(tabs,1);
    auto page=[&](const QString& title){
        auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);
        auto* content=new QWidget;scroll->setWidget(content);
        auto* col=new QVBoxLayout(content);col->setSpacing(12);col->setContentsMargins(14,14,14,14);
        tabs->addTab(scroll,title);return col;
    };
    auto* theme=page("主题与配色");auto* sizes=page("字体与界面比例");
    auto* cards=new QHBoxLayout;theme->addLayout(cards);
    auto* status=new QLabel;theme->addWidget(status);
    auto* grid=new QGridLayout;grid->setVerticalSpacing(8);theme->addLayout(grid);
    auto* contrast=new QLabel;contrast->setWordWrap(true);
    auto* improve=new QPushButton("自动改善");improve->setObjectName("improveContrast");
    auto* check=new QHBoxLayout;check->addWidget(contrast,1);check->addWidget(improve);theme->addLayout(check);
    auto* files=new QHBoxLayout;theme->addLayout(files);
    auto* importTheme=new QPushButton("导入配色…");importTheme->setObjectName("importTheme");
    auto* exportTheme=new QPushButton("导出配色…");exportTheme->setObjectName("exportTheme");
    auto* reset=new QPushButton("恢复预设配色");reset->setObjectName("resetTheme");
    for(auto* button:{importTheme,exportTheme,reset})files->addWidget(button);
    theme->addStretch();
    auto* font=new QComboBox;font->setObjectName("appearanceFont");font->addItem("跟随系统");
    font->addItems(QFontDatabase::families());font->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    font->setMinimumContentsLength(16);
    auto* fontSize=new QDoubleSpinBox;fontSize->setObjectName("appearanceFontSize");
    fontSize->setRange(8,18);fontSize->setSingleStep(.5);fontSize->setDecimals(1);fontSize->setSuffix(" pt");
    auto* slider=new QSlider(Qt::Horizontal);slider->setRange(16,36);slider->setObjectName("appearanceSlider");
    auto* sizeLine=new QHBoxLayout;sizeLine->addWidget(slider,1);sizeLine->addWidget(fontSize);
    auto* density=new QComboBox;density->setObjectName("appearanceDensity");density->addItems({"紧凑","标准","宽松"});
    auto* iconSize=new QComboBox;iconSize->setObjectName("appearanceIconSize");
    iconSize->addItems({"小    32 / 18 px","中    40 / 22 px","大    52 / 28 px"});
    auto* form=new QFormLayout;form->setVerticalSpacing(14);
    form->addRow("界面字体",font);form->addRow("字号",sizeLine);form->addRow("界面密度",density);form->addRow("桌面 / 程序库",iconSize);
    sizes->addLayout(form);
    auto* sample=new QGroupBox("显示样例");auto* sampleRow=new QVBoxLayout(sample);
    sampleRow->addWidget(new QLabel("木星 · Jupiter   2024 × 2024   1.25×"));
    auto* line=new QLineEdit("亮度曲线    0.125 → 0.320");line->setReadOnly(true);sampleRow->addWidget(line);
    sizes->addWidget(sample);sizes->addStretch();
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    auto* ok=buttons->button(QDialogButtonBox::Ok);ok->setText("确定");ok->setObjectName("appearanceConfirm");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    auto* icons=buttons->addButton("管理全局图标…",QDialogButtonBox::ActionRole);
    icons->setObjectName("manageIcons");icons->setToolTip("全局图标单独保存");
    QObject::connect(icons,&QPushButton::clicked,&dialog,[&]{manageToolIcons(&dialog,registry);});
    layout->addWidget(buttons);
    QMap<QString,QPushButton*> presets,swatches;
    bool syncing=false;
    auto update=[&]{
        syncing=true;
        for(auto it=presets.begin();it!=presets.end();++it)
            it.value()->setChecked(it.key()==(draft.custom?"custom":draft.preset));
        status->setText((draft.custom?"自定义 · 基于":"当前配色 · ")+presets.value(draft.preset)->text());
        for(auto it=swatches.begin();it!=swatches.end();++it){
            const auto color=draft.colors[it.key()];
            QPixmap px(52,32);px.fill(color);px.setDevicePixelRatio(2);
            it.value()->setIcon(QIcon(px));it.value()->setIconSize({26,16});
            it.value()->setText(color.name().toUpper());
        }
        bool low=false;
        for(auto key:{"inputBg","panelBg","deskBg","windowBg"})
            low|=appearanceContrast(draft.colors["textColor"],draft.colors[key])<4.5;
        contrast->setText(low?"正文与部分背景对比度偏低。":"颜色仅影响工作台，原图和导出保持不变。");
        improve->setVisible(low);
        font->setCurrentIndex(qMax(0,font->findText(draft.fontFamily)));
        fontSize->setValue(draft.fontSizePt);slider->setValue(qRound(draft.fontSizePt*2));
        density->setCurrentIndex(draft.density);iconSize->setCurrentIndex(draft.iconScale);
        syncing=false;
    };
    QTimer debounce;debounce.setSingleShot(true);
    auto showDraft=[&]{
        debounce.stop();update();QString error;manager.apply(draft,false,error);
    };
    QObject::connect(&debounce,&QTimer::timeout,&dialog,showDraft);
    auto preset=[&](QString key,QString title,QString object){
        auto* button=new QPushButton(title);button->setObjectName(object);button->setCheckable(true);
        button->setMinimumHeight(40);presets[key]=button;cards->addWidget(button);
        const auto colors=[&]{
            if(key=="custom")return manager.savedCustom()->colors;
            AppearanceSettings s;s.setPreset(key);return s.colors;
        }();
        QPixmap chip(32,32);chip.setDevicePixelRatio(2);chip.fill(colors["panelBg"]);
        QPainter p(&chip);p.setPen(Qt::NoPen);p.setBrush(colors["textColor"]);p.drawEllipse(3,3,10,10);p.end();
        button->setIcon(QIcon(chip));
        QObject::connect(button,&QPushButton::clicked,&dialog,[&,key]{
            if(key=="custom"){draft.colors=manager.savedCustom()->colors;draft.preset=manager.savedCustom()->preset;draft.custom=true;}
            else draft.setPreset(key);
            showDraft();
        });
    };
    preset("dark","深色工作台","presetDark");preset("light","浅色高对比","presetLight");preset("night","天文夜视暗红","presetNight");
    if(manager.savedCustom())preset("custom","自定义","presetCustom");
    int i=0;
    for(const auto& item:QList<QPair<QString,QString>>{{"windowBg","主窗口"},{"panelBg","面板"},{"inputBg","输入区"},{"deskBg","桌面"},
            {"textColor","正文"},{"mutedTextColor","次要文字"},{"accentColor","强调色"},{"borderColor","边框"}}){
        const auto key=item.first;auto* color=new QPushButton;
        color->setObjectName("color_"+key);color->setAccessibleName(item.second);swatches[key]=color;
        grid->addWidget(new QLabel(item.second),i/2,2*(i%2));grid->addWidget(color,i/2,2*(i%2)+1);++i;
        QObject::connect(color,&QPushButton::clicked,&dialog,[&,key]{
            const auto selected=QColorDialog::getColor(draft.colors[key],&dialog,"选择颜色",QColorDialog::DontUseNativeDialog);
            if(selected.isValid()){draft.custom=true;draft.colors[key]=selected;showDraft();}
        });
    }
    QObject::connect(improve,&QPushButton::clicked,&dialog,[&]{
        auto& c=draft.colors;
        c["textColor"]=readableInk(c["textColor"],c["panelBg"]);
        c["mutedTextColor"]=readableInk(c["mutedTextColor"],c["panelBg"]);
        for(auto key:{"inputBg","windowBg","deskBg"})
            if(appearanceContrast(c["textColor"],c[key])<4.5)c[key]=c["panelBg"];
        draft.custom=true;showDraft();
    });
    QObject::connect(reset,&QPushButton::clicked,&dialog,[&]{draft.setPreset(draft.preset);showDraft();});
    QObject::connect(importTheme,&QPushButton::clicked,&dialog,[&]{
        const auto path=QFileDialog::getOpenFileName(&dialog,"导入配色",{},"工作台配色 (*.pptheme.json)");
        if(path.isEmpty())return;
        QString error;
        if(loadThemeFile(path,draft,error))showDraft();else QMessageBox::warning(&dialog,"导入配色",error);
    });
    QObject::connect(exportTheme,&QPushButton::clicked,&dialog,[&]{
        auto path=QFileDialog::getSaveFileName(&dialog,"导出配色","PlanetProcessing.pptheme.json","工作台配色 (*.pptheme.json)");
        if(path.isEmpty())return;
        if(!path.endsWith(".pptheme.json",Qt::CaseInsensitive))path+=".pptheme.json";
        QString error;if(!saveThemeFile(path,draft,error))QMessageBox::warning(&dialog,"导出配色",error);
    });
    QObject::connect(font,&QComboBox::currentIndexChanged,&dialog,[&](int index){
        if(!syncing){draft.fontFamily=index?font->itemText(index):QString();showDraft();}
    });
    QObject::connect(fontSize,&QDoubleSpinBox::valueChanged,&dialog,[&](double value){
        if(syncing)return;
        draft.fontSizePt=std::round(value*2)/2;QSignalBlocker guard(slider);slider->setValue(qRound(draft.fontSizePt*2));
        if(slider->isSliderDown())debounce.start(40);else showDraft();
    });
    QObject::connect(slider,&QSlider::valueChanged,&dialog,[&](int value){if(!syncing)fontSize->setValue(value*.5);});
    QObject::connect(slider,&QSlider::sliderReleased,&dialog,showDraft);
    QObject::connect(density,&QComboBox::currentIndexChanged,&dialog,[&](int value){if(!syncing){draft.density=value;showDraft();}});
    QObject::connect(iconSize,&QComboBox::currentIndexChanged,&dialog,[&](int value){if(!syncing){draft.iconScale=value;showDraft();}});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
        QString error;debounce.stop();
        if(manager.apply(draft,true,error))dialog.accept();else QMessageBox::warning(&dialog,"保存外观",error);
    });
    update();dialog.resize(590,480);
    const bool accepted=dialog.exec()==QDialog::Accepted;
    if(!accepted){QString error;manager.apply(initial,false,error);}
    return accepted;
}
