
#include "workspace.h"
#include "lunar_workbench.h"
#include "roi_matrix.h"
#include "layers_dock.h"
#include "effect_controls.h"
#include "solar_layer_plan.h"
#include "solar_checkpoint.h"
#include "solar_cache_copy.h"
#include "script_workflow.h"
#include "core.h"
#include "workspace_layout.h"
#include "workspace_state.h"
#include "image_tray_dock.h"
#include "image_view.h"
#include "solar_script_panel.h"
#include "solar_frame_list.h"
#include "solar_scan.h"
#include <QtConcurrentRun>
#include "asset_input.h"
#include "process_drag.h"
#include <QtWidgets>
#include <QTest>
#include <iostream>
namespace {
void verify(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
void waitStudio(std::function<bool()> fn){
    QElapsedTimer t;t.start();while(!fn()&&t.elapsed()<20000)QTest::qWait(12);verify(fn(),"studio wait timed out");
}
void shot(QWidget& window,QString name){
    if(auto path=qEnvironmentVariable("PP_UI_ARTIFACTS");!path.isEmpty())window.grab().save(QDir(path).filePath(name+".png"));
}
void checkInputSearchExport(Workspace& host,const QDir& dir,QString a,QString b){
    const auto media=qEnvironmentVariable("PP_UX_MEDIA").split(';',Qt::SkipEmptyParts);
    if(media.size()==2){a=QDir::fromNativeSeparators(media.first());b=QDir::fromNativeSeparators(media.last());}
    FileParameter file(Field{"green","绿色",{}},[](QString path){return QFileInfo(path).fileName();});
    file.setPath(a);file.backspace();file.refreshName();file.undo();
    verify(file.path()==a&&file.toolTip()==a,"undo lost the full path behind a short file label");
    const auto quoted='"'+QDir::toNativeSeparators(b)+'"';
    file.setText(quoted);verify(file.path()==b,"quoted Windows path not recognized");
    file.setText(QUrl::fromLocalFile(a).toString());verify(file.path()==a,"file URL not recognized");

    host.openAsset(a);auto* original=host.currentDocument();
    auto* resize=host.openTool(*findTool("menu-resize"));
    auto* pin=resize->findChild<QToolButton*>("pinAssetInput");
    auto* input=resize->findChild<AssetInput*>("input");
    verify(pin&&pin->isVisible()&&pin->isEnabled()&&!pin->isChecked()&&input->path()==a,"initial input binding");
    pin->click();verify(pin->isChecked()&&input->hasHeldPath(),"pin action failed");
    auto* modes=resize->findChild<QComboBox*>("processMode");
    int next=modes->findData("panel-dimensions");verify(next>=0,"dimensions mode missing");
    modes->setCurrentIndex(next);modes->activated(next);
    QMdiSubWindow* dimensions=nullptr;
    for(auto* w:host.workspaceWindows()){
        auto* selector=w->findChild<AssetInput*>("input");
        if(selector&&selector->property("tool")=="panel-dimensions")dimensions=w;
    }
    verify(dimensions,"mode switch failed");
    input=dimensions->findChild<AssetInput*>("input");
    verify(input->hasHeldPath()&&input->document==original,"mode switch lost pinned document");
    bool retained=false;
    QTimer::singleShot(30,&host,[&]{
        auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;
        auto* edit=dialog->findChild<QLineEdit*>();auto* buttons=dialog->findChild<QDialogButtonBox*>();
        if(!edit||!buttons){dialog->reject();return;}
        const auto missing=dir.filePath("missing.tif");
        edit->setText(missing);buttons->button(QDialogButtonBox::Ok)->click();
        retained=dialog->isVisible()&&edit->text()==missing;
        edit->setText(quoted);buttons->button(QDialogButtonBox::Ok)->click();
        if(dialog->isVisible())dialog->reject();
    });
    input->findChild<QAction*>("enterAssetPath")->trigger();
    verify(retained&&input->path()==b&&input->hasHeldPath(),"path correction did not retain text and bind file");
    dimensions->close();
    auto* crop=host.openTool(*findTool("crop"),{{"crop-width",24},{"crop-height",20}});
    auto* bin=host.openTool(*findTool("menu-bin"),{{"factor",2}});
    pin=crop->findChild<QToolButton*>("pinAssetInput");pin->click();
    auto* first=crop->findChild<QPushButton*>("previewButton");
    auto* second=bin->findChild<QPushButton*>("previewButton");
    first->click();second->click();
    auto* preview=host.findChild<QMdiSubWindow*>("sharedPreview");
    auto ready=[&]{return preview&&preview->property("loaded").toBool()&&preview->property("rasterSize").toSize()==QSize(12,10);};
    waitStudio(ready);host.openAsset(b);auto* other=host.currentDocument();
    waitStudio([&]{return ready()&&host.selectedAsset()==b&&bin->findChild<AssetInput*>("input")->path()==b;});
    verify(preview->property("source")==a&&pin->isChecked(),"joint preview lost pinned input");
    shot(*crop,"ux-pinned");
    pin->click();waitStudio([&]{return ready()&&preview->property("source")==b;});
    first->click();second->click();

    auto* search=host.findChild<QLineEdit*>("processSearch");
    auto* matches=host.findChild<QListWidget*>("workspaceSearchMatches");
    auto* tree=host.findChild<QTreeWidget*>("processLibrary");
    search->setText("derotate-rgb");auto* item=tree->currentItem();
    verify(item&&item->data(0,Qt::UserRole)=="derotate-rgb","mode search");
    QTest::keyClick(search,Qt::Key_Escape);
    verify(search->text().isEmpty()&&item->data(0,Qt::UserRole)==item->data(0,Qt::UserRole+1),"clear search did not reset mode");
    search->setText("@"+QFileInfo(a).fileName());
    verify(matches->count()==1,"asset lookup");
    host.openAsset(a,false,true);auto* copy=host.currentDocument();
    waitStudio([&]{return matches->count()==2;});
    verify(copy!=original&&matches->item(0)->text()!=matches->item(1)->text(),"duplicate documents indistinguishable");
    shot(*host.findChild<QDockWidget*>("programLibraryDock"),"ux-search");
    const int row=matches->item(0)->data(Qt::UserRole+2).value<QPointer<QMdiSubWindow>>()==original?0:1;
    matches->setCurrentRow(row);QTest::keyClick(search,Qt::Key_Return);
    verify(host.currentDocument()==original,"search opened wrong copy");
    search->setText(">图像 另存");verify(matches->count()==1,"multi-word menu search");
    search->setText(">Ctrl+E");verify(matches->count()>=1,"shortcut lookup");
    search->clear();
    auto* save=host.findChild<QAction*>("exportCurrentImage");
    verify(save&&save->shortcut()==QKeySequence("Ctrl+E"),"save shortcut");
    original->setProperty("assetAlias","木星_2.753ms");
    const auto out=dir.filePath("exports");verify(dir.mkpath(out),"export directory");
    bool suggested=false,remembered=false;
    QTimer::singleShot(40,&host,[&]{
        if(auto* dialog=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())){
            auto* edit=dialog->findChild<QLineEdit*>("fileNameEdit");
            suggested=edit&&edit->text().startsWith("木星_2.753ms");
            dialog->setDirectory(out);dialog->selectNameFilter("16 位 PNG (*.png)");
            if(edit)edit->setText("木星_2.753ms.v2");
            QMetaObject::invokeMethod(dialog,"accept");
            if(dialog->isVisible())dialog->reject();
        }
    });
    save->trigger();verify(suggested,"suggested export name ignored alias");
    const auto target=QDir(out).filePath("木星_2.753ms.v2.png");
    waitStudio([&]{return QFileInfo::exists(target);});
    QImageReader reader(target);verify(reader.format()=="png"&&!reader.read().isNull(),"invalid exported image");
    QTimer::singleShot(40,&host,[&]{
        if(auto* dialog=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())){
            remembered=dialog->directory()==QDir(out)&&dialog->selectedNameFilter().contains("PNG");dialog->reject();
        }
    });
    save->trigger();verify(remembered,"export did not remember last successful settings");
    verify(QDir(out).entryList(QDir::Files|QDir::Hidden).size()==1,"export left staging files");
    pin->click();
    auto* handle=dynamic_cast<ProcessHandle*>(crop->findChild<QToolButton*>("processDrag"));
    verify(handle&&handle->isEnabled(),"crop drag handle unavailable");
    std::unique_ptr<ApplyDrop> data(handle->snapshot());
    auto* drop=dynamic_cast<ProcessDrop*>(data.get());verify(drop&&drop->run,"invalid crop snapshot");
    drop->run(other,drop->values,true);
    waitStudio([&]{return crop->property("completed").toBool();});
    verify(pin->isChecked()&&crop->findChild<AssetInput*>("input")->document==original,"one-off drag rebound pinned input");
    QFile record(QFileInfo(host.selectedAsset()).dir().filePath("process.json"));
    verify(record.open(QIODevice::ReadOnly)&&QJsonDocument::fromJson(record.readAll()).object()["input"].toString()==b,
           "drag processed wrong source");
}
QStringList exportReview(QDialog* review,const QString& csv){
    QTimer::singleShot(40,review,[csv]{
        if(auto* save=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())){
            save->selectFile(csv);QMetaObject::invokeMethod(save,"accept");
        }
    });
    review->findChild<QPushButton*>("exportSolarReview")->click();
    QFile exported(csv);verify(exported.open(QIODevice::ReadOnly),"review CSV not exported");
    if(!qEnvironmentVariable("PP_UI_ARTIFACTS").isEmpty())
        QFile::copy(csv,QDir(qEnvironmentVariable("PP_UI_ARTIFACTS")).filePath("review.csv"));
    return QString::fromUtf8(exported.readAll()).split("\r\n",Qt::SkipEmptyParts);
}
}
bool checkStudio(Workspace& host,const QDir& dir,QString mode){
    if(mode=="--observed-planet-scripts"){
        // Keep the full capture and stack archive read-only. Run the scripts against
        // a short SER excerpt and an isolated directory of time-stamped stills.
        const auto raw=qEnvironmentVariable("PP_PLANET_SER");
        const auto stills=QDir::fromNativeSeparators(qEnvironmentVariable("PP_PLANET_STACKS"));
        const auto results=QDir::fromNativeSeparators(qEnvironmentVariable("PP_UI_ARTIFACTS"));
        verify(QFileInfo(raw).isFile()&&QFileInfo(stills).isDir()&&QFileInfo(results).isDir(),"missing real script inputs");
        sms::SerReader reader(raw.toStdWString());
        const auto frameCount=qEnvironmentVariable("PP_PLANET_TEST_FRAMES","24").toUInt();
        verify(frameCount>=24&&frameCount<=reader.info.frames,"invalid excerpt length");
        std::vector<uint32_t> frames;for(uint32_t i=0;i<frameCount;++i)frames.push_back(i);
        const auto clip=dir.filePath("Jupiter.ser");reader.exportSer(clip.toStdWString(),frames);
        host.resultsDir=results;host.resize(1500,960);host.show();
        auto run=[&](const QString& id,const QString& input,const QVariantMap& values){
            auto* panel=host.openTool(*findTool(id),values,input);
            auto* selector=panel->findChild<AssetInput*>("input");
            selector->setPath(input,true);
            QTest::qWait(250);
            verify(selector->path()==input,"script input drifted before processing");
            shot(*panel,id);
            panel->findChild<QPushButton*>("run")->click();
            QElapsedTimer clock;clock.start();
            while(!panel->property("completed").toBool()&&clock.elapsed()<(frameCount>128?900000:90000)){
                QTest::qWait(40);
                if(clock.elapsed()>1000&&panel->findChild<QPushButton*>("run")->isEnabled())break;
            }
            shot(*panel,id+"-done");
            verify(panel->property("completed").toBool(),qPrintable(id+" did not complete"));
            auto output=host.selectedAsset();
            verify(QFileInfo(output).isFile()&&output!=input,"script did not select a product");
            std::cout<<id.toStdString()<<" "<<clock.elapsed()<<" ms "<<output.toStdString()<<std::endl;
            panel->close();return output;
        };
        const auto prep=run("script-preprocess",clip,{{"screen","关闭"},{"tracking","disk"},{"flip-x","启用"},{"bin-factor",2}});
        sms::SerReader prepared(prep.toStdWString());
        verify(prepared.info.frames==frameCount&&prepared.info.w==reader.info.w/2&&prepared.info.h==reader.info.h/2,"preprocessing dimensions or count");
        if(reader.info.hasTimestamps)for(uint32_t i=0;i<frameCount;++i)
            verify(prepared.timestamp(i)==reader.timestamp(i),"preprocessing changed UTC or frame order");
        const auto post=storeSteps({{findTool("unsharp"),{{"amount",.25}}}});
        const auto stack=run("script-as4",prep,{{"selection","全局排名选帧"},{"percent",25.},{"scale","1"},{"post-steps",post}});
        sms::Observation processed;
        const auto result=sms::readImage(stack.toStdWString(),&processed);
        verify(!result.empty()&&*std::max_element(result.p.begin(),result.p.end())>.01,"blank stack");
        if(reader.info.hasTimestamps){
            QDirIterator selected(results,{"*_ranked-export.ser"},QDir::Files,QDirIterator::Subdirectories);
            verify(selected.hasNext(),"missing ranked SER");
            sms::SerReader subset(selected.next().toStdWString());
            uint64_t begin=UINT64_MAX,end=0;
            for(uint32_t i=0;i<subset.info.frames;++i){
                const auto stamp=subset.timestamp(i);
                verify(sms::validUtcTicks(stamp),"selected time lost");
                begin=std::min(begin,stamp);end=std::max(end,stamp);
            }
            verify(processed.ticks==begin+(end-begin)/2,"stack TIFF lost selected UTC during sharpening");
        }
        const auto merged=run("script-derotation",stills,{{"target","Jupiter"}});
        verify(sms::readObservation(merged.toStdWString()).ticks!=0,"missing fusion UTC");
        const auto image=sms::readImage(merged.toStdWString());
        verify(image.c==3&&std::all_of(image.p.begin(),image.p.end(),[](float v){return std::isfinite(v);}),"invalid fusion pixels");
        return true;
    }
    if(mode=="--input-search-export"){
        host.resize(1460,940);host.show();QTest::qWait(15);
        checkInputSearchExport(host,dir,dir.filePath("A.png"),dir.filePath("B.png"));return true;
    }
    if(mode=="--solar-raw-check"){
        using namespace SolarScan;
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setApplicationName("PlanetProcessingRawScanTest");
        const auto path=qEnvironmentVariable("PP_SOLAR_RAW");
        verify(QFileInfo(path).isFile(),"select a SER file");
        const auto sequence=solar::loadSequence(path.toStdWString(),false);
        const int n=int(sequence.frames.size());
        verify(sequence.recording&&n>=32,"expected solar SER");
        for(int run=0;run<2;++run){
            QElapsedTimer timer;timer.start();
            auto future=QtConcurrent::run(inspectFrames,path,std::make_shared<std::atomic_int>(n/2),QString());
            future.waitForFinished();
            const auto scan=future.resultAt(future.resultCount()-1);
            verify(scan.part==Scan::Complete&&scan.frames.size()==n&&scan.problem.isEmpty(),"SER scan failed");
            verify(!run||scan.cached,"SER cache not reused");
            int valid=0,timestamps=0,clouds=0;
            for(int i=0;i<n;++i){
                const auto& s=scan.frames[i];
                verify(s.original==i+1&&!s.thumbnail.isNull()&&s.size.isValid(),"SER data out of order");
                valid+=s.disk.valid;timestamps+=s.clock>0;clouds+=s.shadow.any();
            }
            verify(!sequence.recording->info.hasTimestamps||timestamps==n,"SER timestamps lost");
            std::cout<<"SER count="<<n<<" size="<<scan.frames[0].size.width()<<"x"<<scan.frames[0].size.height()
                     <<" ms="<<timer.elapsed()<<" cache="<<scan.cached<<" disks="<<valid<<" times="<<timestamps
                     <<" flagged="<<clouds<<" pick="<<suggestedReference(scan,QBitArray(n),0,n-1,true)+1<<std::endl;
        }
        return true;
    }
    // Optional full-size real-data run. Work on a copy of an absolute-path
    // manifest in a fresh artifact folder, never beside the camera files.
    if(mode=="--solar-batch-check"){
        const auto src=qEnvironmentVariable("PP_LONG_SOLAR_LIST");
        const auto target=qEnvironmentVariable("PP_UI_ARTIFACTS");
        verify(!src.isEmpty()&&!target.isEmpty()&&QFileInfo(src).suffix()=="smslist","missing batch list or test output");
        QDir root(target);verify(root.exists()&&root.isEmpty(),"choose an empty artifact directory");
        const auto path=root.filePath("input.smslist");
        verify(QFile::copy(src,path),"copy input manifest");
        const auto count=int(solar::sequenceImagePaths(path.toStdWString()).size());
        auto op=qEnvironmentVariable("PP_SOLAR_TEST_DETAIL","rl");
        auto* filter=findTool(op);
        verify(filter&&(op=="wavelet-layers"||op=="rl"||op=="unsharp"||op=="wiener"),"invalid batch filter");
        QVariantMap args;
        if(op=="rl")args={{"psf",1.2},{"iterations",10},{"deringing","启用"},{"dark-mask","启用"}};
        else if(op=="wavelet-layers")args={{"layer-1",50},{"layer-2",20},{"layer-3",10}};
        else if(op=="wiener")args={{"strength",1.},{"psf",1.}};
        else args={{"amount",.75}};
        QVariantMap params{{"reference",qMax(1,qEnvironmentVariableIntValue("PP_SOLAR_TEST_REF"))},
            {"enable-screen","1"},{"screen-mode","auto"},{"screen-threshold",60},{"screen-require-disk","1"},
            {"enable-align","1"},{"align-mode","disk"},{"enable-photometry","1"},{"match",.85},
            {"temporal-flat",.8},{"flat-radius",3},{"flat-scale",.16},{"flat-limit",1.35},
            {"enable-detail","1"},{"detail-steps",storeSteps({{filter,args}})},
            {"enable-curve","1"},{"enable-colorize","1"},{"enable-geometry","0"},
            {"export-width",960},{"export-fps",15},{"enable-export","1"}};
        host.resize(1460,940);host.show();
        const bool haDefault=qEnvironmentVariableIntValue("PP_SOLAR_HA_DEFAULT")==1;
        if(haDefault)params.clear();
        auto* panel=host.openTool(*findTool("script-solar-timelapse"),params,path);
        auto* run=panel->findChild<QPushButton*>("run");
        verify(run&&run->isEnabled(),"batch run unavailable");
        if(qEnvironmentVariableIntValue("PP_SOLAR_PICK_CACHE")==1){
            auto* choose=panel->findChild<QPushButton*>("chooseSolarCache");
            choose->click();
            auto* dialog=panel->findChild<QDialog*>("solarCacheChoice");
            auto* test=dialog->findChild<QPushButton*>("probeSolarCache");
            waitStudio([&]{return test->isEnabled();});
            test->click();
            waitStudio([&]{return dialog->property("tested").toBool();});
            auto* table=dialog->findChild<QTableWidget*>("solarCacheTable");
            const auto row=table->currentRow();
            verify(row>=0&&table->item(row,4)->text()=="推荐","missing cache recommendation");
            const auto dest=table->item(row,0)->data(Qt::UserRole).toString();
            std::cout<<"Selected cache volume "<<QDir::toNativeSeparators(dest).left(2).toStdString()
                     <<" write="<<table->item(row,2)->text().toStdString()<<" read="<<table->item(row,3)->text().toStdString()<<std::endl;
            shot(*dialog,"cache-choice");
            dialog->findChild<QPushButton*>("useSolarCache")->click();
            verify(QDir(dest).exists()&&!dialog->isVisible(),"cache choice not applied");
            QTest::qWait(50);
            choose->click();
            auto* reopened=panel->findChild<QDialog*>("solarCacheChoice");
            verify(reopened->findChild<QTableWidget*>("solarCacheTable")->item(0,0)->data(Qt::UserRole)==dest,
                   "selected cache folder not retained");
            reopened->reject();
        }
        QElapsedTimer elapsed;elapsed.start();run->click();
        int next=15;
        while(!run->isEnabled()&&elapsed.elapsed()<3600000){
            QTest::qWait(50);
            if(elapsed.elapsed()/1000>=next){
                std::cout<<"Processing "<<count<<" frames, elapsed "<<elapsed.elapsed()/1000<<" s"<<std::endl;
                next+=30;
            }
        }
        if(!panel->property("completed").toBool()){
            shot(host,"failed");
            for(auto* label:panel->findChildren<QLabel*>())if(label->isVisible())
                std::cerr<<label->text().toUtf8().constData()<<std::endl;
            throw std::runtime_error("full solar processing failed");
        }
        QDirIterator reports(root.path(),{"*.solar.json"},QDir::Files,QDirIterator::Subdirectories);
        verify(reports.hasNext(),"missing solar result");
        QFile file(reports.next());verify(file.open(QIODevice::ReadOnly),"open result");
        const auto report=QJsonDocument::fromJson(file.readAll()).object();
        const auto frames=report["linear"].toArray(),timings=report["timings"].toArray();
        verify(!frames.isEmpty()&&frames.size()<=count&&timings.size()==3,"unexpected real-data pipeline");
        verify(report["stamp"]==solarSequenceStamp(path),"source changed during batch");
        std::cout<<"Input "<<count<<" exported "<<frames.size()<<" in "<<elapsed.elapsed()<<" ms"<<std::endl;
        std::cout<<QJsonDocument(timings).toJson(QJsonDocument::Compact).constData()<<std::endl;
        if(haDefault){
            const auto settings=report["parameters"].toObject();
            verify(settings["export-format"]=="mp4,gif,png"&&settings["export-fps"].toInt()==60&&
                   settings["export-gif-width"].toInt()==640&&settings["export-gif-mb"].toInt()==20&&
                   settings["north-mode"]=="gong"&&settings["map-adapt"]=="1","H-alpha defaults changed");
            const auto folder=QFileInfo(file).dir();
            verify(folder.exists("timelapse.mp4")&&folder.exists("animation.gif")&&
                   QFileInfo(folder.filePath("animation.gif")).size()<=20000000,"H-alpha multi-format export missing or over limit");
            QDirIterator images(folder.path(),{"*.png"},QDir::Files,QDirIterator::Subdirectories);
            int pngs=0;while(images.hasNext()){images.next();++pngs;}
            verify(pngs==frames.size(),"H-alpha PNG count differs from selected frames");
        }else if(host.findChild<QAction*>("calibrateCompute")){
            const auto stats=timings.last().toObject()["sharpening"].toArray();
            verify(stats.size()==1,"missing accelerator counters");
            const auto filterReport=stats.first().toObject();
            verify(filterReport["operation"]==op&&filterReport["cpu_calls"].toInt()+filterReport["gpu_calls"].toInt()==frames.size(),
                   "sharpening count differs from selected frame count");
        }
        return true;
    }
    if(mode=="--solar-scan"){
        using namespace SolarScan;
        const auto fine=meridianNote({{"meridian_rotated",true},{"meridian_extra_deg",-.84},
                                     {"meridian_transition",true},{"meridian_pairs",25}});
        verify(fine.contains("179.16°")&&fine.contains("25 对"),"fine meridian evidence missing");
        verify(meridianNote({{"meridian_rotated",true}}).contains("180°"),"legacy meridian note changed");
        verify(meridianNote({{"meridian_transition",true},{"meridian_pairs",0}}).contains("纹理不足"),
               "missing fallback note for ambiguous roll");
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setApplicationName("PlanetProcessingScanTest");
        const auto list=dir.filePath("scan.smslist");
        QStringList paths;
        for(int i=0;i<97;++i){
            QImage disk(180,180,QImage::Format_Grayscale8);disk.fill(0);
            for(int y=0;y<180;++y)for(int x=0;x<180;++x)
                if(std::hypot(x-90,y-90)<77)disk.scanLine(y)[x]=i==10&&x>126?77:
                    (i==61&&x>122&&y>56&&y<124)?104:155;
            const auto path=dir.filePath(QString("disk-%1.png").arg(i));
            verify(disk.save(path),"save test disk");paths.append(path);
        }
        auto write=[&](QStringList files){
            QFile output(list);verify(output.open(QIODevice::WriteOnly|QIODevice::Truncate),"write scan list");
            output.write((files.join('\n')+'\n').toUtf8());
        };
        const auto report=dir.filePath("scan.solar.json");
        auto run=[&](bool cached,int n,bool withReport=false){
            auto future=QtConcurrent::run(inspectFrames,list,std::make_shared<std::atomic_int>(61),
                                          withReport?report:QString());
            future.waitForFinished();
            const auto result=future.resultAt(future.resultCount()-1);
            verify(result.part==Scan::Complete&&result.frames.size()==n&&result.problem.isEmpty(),"scan incomplete");
            verify(result.cached==cached,"wrong cache state");
            if(!cached){
                verify(future.resultAt(0).part==Scan::Index&&future.resultAt(0).frames[0].thumbnail.isNull(),"index delayed");
                const auto first=future.resultAt(1);
                verify(first.part==Scan::Batch,"no scan progress");
                if(n>61)verify(first.offset<=61&&first.offset+first.frames.size()>61&&
                    !first.frames[61-first.offset].thumbnail.isNull(),"priority frame not decoded first");
            }
            return result;
        };
        write(paths);
        const auto fresh=run(false,97);
        for(const auto& frame:fresh.frames)
            verify(!frame.meridianTransition,"featureless disk or localized cloud caused a false flip");
        QBitArray skip(97);
        const auto pick=suggestedReference(fresh,skip,25,47,true);
        verify(pick==36,"reference tie should prefer the middle");
        skip.setBit(pick);
        verify(suggestedReference(fresh,skip,25,47,true)!=pick,"excluded reference suggested");
        verify(suggestedReference(fresh,skip,61,61,true)<0,"shadowed frame suggested");
        skip.fill(true);
        verify(suggestedReference(fresh,skip,0,96,true)<0,"suggestion outside enabled range");
        verify(fresh.frames[61].disk.valid,"synthetic disk missing");
        verify(!fresh.frames[10].reasons.isEmpty(),"strong shadow disrupting limb went unnoticed");
        verify(fresh.frames[61].shadow.count()>=3&&!fresh.frames[60].shadow.any(),"wrong local cloud overlay");
        const auto warm=run(true,97);
        verify(warm.frames[61].shadow==fresh.frames[61].shadow,"cloud mismatch on memory reuse");
        write(paths.mid(0,7));run(false,7);
        write(paths);
        QJsonObject record{{"original",62},{"flat_review",true},{"flat_peak",1.35},
                           {"flat_issue","limit"},{"flat_applied",true},{"corrected",.57}};
        QFile file(report);verify(file.open(QIODevice::WriteOnly),"create mock flat report");
        file.write(QJsonDocument(QJsonObject{{"format","PlanetProcessing solar result"},
            {"stamp",solarSequenceStamp(list)},{"linear",QJsonArray{record}}}).toJson());
        file.close();
        const auto disk=run(true,97,true);
        verify(disk.frames[61].thumbnail==fresh.frames[61].thumbnail&&
            disk.frames[61].shadow==fresh.frames[61].shadow,"wrong persistent scan data");
        verify(disk.reportMatched&&flatReason(disk.measures.value(62)).contains("1.35"),"flat issue missing");
        verify(run(true,97).measures.isEmpty(),"report leaked through cache");
        QStringList meridian;
        for(int i=0;i<6;++i){
            QImage frame(180,180,QImage::Format_Grayscale8);frame.fill(0);
            for(int y=0;y<180;++y)for(int x=0;x<180;++x){
                if(std::hypot(x-90,y-90)>=77)continue;
                const bool spot=std::hypot(x-55,y-72)<9||std::hypot(x-107,y-119)<6;
                frame.scanLine(y)[x]=spot?90:155;
            }
            if(i>=3)frame=frame.transformed(QTransform().rotate(180));
            const auto name=dir.filePath(QString("meridian-%1.png").arg(i));
            verify(frame.save(name),"save meridian disk");meridian.append(name);
        }
        write(meridian);
        const auto turns=run(false,6);
        for(int j=0;j<6;++j)verify(turns.frames[j].meridianTransition==(j==3),"wrong meridian marker");
        paths.swapItemsAt(61,55);write(paths);
        const auto changed=run(false,97,true);
        verify(!changed.reportMatched&&changed.measures.isEmpty()&&changed.frames[55].shadow.any()&&
            !changed.frames[61].shadow.any(),"order change not recognized");
        QImage replacement(120,140,QImage::Format_Grayscale8);replacement.fill(70);
        verify(replacement.save(paths[55]),"replace test frame");
        verify(run(false,97).frames[55].size==replacement.size(),"replaced frame returned stale");
        return true;
    }
    if(mode=="--calibration"){
        host.show();
        auto* action=host.findChild<QAction*>("calibrateCompute");
        verify(action,"missing calibration action");action->trigger();
        auto* panel=host.findChild<QDialog*>("computeCalibration");
        auto* button=host.findChild<QPushButton*>("rerunCalibration");
        auto* table=host.findChild<QTableWidget*>("computeTimings");
        verify(panel&&panel->isVisible()&&button&&table,"calibration panel missing");
        QElapsedTimer timer;timer.start();
        while(!button->isEnabled()&&timer.elapsed()<180000)QTest::qWait(20);
        verify(button->isEnabled()&&table->rowCount()==10,"missing calibration results");
        for(int i=0;i<table->rowCount();++i){
            for(int j=0;j<table->columnCount();++j)
                verify(table->item(i,j)&&!table->item(i,j)->text().isEmpty(),"empty timing cell");
            std::cout<<table->item(i,0)->text().toUtf8().constData()<<" "<<table->item(i,1)->text().toUtf8().constData()
                     <<" single="<<table->item(i,4)->text().toStdString()<<" warm="<<table->item(i,5)->text().toStdString()<<std::endl;
        }
        shot(*panel,"compute");panel->reject();return true;
    }
    if(!QStringList{"--layers","--layer-targets","--astro-masks","--layer-presets","--solar-layer-sequence","--image-tray","--tray-cache","--tray-scheduling","--compare-inspector","--screen-review","--effect-switches","--toolbar","--variants","--review-tools","--timeline","--lunar-mosaic","--solar-flat"}.contains(mode))return false;
    host.resize(1460,940);host.show();QTest::qWait(15);
    QString a=dir.filePath("A.png"),b=dir.filePath("B.png"),file=dir.filePath("studio.ppworkspace"),error;
    if(mode=="--solar-flat"){
        auto source=dir.filePath("solar.smslist");
        QString real=qEnvironmentVariable("PP_FLAT_INPUT");
        if(!real.isEmpty()){
            auto root=qEnvironmentVariable("PP_UI_ARTIFACTS");
            if(!root.isEmpty()&&qEnvironmentVariableIntValue("PP_FLAT_697")==1)
                source=QDir(root).filePath("solar-"+QUuid::createUuid().toString(QUuid::Id128).left(8)+".smslist");
            verify(QFile::copy(real,source),"copy solar list");
        }
        else{
            QFile list(source);verify(list.open(QIODevice::WriteOnly),"create solar list");
            for(int i=0;i<9;++i){
                sms::Image disk(240,240);
                for(int y=0;y<240;++y)for(int x=0;x<240;++x)
                    if(std::hypot(x-120,y-120)<95)disk.at(x,y)=float(.5+.1*std::cos((x-120)*.02+i));
                auto name=dir.filePath(QString("solar-%1.fits").arg(i));
                sms::writeFits(name.toStdWString(),disk);list.write((name+"\n").toUtf8());
            }
        }
        bool entire=!real.isEmpty()&&qEnvironmentVariableIntValue("PP_FLAT_697")==1;
        int count=real.isEmpty()?9:entire?697:24;
        QVariantMap p{{"enable-screen","1"},{"screen-mode","manual"},{"reference",3},
            {"temporal-flat",.8},{"flat-anchor",.12},{"flat-radius",3},{"flat-scale",.16},{"flat-limit",1.35},
            {"flat-meter","0.42,0.42,0.1,0.1"},{"flat-protect","0.6,0.5,0.1,0.1"},
            {"enable-photometry","1"},{"enable-align","1"},{"align-mode","disk"},
            {"enable-detail","0"},{"enable-curve","0"},{"enable-colorize","0"},{"export-width",entire?720:240},{"export-fps",entire?20:12}};
        auto* panel=host.openTool(*findTool("script-solar-timelapse"),p,source);
        panel->findChild<QPushButton*>("openSolarTimeline")->click();
        auto* timeline=host.findChild<QWidget*>("solarTimeline");
        waitStudio([&]{return timeline->property("ready").toBool();});
        auto* cursor=timeline->findChild<QSpinBox*>("timelineFrame");auto* chart=timeline->findChild<QWidget*>("timelineTracks");
        cursor->setValue(2);QTest::keyClick(chart,Qt::Key_I);
        cursor->setValue(6);QTest::keyClick(chart,Qt::Key_O);
        if(!real.isEmpty()){cursor->setValue(entire?385:10);QTest::keyClick(chart,Qt::Key_X);}
        timeline->findChild<QPushButton*>("timelinePreview")->click();
        waitStudio([&]{auto* seek=host.findChild<QSlider*>("previewSeek");return seek&&seek->maximum()>=4&&seek->isVisible();});
        auto* seek=host.findChild<QSlider*>("previewSeek");
        verify(seek->maximum()-seek->minimum()==4,"range was not isolated");
        auto* frames=panel->findChild<SolarFrameList*>();
        verify(real.isEmpty()?frames->selection().isEmpty():frames->selection()["excluded"]==(entire?"385":"10"),"range changed final screening");
        host.workbench()->activate(PaneRegistry::id(panel));
        panel->findChild<QPushButton*>("run")->click();
        QElapsedTimer time;time.start();
        while(!panel->findChild<QPushButton*>("run")->isEnabled()&&time.elapsed()<(entire?600000:70000))QTest::qWait(25);
        verify(panel->property("completed").toBool(),"temporal flat movie export failed");
        QDirIterator results(QFileInfo(source).absolutePath(),{"*.solar.json"},QDir::Files,QDirIterator::Subdirectories);
        verify(results.hasNext(),"solar result missing");
        QFile journal(results.next());verify(journal.open(QIODevice::ReadOnly),"result");
        auto doc=QJsonDocument::fromJson(journal.readAll()).object();
        auto linear=doc["linear"].toArray();
        auto measurements=doc["timings"].toArray();
        verify(measurements.size()>=3&&measurements[0].toObject()["id"]=="solar-screen"&&
               measurements[1].toObject()["id"]=="solar-photometry","solar phase timings missing");
        for(auto phase:measurements)verify(phase.toObject()["elapsed_ms"].toInteger()>0,"bad measured duration");
        verify(linear.size()==count-int(!real.isEmpty()),"wrong linear count");
        verify(linear[2].toObject()["meter_samples"].toInt()>0&&linear[2].toObject()["flat_neighbors"].toInt()>=2,"missing signal estimate");
        verify(doc["parameters"].toObject()["reference"].toInt()==3,"preview changed reference");
        verify(linear[2].toObject()["corrected"].toDouble()>0,"missing brightness trace");
        verify(linear[2].toObject().contains("flat_issue")&&linear[2].toObject().contains("flat_limited"),"missing flat diagnostics");
        auto* lastReview=panel->findChild<QPushButton*>("reviewLastSolarResult");
        verify(lastReview&&!lastReview->isHidden()&&QFileInfo(frames->property("solarReport").toString())==QFileInfo(journal.fileName()),"last export not attached to its input");
        if(!entire&&qEnvironmentVariableIntValue("PP_CHECK_HA_SHADOW")==1){
            lastReview->click();
            auto* review=panel->findChild<QDialog*>("solarReview");
            waitStudio([&]{return review&&review->property("ready").toBool();});
            auto* filter=review->findChild<QComboBox*>("reviewFilter");
            auto* rows=review->findChild<QTableWidget*>("reviewRows");
            auto* overlay=review->findChild<QCheckBox*>("reviewShadowOverlay");
            auto* picture=review->findChild<QLabel*>("reviewCurrent");
            verify(rows&&overlay&&filter&&picture,"missing diagnostics");
            verify(filter->currentIndex()==2&&!rows->isRowHidden(16),"did not focus last export diagnostics");
            const auto lines=exportReview(review,dir.filePath("flat-review.csv"));
            verify(lines.size()==count+1&&lines[17].section(',',14,14)=="1.35"&&
                   lines[10].section(',',11,11).isEmpty(),"flat CSV mixed original and output indices");
            filter->setCurrentIndex(1);
            verify(!rows->isRowHidden(16),"known H-alpha cloud absent from review");
            rows->setCurrentCell(16,1);QTest::qWait(900);
            verify(picture->property("shadowCells").toInt()>=3,"shadow overlay missing");
            std::cout<<"H-alpha #17 shadow cells="<<picture->property("shadowCells").toInt()
                     <<" reason="<<rows->item(16,2)->text().toUtf8().constData()<<std::endl;
            shot(*review,"ha-cloud-review");
            overlay->click();verify(picture->property("shadowCells").toInt()==0,"overlay persisted");
            filter->setCurrentIndex(2);
            for(auto item:linear){
                auto record=item.toObject();
                const int row=record["original"].toInt()-1;
                verify(row>=0&&rows->isRowHidden(row)!=record["flat_review"].toBool(),"flat flag mapped to wrong original");
            }
            review->reject();
            verify(frames->selection()["excluded"]=="10","review changed manual selection");
        }
        verify(QFileInfo(QFileInfo(journal.fileName()).dir().filePath(doc["source"].toString())).canonicalFilePath()==QFileInfo(source).canonicalFilePath(),"record source");
        QDirIterator cache(host.resultsDir,{"solar-work-*"},QDir::Dirs,QDirIterator::Subdirectories);
        verify(!cache.hasNext(),"completed flat cache not cleaned");
        std::cout<<"temporal flat workflow "<<linear.size()<<" frames "<<time.elapsed()<<" ms"<<std::endl;
        if(!real.isEmpty()){
            auto target=qEnvironmentVariable("PP_UI_ARTIFACTS");
            if(!target.isEmpty()){
                std::cout<<"journal "<<journal.fileName().toStdString()<<std::endl;
                if(!entire)QFile::copy(journal.fileName(),QDir(target).filePath("solar-result.json"));
                QDirIterator movies(QFileInfo(source).absolutePath(),{"*.mp4"},QDir::Files,QDirIterator::Subdirectories);
                if(movies.hasNext())QFile::copy(movies.next(),QDir(target).filePath("solar-result.mp4"));
            }
        }
        return true;
    }
    if(mode=="--lunar-mosaic"){
        sms::Image left(96,96),right(96,96),sine(128,128);
        for(int y=0;y<96;++y)for(int x=0;x<96;++x){
            auto sample=[y](int u){return float(.12+.68*((u*5323+y*41+u*u*31+y*y*177+u*y*67)%523)/523.);};
            left.at(x,y)=sample(x);right.at(x,y)=sample(x+40)*.8f;
        }
        left.at(0,0)=0;
        for(int y=0;y<128;++y)for(int x=0;x<128;++x)
            sine.at(x,y)=float(.5+.12*std::cos(x*sms::pi/4)+.08*std::cos(y*sms::pi/2));
        QString one=dir.filePath("tile1.fits"),two=dir.filePath("tile2.fits"),out=dir.filePath("moon.fits");
        sms::writeFits(one.toStdWString(),left);sms::writeFits(two.toStdWString(),right);
        QJsonArray tiles;
        for(auto path:{one,two})tiles.append(QJsonObject{{"path",path},{"w",96},{"h",96},{"gain",path==one?1:1.25},
            {"transform",QJsonArray{1,0,0,1,path==one?0:40,0}}});
        QFile plan(dir.filePath("plan.json"));verify(plan.open(QIODevice::WriteOnly),"plan");
        plan.write(QJsonDocument(QJsonObject{{"tiles",tiles}}).toJson());plan.close();
        auto run=[](QStringList args){
            QProcess job;job.start(QCoreApplication::applicationDirPath()+"/pp_image.exe",args);
            if(!job.waitForFinished()||job.exitCode()!=0||job.exitStatus()!=QProcess::NormalExit)throw std::runtime_error(job.readAllStandardError().constData());
        };
        run({"lunar-mosaic",plan.fileName(),out});
        auto mosaic=sms::readImage(out.toStdWString());
        auto coverage=sms::readImage(dir.filePath("moon_coverage.fits").toStdWString());
        verify(mosaic.w==136&&mosaic.h==96&&coverage.at(0,0)==1&&coverage.at(54,17)==2,"coverage");
        for(int y=0;y<96;++y)for(int x=0;x<96;++x)verify(std::abs(left.at(x,y)-mosaic.at(x,y))<1e-6,"seam");
        std::unique_ptr<QWidget> studio(makeLunarWorkbench(host,{one,two}));
        waitStudio([&]{return studio->property("ready").toBool();});
        studio->findChild<QPushButton*>("matchTile")->click();
        waitStudio([&]{return studio->property("offset").isValid();});
        verify(studio->property("offset").toPointF()==QPointF(40,0),"match shift");
        std::unique_ptr<QWidget> matrix(makeRoiMatrix(host,{one,two},{"left","right"}));
        waitStudio([&]{return matrix->property("ready").toBool();});
        matrix->findChild<QComboBox*>()->setCurrentIndex(2);
        QString noise=dir.filePath("grid.fits"),clean=dir.filePath("clean.fits");
        sms::writeFits(noise.toStdWString(),sine);
        run({"panel-notch",noise,clean,"fx","0.125","fy","0","notches",R"([{"fx":0,"fy":0.25,"band":0.01,"strength":1}])"});
        for(float v:sms::readImage(clean.toStdWString()).p)verify(std::abs(v-.5)<1.e-5,"dual notch attenuation");
        return true;
    }
    if(mode=="--toolbar"){
        auto* query=host.findChild<QLineEdit*>("processSearch");
        auto* matches=host.findChild<QListWidget*>("workspaceSearchMatches");
        verify(query&&matches,"command search missing");
        query->setText(">月面分块");verify(matches->count()==1,"lunar command lookup");query->clear();
        auto* monitor=host.findChild<QToolButton*>("trayObserve");
        verify(monitor&&!monitor->menu()->actions().first()->isEnabled(),"watch should be opt-in");
        auto* bar=host.findChild<QToolBar*>("workspaceToolbar");
        auto* grip=bar->findChild<QWidget*>("toolbarGrip");
        verify(grip&&grip->isVisible()&&grip->cursor().shape()==Qt::ArrowCursor,"toolbar grip cursor");
        QTest::mouseClick(grip,Qt::LeftButton);
        verify(!QWidget::mouseGrabber()&&grip->cursor().shape()==Qt::ArrowCursor,"click started a drag");
        QTest::mousePress(grip,Qt::LeftButton);
        auto moveGrip=[&](Qt::MouseButtons buttons){
            QPoint local(QApplication::startDragDistance()+40,15);
            QMouseEvent e(QEvent::MouseMove,local,grip->mapToGlobal(local),Qt::NoButton,buttons,Qt::NoModifier);
            QApplication::sendEvent(grip,&e);
        };
        moveGrip(Qt::LeftButton);moveGrip(Qt::NoButton);
        verify(QWidget::mouseGrabber()!=grip&&grip->cursor().shape()==Qt::ArrowCursor,"interrupted toolbar drag still active");
        QTest::mouseRelease(grip,Qt::LeftButton);
        auto ids=[&]{
            QStringList result;
            for(auto* a:bar->actions()){
                auto id=a->property("commandId").toString();if(id.isEmpty())continue;
                verify(!a->icon().isNull()&&!a->toolTip().isEmpty(),"toolbar icon or hint missing");
                result<<id;
            }
            return result;
        };
        verify(ids().size()>=20&&bar->toolButtonStyle()==Qt::ToolButtonIconOnly,"toolbar default");
        host.openAsset(a);auto* doc=host.currentDocument();
        waitStudio([&]{return doc&&doc->property("loaded").toBool();});
        auto* desk=host.workbench()->desk("workspace-desk");
        const auto originalWidth=desk->width();
        auto* toggle=host.findChild<QAction*>("toggleFloatingDesk");
        verify(toggle&&toggle->isEnabled(),"desktop float action");
        toggle->trigger();QTest::qWait(100);
        verify(desk->window()->objectName()=="floatingDockFrame"&&doc->mdiArea()==desk,"desktop float lost document");
        toggle->trigger();QTest::qWait(100);
        verify(desk->window()==&host&&doc->mdiArea()==desk,"desktop failed to dock again");
        verify(qAbs(desk->width()-originalWidth)<12,"desktop did not restore splitter proportions");
        bar->findChild<QToolButton*>("toolbar-stf")->click();
        verify(doc->findChild<QToolButton*>("assetStf")->isChecked(),"toolbar did not target document");
        shot(host,"toolbar");
        QTimer::singleShot(50,&host,[&]{
            if(auto* d=host.findChild<QDialog*>("toolbarEditor")){
                auto* rows=d->findChild<QListWidget*>("toolbarCommands");
                d->findChild<QPushButton*>("toolbarDown")->click();
                rows->item(3)->setCheckState(Qt::Unchecked);shot(*d,"toolbar-editor");d->accept();
            }
        });
        host.findChild<QAction*>("customizeToolbar")->trigger();
        verify(ids().first()=="sequence"&&!ids().contains("save"),"toolbar ordering and visibility");
        Workspace restored(dir.filePath("settings.ini"));
        auto* second=restored.findChild<QToolBar*>("workspaceToolbar");
        QStringList commands;
        for(auto* action:second->actions())if(action->property("commandId").isValid())commands<<action->property("commandId").toString();
        verify(commands==ids(),"toolbar settings did not persist");
        return true;
    }
    if(mode=="--variants"||mode=="--review-tools"||mode=="--timeline"){
        auto path=qEnvironmentVariable("PP_REVIEW_LIST");
        bool real=!path.isEmpty();
        int bad=real?385:4,total=real?697:7;
        if(!real){
            path=dir.filePath("disk.smslist");QFile seq(path);
            verify(seq.open(QIODevice::WriteOnly),"test sequence");
            for(int i=1;i<=total;++i){
                auto f=dir.filePath(QString("frame-%1.png").arg(i));
                QImage sun(i==bad?280:160,160,QImage::Format_Grayscale8);sun.fill(12);
                QPainter p(&sun);p.setBrush(Qt::white);p.drawEllipse(QPoint(80,80),55,55);p.end();
                verify(sun.save(f),"write test disk");seq.write((f+"\n").toUtf8());
            }
        }
        const bool encode=!real||qEnvironmentVariableIntValue("PP_REVIEW_EXPORT")==1;
        QVariantMap params{{"enable-screen","1"},{"screen-mode","manual"},{"reference",real?199:2},{"enable-colorize","0"}};
        if(encode){
            params["enable-align"]="0";params["enable-photometry"]="0";params["export-width"]=real?720:160;
            params["enable-detail"]="0";params["export-fps"]=20;
        }
        auto* panel=host.openTool(*findTool("script-solar-timelapse"),params,path);
        if(mode=="--timeline"){
            auto* frames=panel->findChild<SolarFrameList*>();
            QElapsedTimer elapsed;elapsed.start();
            panel->findChild<QPushButton*>("openSolarTimeline")->click();
            auto* timeline=host.findChild<QWidget*>("solarTimeline");
            verify(timeline,"missing timeline");
            waitStudio([&]{return timeline->property("ready").toBool();});
            std::cout<<"Timeline interactive in "<<elapsed.elapsed()<<" ms"<<std::endl;
            auto* cursor=timeline->findChild<QSpinBox*>("timelineFrame");
            auto* chart=timeline->findChild<QWidget*>("timelineTracks");
            verify(cursor->maximum()==total,"wrong time axis");
            if(real&&qEnvironmentVariableIntValue("PP_WAIT_SCAN")==1){
                auto* suggest=timeline->findChild<QPushButton*>("suggestSolarReference");
                verify(suggest,"missing reference finder");
                if(timeline->property("scanComplete").toBool()){
                    suggest->click();
                    auto text=timeline->findChild<QLabel*>("timelineStatus")->text();
                    verify(text.contains("推荐原帧"),"real sequence should have a reference");
                    std::cout<<"Suggested reference: "<<cursor->value()<<std::endl;
                }
            }
            cursor->setValue(bad-1);QTest::keyClick(chart,Qt::Key_I);
            QTest::keyClick(chart,Qt::Key_Right);QTest::keyClick(chart,Qt::Key_X);
            verify(frames->selection()["excluded"].toString()==QString::number(bad),"wrong original excluded");
            QTest::keyClick(chart,Qt::Key_Z,Qt::ControlModifier);
            verify(frames->selection().isEmpty(),"selection undo");
            QTest::keyClick(chart,Qt::Key_Y,Qt::ControlModifier);
            QTest::keyClick(chart,Qt::Key_M);QTest::keyClick(chart,Qt::Key_Right);QTest::keyClick(chart,Qt::Key_O);
            auto state=frames->property("timelineState").toMap();
            verify(state["in"].toInt()==bad-2&&state["out"].toInt()==bad&&state["labels"].toMap().size()==1,"range/mark");
            verify(timeline->findChild<QLabel*>("timelineStatus")->text().contains(QString("手选后 %1").arg(bad)),"output index");
            if(real){
                cursor->setValue(615);
                verify(timeline->findChild<QLabel*>("timelineStatus")->text().contains("134 秒"),"missing gap");
            }
            if(!real||qEnvironmentVariableIntValue("PP_WAIT_SCAN")==1){
                while(!timeline->property("scanComplete").toBool()&&elapsed.elapsed()<(real?180000:15000))QTest::qWait(20);
                verify(timeline->property("scanComplete").toBool(),"timeline did not finish background scan");
                verify(frames->selection()["excluded"]==QString::number(bad)&&
                       frames->property("timelineState").toMap()["labels"]==state["labels"]&&
                       cursor->value()==(real?615:bad+1),"background scan reset edits or selection");
                std::cout<<"Timeline complete in "<<elapsed.elapsed()<<" ms, cache="<<timeline->property("scanCached").toBool()
                         <<", readers="<<timeline->property("scanReaders").toInt()<<std::endl;
            }
            shot(host,"timeline");
            if(!real){
                verify(host.saveWorkspace(file,error),"cannot save timeline");
                Workspace reopened(dir.filePath("next.ini"));reopened.show();
                verify(reopened.loadWorkspace(file,error),"cannot restore timeline");
                auto* open=reopened.findChild<QPushButton*>("openSolarTimeline");
                verify(open,"missing timeline after reopening workspace");open->click();
                auto* restored=reopened.findChild<QWidget*>("solarTimeline");
                waitStudio([&]{return restored&&restored->property("ready").toBool();});
                auto* saved=reopened.findChild<SolarFrameList*>();
                verify(saved->property("timelineState").toMap()["labels"]==state["labels"]&&
                    saved->selection()["excluded"]==QString::number(bad)&&restored->findChild<QSpinBox*>("timelineFrame")->value()==bad+1,
                    "timeline did not restore marks or cursor");
            }
            return true;
        }
        if(mode=="--variants"){
            auto exercise=[&](QMdiSubWindow* window,auto change,QString name){
                auto* button=window->findChild<QToolButton*>("parameterCompare");
                verify(button,"missing variants button");
                button->click();change();button->click();
                auto* d=window->findChild<QDialog*>("parameterVariants");verify(d,"comparison not opened");
                auto* view=d->findChild<QWidget*>("compareView");verify(view,"comparison view");
                waitStudio([&]{return view->property("ready").toBool();});
                verify(view->property("different").toBool(),"comparison rendered identical previews");
                auto* combo=d->findChild<QComboBox*>("compareMode");
                auto* stf=d->findChild<QComboBox*>("compareStf");verify(stf->count()==2,"independent STF in variants");
                stf->setCurrentIndex(1);waitStudio([&]{return view->property("ready").toBool();});
                auto* image=static_cast<ImageView*>(view->findChild<QWidget*>("comparison0"));
                image->regionSelected(real&&window==panel?QRect(380,355,1180,1180):QRect(5,5,24,24));combo->setCurrentIndex(2);QTest::qWait(400);
                verify(!image->viewState()["fit"].toBool(),"blink lost region zoom");
                combo->setCurrentIndex(1);shot(*d,name);
                d->findChild<QPushButton*>("useVariantA")->click();QTest::qWait(20);
            };
            auto* color=panel->findChild<QCheckBox*>("value_enable-colorize");
            verify(color,"color toggle");exercise(panel,[=]{color->setChecked(true);},"variants");
            verify(!color->isChecked(),"variant A not applied");
            host.openAsset(a);
            waitStudio([&]{return host.currentDocument()&&host.currentDocument()->property("loaded").toBool();});
            auto* container=host.openTool(*findTool("process-container"),{{"steps",storeSteps({{findTool("menu-invert"),{}}})}});
            auto* bypass=container->findChild<QCheckBox*>("bypassEffects");
            exercise(container,[=]{bypass->click();},"container-variants");
            verify(!bypass->isChecked(),"container A restore");return true;
        }
        QElapsedTimer elapsed;elapsed.start();
        panel->findChild<QPushButton*>("reviewSolarFrames")->click();
        auto* review=panel->findChild<QDialog*>("solarReview");verify(review,"review not opened");
        waitStudio([&]{return review->property("indexed").toBool()||review->property("ready").toBool();});
        std::cout<<"Review list available in "<<elapsed.elapsed()<<" ms"<<std::endl;
        while(!review->property("ready").toBool()&&elapsed.elapsed()<(real?180000:10000))QTest::qWait(20);
        verify(review->property("ready").toBool(),"scan failed");
        auto* rows=review->findChild<QTableWidget*>("reviewRows");
        verify(rows->rowCount()==total&&!rows->isRowHidden(bad-1)&&rows->item(bad-1,1)->text().toInt()==bad,"anomaly not flagged");
        auto* filter=review->findChild<QComboBox*>("reviewFilter");
        verify(filter&&filter->count()==5&&filter->itemText(4).contains("翻中天"),"missing review categories");
        filter->setCurrentIndex(2);
        verify(rows->isRowHidden(bad-1)&&rows->currentRow()<0,"unrelated flat report leaked into review");
        filter->setCurrentIndex(3);
        verify(!rows->isRowHidden(0)&&rows->currentRow()>=0,"cannot browse all frames");
        filter->setCurrentIndex(0);
        std::cout<<"Scanned "<<total<<" frames in "<<elapsed.elapsed()<<" ms, flagged frame "<<bad
                 <<", cache="<<review->property("scanCached").toBool()<<std::endl;
        rows->setCurrentCell(bad-1,1);QTest::qWait(real?1200:200);
        shot(*review,"review");
        rows->item(bad-1,0)->setCheckState(Qt::Unchecked);
        review->findChild<QAction*>("undoReview")->trigger();
        verify(rows->item(bad-1,0)->checkState()==Qt::Checked,"undo before applying");
        review->findChild<QAction*>("redoReview")->trigger();
        const auto lines=exportReview(review,dir.filePath("solar-review.csv"));
        verify(lines.size()==total+1&&lines[bad].startsWith(QString("%1,%1,0,").arg(bad))&&
               lines[1].startsWith("1,1,1,"),"review filter or exclusion corrupted CSV");
        if(real)verify(lines[615].section(',',5,5).toDouble()==134,"timeline gap missing in CSV");
        review->findChild<QPushButton*>("applyReview")->click();QTest::qWait(50);
        auto* screen=panel->findChild<SolarFrameList*>();
        verify(screen->selection()["excluded"]==QString::number(bad),"review did not update manual selection");
        panel->findChild<QPushButton*>("chooseSolarCache")->click();
        auto* locations=panel->findChild<QDialog*>("solarCacheChoice");
        verify(locations,"cache chooser did not open");
        auto* probe=locations->findChild<QPushButton*>("probeSolarCache");
        auto* drives=locations->findChild<QTableWidget*>("solarCacheTable");
        waitStudio([&]{return probe->isEnabled();});
        verify(drives&&drives->rowCount()>=1&&drives->currentRow()==0,"cache candidates missing");
        if(qEnvironmentVariableIntValue("PP_TEST_CACHE_SPEED")==1){
            probe->click();
            waitStudio([&]{return locations->property("tested").toBool();});
            for(int i=0;i<drives->rowCount();++i)
                std::cout<<drives->item(i,0)->text().left(14).toStdString()<<" write="<<drives->item(i,2)->text().toStdString()
                         <<" read="<<drives->item(i,3)->text().toStdString()<<" "<<drives->item(i,4)->text().toStdString()<<std::endl;
            verify(drives->item(drives->currentRow(),4)->text()=="推荐","no disk recommendation");
            shot(*locations,"cache-choice");
        }
        locations->reject();
        panel->findChild<QPushButton*>("estimateExport")->click();
        auto* estimate=panel->findChild<QDialog*>("solarEstimate");verify(estimate,"estimate not opened");
        waitStudio([&]{return estimate->property("ready").toBool();});shot(*estimate,"estimate");
        verify(estimate->property("frames").toInt()==total-1,"wrong estimated count");
        if(encode){
            elapsed.restart();estimate->findChild<QPushButton*>("startEstimatedExport")->click();
            while(!panel->findChild<QPushButton*>("run")->isEnabled()&&elapsed.elapsed()<(real?600000:30000))QTest::qWait(50);
            verify(panel->property("completed").toBool(),"export from estimate did not complete");
            bool visible=false;
            for(auto* window:host.workspaceWindows())if(window->property("animationPath").toString().endsWith(".mp4")&&window->isVisible())visible=true;
            verify(visible,"export not shown in workspace");
            std::cout<<"Exported "<<(total-1)<<" frames from estimate in "<<elapsed.elapsed()<<" ms"<<std::endl;
            shot(host,"export-done");host.workbench()->activate(PaneRegistry::id(panel));
        }else estimate->reject();
        auto* table=screen->findChild<QTableView*>("solarScreenFrames");
        table->setFocus();QTest::keyClick(table,Qt::Key_Z,Qt::ControlModifier);
        verify(screen->selection().isEmpty(),"undo review");return true;
    }
    if(mode=="--layers"||mode=="--layer-targets"||mode=="--astro-masks"){
        host.openAsset(a);auto* doc=dynamic_cast<AssetWindow*>(host.currentDocument());
        waitStudio([&]{return doc->property("loaded").toBool();});
        host.activatePane("layers-dock");auto* layers=dynamic_cast<LayersDock*>(host.findChild<QDockWidget*>("layersDock")->widget());
        auto* list=layers->findChild<QListWidget*>("layersList");verify(list&&list->count()==1,"no background");
        if(mode=="--layer-targets"){
            auto* tool=host.openTool(*findTool("menu-invert"),{},a);
            auto* target=tool->findChild<QComboBox*>("outputTargetMode");verify(target&&target->isVisible(),"layer target missing");
            target->setCurrentIndex(3);tool->findChild<QPushButton*>("run")->click();
            verify(Layers::stack(doc).size()==2,"add adjustment target");
            target->setCurrentIndex(2);tool->findChild<QPushButton*>("run")->click();
            waitStudio([&]{return Layers::stack(doc).size()==3;});
            verify(Layers::stack(doc).last().toMap()["kind"]=="pixel","new pixel layer");
            auto pixels=sms::readImage(Layers::stack(doc).last().toMap()["imagePath"].toString().toStdWString());
            verify(fabs(pixels.at(0,0)-90./255)<1e-5,"visible pixels not processed");
            return true;
        }
        if(mode=="--astro-masks"){
            for(int x:{47,68,80}){
                sms::Image sun(128,105,1,.02f);
                if(x!=80)for(int j=0;j<sun.h;++j)for(int i=0;i<sun.w;++i)if(std::hypot(i-x,j-50)<34&&!(i<x-28&&j<44))sun.at(i,j)=.8f;
                auto path=dir.filePath(QString("sun%1.fits").arg(x));sms::writeFits(path.toStdWString(),sun);
                host.openAsset(path);doc=dynamic_cast<AssetWindow*>(host.currentDocument());
                auto item=Layers::adjustment(*findTool("menu-invert"),{});
                QVariantMap mask{{"kind","disk"},{"space","disk"},{"feather",2}};
                if(x==80)mask["keyframes"]=QVariantList{QVariantMap{{"frame",0},{"x",80},{"y",50},{"r",34}}};
                item["mask"]=mask;auto items=Layers::stack(doc);items<<item;
                auto out=Layers::materialize(doc,host.resultsDir,error,items);
                verify(!out.isEmpty(),"disk mask");auto im=sms::readImage(out.toStdWString());
                verify(fabs(im.at(x,50)-(1-sun.at(x,50)))<1e-5&&fabs(im.at(0,0)-.02)<1e-5,"disk did not follow");
            }
            return true;
        }
        layers->addAdjustment(doc,*findTool("menu-invert"),{});verify(list->count()==2,"no adjustment");
        auto* spin=layers->findChild<QSpinBox*>("opacitySpin");
        spin->setValue(55);spin->setValue(40);spin->setValue(50);
        verify(doc->revision==2,"opacity gesture history");auto out=host.visibleSource(doc);verify(!out.isEmpty(),"no rendered file");
        verify(fabs(sms::readImage(out.toStdWString()).at(1,1)-.5)<1e-5,"wrong layer opacity");
        list->item(0)->setCheckState(Qt::Unchecked);QTest::qWait(50);
        verify(fabs(sms::readImage(host.visibleSource(doc).toStdWString()).at(1,1)-90./255)<1e-5,"hidden adjustment rendered");
        host.findChild<QAction*>("undoImage")->trigger();QTest::qWait(30);
        verify(Layers::stack(doc).last().toMap().value("visible",true).toBool(),"undo layer");
        verify(host.saveWorkspace(file,error),"save layers");Workspace restored(dir.filePath("again.ini"));restored.show();
        verify(restored.loadWorkspace(file,error),"load layers");waitStudio([&]{return restored.currentDocument()&&restored.currentDocument()->property("loaded").toBool();});
        verify(restored.currentDocument()->property("manifest").isValid(),"layer history lost");
        shot(host,"layers");return true;
    }
    if(mode=="--layer-presets"||mode=="--solar-layer-sequence"){
        auto first=Layers::adjustment(*findTool("panel-notch"),{{"fx",.125},{"fy",0}});
        auto second=Layers::adjustment(*findTool("panel-notch"),{{"fx",0},{"fy",.125}});
        auto color=Layers::adjustment(*findTool("solar-colorize"),{});
        auto p=Presets::create({first,second,color},QSize(56,40),"双向网格");
        QString path=dir.filePath("test.pplayer.json");
        verify(Presets::save(path,p).isEmpty(),"save preset");
        auto loaded=Presets::load(path,error);auto plan=SolarLayerPlan::compile(loaded);
        verify(plan.problem.isEmpty()&&plan.blocks[4].size()==2&&plan.blocks[5].size()==1,"lost duplicate tool");
        if(mode=="--layer-presets"){
            p["layers"]=QVariantList{color,first};verify(!SolarLayerPlan::compile(p).problem.isEmpty(),"silently reordered layers");
            QVariantMap still{{"id","file"},{"kind","pixel"},{"imagePath",a}};
            p["layers"]=QVariantList{still};verify(!SolarLayerPlan::compile(p).problem.isEmpty(),"baked background accepted");
            still["binding"]="fixed";p["layers"]=QVariantList{still};verify(SolarLayerPlan::compile(p).problem.isEmpty(),"fixed reference rejected");
            still["imagePath"]=dir.filePath("missing.tif");p["layers"]=QVariantList{still};verify(!Presets::validate(p).isEmpty(),"missing file accepted");
            loaded["version"]=999;verify(!Presets::validate(loaded).isEmpty(),"unknown version");
            verify(Presets::examples().size()>=6,"examples");
            bool found=false;
            for(const auto& recipe:Presets::examples())if(recipe["name"]=="太阳 · 日面、盘缘、日珥分区"){
                auto plan=SolarLayerPlan::compile(recipe);found=true;
                verify(plan.problem.isEmpty()&&plan.blocks.size()==3,"solar zone preset");
            }
            verify(found,"missing solar surfaces");
            auto* filter=host.openTool(*findTool("panel-notch"),{},a);
            auto* add=filter->findChild<QPushButton*>("pinNoisePeak");
            auto* peaks=filter->findChild<QListWidget*>("noisePeaks");
            verify(add&&peaks,"peak controls missing");add->click();
            filter->findChild<QDoubleSpinBox*>("value_fx")->setValue(-.125);
            filter->findChild<QDoubleSpinBox*>("value_strength")->setValue(.8);add->click();
            verify(peaks->count()==1,"duplicate conjugate");
            filter->findChild<QDoubleSpinBox*>("value_fy")->setValue(.25);add->click();
            verify(peaks->count()==2,"second peak");
            peaks->item(0)->setCheckState(Qt::Unchecked);
            verify(filter->findChild<QLineEdit*>("value_notches")->text().contains("false"),"peak bypass not persisted");
            return true;
        }
        SolarCheckpoint cache;
        cache.folder=dir.filePath("solar-work-TEST01");cache.source=QFileInfo(a).canonicalFilePath();
        cache.plan=QJsonArray{1};
        verify(QDir().mkpath(cache.folder)&&cache.save(),"checkpoint fixture");
        auto keep=QDir(cache.folder).filePath("saved.png");
        verify(QFile::copy(a,keep)&&protectedResultJob(cache.folder,{{keep},{}}),"tray reference lost");
        verify(!protectedResultJob(cache.folder,{{a},{}}),"unrelated image blocked cleanup");
        cache.folder=dir.filePath("solar-work-TEST02");
        verify(QDir().mkpath(cache.folder)&&cache.save(),"second checkpoint fixture");
        auto exact=latestSolarCheckpoint(dir.path(),a,"solar-work-TEST01");
        verify(exact&&QFileInfo(exact->folder).fileName()=="solar-work-TEST01","wrong resume job selected");
        exact->plan=QJsonArray{1,2};
        QFile frames(QDir(exact->folder).filePath("linear.smslist"));
        verify(frames.open(QIODevice::WriteOnly),"cache fixture list");
        frames.write("# pp-reference 1\nsaved.png\n"+a.toUtf8()+"\n");frames.close();
        exact->completed=QJsonArray{QJsonObject{{"input","linear.smslist"},{"stamp",solarSequenceStamp(frames.fileName())}}};
        verify(exact->save()&&dir.mkpath("newRoot"),"transfer fixture");
        auto [copied,problem]=copySolarCheckpoint(*exact,dir.filePath("newRoot"));
        auto moved=latestSolarCheckpoint(dir.filePath("newRoot"),a);QString copiedInput;
        verify(problem.isEmpty()&&!copied.isEmpty()&&moved&&moved->reusablePrefix(exact->plan,copiedInput)==1,"could not verify copied prefix");
        QFile copiedList(copiedInput);verify(copiedList.open(QIODevice::ReadOnly),"missing copied list");
        const auto content=copiedList.readAll();
        verify(content.startsWith("# pp-reference 1")&&content.contains(a.toUtf8())&&!content.contains(keep.toUtf8())&&QFileInfo::exists(keep),"migration changed original or copied unrelated data");
        cache.folder=dir.path();cache.plan=QJsonArray{1,2,3};
        cache.completed=QJsonArray{QJsonObject{{"input","A.png"},{"stamp",solarSequenceStamp(a)}},
            QJsonObject{{"input","B.png"},{"stamp",solarSequenceStamp(b)}}};
        QString next;
        verify(cache.reusablePrefix({1,2,4},next)==2&&next==b,"encoder change invalidated stable prefix");
        verify(cache.reusablePrefix({1,3,4},next)==1&&next==a,"changed stage reused stale output");
        verify(cache.reusablePrefix({2,2,3},next)==0,"changed first step reused stale data");
        auto* t=findTool("script-solar-timelapse");
        QVariantMap params{{"enable-screen","0"},{"enable-align","0"},{"enable-photometry","0"},{"enable-curve","0"},
            {"enable-detail","1"},{"enable-colorize","1"},{"enable-export","1"},{"layer-recipe",loaded}};
        auto stages=workflowStages({t,params});auto preview=solarPreviewStages({t,params});
        verify(stages.size()==3&&preview.size()==2&&preview[0].tool==&recipeTool()&&preview[1].values==stages[1].process.values,"inconsistent sequence plan");
        auto* dialog=host.openTool(*t,params,dir.path());auto* panel=dialog->findChild<SolarScriptPanel*>();
        verify(panel->property("layerRecipe").toMap()==loaded,"lost recipe");
        auto* enabled=panel->findChild<QListWidget*>("solarLayerSteps4");
        waitStudio([&]{return enabled&&enabled->count()==2;});
        enabled->item(0)->setCheckState(Qt::Unchecked);
        waitStudio([&]{return !panel->property("layerRecipe").toMap()["layers"].toList()[0].toMap().value("visible",true).toBool();});
        verify(enabled->item(1)->checkState()==Qt::Checked,"duplicate filter toggled with sibling");
        dialog->findChild<QPushButton*>("run")->click();
        waitStudio([&]{return dialog->property("completed").toBool();});return true;
    }
    if(mode=="--screen-review"){
        auto path=qEnvironmentVariable("PP_REVIEW_LIST");
        if(path.isEmpty()){
            path=dir.filePath("frames.smslist");
            QFile seq(path);verify(seq.open(QIODevice::WriteOnly),"test sequence");
            for(int i=0;i<697;++i)seq.write(((i%2?a:b)+"\n").toUtf8());
        }
        auto* window=host.openTool(*findTool("script-solar-timelapse"),{{"screen-mode","manual"},{"enable-screen","1"}},path);
        auto* table=window->findChild<QTableView*>("solarScreenFrames");
        auto* screen=window->findChild<SolarFrameList*>();
        auto* picture=screen->findChild<QWidget*>("solarScreenPicture");
        auto shown=[picture]{return picture->property("previewedFrame").toInt();};
        waitStudio([&]{return table->model()->rowCount()==697&&shown()==1;});
        table->setFocus();
        QElapsedTimer elapsed;elapsed.start();
        auto go=[table](int frame){
            table->selectionModel()->setCurrentIndex(table->model()->index(frame-1,1),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
        };
        for(int i=1;i<=697;i+=5){go(i);if(i%7==0)QCoreApplication::processEvents();}
        go(385);waitStudio([&]{return shown()==385;});
        std::cout<<"Rapid scrub to mixed-size frame 385 including final thumbnail "<<elapsed.elapsed()<<" ms\n";
        QTest::keyClick(table,Qt::Key_X);
        verify(screen->selection()["excluded"]=="385"&&table->currentIndex().row()==385,"wrong exclusion after fast scrolling");
        go(199);QTest::keyClick(table,Qt::Key_R);
        waitStudio([&]{return shown()==199&&window->findChild<QSpinBox*>("solarReference")->value()==199;});
        shot(*window,"screen-review");
        QTest::keyClick(table,Qt::Key_BracketRight);verify(table->currentIndex().row()==384,"jump to rejected");
        go(697);QTest::keyClick(table,Qt::Key_X);
        verify(screen->selection()["excluded"]=="385,697"&&table->currentIndex().row()==696,"end of list handling");
        QTest::keyClick(table,Qt::Key_Z,Qt::ControlModifier);
        verify(screen->selection()["excluded"]=="385","screen undo removed earlier choice");
        QTest::keyClick(table,Qt::Key_Z,Qt::ControlModifier);
        verify(screen->selection().isEmpty(),"undo all");
        QTest::keyClick(table,Qt::Key_Y,Qt::ControlModifier);
        verify(screen->selection()["excluded"]=="385","redo first mark");
        verify(table->model()->index(384,0).data(Qt::CheckStateRole).toInt()==Qt::Unchecked,"redo checkbox state not restored");
        verify(table->selectionModel()->selectedRows().size()==1&&table->currentIndex().row()==384,"redo accidentally extended selection");
        go(1);QTest::keyClick(table,Qt::Key_X);
        verify(screen->selection()["excluded"]=="1,385","branch ignored previous selection");
        QTest::keyClick(table,Qt::Key_Y,Qt::ControlModifier);
        verify(screen->selection()["excluded"]=="1,385","redo overwrote new choice");
        waitStudio([&]{return shown()==2;});
        go(1);waitStudio([&]{return shown()==1;});
        go(2);verify(shown()==2,"hot frame should be immediate");
        return true;
    }
    if(mode=="--effect-switches"){
        auto recipe=storeSteps({{findTool("wavelet"),{}},{findTool("unsharp"),{}},{findTool("wavelet"),{{"hfGain",37}}}});
        auto* c=host.openTool(*findTool("process-container"),{{"steps",recipe}});
        auto* list=c->findChild<QListWidget*>("containerList");list->item(1)->setCheckState(Qt::Unchecked);
        auto* bypass=c->findChild<QCheckBox*>("bypassEffects");bypass->click();QTest::qWait(20);
        verify(!c->findChild<QPushButton*>("run")->isEnabled(),"bypass did not disable rendering");
        bypass->click();QTest::qWait(100);
        auto exercise=[](QListWidget* list){
            list->setFocus();list->setCurrentRow(1);
            QTimer::singleShot(50,list,[]{
                if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){
                    dialog->setTextValue("对比用锐化");dialog->accept();
                }
            });
            QTest::keyClick(list,Qt::Key_F2);
            verify(list->item(1)->data(effectLabelRole)=="对比用锐化","rename shortcut conflict");
            auto checks=[&]{
                QString state;
                for(int i=0;i<list->count();++i)state+=list->item(i)->checkState()==Qt::Checked?"1":"0";
                return state;
            };
            QTest::keyClick(list,Qt::Key_S);verify(checks()=="010","solo hidden instance");
            list->setCurrentRow(2);QTest::keyClick(list,Qt::Key_S);verify(checks()=="001","transfer solo");
            QTest::keyClick(list,Qt::Key_S);verify(checks()=="101","restore after solo");
            list->setCurrentRow(1);QTest::keyClick(list,Qt::Key_D,Qt::ControlModifier);
            verify(checks()=="1001"&&list->currentRow()==2,"duplicate did not preserve bypass");
            verify(list->item(2)->data(effectLabelRole)=="对比用锐化 副本","copy indistinguishable from original");
            QTest::keyClick(list,Qt::Key_Space);verify(checks()=="1011","copy checkbox linked to original");
            QTest::keyClick(list,Qt::Key_Up,Qt::AltModifier);verify(checks()=="1101","move up");
            QTest::keyClick(list,Qt::Key_Delete);verify(checks()=="101","remove copy");
        };
        exercise(list);QTest::qWait(80);shot(*c,"effect-switches");
        auto* solar=host.openTool(*findTool("script-solar-timelapse"),{{"detail-steps",recipe}});
        auto* panel=solar->findChild<SolarScriptPanel*>();auto* detail=solar->findChild<QListWidget*>("solarDetailSteps");
        verify(detail&&detail->count()==3,"solar detail load");
        detail->item(1)->setCheckState(Qt::Unchecked);verify(activeSteps(panel->detailSteps()).size()==2,"inactive solar step");
        exercise(detail);
        verify(activeSteps(panel->detailSteps()).size()==2,"solar mask lost after duplicate");
        verify(panel->detailSteps()[1].toMap()["label"]=="对比用锐化","missing solar label");
        verify(host.saveWorkspace(file,error),"save bypass");
        Workspace reopened(dir.filePath("again.ini"));reopened.show();verify(reopened.loadWorkspace(file,error),"load bypass");
        verify(reopened.findChild<QListWidget*>("containerList")->item(1)->checkState()==Qt::Unchecked,"lost bypass");
        verify(reopened.findChild<QListWidget*>("containerList")->item(1)->data(effectLabelRole)=="对比用锐化","lost name");
        verify(reopened.findChild<QListWidget*>("solarDetailSteps")->item(1)->data(effectLabelRole)=="对比用锐化","lost solar name");
        return true;
    }
    host.activatePane("image-tray");auto* view=host.findChild<QListView*>("imageTrayView");verify(view&&view->isVisible(),"tray hidden");
    auto* tray=dynamic_cast<ImageTrayDock*>(host.findChild<QDockWidget*>("imageTrayDock")->widget());
    if(mode=="--tray-scheduling"){
        QElapsedTimer elapsed;elapsed.start();
        for(int i=0;i<697;++i)tray->index(a,QString::number(i),i+1);
        for(int i=0;i<697;i+=8)view->scrollTo(view->model()->index(i,0));
        std::cout<<"697 cards index and scroll "<<elapsed.elapsed()<<" ms\n";
        verify(view->model()->rowCount()==697,"card loss");
        view->scrollToTop();waitStudio([&]{return !view->model()->index(0,0).data(Qt::DecorationRole).value<QPixmap>().isNull();});return true;
    }
    QMimeData data;data.setUrls({QUrl::fromLocalFile(b)});QDragEnterEvent enter({10,10},Qt::CopyAction,&data,Qt::LeftButton,{});QApplication::sendEvent(view->viewport(),&enter);
    QDropEvent drop(QPointF(10,10),Qt::CopyAction,&data,Qt::LeftButton,{});QApplication::sendEvent(view->viewport(),&drop);
    verify(view->model()->rowCount()==1&&host.workspaceWindows().isEmpty(),"index opened a document");
    host.openAsset(a);auto* doc=host.currentDocument();waitStudio([&]{return doc->property("loaded").toBool();});
    auto* editor=host.openTool(*findTool("stretch"),{},a);auto* input=editor->findChild<AssetInput*>("input");input->setPath(a,true);
    tray->stash(doc);verify(!doc->isVisible()&&view->model()->rowCount()==2,"stash failed");
    auto id=view->model()->index(1,0).data(Qt::UserRole).toMap()["id"].toString();
    if(mode=="--compare-inspector"){
        view->selectAll();host.findChild<QPushButton*>("trayCompare")->click();
        auto* c=host.findChild<QWidget*>("compareView");verify(c,"comparison missing");waitStudio([&]{return c->property("ready").toBool();});
        auto* choice=c->findChild<QComboBox*>("compareMode");choice->setCurrentIndex(1);choice->setCurrentIndex(2);
        QTest::keyClick(c->findChild<QWidget*>("comparison0"),Qt::Key_Space);
        verify(c->findChild<QPushButton*>("blinkPause")->text()=="播放","blink pause");
        tray->wake(id);host.activatePane("histogram-dock");host.activatePane("history-dock");
        verify(host.findChild<QListWidget*>("revisionList")->count()==1,"no history");return true;
    }
    tray->sleep(id);verify(doc->property("sleeping").toBool(),"sleep");
    verify(host.saveWorkspace(file,error),"tray save");
    Workspace restored(dir.filePath("next.ini"));restored.show();verify(restored.loadWorkspace(file,error),"restore");
    auto* cards=restored.findChild<QListView*>("imageTrayView");verify(cards->model()->rowCount()==2,"index count");
    auto* bound=restored.findChild<AssetInput*>("input");verify(bound&&bound->hasHeldPath()&&bound->path()==a,"held path lost");
    if(mode=="--tray-cache"){
        QFile ws(file);verify(ws.open(QIODevice::ReadOnly),"project file");auto json=QJsonDocument::fromJson(ws.readAll()).object();
        verify(json["imageTray"].toObject()["items"].toArray()[0].toObject()["path"]=="B.png","nonportable index");return true;
    }
    tray->wake(id);waitStudio([&]{return doc->property("loaded").toBool()&&doc->isVisible();});
    host.openAsset(a,false,true);tray->stash(host.currentDocument());verify(view->model()->rowCount()==3,"collapsed branches");
    view->selectAll();std::unique_ptr<QMimeData> mime(view->model()->mimeData(view->selectionModel()->selectedRows()));
    verify(mime->hasFormat(trayMime)&&mime->urls().size()==3,"tray MIME");
    host.findChild<QLineEdit*>("traySearch")->setText("B.png");verify(view->model()->rowCount()==1,"tray filter");shot(host,"tray");return true;
}
