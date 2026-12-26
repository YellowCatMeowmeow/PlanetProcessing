#include "workspace.h"
#include <QtWidgets>
#include <stdexcept>
#include "appearance_dialog.h"
#include "tool_icon_registry.h"
#include "tool_artwork.h"
#include "catalog_consolidation.h"
#include "tool_icon_dialog.h"
#include "workspace_paths.h"

static void require(bool value,const char* reason){
    if(!value)throw std::runtime_error(reason);
}
static void capture(QWidget* widget,const QString& name){
    const auto root=qEnvironmentVariable("PP_UI_ARTIFACTS");
    if(!root.isEmpty()&&QDir(root).exists())widget->grab().save(QDir(root).filePath(name+".png"));
}
void checkAppearance(Workspace& host,const QDir& dir){
    host.show();QApplication::processEvents();
    auto* manager=host.findChild<AppearanceManager*>();
    auto* desk=host.findChild<QMdiArea*>();
    auto* menu=host.findChild<QAction*>("openAppearanceDialog");
    auto* tree=host.findChild<QTreeWidget*>("processLibrary");
    const auto config=dir.filePath("appearance.json");
    require(manager&&desk&&menu&&tree,"appearance entry points");
    const auto original=manager->current();
    const auto before=desk->background().color();
    const auto font=qApp->font();
    auto* tool=host.openTool(*findTool("wavelet"));
    const auto geometry=tool->geometry();
    bool changed=false,oversize=false;
    QTimer::singleShot(0,&host,[&]{
        auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if(!dialog)return;
        dialog->findChild<QPushButton*>("presetNight")->click();
        QApplication::processEvents();
        capture(dialog,"night");
        dialog->findChild<QTabWidget*>()->setCurrentIndex(1);
        changed=desk->background().color()==QColor("#0a0203")&&currentWorkspaceTheme()==WorkspaceTheme::Dark;
        dialog->findChild<QDoubleSpinBox*>("appearanceFontSize")->setValue(18);
        dialog->findChild<QComboBox*>("appearanceDensity")->setCurrentIndex(2);
        dialog->findChild<QComboBox*>("appearanceIconSize")->setCurrentIndex(2);
        QApplication::processEvents();
        QApplication::processEvents();
        capture(dialog,"large-font");
        capture(tool,"tool-large");
        auto* run=tool->findChild<QPushButton*>("run");
        oversize=tree->iconSize()==QSize(28,28)&&qApp->font().pointSizeF()==18&&run->font().pointSizeF()==18&&run->isVisible()
            &&tool->widget()->rect().contains(run->mapTo(tool->widget(),run->rect().center()));
        dialog->reject();
    });
    menu->trigger();QApplication::processEvents();
    require(changed&&oversize,"night theme or large-font preview not applied");
    require(manager->current()==original&&desk->background().color()==before&&qApp->font()==font&&
        tool->findChild<QPushButton*>("run")->font().pointSizeF()==font.pointSizeF()&&
        geometry==tool->geometry()&&!QFileInfo::exists(config),"appearance rollback wrote settings or changed layout");
    QString error;
    auto custom=original;custom.setPreset("night");custom.custom=true;
    custom.colors["deskBg"]=QColor("#42171d");custom.fontSizePt=11.5;custom.iconScale=0;custom.density=0;
    const auto theme=dir.filePath("night.pptheme.json");
    require(saveThemeFile(theme,custom,error),"write theme");
    AppearanceSettings imported;
    require(loadThemeFile(theme,imported,error)&&imported==custom,"theme round trip");
    require(writeWorkspaceFile(theme,R"({"version":1,"colors":{"deskBg":"junk"}})",error)
        &&!loadThemeFile(theme,imported,error),"invalid theme accepted");
    require(manager->apply(custom,true,error),"save custom appearance");
    host.findChild<QAction*>("themeLight")->trigger();
    require(manager->current().preset=="light"&&manager->savedCustom()==custom,"custom theme lost after toggle");
    require(manager->apply(custom,true,error),"save appearance again");
    Workspace restored(dir.filePath("settings.ini"));
    require(restored.findChild<AppearanceManager*>()->current()==custom&&
        restored.findChild<QMdiArea*>()->background().color()==QColor("#42171d"),"appearance not restored");
    const QDir other(dir.filePath("other"));
    QSettings legacy(other.filePath("settings.ini"),QSettings::IniFormat);
    legacy.setValue("appearance/theme","light");legacy.setValue("pins",QVariantList{});legacy.sync();
    Workspace clean(legacy.fileName());
    require(clean.findChild<AppearanceManager*>()->current().preset=="light"&&
        clean.findChildren<QToolButton*>(QRegularExpression("^desktopShortcut-")).isEmpty(),"legacy theme or empty pins");
    require(workspaceResource(&clean,"solar_gradients.json")==other.filePath("solar_gradients.json")&&
        workspaceResource(&host,"solar_gradients.json")==dir.filePath("solar_gradients.json"),"configuration isolation");
}

// Render through the same registry as the library. Exercise both palettes independently
// of the test machine's current theme and keep legacy ids resolvable in saved projects.
static void checkBuiltinArtwork(ToolIconRegistry& registry){
    const auto tools=containerTools()+scriptTools()+catalog()+observingTools()+
        QVector<Tool>{ephemerisTool(),ephemerisTableTool(),*findTool("layer-recipe")};
    QMap<QString,QList<Tool>> groups;
    QStringList order;
    QHash<QByteArray,QString> seen;
    for(const auto& t:tools){
        const bool legacy=isCompatibilityTool(t.id);
        for(bool night:{false,true}){
            QImage proof(48,48,QImage::Format_ARGB32_Premultiplied);proof.fill(Qt::transparent);
            QPainter p(&proof);p.setRenderHint(QPainter::Antialiasing);
            if(!paintToolArtwork(p,t.id,QColor(night?"#dd6464":"#87bdef"),night))
                throw std::runtime_error(("Missing artwork for "+t.id).toStdString());
            p.end();
            if(night)for(int y=0;y<48;++y)for(int x=0;x<48;++x){
                const auto c=proof.pixelColor(x,y);
                if(c.alpha()>150)require(c.red()>=c.green()&&c.red()>=c.blue(),"non-red night icon");
            }
        }
        for(int size:{18,40}){
            const auto pix=registry.preview(t,{}).pixmap(QSize(size,size),1.).toImage();
            require(pix.size()==QSize(size,size)&&pix.pixelColor(size/2,size/2).alpha()>200,"bad icon size or blank centre");
            if(legacy)continue;
            const QByteArray pixels(reinterpret_cast<const char*>(pix.constBits()),pix.sizeInBytes());
            if(seen.contains(pixels))throw std::runtime_error(("Duplicate artwork for "+t.id+" and "+seen.value(pixels)).toStdString());
            seen.insert(pixels,t.id);
        }
        if(!legacy){
            if(!groups.contains(t.group))order.append(t.group);
            groups[t.group].append(t);
        }
    }
    const auto root=qEnvironmentVariable("PP_UI_ARTIFACTS");
    if(root.isEmpty())return;
    constexpr int columns=5,cellW=310,cellH=60,gutter=34;
    int h=112,count=0;
    for(const auto& group:order){
        const int n=int(groups[group].size());count+=n;
        h+=48+((n+columns-1)/columns)*cellH;
    }
    QImage sheet(columns*cellW+2*gutter,h,QImage::Format_RGB32);sheet.fill(QColor("#101924"));
    QPainter p(&sheet);p.setRenderHint(QPainter::Antialiasing);
    auto font=[&](int size,bool bold){
        QFont f("Microsoft YaHei UI");f.setPixelSize(size);f.setBold(bold);p.setFont(f);
    };
    font(29,true);p.setPen(QColor("#f0f6ff"));p.drawText(gutter,54,"PlanetProcessing    /    工作台图标");
    font(17,false);p.setPen(QColor("#94b5d3"));
    p.drawText(QRect(0,23,sheet.width()-gutter,40),Qt::AlignVCenter|Qt::AlignRight,
        QString("%1 个分组     ·     %2 个程序、模式与脚本").arg(order.size()).arg(count));
    int y=82;
    for(const auto& group:order){
        font(18,true);p.setPen(QColor("#8fdcd5"));p.drawText(gutter,y+28,group);
        p.setPen(QColor("#2f4357"));p.drawLine(gutter+p.fontMetrics().horizontalAdvance(group)+20,y+21,sheet.width()-gutter,y+21);
        y+=48;int i=0;
        for(const auto& t:groups[group]){
            const int x=gutter+(i%columns)*cellW,top=y+(i/columns)*cellH;
            registry.preview(t,{}).paint(&p,QRect(x,top+2,46,46));
            p.setPen(QColor("#e0eaf7"));font(16,false);
            if(p.fontMetrics().horizontalAdvance(t.name)>cellW-67)font(14,false);
            p.drawText(QRect(x+56,top,cellW-63,50),Qt::AlignVCenter|Qt::TextWordWrap,t.name);
            ++i;
        }
        y+=((i+columns-1)/columns)*cellH;
    }
    p.end();
    require(sheet.save(QDir(root).filePath("workbench-icons.png")),"save icon atlas");
    require(sheet.scaledToWidth(940,Qt::SmoothTransformation).save(QDir(root).filePath("icons-overview.png")),"save icon preview");
}

void checkCustomIcons(Workspace& host,const QDir& dir){
    host.show();QApplication::processEvents();
    const auto& tool=*findTool("wavelet");
    auto* registry=host.findChild<ToolIconRegistry*>();
    auto* tree=host.findChild<QTreeWidget*>("processLibrary");
    auto* form=host.openTool(tool);
    auto* handle=form->findChild<QToolButton*>("processDrag");
    QTreeWidgetItem* row=nullptr;
    for(QTreeWidgetItemIterator it(tree);*it;++it)if((*it)->data(0,Qt::UserRole)==tool.id)row=*it;
    require(registry&&row&&handle,"icon connections");
    checkBuiltinArtwork(*registry);
    const auto old=row->icon(0).cacheKey();
    capture(&host,"desktop");
    const auto previousWindow=form->windowIcon().cacheKey();
    QString error;
    QVariantMap text{{"mode","text"},{"text","☀🌙"},{"fontScale",1.2}};
    require(registry->setToolSpec(tool.id,text,error),"set Unicode icon");
    bool galleryOk=false;
    QTimer::singleShot(0,&host,[&]{
        auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if(!dialog)return;
        auto* list=dialog->findChild<QListWidget*>("iconGallery");
        auto* query=dialog->findChild<QLineEdit*>("iconSearch");
        auto* group=dialog->findChild<QComboBox*>("iconGroup");
        auto* custom=dialog->findChild<QCheckBox*>("customIconsOnly");
        if(list&&query&&custom&&group){
            const int count=list->count();
            capture(dialog,"icon-gallery");
            group->setCurrentIndex(group->findData("脚本"));
            const bool scripts=list->count()>=scriptTools().size()&&list->count()<count;
            group->setCurrentIndex(0);query->setText("solar-colorize");
            const bool solar=list->count()==1&&list->item(0)->data(Qt::UserRole)=="solar-colorize";
            query->clear();custom->setChecked(true);
            galleryOk=count>=120&&scripts&&solar&&list->count()==1&&list->item(0)->data(Qt::UserRole)==tool.id;
        }
        dialog->reject();
    });
    manageToolIcons(&host,*registry);
    require(galleryOk,"icon gallery filters or custom defaults");
    require(row->icon(0).cacheKey()!=old&&form->windowIcon().cacheKey()!=previousWindow&&
        row->icon(0).cacheKey()==handle->icon().cacheKey(),"library or open tool icon stale");
    require(!registry->setToolSpec(tool.id,{{"mode","text"},{"text","ABCDE"}},error),"accepted >4 graphemes");
    require(!registry->setToolSpec(tool.id,{{"mode","image"},{"imageFile","../A.png"}},error),"path traversal");
    host.pin(tool,{{"hfGain",45}},"月面");
    host.pin(tool,{{"hfGain",60}},"木星");
    auto pin=[](Workspace& w,const QString& name)->QToolButton*{
        for(auto* b:w.findChildren<QToolButton*>(QRegularExpression("^desktopShortcut-")))
            if(b->accessibleName()==name)return b;
        return nullptr;
    };
    auto* moon=pin(host,"月面");auto* jupiter=pin(host,"木星");
    require(moon&&jupiter,"two shortcut instances");
    auto edit=[&](QToolButton* button,const QString& label,bool accept){
        QTimer::singleShot(0,button,[=]{
            auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if(!dialog)return;
            dialog->findChild<QLineEdit*>("iconText")->setText(label);
            if(accept)capture(dialog,"editor");
            if(accept)dialog->findChild<QPushButton*>("iconConfirm")->click();
            else dialog->reject();
        });
        button->findChild<QAction*>("customizeDesktopIcon")->trigger();
    };
    edit(jupiter,"木",true);edit(jupiter,"取消",false);
    const auto stable=jupiter->icon().cacheKey();
    QImage source(400,200,QImage::Format_ARGB32);source.fill(QColor("#25ac92"));
    const auto image=dir.filePath("test-icon.png");
    require(source.save(image),"save PNG");
    const auto imageSpec=registry->importImage(ToolIconRegistry::readImage(image,error),error);
    require(!imageSpec.isEmpty()&&QFile::remove(image),"import PNG into icon store");
    const auto stored=dir.filePath("custom_icons/"+imageSpec["imageFile"].toString());
    require(QImage(stored).size()==QSize(128,64),"image not normalized");
    require(registry->setToolSpec(tool.id,imageSpec,error),"PNG icon failed");
    require(jupiter->icon().cacheKey()==stable&&moon->icon().cacheKey()==row->icon(0).cacheKey(),"global edit affected override");
    // Accept the global image as the instance image, then transfer the project without its settings directory.
    QTimer::singleShot(0,moon,[]{
        if(auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget()))
            dialog->findChild<QPushButton*>("iconConfirm")->click();
    });
    moon->findChild<QAction*>("customizeDesktopIcon")->trigger();
    const auto pixels=moon->icon().pixmap(QSize(40,40),1.5).toImage();
    require(pixels.size()==QSize(60,60)&&pixels.pixelColor(30,30)==QColor("#25ac92"),"scaled image icon");
    const auto localPixels=jupiter->icon().pixmap(48,48).toImage();
    auto project=dir.filePath("icons.ppworkspace");
    require(host.saveWorkspace(project,error),"save icon project");
    Workspace again(dir.filePath("settings.ini"));
    auto* copy=pin(again,"木星");
    require(copy&&copy->objectName()==jupiter->objectName()&&again.findChild<ToolIconRegistry*>()->specFor(tool.id)==imageSpec,
        "shortcut id or image lost across restart");
    require(registry->resetAll(error)&&registry->specFor(tool.id).isEmpty()&&jupiter->icon().cacheKey()==stable,
        "reset lost shortcut override");
    require(!row->icon(0).isNull()&&jupiter->icon().pixmap(48,48).toImage()==localPixels,"no fallback glyph or changed instance pixels");
    const QDir other(dir.filePath("other"));
    Workspace imported(other.filePath("workspace.ini"));
    require(imported.loadWorkspace(project,error),"import portable icons");
    const auto* importedMoon=pin(imported,"月面");
    require(importedMoon&&importedMoon->icon().pixmap(QSize(40,40),1.5).toImage()==pixels&&
        QFileInfo::exists(other.filePath("custom_icons/"+imageSpec["imageFile"].toString()))&&
        imported.findChild<ToolIconRegistry*>()->ids().isEmpty(),"project leaked or lost image icons");
    auto bad=registry->portable(imageSpec);bad["imageData"]="AAAA";bad["imageFile"]=QString(64,'a')+".png";
    require(registry->restore(bad).isEmpty(),"corrupt portable icon accepted");
    auto* recent=host.findChild<QListWidget*>("recentPrograms");
    require(recent&&recent->count()&&recent->item(0)->icon().cacheKey()==row->icon(0).cacheKey(),"recent icon did not refresh");
}
