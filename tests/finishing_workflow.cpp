#include "asset_input.h"
#include "core.h"
#include "image_view.h"
#include "parameter_control.h"
#include "workspace.h"
#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QPushButton>
#include <QListWidget>
#include <QtTest/QTest>
#include <cmath>
#include <stdexcept>

namespace {
void check(bool ok,const char* message){
    if(!ok)throw std::runtime_error(message);
}

template<class T>
T* control(QObject& owner,const char* name){
    auto* result=owner.findChild<T*>(name);
    if(!result)throw std::runtime_error(std::string("Missing finishing control: ")+name);
    return result;
}

bool nearColor(const QColor& a,const QColor& b){
    return qAbs(a.red()-b.red())<=1&&qAbs(a.green()-b.green())<=1&&qAbs(a.blue()-b.blue())<=1;
}
}

void checkImageFinishing(Workspace& host,const QDir& dir,const QString& source){
    host.resize(1024,680);
    host.show();
    host.openAsset(source);
    auto* action=control<QAction>(host,"openFinishing");
    check(action->isEnabled(),"Finishing action unavailable for an open still");
    action->trigger();
    auto* editor=control<QMdiSubWindow>(host,"finishingWindow");
    auto* input=control<AssetInput>(*editor,"input");
    auto* preview=control<QMdiSubWindow>(*editor,"finishingPreview");
    auto* picture=dynamic_cast<ImageView*>(control<QWidget>(*preview,"previewPicture"));
    check(picture&&input->path()==source,"Finishing did not bind the selected image");
    auto* list=control<QListWidget>(*editor,"recipeSteps");
    auto* detail=control<QDoubleSpinBox>(*editor,"value_layer-1");
    detail->setValue(27.5);
    list->item(0)->setCheckState(Qt::Unchecked);

    const QImage original(source);
    const auto before=original.pixelColor(0,0);
    auto loaded=[&]{return preview->property("loaded").toBool()&&!picture->currentFrame().isNull();};
    auto sample=[&]{return picture->currentFrame().pixelColor(0,0);};
    check(QTest::qWaitFor([&]{return loaded()&&nearColor(sample(),before);},10000),
          "Disabling all stages did not restore the source preview");
    for(const auto* name:{"value_layer-2","value_layer-6"}){
        const auto* box=control<QDoubleSpinBox>(*editor,name);
        check(box->height()>=box->fontMetrics().height(),
              "Compact finishing layout clipped the numeric wavelet controls");
    }
    check(host.openLibraryTool(*findTool("stretch"),source)==editor,"Tree created a new editor");
    control<QDoubleSpinBox>(*editor,"value_mid")->setValue(.24);
    check(QTest::qWaitFor([&]{return loaded()&&sample().green()>before.green()+15;},10000),
          "Midtone edit did not update the inline image");
    const auto tone=sample();
    host.openLibraryTool(*findTool("menu-saturation"),source);
    control<QDoubleSpinBox>(*editor,"value_saturation")->setValue(0.);
    const auto luma=qRound(.2126*tone.red()+.7152*tone.green()+.0722*tone.blue());
    const QColor gray(luma,luma,luma);
    check(QTest::qWaitFor([&]{return loaded()&&nearColor(sample(),gray);},10000),
          "Desaturation did not consume the adjusted midtones");
    const auto finishedColor=sample();
    auto* compare=control<QCheckBox>(*preview,"compareOriginal");
    check(compare->isVisibleTo(editor),"Original comparison is inaccessible in the editor");
    compare->setChecked(true);
    // Sample opposite sides of the displayed split inside the image, away from its divider.
    check(QTest::qWaitFor([&]{
        if(!loaded())return false;
        const auto frame=picture->grab().toImage();
        const auto visible=picture->imageRect().intersected(picture->rect().toRectF());
        const auto point=[&](double fraction){
            return (frame.devicePixelRatio()*QPointF(visible.left()+fraction*visible.width(),visible.center().y())).toPoint();
        };
        return nearColor(frame.pixelColor(point(.25)),before)&&nearColor(frame.pixelColor(point(.75)),finishedColor);
    },10000),"Original/result split did not display both images");
    compare->setChecked(false);

    const QRect region(4,5,16,12);
    picture->regionSelected(region);
    auto* roi=control<QCheckBox>(*preview,"previewRoi");
    check(roi->isEnabled(),"ROI preview unavailable after selecting a region");
    roi->setChecked(true);
    check(QTest::qWaitFor([&]{return loaded()&&picture->currentFrame().size()==original.size()&&nearColor(picture->currentFrame().pixelColor(region.center()),finishedColor)&&nearColor(sample(),before);},10000),
          "ROI preview did not render the selected region");

    auto* apply=control<QPushButton>(*editor,"applyFinishing");
    check(apply->isEnabled(),"Ready finishing recipe cannot be applied");
    apply->click();
    check(QTest::qWaitFor([&]{return host.assets().size()==2;},20000),"Applying edits did not publish a result");
    auto results=host.assets();
    results.removeAll(source);
    check(results.size()==1&&input->path()==source,"Publishing the result rebound or replaced the input");
    const auto output=sms::readImage(results.first().toStdWString());
    check(QSize(output.w,output.h)==original.size()&&output.c==3,"Full-image processing used the preview crop");
    const auto corner=[&](int x,int y){
        return QColor(qRound(255*output.at(x,y,0)),qRound(255*output.at(x,y,1)),qRound(255*output.at(x,y,2)));
    };
    check(nearColor(corner(0,0),finishedColor)&&nearColor(corner(output.w-1,output.h-1),finishedColor),
          "Full-size processing disagrees with the displayed recipe");
    check(QImage(source)==original,"Finishing changed the source file");

    const auto session=dir.filePath("finishing.ppworkspace");
    QString message;
    check(host.saveWorkspace(session,message),"Could not save the finishing workspace");
    ProcessingSession restoredStorage(dir.filePath("finishing-restore.ini")); Workspace restored(restoredStorage);
    restored.resultsDir=dir.filePath("mono-results");
    restored.show();
    check(restored.loadWorkspace(session,message),"Could not reload the finishing workspace");
    auto* restoredEditor=control<QMdiSubWindow>(restored,"finishingWindow");
    auto* restoredList=control<QListWidget>(*restoredEditor,"recipeSteps");
    check(control<AssetInput>(*restoredEditor,"input")->path()==source&&restoredList->count()==3&&
          restoredList->item(0)->checkState()==Qt::Unchecked&&restoredList->item(1)->checkState()==Qt::Checked&&restoredList->item(2)->checkState()==Qt::Checked,
          "Restore lost step order or bypass state");
    restoredList->setCurrentRow(0);
    check(control<QDoubleSpinBox>(*restoredEditor,"value_layer-1")->value()==27.5,"Bypassed parameter lost");
    auto* restoredPreview=control<QMdiSubWindow>(*restoredEditor,"finishingPreview");
    auto* restoredView=dynamic_cast<ImageView*>(control<QWidget>(*restoredPreview,"previewPicture"));
    check(QTest::qWaitFor([&]{return restoredPreview->property("loaded").toBool()&&restoredView&&
                                nearColor(restoredView->currentFrame().pixelColor(0,0),finishedColor);},10000),
          "Restored recipe did not reproduce the adjusted image");
    auto* save=control<QPushButton>(*restoredEditor,"exportFinishing");
    check(save->isEnabled()&&restoredEditor->property("exportPath").toString()==results.first(),
          "Restoring the editor did not restore its finished export");
    restoredList->setCurrentRow(1);control<QDoubleSpinBox>(*restoredEditor,"value_mid")->setValue(.38);
    check(!save->isEnabled()&&restoredEditor->property("exportPath").toString().isEmpty(),
          "Editing the restored recipe left a stale result available for export");

    // A source chosen in the editor need not have an asset window. Channel detection
    // therefore finishes asynchronously, including when this editor is restored.
    const auto mono=dir.filePath("luminance.fits");
    sms::writeFits(mono.toStdWString(),sms::Image(24,18,1,.3f));
    control<AssetInput>(*restoredEditor,"input")->setPath(mono,true);

    check(QTest::qWaitFor([&]{return !(restoredList->item(2)->flags()&Qt::ItemIsEnabled)&&restoredPreview->property("loaded").toBool();},10000),
          "Single-channel input retained RGB processing");
    control<QPushButton>(*restoredEditor,"applyFinishing")->click();
    check(QTest::qWaitFor([&]{return save->isEnabled();},10000),"Monochrome finishing did not publish a result");
    const auto monoOutput=restoredEditor->property("exportPath").toString();
    check(sms::readImage(monoOutput.toStdWString()).c==1,"Finishing changed monochrome channel count");
    const auto monoSession=dir.filePath("mono.ppworkspace");
    check(restored.saveWorkspace(monoSession,message),"Could not save the monochrome workspace");
    ProcessingSession reopenedStorage(dir.filePath("mono-restore.ini")); Workspace reopened(reopenedStorage);
    reopened.show();
    check(reopened.loadWorkspace(monoSession,message),"Could not restore the monochrome workspace");
    auto* monoEditor=control<QMdiSubWindow>(reopened,"finishingWindow");
    const auto* monoList=control<QListWidget>(*monoEditor,"recipeSteps");
    check(QTest::qWaitFor([&]{return !(monoList->item(2)->flags()&Qt::ItemIsEnabled);},10000),
          "Restored monochrome input never completed channel detection");
    check(control<QPushButton>(*monoEditor,"exportFinishing")->isEnabled()&&
          monoEditor->property("exportPath").toString()==monoOutput,
          "Channel detection discarded the saved monochrome export");
}

void checkStackToFinishing(Workspace& host,QMdiSubWindow* window){
    auto* area=window->mdiArea();
    check(window->property("stackWorkspace").toBool(),"Bayer stacking workspace is missing");
    auto* handoff=control<QPushButton>(*window,"finishStackResult");
    auto* result=control<QPushButton>(*window,"stackResultView");
    const auto output=result->property("path").toString();
    check(isImage(output)&&handoff->isVisibleTo(window)&&handoff->isEnabled(),
          "Completed Bayer stack has no handoff to image finishing");
    // Activate a different image so a lost handoff cannot pass via the global selection.
    for(const auto& path:host.assets())if(isImage(path)&&path!=output){
        host.openAsset(path);
        break;
    }
    check(host.selectedAsset()!=output,"Handoff test requires a second stack result");
    handoff->click();
    auto* editor=control<QMdiSubWindow>(host,"finishingWindow");
    check(control<AssetInput>(*editor,"input")->path()==output,"Finishing opened the wrong stack result");
    auto* revisit=control<QAction>(*editor,"revisitAlignment");check(revisit->isEnabled(),"Missing stack source action");
    revisit->trigger();auto* origin=area->activeSubWindow();
    check(origin!=window&&origin->property("stackWorkspace").toBool()&&control<AssetInput>(*origin,"input")->path()==control<AssetInput>(*window,"input")->path(),
          "AP revisit lost the original script and science sequence");
    auto* ap=control<QWidget>(*origin,"stackAlignmentView");
    const auto reference=QFileInfo(output).dir().filePath("reference.tif");
    check(QTest::qWaitFor([&]{return ap->property("loaded").toBool();},10000)&&
          QFileInfo(ap->property("apReference").toString())==QFileInfo(reference),"Missing original AP reference");
}
