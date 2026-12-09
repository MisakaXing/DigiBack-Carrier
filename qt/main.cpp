#include "photo_output.h"
#include "firewire_bridge.h"
#include "capture_lifecycle.h"
#include "jpeg_capture_exif.h"
#include "renderer.h"
#include "touch_shell.h"
#include "touch_preferences.h"
#include "sound_feedback.h"
#include "operation_feedback.h"
#include "preview_assist.h"
#include "gpu_composition_layer.h"
#include "boot_splash.h"
#include <QStorageInfo>
#include <QImageReader>
#include <QTimeZone>
#include <QElapsedTimer>
#include <QDeadlineTimer>
#include <QSet>
#include <QGestureEvent>
#include <QPinchGesture>
#include "camera_wb_catalog.h"
#include <QApplication>
#include <QScreen>
#include <QMainWindow>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QComboBox>
#include <QPushButton>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QLineEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFileInfo>
#include <QDir>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QDateTime>
#include <QTimer>
#include <QTransform>
#include <QCloseEvent>
#include <QCommandLineParser>
#include <iostream>
#include <QMouseEvent>
#include <functional>
#include <algorithm>
#include <QFile>
#include <QQueue>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QSpinBox>
#include <QShortcut>
#include <QKeyEvent>
#include <QPainter>
#include <QWheelEvent>
#include <QScrollBar>
#include <QContextMenuEvent>
#include <cmath>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>

namespace {
// Plan for an IQ4 150MP single frame: transport + 16-bit mosaic + IIQ,
// full-size JPEG, packet records, filesystem overhead and working margin.
constexpr qint64 CaptureWorkspaceMinimum = 2560LL * 1024 * 1024;

bool enhancedBack(const QJsonObject &device)
{
    return device["capture_protocol"].toString() == "enhanced";
}

QString enhancedPreviewTool()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath("phaseone-full-preview");
}

bool canReceive(const QJsonObject &device)
{
    if (!enhancedBack(device))
        return device["supported"].toBool();
    return device["enhanced_ui_candidate"].toBool() &&
           QFileInfo(enhancedPreviewTool()).isExecutable();
}

bool captureFile(const QString &file, const QString &session, const QString &name)
{
    const QFileInfo source(file);
    const auto root = QFileInfo(session).canonicalFilePath();
    const auto dest = source.canonicalFilePath();
    return source.fileName() == name && !root.isEmpty() &&
           source.isFile() && !source.isSymLink() && source.size() > 0 &&
           dest == QDir(root).filePath("frame-000001/" + name);
}

void trimIncompleteCaptures(const QString &stagingRoot, bool keepLatest)
{
    const QDir staging(stagingRoot);
    const auto sessions = staging.entryInfoList(
        {"continuous-*"}, QDir::Dirs | QDir::NoSymLinks | QDir::NoDotAndDotDot, QDir::Time);
    bool keptLatestIncomplete = false;
    for (const auto &session : sessions) {
        const QDir frame(QDir(session.absoluteFilePath()).filePath("frame-000001"));
        // Keep recoverable sensor data, including writes interrupted before meta.json.
        const QFileInfo raw(frame.filePath("sensor-u16le.bin"));
        if ((raw.exists() && raw.size() > 0) ||
            QFileInfo(frame.filePath("capture.IIQ")).size() > 0 ||
            QFileInfo(frame.filePath("enhanced-image.bin")).size() > 0)
            continue;
        const QFileInfo transport(frame.filePath("iso-full.bin"));
        if (keepLatest && !keptLatestIncomplete && transport.exists() && transport.size() > 0) {
            keptLatestIncomplete = true;
            continue;
        }
        QDir(session.absoluteFilePath()).removeRecursively();
    }
}
}
// Runs in the render worker process, after renderRaw has released its large
// buffers. Reception and the UI remain in their existing processes.
QJsonObject exportRenderedIiq(const QString &metaPath,const QString &jpegPath,
                             const QString &destination,const QJsonObject &renderReport){
 QFile f(metaPath);if(!f.open(QIODevice::ReadOnly))return {{"status","error"},{"error","Cannot read IIQ source metadata"}};
 const auto meta=QJsonDocument::fromJson(f.readAll()).object();
 if(meta["model_id"].toInt()!=80&&meta["model_id"].toInt()!=66)
     return {{"status","unsupported"},{"reason","IIQ writer for this model is not implemented"}};
 const QString tool=qEnvironmentVariable("PHASEONE_IIQ_TOOL",QDir(QCoreApplication::applicationDirPath()).filePath("../../tools/package_h25_iiq.py"));
 const auto stem=PhotoOutput::stem(meta);
 const auto directory=QFileInfo(metaPath).dir();
 const auto legacy=directory.filePath("capture.IIQ");
 const QString output=stem.isEmpty()||QFileInfo::exists(legacy)?legacy:directory.filePath(stem+".IIQ");
 QProcess exporter;exporter.setProgram("python3");exporter.setArguments({tool,"--meta",metaPath,"--preview",jpegPath,"--render-report",jpegPath+".json","--output",output,"--require-calibration"});
 exporter.start();if(!exporter.waitForStarted(5000))return {{"status","error"},{"error",exporter.errorString()}};
 if(!exporter.waitForFinished(90000)){exporter.kill();exporter.waitForFinished(5000);return {{"status","error"},{"error","IIQ export timed out"}};}
 const auto stdoutData=exporter.readAllStandardOutput();const auto stderrData=exporter.readAllStandardError();
 const auto detail=QJsonDocument::fromJson(stdoutData).object();
 if(exporter.exitStatus()!=QProcess::NormalExit||exporter.exitCode()!=0||detail.isEmpty())return {{"status","error"},{"output",output},{"error",QString::fromUtf8(stderrData.isEmpty()?stdoutData:stderrData).right(4096)}};
 QJsonObject result{{"status","saved"},{"output",output},{"details",detail}};
 if(jpegPath!=destination){
  const auto dimensions=renderReport["dimensions"].toArray();
  const QSize size=dimensions.size()==2?QSize(dimensions[0].toInt(),dimensions[1].toInt()):QSize();
  result["jpeg_capture_time"]=JpegCaptureExif::synchronize(output,jpegPath,destination,size,meta,detail);
 }
 return result;
}

int runRenderWorker(const QString &metaPath,const QString &destination,const QJsonObject &options,
                    bool exportIiq){
 const QFileInfo target(destination);
 const bool embeddedInput=options["embedded_preview_only"].toBool()&&
                          target.fileName()==".embedded-input.jpg";
 const bool stageJpeg=exportIiq&&!embeddedInput&&options["validation_encoding"].toString()!="png";
 std::optional<QTemporaryDir> staging;
 QString jpegPath=destination;
 if(stageJpeg){
  if(!QDir().mkpath(target.absolutePath()))
   throw std::runtime_error("Cannot create JPEG directory");
  staging.emplace(target.dir().filePath(".render-XXXXXX"));
  if(!staging->isValid())
   throw std::runtime_error(staging->errorString().toStdString());
  jpegPath=staging->filePath(target.fileName());
 }
 auto report=renderRaw(metaPath,jpegPath,options);
 if(exportIiq){
  report["output"]=target.absoluteFilePath();
  const auto iiq=exportRenderedIiq(metaPath,jpegPath,destination,report);
  report["iiq"]=iiq;
  if(iiq["jpeg_capture_time"].toObject()["status"]=="error"){
   std::cout<<QJsonDocument(report).toJson(QJsonDocument::Compact).constData()<<std::endl;
   return 1;
  }
  // When no IIQ was made, publish the original render with its canonical EXIF.
  if(stageJpeg&&iiq["status"]!="saved"&&
     std::rename(QFile::encodeName(jpegPath).constData(),QFile::encodeName(destination).constData())!=0)
   throw std::runtime_error(std::strerror(errno));
  QSaveFile result(destination+".json");
  const auto json=QJsonDocument(report).toJson();
  if(!result.open(QIODevice::WriteOnly)||result.write(json)!=json.size()||!result.commit())
   throw std::runtime_error("Cannot save IIQ export result: "+result.errorString().toStdString());
 }
 std::cout<<QJsonDocument(report).toJson(QJsonDocument::Compact).constData()<<std::endl;
 return 0;
}
std::unique_ptr<QSettings> viewerSettings(){const auto path=qEnvironmentVariable("PHASEONE_SETTINGS_FILE");if(!path.isEmpty())return std::make_unique<QSettings>(path,QSettings::IniFormat);return std::make_unique<QSettings>(QStringLiteral("PhaseOne"),QStringLiteral("LightPhaseViewer"));}
QPoint mouseGlobalPosition(const QMouseEvent *event){
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
 return event->globalPosition().toPoint();
#else
 return event->globalPos();
#endif
}
QString renderModelForDescriptor(const QJsonObject &description){
 const auto name=description["model"].toString().toUpper().remove(' ');
 if(enhancedBack(description))return "enhanced-"+QString::fromLatin1(name.toUtf8().toHex());
 if(description["model_id"].toInt()==80||name=="H25")return "H25";
 if(description["model_id"].toInt()==66||name=="LIGHTPHASE"||description["serial"]=="BB010542")return "LightPhase";
 if(description["model_id"].toInt()==82&&name=="P25")return "P25";
 if(name.isEmpty())return {};
 std::optional<uint32_t> id;if(description.contains("model_id")&&description["provider"].toString()!="leaf-sbp2")id=uint32_t(description["model_id"].toInt());
 const auto make=description["file_make"].toString(description["make"].toString());
 const auto fileModel=description["file_model"].toString(description.contains("make")?description["model"].toString():QString());
 const auto resolution=resolveCameraWhiteBalanceModel(id,description["model"].toString(),make,fileModel);
 return QString(resolution.resolved&&resolution.color?"camera-":"generic-")+description["provider"].toString("raw")+"-"+QString::fromLatin1(description["model"].toString().toUtf8().toHex());
}
bool hasCaptureOneDevelopment(const QString &model){
 if(model!="LightPhase"&&model!="H25"&&model!="P25")return false;
 const auto defaultProfile=model=="P25"?"Product Flash":"Outdoor Daylight";
 return QFile::exists(":/c1/sRGB Color Space Profile.icm")&&
        QFile::exists(":/c1/PhaseOne"+model+"-"+defaultProfile+".icm");
}
QJsonObject captureDevelopmentForModel(QJsonObject options,const QString &model){
 if(!hasCaptureOneDevelopment(model)){
  options["color_pipeline"]="generic";
  return options;
 }
 const auto pipeline=options["color_pipeline"].toString();
 const auto profile=options["c1_profile"].toString();
 const bool p25=model=="P25";
 const bool knownPipeline=p25?pipeline=="c1-p25-v9":pipeline=="c1-lightphase"||pipeline=="c1-lightphase-v9";
 const bool knownProfile=profile=="Outdoor Daylight"||profile=="Product Flash"||profile=="Portrait Natural"||
                        profile=="Product Tungsten"||((model=="H25"||p25)&&(profile=="Generic"||profile=="Generic - Easy Gray"));
 if(!knownPipeline)options["color_pipeline"]=p25?"c1-p25-v9":"c1-lightphase-v9";
 if(!knownPipeline||!knownProfile)options["c1_profile"]=p25?"Product Flash":"Outdoor Daylight";
 return options;
}
QJsonArray neutralBoxForPreviewPoint(const QJsonObject &meta,QPoint point,QSize displaySize,int previewTurns){
 const auto crop=meta["crop"].toArray();if(crop.size()!=4||displaySize.width()<=0||displaySize.height()<=0)return {};
 const int cw=crop[2].toInt(),ch=crop[3].toInt();if(cw<=0||ch<=0)return {};
 double u=std::clamp(point.x()/double(displaySize.width()),0.,1.),v=std::clamp(point.y()/double(displaySize.height()),0.,1.);
 const int nativeDegrees=meta["display_rotation_clockwise_degrees"].toInt();if(nativeDegrees%90)return {};
 const int turns=((previewTurns+nativeDegrees/90)%4+4)%4;
 for(int i=0;i<turns;++i){const double old=u;u=v;v=1-old;}
 const int bw=std::min(32,cw),bh=std::min(32,ch);
 return {crop[0].toInt()+std::clamp(int(u*cw)-bw/2,0,cw-bw),crop[1].toInt()+std::clamp(int(v*ch)-bh/2,0,ch-bh),bw,bh};
}
class PreviewLabel : public QLabel {
public: using QLabel::QLabel;std::function<void(QPoint)> picked;std::function<void()> pickCancelled;QPixmap sourceImage;bool keyboardPicking=false,panning=false;QPoint pickPoint,lastPanGlobal;std::function<void(QPoint)> panBy;std::function<void()> panEnded,fitRequested;std::function<void(double,QPoint)> wheelZoom;std::function<void(QPoint)> menuRequested;
 QPixmap displayCache; QImage gpuPixels,gpuOverview; QCache<int,QImage> gpuTiles{32};
 PreviewMasks masks; bool peak=false,zebra=false,compositing=false;
 void setAssist(bool p,bool z){peak=p;zebra=z;update();}
 void setDisplayImage(const QPixmap &value,const QSize &size){const bool changed=sourceImage.cacheKey()!=value.cacheKey();if(changed){sourceImage=value;gpuPixels=value.toImage();gpuOverview={};gpuTiles.clear();masks=makePreviewMasks(gpuPixels);displayCache=value;}setFixedSize(size);update();}
 QVector<GpuCompositionLayer::Quad> gpuQuads(const QRect &target,const QRect &viewport,qreal dpr){
  QVector<GpuCompositionLayer::Quad> quads;
  if(gpuPixels.isNull()||target.isEmpty()||!target.intersects(viewport))return quads;
  constexpr int overviewLimit=2048,tileSize=512;
  if(qMax(gpuPixels.width(),gpuPixels.height())<=overviewLimit){
   quads.append({gpuPixels,target});
  }else if(qMax(target.width(),target.height())*dpr<=overviewLimit){
   if(gpuOverview.isNull())
    gpuOverview=gpuPixels.scaled(overviewLimit,overviewLimit,Qt::KeepAspectRatio,Qt::SmoothTransformation);
   quads.append({gpuOverview,target});
  }else{
   const qreal sx=target.width()/qreal(gpuPixels.width()),sy=target.height()/qreal(gpuPixels.height());
   // Keep source tiles near display density. Their one-sample apron
   // prevents seams when the hardware samples a fractional position.
   int step=1;
   while(qMax(sx,sy)*dpr*step*2<=1&&step<8)step*=2;
   const int span=tileSize*step;
   const auto visible=target.intersected(viewport);
   const int left=int((visible.x()-target.x())/sx)/span,top=int((visible.y()-target.y())/sy)/span;
   const int right=int((visible.right()-target.x())/sx)/span,bottom=int((visible.bottom()-target.y())/sy)/span;
   gpuTiles.setMaxCost(qBound(16,(right-left+1)*(bottom-top+1)+6,48));
   for(int y=top;y<=bottom;++y){
    for(int x=left;x<=right;++x){
     const QRect inner=QRect(x*span,y*span,span,span).intersected(gpuPixels.rect());
     const QRect source=inner.adjusted(-step,-step,step,step).intersected(gpuPixels.rect());
     if(inner.isEmpty())continue;
     const int key=(step<<16)|(y<<8)|x;
     auto *tile=gpuTiles.object(key);
     if(!tile){
      auto pixels=gpuPixels.copy(source);
      if(step>1)pixels=pixels.scaled((source.width()+step-1)/step,(source.height()+step-1)/step,
                                    Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
      tile=new QImage(std::move(pixels));
      gpuTiles.insert(key,tile);
     }
     const qreal tx=tile->width()/qreal(source.width()),ty=tile->height()/qreal(source.height());
     quads.append({*tile,QRectF(target.x()+inner.x()*sx,target.y()+inner.y()*sy,inner.width()*sx,inner.height()*sy),
                   1,QRectF((inner.x()-source.x())*tx,(inner.y()-source.y())*ty,inner.width()*tx,inner.height()*ty)});
    }
   }
  }
  if(zebra)quads.append({masks.zebra,target});
  if(peak)quads.append({masks.peaking,target});
  return quads;
 }
 void beginPick(const QPoint &point=QPoint(-1,-1)){panning=false;keyboardPicking=true;pickPoint=point.x()<0?rect().center():QPoint(std::clamp(point.x(),0,std::max(0,width()-1)),std::clamp(point.y(),0,std::max(0,height()-1)));setFocus(Qt::ShortcutFocusReason);update();}
 void endPick(){keyboardPicking=false;update();}
protected:
 void paintEvent(QPaintEvent *e)override{if(compositing)return;if(sourceImage.isNull())QLabel::paintEvent(e);else{QPainter p(this);p.setRenderHint(QPainter::SmoothPixmapTransform);p.drawPixmap(rect(),displayCache);if(zebra)p.drawImage(rect(),masks.zebra);if(peak)p.drawImage(rect(),masks.peaking);}if(keyboardPicking){QPainter p(this);p.setPen(QPen(Qt::black,3));p.drawLine(pickPoint+QPoint(-12,0),pickPoint+QPoint(12,0));p.drawLine(pickPoint+QPoint(0,-12),pickPoint+QPoint(0,12));p.setPen(QPen(Qt::white,1));p.drawLine(pickPoint+QPoint(-12,0),pickPoint+QPoint(12,0));p.drawLine(pickPoint+QPoint(0,-12),pickPoint+QPoint(0,12));}}
 void keyPressEvent(QKeyEvent *e)override{if(keyboardPicking){const int step=e->modifiers().testFlag(Qt::ShiftModifier)?1:16;QPoint delta;if(e->key()==Qt::Key_Left)delta.setX(-step);else if(e->key()==Qt::Key_Right)delta.setX(step);else if(e->key()==Qt::Key_Up)delta.setY(-step);else if(e->key()==Qt::Key_Down)delta.setY(step);else if(e->key()==Qt::Key_Return||e->key()==Qt::Key_Enter){endPick();if(picked)picked(pickPoint);e->accept();return;}else if(e->key()==Qt::Key_Escape){endPick();if(pickCancelled)pickCancelled();e->accept();return;}else{QLabel::keyPressEvent(e);return;}pickPoint.setX(std::clamp(pickPoint.x()+delta.x(),0,std::max(0,width()-1)));pickPoint.setY(std::clamp(pickPoint.y()+delta.y(),0,std::max(0,height()-1)));update();e->accept();return;}QLabel::keyPressEvent(e);}
 void mousePressEvent(QMouseEvent *e)override{if(e->button()==Qt::LeftButton){if(keyboardPicking&&picked){endPick();picked(e->pos());}else if(panBy){panning=true;lastPanGlobal=mouseGlobalPosition(e);setCursor(Qt::ClosedHandCursor);}e->accept();return;}QLabel::mousePressEvent(e);}
 void mouseMoveEvent(QMouseEvent *e)override{if(panning){const QPoint delta=mouseGlobalPosition(e)-lastPanGlobal;lastPanGlobal=mouseGlobalPosition(e);if(panBy)panBy(delta);e->accept();return;}QLabel::mouseMoveEvent(e);}
 void mouseReleaseEvent(QMouseEvent *e)override{if(e->button()==Qt::LeftButton&&panning){panning=false;if(panEnded)panEnded();e->accept();return;}QLabel::mouseReleaseEvent(e);}
 void mouseDoubleClickEvent(QMouseEvent *e)override{if(e->button()==Qt::LeftButton&&!keyboardPicking){panning=false;if(fitRequested)fitRequested();if(panEnded)panEnded();e->accept();return;}QLabel::mouseDoubleClickEvent(e);}
 void wheelEvent(QWheelEvent *e)override{if(wheelZoom){const double steps=e->angleDelta().y()?e->angleDelta().y()/120.:e->pixelDelta().y()/120.;if(steps!=0){
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
 wheelZoom(std::pow(1.2,steps),e->globalPosition().toPoint());
#else
 wheelZoom(std::pow(1.2,steps),e->globalPos());
#endif
e->accept();return;}}QLabel::wheelEvent(e);}
 void contextMenuEvent(QContextMenuEvent *e)override{if(menuRequested){menuRequested(e->globalPos());e->accept();}else QLabel::contextMenuEvent(e);}
};
class Viewer : public QMainWindow {
 QString mirrorRoot;
 QString publicationPrimary,publicationSecondary;
 QString publishedPreview,firstPublishedPreview;
 quint64 photoRevision=0;
 bool publishingFrame()const{return qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1&&!frameBeingDeveloped.isEmpty()&&activeRenderMeta==frameBeingDeveloped;}
 QSet<QString> framesToMirror;
 bool singleCapture=false,singleArmedOnce=false;
 bool frameCompletedByReceiver=false,nextFramePending=false;
 QString frameBeingDeveloped,captureFailure,captureFailureDetail;
 QDeadlineTimer discoveryDeadline{QDeadlineTimer::Forever};
 bool renderPreviewOnly=false;
 bool renderEmbedded=false;
 bool renderingEnhanced=false,receivingEnhanced=false;
 QTimer enhancedRenderDeadline;
  bool storageBlocked=false,powerBlocked=false,cameraPowerOff=false,probeInvalidated=false;int receivedFrames=0;QProcess receiver;QByteArray receiverPending;struct FrameRenderJob { QString meta; QJsonObject options; quint64 captureId; };
  QQueue<FrameRenderJob> renderQueue;QJsonObject receivingRenderOptions;bool watchRequested=false,receiverArmed=false,frameReceiving=false,receiverStopping=false,initialArmWaiting=false;int pendingIso=0,listenNumber=0;QString expectedGuid,activeRenderMeta,lastIiqStatus;
  CaptureLifecycle captureLifecycle;
  quint64 receivingCaptureId=0,renderCaptureId=0;
  QString captureDeviceGuid,processReportedError;
  QByteArray processErrorTail,receiverErrorTail;
 QProcess photoBeep;
 QStringList detectedFireWire;
 QElapsedTimer lastDeviceProbe;
 QProcess process;QByteArray pending;QString operation,outputDirectory,renderedPath,lastWhiteBalance,identityRecoveryKey;bool cancelRequested=false,closing=false;std::optional<QDeadlineTimer> rearmDeadline;
 QComboBox *devices,*iso;QPushButton *refresh,*setIso,*capture,*cancel,*load,*queryFeatures,*zoom=nullptr;QLabel *status=nullptr,*imageLabel=nullptr,*featureSummary=nullptr;QScrollArea *scroll=nullptr;QLineEdit *cli;QPlainTextEdit *log;QPixmap image;bool fit=true;double zoomScale=1;int wantedIso=50;QString captureSnapshot,currentMeta,neutralBox,renderSettingsModel;QComboBox *wbMode,*wbAutoMethod,*colorPipeline,*cameraProfile;QPushButton *lockWhiteBalance=nullptr;QJsonArray renderedWb,lockedWb;QSpinBox *wbStrength,*wbTemperature,*wbTint,*wbBias;QTimer wbDebounce;std::unique_ptr<QSettings> settings=viewerSettings();bool redevelopRequested=false;bool pickingNeutral=false;int previewTurns=0;
  QString pendingSound;
  GpuCompositionLayer *previewGpu=nullptr;
  QTimer previewMotionIdle;
  bool previewTouchMotion=false;
 QRect previewGpuRect()const{
  return QRect(imageLabel->mapTo(scroll->viewport(),QPoint()),imageLabel->size());
 }
  void finishPreviewMotion(){
   auto *label=static_cast<PreviewLabel*>(imageLabel);
   if(previewGpu)previewGpu->finish();
   if(label->compositing){label->compositing=false;label->update();}
  }
  void drawPreviewMotion(){
   auto *label=static_cast<PreviewLabel*>(imageLabel);
   if(image.isNull()||pickingNeutral||!GpuCompositionLayer::availablePlatform()){
    finishPreviewMotion();
    return;
   }
   auto *viewport=scroll->viewport();
   if(!viewport->isVisible())return;
   if(!previewGpu){
    previewGpu=new GpuCompositionLayer(viewport);
    previewGpu->setObjectName("pinchGpuComposition");
    previewGpu->onFallback=[this]{finishPreviewMotion();};
   }
   if(!previewGpu->usable())return;
   const auto target=previewGpuRect();
   auto quads=label->gpuQuads(target,viewport->rect(),viewport->devicePixelRatioF());
   if(quads.isEmpty()){finishPreviewMotion();return;}
   label->compositing=previewGpu->present(viewport->rect(),viewport->palette().color(viewport->backgroundRole()),
                                        std::move(quads));
  }
  void setPreviewTouchMotion(bool active){
   previewTouchMotion=active;
   previewMotionIdle.stop();
   if(active)drawPreviewMotion();
   else finishPreviewMotion();
  }
  void refreshPreviewMotion(){
   if(previewTouchMotion||previewMotionIdle.isActive())drawPreviewMotion();
  }
 void playSound(const QString &event){
  auto prefs=touchPreferences();
  if(!SoundFeedback::enabled(prefs,event))return;
  if(photoBeep.state()!=QProcess::NotRunning){
   if(event!=SoundFeedback::Tap)pendingSound=event;
   return;
  }
  const auto helper=qEnvironmentVariable("PHASEONE_BUZZER_HELPER",
                   QCoreApplication::applicationDirPath()+"/../share/tools/photo_beep.py");
  if(QFileInfo::exists(helper))photoBeep.start("python3",{helper,event});
 }
 void showPreviewActions(QPushButton *rotate,QPushButton *neutral,QPushButton *redevelop){
  TouchSettings::CardDialog dialog(centralWidget(),"照片工具",510);
  dialog.setObjectName("previewMenu");
  const auto add=[&](const QString &label,const char *name,bool enabled,std::function<void()> run){
   auto *action=new QPushButton(label);
   action->setObjectName(name);
   action->setMinimumHeight(64);
   action->setEnabled(enabled);
   dialog.body->addWidget(action);
   connect(action,&QPushButton::clicked,&dialog,[&dialog,run]{dialog.accept();run();});
  };
  add("适合窗口","previewFitAction",true,[this]{fitImage();});
  add("显示 100%","previewActualAction",true,[this]{actualSize();});
  add("旋转预览 90°","previewRotateAction",true,[rotate]{rotate->click();});
  add("点取中性灰","previewNeutralAction",!currentMeta.isEmpty()&&process.state()==QProcess::NotRunning,
      [neutral]{neutral->click();});
  add("重新显影","previewRedevelopAction",!currentMeta.isEmpty(),[redevelop]{redevelop->click();});
  add("取消","previewCancelAction",true,[&dialog]{dialog.reject();});
  dialog.exec();
 }
 QString chooseMetadata(){
  TouchSettings::CardDialog dialog(centralWidget(),"选择 RAW 元数据",830);
  auto *location=new QLineEdit;
  location->setPlaceholderText("打开目录或输入照片位置");
  location->setContextMenuPolicy(Qt::NoContextMenu);
  dialog.body->addWidget(location);
  auto *items=new QListWidget;
  items->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  items->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  items->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  items->setMinimumHeight(300);
  QScroller::grabGesture(items->viewport(),QScroller::TouchGesture);
  dialog.body->addWidget(items);
  auto *feedback=new QLabel;
  dialog.body->addWidget(feedback);
  QDir directory(qEnvironmentVariable("PHASEONE_PHOTO_DIR",QDir::homePath()));
  QString selected,shownPath,actualPath;
  const auto showLocation=[&](const QString &path){
   actualPath=path;
   shownPath=DisplayPaths::file(path);
   location->setText(shownPath);
  };
  std::function<void(QString)> load;
  load=[&](QString path){
   const QFileInfo file(QDir::cleanPath(directory.absoluteFilePath(path)));
   if(file.isFile()&&file.isReadable()&&file.suffix().compare("json",Qt::CaseInsensitive)==0){
    selected=file.absoluteFilePath();
    dialog.accept();
    return;
   }
   if(!file.isDir()||!file.isReadable()){
    feedback->setText("无法读取所选目录或 JSON 文件");
    return;
   }
   directory=QDir(file.absoluteFilePath());
   showLocation(directory.absolutePath());
   feedback->clear();
   items->clear();
   if(!directory.isRoot()){
    auto *up=new QListWidgetItem("‹  上一级",items);
    up->setData(Qt::UserRole,"..");
    up->setSizeHint(QSize(400,60));
   }
   for(const auto &entry:directory.entryInfoList({"*.json"},QDir::AllDirs|QDir::Files|QDir::NoDotAndDotDot,QDir::DirsFirst|QDir::Name)){
    auto *item=new QListWidgetItem(entry.fileName()+(entry.isDir()?"  ›":""),items);
    item->setData(Qt::UserRole,entry.absoluteFilePath());
    item->setSizeHint(QSize(400,60));
   }
  };
  connect(items,&QListWidget::itemClicked,&dialog,[&](QListWidgetItem *item){
   const auto path=item->data(Qt::UserRole).toString();
   if(QFileInfo(directory.absoluteFilePath(path)).isDir())load(path);
   else showLocation(path);
  });
  const auto openLocation=[&]{
   load(location->text()==shownPath?actualPath:DisplayPaths::resolveLocation(location->text()));
  };
  auto *actions=new QHBoxLayout;
  for(auto label:{"取消","打开"}){
   auto *button=new QPushButton(QString::fromUtf8(label));
   button->setMinimumHeight(66);
   actions->addWidget(button,1);
   if(button->text()=="取消")connect(button,&QPushButton::clicked,&dialog,&QDialog::reject);
   else{
    button->setProperty("dialogPrimary",true);
    connect(button,&QPushButton::clicked,&dialog,openLocation);
   }
  }
  dialog.body->addLayout(actions);
  connect(location,&QLineEdit::returnPressed,&dialog,openLocation);
  load(directory.absolutePath());
  return dialog.exec()==QDialog::Accepted?selected:QString();
 }
 void checkFireWireDevices(){
  if(powerBlocked||closing||receiver.state()!=QProcess::NotRunning||process.state()!=QProcess::NotRunning
     ||watchRequested||!renderQueue.isEmpty())return;
  const QDir bus(qEnvironmentVariable("PHASEONE_FIREWIRE_SYSFS","/sys/bus/firewire/devices"));
  if(!bus.exists())return;
  QStringList nodes;
  for(const auto &node:bus.entryList({"fw*"},QDir::Dirs|QDir::NoDotAndDotDot)){
   if(node.contains('.'))continue;
   QFile local(bus.filePath(node+"/is_local"));
   QFile guid(bus.filePath(node+"/guid"));
   if(local.open(QIODevice::ReadOnly)&&local.readAll().trimmed()=="0"){
    nodes<<node+(guid.open(QIODevice::ReadOnly)?QString::fromLatin1(guid.readAll().trimmed()):QString());
   }
  }
  const bool changed=nodes!=detectedFireWire;
  detectedFireWire=nodes;
  const auto selected=devices->currentData().toJsonObject();
  const bool incomplete=selected.isEmpty()||!selected["capability_error"].toString().isEmpty();
  if(changed||(incomplete&&!nodes.isEmpty()&&(!lastDeviceProbe.isValid()||lastDeviceProbe.elapsed()>=3000)))refreshDevices();
 }
 void append(const QString &s){log->appendPlainText(DisplayPaths::text(s));std::cerr<<s.toUtf8().constData()<<std::endl;}
 bool isoReady()const{const auto d=devices->currentData().toJsonObject();const auto f=d["features"].toObject();return f.isEmpty()?d["supported"].toBool():f["iso"].toObject()["ready"].toBool();}
 void busy(bool value){const bool listening=receiver.state()!=QProcess::NotRunning;const auto d=devices->currentData().toJsonObject();refresh->setEnabled(!powerBlocked&&!value&&!listening);setIso->setEnabled(!powerBlocked&&!value&&!frameReceiving&&isoReady());capture->setEnabled(!powerBlocked&&!storageBlocked&&!value&&!listening&&!watchRequested&&canReceive(d));queryFeatures->setEnabled(!powerBlocked&&!value&&!listening&&(d["recognized"].toBool()&&d["provider"].toString()=="phase-one-csr"||d["provider"].toString()=="leaf-sbp2"));load->setEnabled(!value);devices->setEnabled(!powerBlocked&&!value&&!listening);iso->setEnabled(!powerBlocked&&!value&&!frameReceiving&&isoReady());cli->setEnabled(!value&&!listening);cancel->setEnabled(value||listening||watchRequested);cancel->setText(watchRequested||listening?"暂停接收":"取消");}
 void updateSelectedDevice(bool updateRendering=true){
  const auto guid=devices->currentData().toJsonObject()["guid"].toString();
  if(!guid.isEmpty()){
   if(!captureDeviceGuid.isEmpty()&&captureDeviceGuid!=guid)captureLifecycle.reset();
   captureDeviceGuid=guid;
  }
  const auto d=devices->currentData().toJsonObject();if(updateRendering)useRenderSettings(renderModelForDescriptor(d));iso->clear();for(const auto &v:d["iso_values"].toArray())iso->addItem(QString::number(v.toInt()),v.toInt());
  if(iso->count()==0)iso->addItem("ISO 尚未就绪",-1);else{const int at=iso->findData(wantedIso);iso->setCurrentIndex(at>=0?at:0);}
  const auto f=d["features"].toObject();const auto i=f["iso"].toObject();QStringList options;for(const auto &v:i["advertised_values"].toArray())options<<QString::number(v.toInt());
  const QString captureState=canReceive(d)?"RAW采集可用":"RAW采集尚未适配";
  featureSummary->setText(d.isEmpty()?"等待后背连接":QString("%1 · %2 · %3；ISO：%4%5").arg(d["model"].toString(),f["protocol"].toString(d["provider"].toString()),captureState,isoReady()?"可调整":"不可调整",options.isEmpty()?QString():"；原厂档位 "+options.join(" / ")));
  featureSummary->setToolTip(DisplayPaths::text(i["reason"].toString()+"\n"+d["support_reason"].toString()+"\n"+d["capability_error"].toString()));busy(process.state()!=QProcess::NotRunning);
 }
 void setCameraPowerEnabled(bool enabled){
  cameraPowerOff=!enabled;
  if(enabled)return;
  captureLifecycle.reset();
  probeInvalidated=true;
  detectedFireWire.clear();
  lastDeviceProbe.invalidate();
  expectedGuid.clear();
  identityRecoveryKey.clear();
  const QSignalBlocker deviceSignals(devices);
  devices->clear();
  updateSelectedDevice(false);
  status->setText("板载后背供电已关闭");
  append("板载后背供电已关闭，已清除识别记录");
 }

 double imageDisplayScale()const{if(image.isNull())return 1;return fit?std::min(std::max(1,scroll->viewport()->width()-4)/double(image.width()),std::max(1,scroll->viewport()->height()-4)/double(image.height())):zoomScale;}
 void updatePreviewCursor(){scroll->setProperty("picking",pickingNeutral);if(pickingNeutral)imageLabel->setCursor(Qt::CrossCursor);else if(scroll->horizontalScrollBar()->maximum()>0||scroll->verticalScrollBar()->maximum()>0)imageLabel->setCursor(Qt::OpenHandCursor);else imageLabel->setCursor(Qt::ArrowCursor);}
  void scaleImage(){scroll->setProperty("zoomed",!fit);scroll->setProperty("picking",pickingNeutral);if(zoom)zoom->setText(fit?"显示 100%":"适合窗口");if(image.isNull()){finishPreviewMotion();return;}const double scale=imageDisplayScale();const QSize size(std::max(1,qRound(image.width()*scale)),std::max(1,qRound(image.height()*scale)));static_cast<PreviewLabel*>(imageLabel)->setDisplayImage(image,size);zoom->setText(fit?"显示 100%":"适合窗口");zoom->setToolTip(QString("当前缩放 %1%；滚轮缩放，左键拖动，双击适合窗口").arg(scale*100,0,'f',1));refreshPreviewMotion();updatePreviewCursor();}
 void fitImage(){fit=true;scaleImage();scroll->horizontalScrollBar()->setValue(0);scroll->verticalScrollBar()->setValue(0);}
 void actualSize(){fit=false;zoomScale=1;scaleImage();}
 void zoomAt(double factor,const QPoint &global){zoomBetween(factor,global,global);}
  void zoomBetween(double factor,const QPoint &from,const QPoint &to){if(image.isNull()||!std::isfinite(factor)||factor<=0)return;const QPoint anchor=scroll->viewport()->mapFromGlobal(to);const QPoint local=imageLabel->mapFromGlobal(from);const double nx=local.x()/double(std::max(1,imageLabel->width())),ny=local.y()/double(std::max(1,imageLabel->height()));zoomScale=std::clamp(imageDisplayScale()*factor,.05,8.);fit=false;scaleImage();const QPoint target=imageLabel->mapTo(scroll->viewport(),QPoint(qRound(nx*imageLabel->width()),qRound(ny*imageLabel->height())));scroll->horizontalScrollBar()->setValue(scroll->horizontalScrollBar()->value()+target.x()-anchor.x());scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->value()+target.y()-anchor.y());if(!previewTouchMotion&&GpuCompositionLayer::availablePlatform())previewMotionIdle.start(140);refreshPreviewMotion();updatePreviewCursor();}
 void start(const QString &op,const QStringList &args,const QString &program=QString()){
   processReportedError.clear();
   processErrorTail.clear();
  operation=op;pending.clear();cancelRequested=false;busy(true);status->setText(op=="capture"?"正在准备接收，请等待就绪提示后释放机械快门":op=="render"?(renderingEnhanced?"Enhanced IIQ 显影与 JPEG 编码中…":"GPU 全分辨率显影与 CPU JPEG 编码中…"):"正在读取后背状态…");
  append(QString("启动 %1 %2").arg(program.isEmpty()?cli->text():program,args.join(' ')));process.setProgram(program.isEmpty()?cli->text():program);process.setArguments(args);auto environment=QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_LINUX
 if(op=="render"){const auto platform=qEnvironmentVariable("PHASEONE_RENDER_PLATFORM","offscreen");environment.insert("QT_QPA_PLATFORM",platform);environment.insert("PHASEONE_HEADLESS_EGL",platform=="offscreen"?"1":"0");if(platform=="offscreen")environment.insert("EGL_PLATFORM","surfaceless");else environment.remove("EGL_PLATFORM");}
#endif
 process.setProcessEnvironment(environment);process.start();
 }
 QJsonObject selectedRenderOptions()const{QJsonObject out{{"c1_profile",cameraProfile->currentData().toString()},{"color_pipeline",colorPipeline->currentData().toString()},{"wb_mode",wbMode->currentData().toString()},{"wb_method",wbAutoMethod->currentData().toString()},{"wb_auto_strength",wbStrength->value()/100.},{"wb_temperature",wbTemperature->value()},{"wb_tint",wbTint->value()},{"wb_temperature_bias",wbBias->value()}};if(wbMode->currentData().toString()=="locked")out["wb_gains"]=lockedWb;return captureDevelopmentForModel(out,renderSettingsModel);}
 QString renderSettingsKey()const{return renderSettingsModel.isEmpty()||renderSettingsModel=="LightPhase"?"render/options":"render/options/"+renderSettingsModel;}
 void updateWbControls(){
  const bool h25=renderSettingsModel=="H25";
  const bool hasC1=hasCaptureOneDevelopment(renderSettingsModel);
  const bool p25=renderSettingsModel=="P25";
  const bool enhanced=renderSettingsModel.startsWith("enhanced-");
  
  if(auto *items=qobject_cast<QStandardItemModel*>(colorPipeline->model()))for(int i=0;i<colorPipeline->count();++i){
   const auto pipeline=colorPipeline->itemData(i).toString();
   items->item(i)->setEnabled(pipeline=="generic"?!hasC1:hasC1&&(pipeline=="c1-p25-v9"?p25:!p25));
  }
  if(auto *items=qobject_cast<QStandardItemModel*>(wbAutoMethod->model()))for(int i=0;i<wbAutoMethod->count();++i)items->item(i)->setEnabled(true);
  if(auto *items=qobject_cast<QStandardItemModel*>(wbMode->model()))for(int i=0;i<wbMode->count();++i)items->item(i)->setEnabled(true);
  if(auto *items=qobject_cast<QStandardItemModel*>(cameraProfile->model()))for(int i=0;i<cameraProfile->count();++i)items->item(i)->setEnabled(h25||p25||cameraProfile->itemData(i)!="Generic"&&cameraProfile->itemData(i)!="Generic - Easy Gray");
  cameraProfile->setItemText(cameraProfile->findData("Generic"),p25?"通用 · P25":"通用 · H25");
  cameraProfile->setItemText(cameraProfile->findData("Generic - Easy Gray"),p25?"柔和灰阶 · P25":"柔和灰阶 · H25");
  colorPipeline->setItemText(colorPipeline->findData("generic"),enhanced?"LibRaw · Enhanced":h25?"基础显影 · H25":"基础显影");
  colorPipeline->setItemText(colorPipeline->findData("c1-lightphase-v9"),h25?"C1 显影 · H25 V9 float（适配）":"C1 原厂兼容 · V9 float（验证中）");
  if(lockWhiteBalance)lockWhiteBalance->setEnabled(renderedWb.size()==3);cameraProfile->setEnabled(colorPipeline->currentData().toString()!="generic");
  wbAutoMethod->setItemText(wbAutoMethod->findData("camera-auto"),h25?"原厂自动 V2012 · H25型号":"原厂自动 V2012");wbMode->setToolTip(h25?"H25预设和色温采用型号专用表；阴天、阴影和HMI由色温推算。自动结果仍受场景及RAW校准影响":"");
  for(const auto &item:QList<QPair<QString,QString>>{{"阴天","cloudy"},{"阴影","shade"},{"HMI","hmi"}}){const int index=wbMode->findData(item.second);if(index>=0)wbMode->setItemText(index,item.first+(h25?"（色温推算）":""));}
  colorPipeline->setToolTip(enhanced?"Enhanced IIQ 使用 LibRaw 显影；不套用 Legacy 专用颜色曲线":p25?"P25 原厂 ICC 与专用九点曲线，已支持离线 IIQ 显影":h25?"H25 使用共享 C1 Film/Gamma 显影与 H25 原装 ICC；未完整复刻原厂暗场和坏点校准":"原厂兼容：LightPhase 原始 ICC 与恢复的曲线；去马赛克和暗场尚未完全复刻");
  const auto mode=wbMode->currentData().toString();const bool automatic=mode=="auto",custom=mode=="custom-temperature";wbAutoMethod->setEnabled(automatic&&!enhanced);wbStrength->setEnabled(automatic&&!enhanced);wbBias->setEnabled(automatic&&!enhanced);wbTemperature->setEnabled(custom);wbTint->setEnabled(custom);
 }
 void useRenderSettings(const QString &model){
  if(model.isEmpty()||model==renderSettingsModel)return;
  renderSettingsModel=model;wbDebounce.stop();neutralBox.clear();renderedWb={};pickingNeutral=false;if(imageLabel){imageLabel->unsetCursor();static_cast<PreviewLabel*>(imageLabel)->endPick();}
  auto stored=captureDevelopmentForModel(QJsonDocument::fromJson(settings->value(renderSettingsKey()).toString().toUtf8()).object(),model);
  if(model=="H25"&&settings->value("render/h25WbAdaptationVersion",0).toInt()<1){stored["wb_method"]="camera-auto";settings->setValue("render/h25WbAdaptationVersion",1);}
  const QSignalBlocker a(colorPipeline),b(cameraProfile),c(wbMode),d(wbAutoMethod),e(wbStrength),f(wbTemperature),g(wbTint),h(wbBias);
  const auto choose=[](QComboBox *box,const QString &value,const QString &fallback){const int found=box->findData(value);box->setCurrentIndex(found>=0?found:box->findData(fallback));};
  choose(colorPipeline,stored["color_pipeline"].toString(),"generic");
  choose(cameraProfile,stored["c1_profile"].toString(),model=="P25"?"Product Flash":"Outdoor Daylight");
  const QString defaultWb=model=="P25"||model.startsWith("enhanced-")?"shot":"auto";
  lockedWb=stored["wb_gains"].toArray();QString mode=stored["wb_mode"].toString(defaultWb);if(mode=="locked"&&lockedWb.size()!=3)mode=defaultWb;
  const QString defaultMethod=model=="P25"||model.startsWith("generic-")?"grayness-index":"camera-auto";
  choose(wbMode,mode,defaultWb);choose(wbAutoMethod,stored["wb_method"].toString(defaultMethod),defaultMethod);
  wbStrength->setValue(qRound(stored["wb_auto_strength"].toDouble(1.)*100));wbTemperature->setValue(stored["wb_temperature"].toInt(5500));wbTint->setValue(stored["wb_tint"].toInt());wbBias->setValue(stored["wb_temperature_bias"].toInt());updateWbControls();
  saveWbSettings();
 }
 void useRenderSettingsForMeta(const QString &path){QFile file(path);if(file.open(QIODevice::ReadOnly))useRenderSettings(renderModelForDescriptor(QJsonDocument::fromJson(file.readAll()).object()));}
 void scheduleRedevelop(){if(storageBlocked)return;redevelopRequested=true;wbDebounce.start();}
 void saveWbSettings(){settings->setValue(renderSettingsKey(),QString::fromUtf8(QJsonDocument(selectedRenderOptions()).toJson(QJsonDocument::Compact)));settings->sync();}
 QJsonObject incomingRenderOptions() const {
  auto options=selectedRenderOptions();
  auto prefs=touchPreferences();
  options["embedded_preview_only"]=prefs.value("embeddedPreviewOnly",false).toBool();
  options["photo_folder_layout"]=prefs.value("photoFolderLayout","month-flat").toString();
  return options;
 }
  void render(const QString &meta,const QJsonObject &captureOptions={},quint64 captureId=0){
   renderCaptureId=captureId;
   renderingEnhanced=false;
   if(!QFileInfo::exists(meta)){captureLifecycle.failed(captureId,"原始照片暂不可访问");framesToMirror.remove(meta);redevelopRequested=false;if(frameBeingDeveloped==meta){activeRenderMeta=meta;finishFrameDevelopment(false,"原始照片暂不可访问");}status->setText("原始照片暂不可访问，请结束USB读取或检查存储卡");return;}
  useRenderSettingsForMeta(meta);
  activeRenderMeta=meta;
  lastRenderReport={};
  redevelopRequested=false;
  auto options=captureOptions.isEmpty()?selectedRenderOptions():captureOptions;
  QFile source(meta);
  QJsonObject metadata;
  if(source.open(QIODevice::ReadOnly))metadata=QJsonDocument::fromJson(source.readAll()).object();
  if(metadata["capture_protocol"].toString()=="enhanced" || QFileInfo(meta).fileName()=="enhanced-frame.json"){
   renderingEnhanced=true;
   const auto iiq=QFileInfo(meta).dir().filePath("capture.IIQ");
   renderPreviewOnly=options["embedded_preview_only"].toBool();
   renderEmbedded=false;
   if(!QFileInfo(iiq).isFile()||QFileInfo(iiq).isSymLink()){
    finishFrameDevelopment(false,"没有可解码的 Enhanced IIQ；原始传输保留在接收缓存");
    return;
   }
   renderedPath=QFileInfo(meta).dir().filePath("developed.jpg");
   activeRenderOptions=options;
   captureLifecycle.advance(captureId,"transcoding");
   enhancedRenderDeadline.start(180000);
   start("render",{"--capture",iiq,renderedPath,meta,QString::fromUtf8(QJsonDocument(options).toJson(QJsonDocument::Compact))},enhancedPreviewTool());
   return;
  }
  options=captureDevelopmentForModel(options,renderModelForDescriptor(metadata));
  const auto directory=QFileInfo(meta).dir();
  const auto stem=PhotoOutput::stem(metadata);
  renderPreviewOnly=options["embedded_preview_only"].toBool();
  const int modelId=metadata["model_id"].toInt();
  const bool canExport=modelId==80||modelId==66;
  renderEmbedded=renderPreviewOnly&&canExport;
  const auto filename=renderEmbedded?".embedded-input.jpg":
      renderPreviewOnly?(stem.isEmpty()?QString("preview"):stem)+"-preview.jpg":
      stem.isEmpty()||QFileInfo::exists(directory.filePath("developed.jpg"))?"developed.jpg":stem+".jpg";
  renderedPath=directory.filePath(filename);
  if(!captureOptions.isEmpty()&&renderSettingsModel=="H25")options["h25_current_edge_black"]=true;
  QStringList args{"--render",meta,"--output",renderedPath,"--render-options",QString::fromUtf8(QJsonDocument(options).toJson(QJsonDocument::Compact))};
  if(captureOptions.isEmpty()&&!neutralBox.isEmpty())args<<"--neutral-box"<<neutralBox;
  if(canExport)args<<"--export-iiq";
   activeRenderOptions=options;
   captureLifecycle.advance(captureId,renderPreviewOnly?"preview":"transcoding");
   start("render",args,QCoreApplication::applicationFilePath());
 }
 void event(const QJsonObject &object){const QString name=object["event"].toString();
  if((name=="probe"&&(cameraPowerOff||probeInvalidated))||(name=="features"&&cameraPowerOff))return;
  if(name=="features"){const auto d=object["device"].toObject();for(int index=0;index<devices->count();++index)if(devices->itemData(index).toJsonObject()["guid"]==d["guid"]){devices->setItemData(index,d);break;}updateSelectedDevice();status->setText("型号功能已读取；"+d["model"].toString());}
  else if(name=="probe"){
   const auto previousGuid=devices->currentData().toJsonObject()["guid"].toString();const QSignalBlocker deviceSignals(devices);
   devices->clear();for(const auto &v:object["devices"].toArray()){const auto d=v.toObject();if(d["rom"].toObject()["vendor_oui"].toInt()!=0xe058&&!d["recognized"].toBool()&&d["provider"].toString()!="leaf-sbp2")continue;QString label=d["model"].toString()+" · "+d["serial"].toString()+" · "+DisplayPaths::file(d["device"].toString());if(!canReceive(d))label+="（RAW 采集不可用）";devices->addItem(label,d);}
   const QString selectedGuid=expectedGuid.isEmpty()?previousGuid:expectedGuid;
   int selected=-1,firstSupported=-1,supportedCount=0;
   for(int i=0;i<devices->count();++i){
    const auto d=devices->itemData(i).toJsonObject();
    if(!selectedGuid.isEmpty()&&d["guid"].toString()==selectedGuid)selected=i;
    if(canReceive(d)){
     if(firstSupported<0)firstSupported=i;
     ++supportedCount;
    }
   }
   if(selected<0&&watchRequested&&!expectedGuid.isEmpty()&&supportedCount==1){
    const auto replacement=devices->itemData(firstSupported).toJsonObject();
    if(!replacement["guid"].toString().isEmpty()){
     append(QString("后背已更换：%1 → %2；重新准备接收").arg(expectedGuid,replacement["guid"].toString()));
     expectedGuid=replacement["guid"].toString();
     identityRecoveryKey.clear();
    }
   }
   if(selected<0)selected=firstSupported;
   if(selected>=0)devices->setCurrentIndex(selected);
   updateSelectedDevice();if(devices->count()==0)status->setText("未发现后背，请检查 FireWire 连接与访问权限");
  }else if(name=="armed")status->setText("已准备接收。请释放机械快门；软件正在等待 RAW");
  else if(name=="render_complete"){
   lastRenderReport=object;
   renderedWb=object["wb"].toArray();updateWbControls();
   const auto iiq=object["iiq"].toObject();lastIiqStatus=iiq["status"]=="saved"?"；IIQ已保存":iiq["status"]=="error"?"；IIQ保存失败，详情见日志":QString();if(!iiq.isEmpty())append(QString::fromUtf8(QJsonDocument(iiq).toJson(QJsonDocument::Compact)));
   const int at=wbMode->findData(object["wb_mode"].toString());const QString mode=at>=0?wbMode->itemText(at):"白平衡";
   lastWhiteBalance=renderingEnhanced?QString():QString("%1 · 估计 %2 K · 色调 %3").arg(mode).arg(qRound(object["wb_temperature_kelvin"].toDouble())).arg(object["wb_tint"].toDouble(),0,'f',1);
   if(object["wb_mode"].toString()=="auto")lastWhiteBalance+=QString(" · 可信度 %1%").arg(qRound(100*object["wb_confidence"].toDouble()));
   if(!object["warnings"].toArray().isEmpty())append("显影提示："+object["warnings"].toArray().first().toString());
   }else if(name=="error"){
    processReportedError=object["message"].toString(object["error"].toString());
    status->setText("操作失败："+DisplayPaths::text(processReportedError));
   }
 }
 void consume(bool final=false){pending+=process.readAllStandardOutput();for(;;){const int pos=pending.indexOf('\n');if(pos<0)break;const auto line=pending.left(pos).trimmed();pending.remove(0,pos+1);if(line.isEmpty())continue;append(QString::fromUtf8(line));const auto doc=QJsonDocument::fromJson(line);if(doc.isObject())event(doc.object());}if(final&&!pending.trimmed().isEmpty()){append(QString::fromUtf8(pending));const auto doc=QJsonDocument::fromJson(pending);if(doc.isObject())event(doc.object());pending.clear();}}
 QString receiveState()const{if(watchRequested&&rearmDeadline){const qint64 remaining=rearmDeadline->remainingTime();return QString(initialArmWaiting?"预位前等待 %1 秒；暂勿释放快门":"拍后等待 %1 秒；暂勿释放快门").arg((remaining+999)/1000);}return receiverArmed?(frameReceiving?"正在接收 RAW":"持续接收已就绪"):watchRequested?"正在连接后背":"接收已暂停";}
 void maybeClose(){if(closing&&receiver.state()==QProcess::NotRunning&&process.state()==QProcess::NotRunning)QTimer::singleShot(0,this,[this]{close();});}
 void failCapture(const QString &title,const QString &detail){
  if(captureFailure.isEmpty())playSound(SoundFeedback::Error);
  captureFailure=title;
  captureFailureDetail=DisplayPaths::text(detail);
  watchRequested=false;
  nextFramePending=false;
  pendingIso=0;
  status->setText(title+"："+captureFailureDetail);
  busy(process.state()!=QProcess::NotRunning);
 }
  void finishFrameDevelopment(bool success,const QString &error=QString(),
                              const QString &webDetail={},const QString &savedKind={}){
   const auto captureId=renderCaptureId;
   renderCaptureId=0;
   if(frameBeingDeveloped.isEmpty()||frameBeingDeveloped!=activeRenderMeta){
    captureLifecycle.discard(captureId);
    return;
   }
   const auto detail=webDetail.isEmpty()?error:webDetail;
   if(!success&&cancelRequested)captureLifecycle.cancelled(captureId,"转码或保存已取消");
   else if(!success)captureLifecycle.failed(captureId,detail);
   else if(!savedKind.isEmpty())captureLifecycle.saved(captureId,savedKind);
   else captureLifecycle.discard(captureId);
  frameBeingDeveloped.clear();
  if(!success){failCapture("照片处理失败",error);return;}
  nextFramePending=watchRequested&&!singleCapture;
 }
 void advanceJobs(){
  if(closing){maybeClose();return;}if(process.state()!=QProcess::NotRunning)return;
  if(pendingIso>0&&receiver.state()==QProcess::NotRunning){const int wanted=pendingIso;pendingIso=0;const auto d=devices->currentData().toJsonObject();start("iso",{"set-iso","--device",d["device"].toString(),"--iso",QString::number(wanted)});return;}
   if(!renderQueue.isEmpty()){const auto job=renderQueue.dequeue();neutralBox.clear();render(job.meta,job.options,job.captureId);return;}
  if(redevelopRequested&&!currentMeta.isEmpty()){render(currentMeta);return;}
  if(nextFramePending&&receiver.state()==QProcess::NotRunning){
   nextFramePending=false;
   startReceiver();
  }
 }
 bool mirrorRenderedFrame(){
   if(publishingFrame())return false;
   if(!framesToMirror.remove(activeRenderMeta))return false;
   captureLifecycle.advance(renderCaptureId,"saving");
  start("mirror",{QCoreApplication::applicationDirPath()+"/../share/tools/mirror_capture.py",
                   QFileInfo(activeRenderMeta).absolutePath(),mirrorRoot},"python3");
  status->setText("正在保存 SD 卡副本…");
  return true;
 }
 QJsonObject activeRenderOptions,lastRenderReport;
 bool publishFrame(const QJsonObject &report){
  const auto iiq=report["iiq"].toObject();
  if(iiq["status"]!="saved"){
   finishFrameDevelopment(false,iiq["error"].toString("IIQ 封装失败，原始数据仍保存在接收缓存"));
   return false;
  }
  QFile file(activeRenderMeta);
  if(!file.open(QIODevice::ReadOnly)){
   finishFrameDevelopment(false,"无法读取照片日期和名称");
   return false;
  }
  const auto meta=QJsonDocument::fromJson(file.readAll()).object();
  auto stem=PhotoOutput::stem(meta);
  if(stem.isEmpty())stem=QString("capture-%1-%2").arg(meta["captured_at_unix_ms"].toVariant().toLongLong()).arg(listenNumber);
  const auto zone=QTimeZone(meta["captured_at_timezone"].toString(qEnvironmentVariable("PHASEONE_EXIF_TIMEZONE")).toUtf8());
  auto shot=QDateTime::fromMSecsSinceEpoch(meta["captured_at_unix_ms"].toVariant().toLongLong());
  if(zone.isValid())shot=shot.toTimeZone(zone);
  if(shot.toMSecsSinceEpoch()<=0)shot=QFileInfo(activeRenderMeta).lastModified();
  const auto layout=activeRenderOptions["photo_folder_layout"].toString();
  const QString folder=layout=="flat"?QString():shot.toString(layout=="year"?"yyyy":layout=="month"?"yyyy/MM":layout=="day"?"yyyy/MM/dd":"yyyyMM");
  auto destination=QDir(publicationPrimary);
   firstPublishedPreview=destination.filePath((folder.isEmpty()?QString():folder+"/")+stem+(renderPreviewOnly?".IIQ":".jpg"));
   captureLifecycle.advance(renderCaptureId,"saving");
  start("publish",{QCoreApplication::applicationDirPath()+"/../share/tools/mirror_capture.py","publish",
    QFileInfo(activeRenderMeta).absolutePath(),QFileInfo(iiq["output"].toString()).fileName(),
    renderPreviewOnly?QString():QFileInfo(renderedPath).fileName(),publicationPrimary,publicationSecondary,
    folder,stem},"python3");
  status->setText("正在保存照片…");
  return true;
 }
 void failArming(const QString &detail){failCapture("预位失败",detail);}
 void retryDiscovery(){
  if(qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1){
   const auto bridge=FirewireBridge::inspect();
   if(FirewireBridge::definitelyUnavailable(bridge)){failArming(FirewireBridge::text(bridge));return;}
  }
  if(singleCapture||discoveryDeadline.hasExpired()){
   const auto device=devices->currentData().toJsonObject();
   QString reason=device["capability_error"].toString();
   if(reason.isEmpty())reason=status->text();
   failArming(reason);
   return;
  }
  QTimer::singleShot(2000,this,[this]{if(!watchRequested||closing||receiver.state()!=QProcess::NotRunning||pendingIso>0)return;if(process.state()!=QProcess::NotRunning){retryDiscovery();return;}refreshDevices();});
 }
 void prepareReceiver(){
  if(powerBlocked){failArming("板载后背供电已关闭");return;}
  if(storageBlocked){failArming("照片存储暂不可写，请检查存储设置");return;}
  const auto recoveryDevice=devices->currentData().toJsonObject();
  const auto guid=recoveryDevice["guid"].toString();
  if(!expectedGuid.isEmpty()&&guid!=expectedGuid){
   status->setText("正在等待原后背恢复，或等待唯一可用的替换后背");
   retryDiscovery();
   return;
  }
  if(recoveryDevice["recognized"].toBool()&&!recoveryDevice["capability_error"].toString().isEmpty()
     &&qEnvironmentVariableIntValue("PHASEONE_RECOVER_STALE")
     &&(recoveryDevice["model_id"].toInt()==0x42||recoveryDevice["model_id"].toInt()==0x50)
     &&(expectedGuid.isEmpty()||expectedGuid==recoveryDevice["guid"].toString())){
   const QString key=recoveryDevice["guid"].toString()+":"+QString::number(recoveryDevice["generation"].toInt());
   if(identityRecoveryKey!=key){identityRecoveryKey=key;status->setText("正在关闭残留传输，随后重新读取后背状态…");start("recover-identity",{"recover","--device",recoveryDevice["device"].toString(),"--expected-guid",recoveryDevice["guid"].toString()});return;}
  }
  const auto d=devices->currentData().toJsonObject();if(!canReceive(d)){if(d["recognized"].toBool()&&!d["capability_error"].toString().isEmpty()){status->setText("后背状态读取暂未完成，正在自动重试…");retryDiscovery();return;}if(d["recognized"].toBool()||d["provider"].toString()=="leaf-sbp2")failArming(enhancedBack(d)?(!QFileInfo(enhancedPreviewTool()).isExecutable()?QString("缺少 Enhanced IIQ 显影组件"):d["enhanced_capture_reason"].toString("Enhanced 后背能力不满足收图条件")):QString("型号已识别，但尚未支持 RAW 采集"));else startReceiver();return;}
  if(enhancedBack(d)){
   expectedGuid=guid;identityRecoveryKey.clear();pendingIso=0;
   startReceiver();
   return;
  }
  expectedGuid=guid;identityRecoveryKey.clear();wantedIso=iso->currentData().toInt();pendingIso=wantedIso;if(qEnvironmentVariableIntValue("PHASEONE_RECOVER_STALE")){start("recover",{"recover","--device",d["device"].toString(),"--expected-guid",d["guid"].toString()});}else advanceJobs();
 }
 void startReceiver(){
  if(powerBlocked||storageBlocked||!watchRequested||closing||receiver.state()!=QProcess::NotRunning)return;
  const auto d=devices->currentData().toJsonObject();
  if(!canReceive(d)||(!expectedGuid.isEmpty()&&d["guid"].toString()!=expectedGuid)){status->setText(d.isEmpty()?QString("未检测到后背，请检查后背供电和火线电缆"):QString("等待已选且协议已验证的后背连接…"));retryDiscovery();return;}
  if(!mirrorRoot.isEmpty()){
   const QStorageInfo mirrorSpace(mirrorRoot);
   if(!QFileInfo(mirrorRoot).isDir()||!mirrorSpace.isReady()||mirrorSpace.isReadOnly()||mirrorSpace.bytesAvailable()<512LL*1024*1024){
    failArming("双写需要可写且空间充足的 SD 卡");return;
   }
  }
  const QString photoRoot=qEnvironmentVariable("PHASEONE_PHOTO_DIR");QStorageInfo space(photoRoot);if(!photoRoot.isEmpty()&&(!QFileInfo(photoRoot).isDir()||!space.isValid()||space.isReadOnly()||space.bytesAvailable()<512LL*1024*1024)){failArming("照片存储不可写或空间不足，请检查存储设置");return;}
   expectedGuid=d["guid"].toString();receiverPending.clear();receiverErrorTail.clear();receivingRenderOptions={};receivingCaptureId=0;frameCompletedByReceiver=false;receiverArmed=false;frameReceiving=false;receiverStopping=false;rearmDeadline.reset();
  publicationPrimary=photoRoot;
  publicationSecondary=mirrorRoot;
  const auto stagingRoot=qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1?
     qEnvironmentVariable("PHASEONE_CAPTURE_STAGING","/userdata/phaseone/capture-staging"):photoRoot;
  if(qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1){
   const auto workspace=qEnvironmentVariable("PHASEONE_CAPTURE_WORK_MOUNT");
   if(!workspace.isEmpty()){
    const QStorageInfo scratch(stagingRoot);
    if(!scratch.isValid()||!scratch.isReady()||scratch.isReadOnly()||
       scratch.rootPath()!=workspace||scratch.fileSystemType()!="ext4"){
     failArming("拍摄暂存卷未挂载或不可写");
     return;
    }
    trimIncompleteCaptures(stagingRoot,true);
    if(QStorageInfo(stagingRoot).bytesAvailable()<CaptureWorkspaceMinimum)
     trimIncompleteCaptures(stagingRoot,false);
    if(QStorageInfo(stagingRoot).bytesAvailable()<CaptureWorkspaceMinimum){
     failArming("拍摄暂存剩余空间不足，未保存的 RAW 仍在暂存卷中");
     return;
    }
   }else{
    const QStorageInfo scratch(QFileInfo(stagingRoot).absolutePath());
    if(!scratch.isReady()||scratch.bytesAvailable()<qint64(1536)*1024*1024){
     failArming("系统分区可用空间不足，无法暂存本次 RAW 和显影文件");
     return;
    }
   }
  }
  outputDirectory=QDir(stagingRoot.isEmpty()?QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).filePath("PhaseOne"):stagingRoot)
     .filePath("continuous-"+QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-zzz")+QString("-%1-%2").arg(QCoreApplication::applicationPid()).arg(++listenNumber));
  receivingEnhanced=enhancedBack(d);
  QStringList args{"listen","--device",d["device"].toString(),"--output",outputDirectory,"--frame-timeout","15"};
  if(receivingEnhanced)args<<"--expected-guid"<<expectedGuid<<"--expected-protocol"<<"enhanced";
  else {
   args<<"--iso"<<QString::number(iso->currentData().toInt());
   if(d["capture_protocol"].toString()=="legacy")args<<"--expected-guid"<<expectedGuid<<"--expected-protocol"<<"legacy";
  }
  bool delayValid=false;int rearmDelay=qEnvironmentVariableIntValue("PHASEONE_REARM_DELAY_MS",&delayValid);if(!delayValid||rearmDelay<0||rearmDelay>60000)rearmDelay=5000;args<<"--rearm-delay-ms"<<QString::number(rearmDelay);
  // Each invocation receives exactly one RAW. Keep the next transfer closed until JPEG/SD writes finish.
  args<<"--frames"<<"1";
  append("接收启动 "+cli->text()+" "+args.join(' '));receiver.setProgram(cli->text());receiver.setArguments(args);receiver.start();busy(process.state()!=QProcess::NotRunning);status->setText(receiveState());
 }
 void consumeReceiver(bool final=false){
  receiverPending+=receiver.readAllStandardOutput();
  while(receiverPending.contains('\n')||(final&&!receiverPending.isEmpty())){
   const int at=receiverPending.indexOf('\n');const auto line=(at<0?receiverPending:receiverPending.left(at)).trimmed();if(at<0)receiverPending.clear();else receiverPending.remove(0,at+1);if(line.isEmpty())continue;append(QString::fromUtf8(line));const auto object=QJsonDocument::fromJson(line).object();const auto name=object["event"].toString();
   if(name=="armed"){if(!receiverArmed)playSound(SoundFeedback::Ready);discoveryDeadline=QDeadlineTimer(QDeadlineTimer::Forever);rearmDeadline.reset();receiverArmed=true;singleArmedOnce=singleCapture;frameReceiving=false;status->setText(singleCapture?"单次已预位，请释放机械快门":"持续接收已就绪；释放机械快门后将自动显示照片");}
   else if(name=="calibration-preparing"){status->setText("正在核对后背单机校准与缺陷列表…");}
   else if(name=="calibration-download-started"){status->setText(QString("正在从后背读取 %1 字节工厂校准及缺陷列表…").arg(object["bytes"].toInt()));}
   else if(name=="calibration-download-progress"){status->setText(QString("正在读取工厂校准及缺陷列表：%1 / %2 字节").arg(object["received_bytes"].toInt()).arg(object["total_bytes"].toInt()));}
   else if(name=="calibration-ready"){status->setText("单机校准与缺陷列表已绑定；正在准备接收…");}
   else if(name=="calibration-error"){status->setText("单机校准读取失败；继续接收原始RAW，详情见日志");}
   else if(name=="rearm_delay"){initialArmWaiting=receivingEnhanced?receivedFrames==0:object["initial_arm"].toBool();receiverArmed=false;frameReceiving=false;rearmDeadline.emplace(qMax(qint64(0),object["remaining_ms"].toVariant().toLongLong()));status->setText(receiveState());}
    else if(name=="receiving"){
     if(!receivingCaptureId&&!receiverStopping&&!closing)receivingCaptureId=captureLifecycle.begin();
     if(!frameReceiving)receivingRenderOptions=incomingRenderOptions();
     frameReceiving=true;status->setText(QString("正在接收第 %1 张 RAW").arg(receivedFrames+1));
    }
   else if(name=="frame_complete"){
    const bool enhanced=object["capture_protocol"].toString()=="enhanced";
    if(enhanced!=receivingEnhanced||(enhanced&&(!object["transport_complete"].toBool()||
        !captureFile(object["frame_metadata"].toString(),outputDirectory,"enhanced-frame.json")||
        !captureFile(object["iiq_file"].toString(),outputDirectory,"capture.IIQ")))){
     const auto detail=object["iiq_error"].toString("未生成有效 IIQ 或收图协议不匹配");
     if(!receivingCaptureId&&!receiverStopping&&!closing)receivingCaptureId=captureLifecycle.begin();
     captureLifecycle.failed(receivingCaptureId,detail);
     receivingCaptureId=0;
     frameReceiving=false;receiverArmed=false;
     failCapture("照片处理失败",detail+"；请检查接收缓存");
     continue;
    }
    singleArmedOnce=singleCapture;
    ++receivedFrames;playSound(SoundFeedback::Raw);
    initialArmWaiting=false;frameReceiving=false;receiverArmed=false;rearmDeadline.reset();
    frameCompletedByReceiver=true;
    const QString meta=object[enhanced?"frame_metadata":"meta"].toString();
    QFile shot(meta);
    QJsonObject registers;
    if(shot.open(QIODevice::ReadOnly))
        registers=QJsonDocument::fromJson(shot.readAll()).object()["camera_status"].toObject()["registers"].toObject();
    if(registers["image_counter"].isDouble()&&devices->currentIndex()>=0){
     auto device=devices->currentData().toJsonObject();
     auto info=device["back_info"].toObject();
     info["lifetime_captures"]=registers["image_counter"];
     device["back_info"]=info;
     const QSignalBlocker blocker(devices);
     devices->setItemData(devices->currentIndex(),device);
    }
    frameBeingDeveloped=meta;
    if(!mirrorRoot.isEmpty()&&qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")!=1)framesToMirror.insert(meta);
     if(!receivingCaptureId&&!receiverStopping&&!closing)receivingCaptureId=captureLifecycle.begin();
     captureLifecycle.advance(receivingCaptureId,"queued");
     renderQueue.enqueue({meta,receivingRenderOptions.isEmpty()?incomingRenderOptions():receivingRenderOptions,receivingCaptureId});
     receivingCaptureId=0;
    receivingRenderOptions={};
    append(QString("RAW %1 已保存，正在等待 JPEG 转码").arg(receivedFrames));
    advanceJobs();
   }
   else if(name=="stopped"){rearmDeadline.reset();receiverArmed=false;frameReceiving=false;}
   else if(name=="error"){
    const bool beforeReady=!receiverArmed&&!frameReceiving;
    receiverArmed=false;frameReceiving=false;
     const auto error=object["error"].toString();
     if(!receiverStopping){
      const auto detail=error.contains("H25 image packet")?"RAW 缺包，请重拍":error.section("; partial transport",0,0);
      if(!receivingCaptureId&&!beforeReady&&!frameCompletedByReceiver&&!closing)
       receivingCaptureId=captureLifecycle.begin();
      const auto actual=error.section("; partial transport",0,0).trimmed();
      captureLifecycle.failed(receivingCaptureId,actual.isEmpty()?object["message"].toString():actual);
      failCapture(beforeReady?"预位失败":"接收失败",detail);
    }
   }
   busy(process.state()!=QProcess::NotRunning);
  }
 }
 void receiverFinished(int code,QProcess::ExitStatus exit){
  consumeReceiver(true);
   const bool beforeReady=!receiverArmed&&!frameReceiving;
   const bool unfinished=watchRequested&&!frameCompletedByReceiver;
   if(receiverStopping)captureLifecycle.cancelled(receivingCaptureId,"RAW 接收已取消");
   else if(receivingCaptureId||(!beforeReady&&unfinished&&(code!=0||exit!=QProcess::NormalExit||singleCapture))){
    if(!receivingCaptureId&&!closing)receivingCaptureId=captureLifecycle.begin();
    const auto stderrDetail=QString::fromUtf8(receiverErrorTail+receiver.readAllStandardError()).trimmed().section('\n',-1);
    const auto reason=QString("接收进程未完成本帧 RAW，退出码 %1。").arg(code);
    captureLifecycle.failed(receivingCaptureId,stderrDetail.isEmpty()?reason:reason+" "+stderrDetail);
   }
   receivingCaptureId=0;
  if(singleCapture){watchRequested=false;pendingIso=0;}rearmDeadline.reset();receiverArmed=false;frameReceiving=false;busy(process.state()!=QProcess::NotRunning);
  if(closing){maybeClose();return;}
  if(receiverStopping){receiverStopping=false;if(code!=0||exit!=QProcess::NormalExit){pendingIso=0;watchRequested=false;status->setText("接收停止时恢复未确认，请检查日志");busy(process.state()!=QProcess::NotRunning);return;}if(pendingIso>0||!renderQueue.isEmpty()){advanceJobs();return;}status->setText("接收已暂停；后背配置已恢复");return;}
  if(frameCompletedByReceiver){
   if(code!=0||exit!=QProcess::NormalExit){
    watchRequested=false;nextFramePending=false;
    append("本帧 RAW 已保存，接收进程异常退出，已暂停再次预位");
   }
   advanceJobs();
   return;
  }
  if(unfinished&&(code!=0||exit!=QProcess::NormalExit||singleCapture)){
   failCapture(beforeReady?"预位失败":"接收失败",QString("接收进程提前退出，退出码 %1。").arg(code));
   return;
  }
  if(watchRequested){append("接收进程结束；2秒后重新探测相同GUID");retryDiscovery();}
  advanceJobs();
 }
  void cancelOperation(){
   captureLifecycle.cancelled(receivingCaptureId,"RAW 接收已取消");
  if(watchRequested||receiver.state()!=QProcess::NotRunning){watchRequested=false;nextFramePending=false;pendingIso=0;receiverStopping=true;status->setText("正在暂停接收并恢复后背配置…");if(receiver.state()!=QProcess::NotRunning)receiver.terminate();else{receiverStopping=false;status->setText("接收已暂停");}busy(process.state()!=QProcess::NotRunning);return;}
  if(process.state()!=QProcess::NotRunning){cancelRequested=true;process.terminate();cancel->setEnabled(false);}
 }

 protected:
 bool eventFilter(QObject *target,QEvent *event)override{if(target==scroll->viewport()&&event->type()==QEvent::Resize){QTimer::singleShot(0,this,[this]{scaleImage();});}if(event->type()==QEvent::Gesture){auto *g=static_cast<QGestureEvent*>(event);if(auto *pinch=static_cast<QPinchGesture*>(g->gesture(Qt::PinchGesture))){zoomAt(pinch->scaleFactor()/std::max(.001,pinch->lastScaleFactor()),scroll->viewport()->mapToGlobal(pinch->centerPoint().toPoint()));g->accept();return true;}}if(target==scroll->viewport()&&event->type()==QEvent::ContextMenu){auto *menuEvent=static_cast<QContextMenuEvent*>(event);auto *preview=static_cast<PreviewLabel*>(imageLabel);if(preview->menuRequested){preview->menuRequested(menuEvent->globalPos());return true;}}if(target==scroll->viewport()&&event->type()==QEvent::MouseButtonDblClick){auto *mouse=static_cast<QMouseEvent*>(event);if(mouse->button()==Qt::LeftButton&&!pickingNeutral){fitImage();return true;}}if(target==scroll->viewport()&&event->type()==QEvent::Wheel){auto *wheel=static_cast<QWheelEvent*>(event);const double steps=wheel->angleDelta().y()?wheel->angleDelta().y()/120.:wheel->pixelDelta().y()/120.;if(steps!=0){
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
 zoomAt(std::pow(1.2,steps),wheel->globalPosition().toPoint());
#else
 zoomAt(std::pow(1.2,steps),wheel->globalPos());
#endif
 return true;}}if(event->type()==QEvent::KeyPress){auto *key=static_cast<QKeyEvent*>(event);if((key->key()==Qt::Key_Return||key->key()==Qt::Key_Enter)&&key->modifiers()==Qt::NoModifier){if(auto *button=qobject_cast<QPushButton*>(target)){if(button->isEnabled())button->click();return true;}}}return QMainWindow::eventFilter(target,event);}
 void resizeEvent(QResizeEvent *e)override{QMainWindow::resizeEvent(e);scaleImage();}
  void closeEvent(QCloseEvent *e)override{captureLifecycle.reset();if(receiver.state()!=QProcess::NotRunning||process.state()!=QProcess::NotRunning){closing=true;watchRequested=false;receiverStopping=true;if(receiver.state()!=QProcess::NotRunning)receiver.terminate();if(process.state()!=QProcess::NotRunning)process.terminate();e->ignore();}else e->accept();}

 bool beginCapture(bool single){
  if(watchRequested||receiver.state()!=QProcess::NotRunning||process.state()!=QProcess::NotRunning)return false;
  if(powerBlocked||storageBlocked){
   failArming(powerBlocked?"板载后背供电尚未就绪":"照片存储暂不可写，请检查存储设置");
   return false;
  }
  if(qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1){
   const auto bridge=FirewireBridge::inspect();
   if(FirewireBridge::definitelyUnavailable(bridge)){
    failArming(FirewireBridge::text(bridge));
    return false;
   }
  }
   singleCapture=single;
   singleArmedOnce=false;
  discoveryDeadline.setRemainingTime(8000);
  expectedGuid=devices->currentData().toJsonObject()["guid"].toString();
  identityRecoveryKey.clear();
  captureFailure.clear();captureFailureDetail.clear();
  nextFramePending=false;
  watchRequested=true;
  if(canReceive(devices->currentData().toJsonObject()))prepareReceiver();
  else refreshDevices();
  return true;
 }

 public:
 void setAutomatic(bool value){watchRequested=value;}
 void setCaptureSnapshot(const QString &path){captureSnapshot=path;}
 void setInitialMeta(const QString &path){if(!QFileInfo::exists(path))throw std::runtime_error("--initial-meta file does not exist");currentMeta=QFileInfo(path).absoluteFilePath();scheduleRedevelop();}
 void queueCapture(int wanted){if(wanted<=0||wanted>65535)throw std::runtime_error("--capture-iso must be 1..65535");wantedIso=wanted;watchRequested=true;}
 void refreshDevices(){
  if(powerBlocked||cameraPowerOff||closing||receiver.state()!=QProcess::NotRunning||process.state()!=QProcess::NotRunning)return;
  probeInvalidated=false;
  lastDeviceProbe.start();
  start("probe",{"probe"});
 }
 void showPreview(const QString &path){const auto adjacent=QFileInfo(path).dir().filePath("meta.json");currentMeta=QFileInfo::exists(adjacent)?adjacent:QString();publishedPreview=path;previewTurns=0;image=QPixmap::fromImage(PhotoOutput::read(path,QSize(16384,16384)));renderedPath=path;scaleImage();status->setText(QString("照片预览 %1 × %2：%3").arg(image.width()).arg(image.height()).arg(DisplayPaths::file(path)));}
 explicit Viewer(std::function<void(QWidget *)> startupBatteryReady){setWindowTitle("Phase / Field");resize(1920,1080);auto *root=new QWidget;auto *layout=new QVBoxLayout(root);auto *controls=new QHBoxLayout;cli=new QLineEdit(qEnvironmentVariable("PHASEONE_CLI","phaseone"));cli->setPlaceholderText("Rust phaseone 可执行文件路径");cli->setMaximumWidth(340);devices=new QComboBox;devices->setObjectName("devices");devices->setMinimumWidth(300);iso=new QComboBox;iso->setObjectName("iso");iso->addItem("50",50);refresh=new QPushButton("刷新后背");setIso=new QPushButton("设置 ISO");queryFeatures=new QPushButton("读取型号功能");queryFeatures->setObjectName("queryFeatures");capture=new QPushButton("开始持续接收");cancel=new QPushButton("取消");capture->setObjectName("startReceiver");cancel->setObjectName("pauseReceiver");setIso->setObjectName("setIso");cancel->setEnabled(false);controls->addWidget(devices,1);controls->addWidget(iso);controls->addWidget(refresh);controls->addWidget(setIso);controls->addWidget(queryFeatures);controls->addWidget(capture);controls->addWidget(cancel);layout->addLayout(controls);featureSummary=new QLabel("等待后背连接");featureSummary->setObjectName("cameraFeatures");featureSummary->setWordWrap(true);layout->addWidget(featureSummary);
 auto *second=new QHBoxLayout;second->addWidget(new QLabel("CLI"));second->addWidget(cli);load=new QPushButton("载入离线 meta.json");zoom=new QPushButton("显示 100%");zoom->setObjectName("previewZoom");second->addWidget(load);second->addWidget(zoom);auto *rotate=new QPushButton("旋转预览 90°");rotate->setObjectName("rotatePreview");second->addWidget(rotate);connect(rotate,&QPushButton::clicked,this,[this]{if(!image.isNull()){image=image.transformed(QTransform().rotate(90));previewTurns=(previewTurns+1)%4;scaleImage();}});auto *redevelop=new QPushButton("重新显影");second->addWidget(redevelop);auto *neutral=new QPushButton("点取中性灰");neutral->setObjectName("pickNeutral");second->addWidget(neutral);connect(redevelop,&QPushButton::clicked,this,[this]{scheduleRedevelop();});connect(neutral,&QPushButton::clicked,this,[this]{if(process.state()==QProcess::NotRunning&&!currentMeta.isEmpty()){pickingNeutral=true;scroll->setProperty("picking",true);imageLabel->setCursor(Qt::CrossCursor);static_cast<PreviewLabel*>(imageLabel)->beginPick(imageLabel->mapFrom(scroll->viewport(),scroll->viewport()->rect().center()));status->setText("选择已知中性的灰白表面：鼠标点击，或方向键移动十字、Shift+方向键微调、Enter确认、Esc取消");}});second->addStretch();layout->addLayout(second);
 auto *colorRow=new QHBoxLayout;colorRow->addWidget(new QLabel("显影"));colorPipeline=new QComboBox;colorPipeline->setObjectName("colorPipeline");colorPipeline->addItem("基础显影", "generic");colorPipeline->addItem("C1 原厂兼容 · legacy（验证中）", "c1-lightphase");colorPipeline->addItem("C1 原厂兼容 · V9 float（验证中）", "c1-lightphase-v9");colorPipeline->addItem("C1 P25 · 专用原厂曲线和 ICC", "c1-p25-v9");colorPipeline->setToolTip("原厂兼容：LightPhase 原始 ICC 与恢复的曲线；去马赛克和暗场尚未完全复刻");colorRow->addWidget(colorPipeline);colorRow->addWidget(new QLabel("相机色彩"));cameraProfile=new QComboBox;cameraProfile->setObjectName("cameraProfile");for(const auto &item:QList<QPair<QString,QString>>{{"产品 / 闪光","Product Flash"},{"户外 / 日光","Outdoor Daylight"},{"人像 / 自然","Portrait Natural"},{"产品 / 钨丝灯","Product Tungsten"}})cameraProfile->addItem(item.first,item.second);cameraProfile->addItem("通用 · H25","Generic");cameraProfile->addItem("柔和灰阶 · H25","Generic - Easy Gray");colorRow->addWidget(cameraProfile);colorRow->addStretch();layout->addLayout(colorRow);
 auto *whiteBalanceRow=new QHBoxLayout;whiteBalanceRow->addWidget(new QLabel("白平衡"));wbMode=new QComboBox;wbMode->setObjectName("wbMode");
 for(const auto &item:QList<QPair<QString,QString>>{{"自动","auto"},{"日光","daylight"},{"闪光灯","flash"},{"阴天","cloudy"},{"阴影","shade"},{"钨丝灯","tungsten"},{"荧光灯","fluorescent"},{"HMI 灯","hmi"},{"拍摄时","shot"},{"锁定白平衡","locked"},{"自定色温 / 色调","custom-temperature"}})wbMode->addItem(item.first,item.second);
 wbMode->setItemData(wbMode->findData("shot"),"读取 RAW 中的拍摄时白平衡；实时传输无此元数据时使用日光并在显影报告中提示",Qt::ToolTipRole);whiteBalanceRow->addWidget(wbMode);wbAutoMethod=new QComboBox;wbAutoMethod->setObjectName("wbAutoMethod");wbAutoMethod->addItem("原厂自动 V2012","camera-auto");wbAutoMethod->addItem("灰像素检测","grayness-index");wbAutoMethod->addItem("Shades of Gray","shades-of-gray");wbAutoMethod->addItem("灰世界","gray-world");whiteBalanceRow->addWidget(wbAutoMethod);
 wbStrength=new QSpinBox;wbStrength->setObjectName("wbStrength");wbStrength->setRange(0,100);wbStrength->setSuffix(" %");wbStrength->setValue(100);wbStrength->setToolTip("自动白平衡校正强度；100% 使用完整估计");whiteBalanceRow->addWidget(new QLabel("强度"));whiteBalanceRow->addWidget(wbStrength);
 wbBias=new QSpinBox;wbBias->setObjectName("wbBias");wbBias->setRange(-1000,1000);wbBias->setSingleStep(100);wbBias->setSuffix(" K");wbBias->setToolTip("自动白平衡冷暖偏移（应用级设置）");whiteBalanceRow->addWidget(new QLabel("自动偏移"));whiteBalanceRow->addWidget(wbBias);whiteBalanceRow->addStretch();layout->addLayout(whiteBalanceRow);
 auto *temperatureRow=new QHBoxLayout;wbTemperature=new QSpinBox;wbTemperature->setObjectName("wbTemperature");wbTemperature->setRange(800,14000);wbTemperature->setSingleStep(100);wbTemperature->setValue(5500);wbTemperature->setSuffix(" K");wbTint=new QSpinBox;wbTint->setObjectName("wbTint");wbTint->setRange(-100,100);wbTint->setToolTip("原程序色调单位：负值偏绿，正值偏洋红；极值受增益限幅影响");temperatureRow->addWidget(new QLabel("自定色温"));temperatureRow->addWidget(wbTemperature);temperatureRow->addWidget(new QLabel("色调（绿 − / 洋红 +）"));temperatureRow->addWidget(wbTint);lockWhiteBalance=new QPushButton("锁定当前白平衡");lockWhiteBalance->setObjectName("lockWhiteBalance");lockWhiteBalance->setToolTip("固定当前照片的白平衡用于后续拍摄；晨昏暖光不会被逐张重新中和。Ctrl+L 锁定");temperatureRow->addWidget(lockWhiteBalance);temperatureRow->addWidget(new QLabel("白平衡从下一张生效"));temperatureRow->addStretch();layout->addLayout(temperatureRow);
 useRenderSettings("LightPhase");
 wbDebounce.setSingleShot(true);wbDebounce.setInterval(350);connect(&wbDebounce,&QTimer::timeout,this,[this]{advanceJobs();});const auto wbChanged=[this]{neutralBox.clear();pickingNeutral=false;if(imageLabel){imageLabel->unsetCursor();static_cast<PreviewLabel*>(imageLabel)->endPick();}if(scroll)scroll->setProperty("picking",false);updateWbControls();saveWbSettings();};connect(cameraProfile,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[wbChanged](int){wbChanged();});connect(lockWhiteBalance,&QPushButton::clicked,this,[this,wbChanged]{if(renderedWb.size()!=3)return;lockedWb=renderedWb;const int at=wbMode->findData("locked");if(wbMode->currentIndex()==at)wbChanged();else wbMode->setCurrentIndex(at);});connect(colorPipeline,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[wbChanged](int){wbChanged();});connect(wbMode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[wbChanged](int){wbChanged();});connect(wbAutoMethod,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[wbChanged](int){wbChanged();});for(auto *control:{wbStrength,wbTemperature,wbTint,wbBias})connect(control,QOverload<int>::of(&QSpinBox::valueChanged),this,[wbChanged](int){wbChanged();});
 status=new QLabel("请连接后背。支持情况以探测结果与协议验证为准。");status->setObjectName("receiverStatus");status->setWordWrap(true);layout->addWidget(status);auto *note=new QLabel("曝光由机械快门同步触发；是否需唤醒取决于后背与机身的待拍状态。RAW → 相机白平衡 / 灯光预设 / 中性点校正 → GPU 全分辨率显影 → JPEG。仅验证的协议允许写入。");note->setWordWrap(true);layout->addWidget(note);
 scroll=new QScrollArea;scroll->setObjectName("previewScroll");scroll->viewport()->installEventFilter(this);auto *preview=new PreviewLabel("全分辨率 JPEG 将显示在此处");preview->setObjectName("preview");preview->setFocusPolicy(Qt::StrongFocus);imageLabel=preview;preview->setMinimumSize(320,80);preview->panBy=[this](QPoint delta){if(!pickingNeutral){scroll->horizontalScrollBar()->setValue(scroll->horizontalScrollBar()->value()-delta.x());scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->value()-delta.y());}};preview->panEnded=[this]{updatePreviewCursor();};preview->fitRequested=[this]{fitImage();};preview->wheelZoom=[this](double factor,QPoint global){zoomAt(factor,global);};preview->menuRequested=[this,rotate,neutral,redevelop](QPoint){showPreviewActions(rotate,neutral,redevelop);};preview->pickCancelled=[this]{pickingNeutral=false;updatePreviewCursor();status->setText(receiveState()+"；已取消中性点选择");};preview->picked=[this](QPoint p){if(!pickingNeutral||image.isNull()||process.state()!=QProcess::NotRunning)return;pickingNeutral=false;scroll->setProperty("picking",false);imageLabel->unsetCursor();QFile mf(currentMeta);if(!mf.open(QIODevice::ReadOnly))return;const auto box=neutralBoxForPreviewPoint(QJsonDocument::fromJson(mf.readAll()).object(),p,imageLabel->size(),previewTurns);if(box.size()!=4)return;neutralBox=QString("%1,%2,%3,%4").arg(box[0].toInt()).arg(box[1].toInt()).arg(box[2].toInt()).arg(box[3].toInt());render(currentMeta);};imageLabel->setAlignment(Qt::AlignCenter);scroll->setWidget(imageLabel);scroll->setAlignment(Qt::AlignCenter);layout->addWidget(scroll,1);log=new QPlainTextEdit;log->setReadOnly(true);log->setMaximumBlockCount(2000);log->setMaximumHeight(170);layout->addWidget(log);setCentralWidget(root);
 auto *keyboardHelp=new QLabel("键盘：Tab / Shift+Tab 切换控件；方向键调整；Enter / Space 确认。Ctrl+I ISO；Ctrl+B 白平衡；Ctrl+Space 接收/暂停；Ctrl+Enter 重新显影；Ctrl+0 适合窗口；Ctrl+1 原尺寸；Ctrl+R 旋转；Ctrl+G 中性点；Ctrl+L 锁定白平衡；F11 全屏。鼠标：滚轮缩放、左键拖动、双击适配、右键菜单。");keyboardHelp->setObjectName("keyboardHelp");keyboardHelp->setWordWrap(true);layout->insertWidget(layout->count()-2,keyboardHelp);
 for(auto *button:root->findChildren<QPushButton*>())button->installEventFilter(this);
 QList<QWidget*> tabOrder{devices,iso,refresh,setIso,queryFeatures,capture,cancel,cli,load,zoom,rotate,redevelop,neutral,colorPipeline,cameraProfile,wbMode,wbAutoMethod,wbStrength,wbBias,wbTemperature,wbTint,lockWhiteBalance,preview,log};for(int i=1;i<tabOrder.size();++i)QWidget::setTabOrder(tabOrder[i-1],tabOrder[i]);
 const auto shortcut=[this](const QString &keys,const std::function<void()> &action){auto *s=new QShortcut(QKeySequence(keys),this);s->setAutoRepeat(false);connect(s,&QShortcut::activated,this,action);};
 // Ctrl+I / Ctrl+B are owned by the touch shell so hidden controls open first.
 shortcut("Ctrl+Return",[redevelop]{if(redevelop->isEnabled())redevelop->click();});shortcut("Ctrl+Enter",[redevelop]{if(redevelop->isEnabled())redevelop->click();});
 shortcut("Ctrl+L",[this]{if(lockWhiteBalance->isEnabled())lockWhiteBalance->click();});shortcut("Ctrl+0",[this]{fitImage();});shortcut("Ctrl+1",[this]{actualSize();});shortcut("Ctrl+R",[rotate]{rotate->click();});shortcut("Ctrl+G",[neutral]{neutral->click();});shortcut("F11",[this]{isFullScreen()?showNormal():showFullScreen();});
 connect(refresh,&QPushButton::clicked,this,&Viewer::refreshDevices);
 connect(devices,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int){updateSelectedDevice();});
 connect(queryFeatures,&QPushButton::clicked,this,[this]{const auto d=devices->currentData().toJsonObject();watchRequested=false;start("features",{"features","--device",d["device"].toString(),"--initialize-query-context","1"});});
 connect(setIso,&QPushButton::clicked,this,[this]{const auto d=devices->currentData().toJsonObject();if(!isoReady())return;wantedIso=iso->currentData().toInt();if(receiver.state()!=QProcess::NotRunning){pendingIso=iso->currentData().toInt();receiverStopping=true;status->setText("暂停监听，设置 ISO 后自动恢复接收…");receiver.terminate();}else start("iso",{"set-iso","--device",d["device"].toString(),"--iso",QString::number(iso->currentData().toInt())});});
 connect(capture,&QPushButton::clicked,this,[this]{beginCapture(false);});

 connect(load,&QPushButton::clicked,this,[this]{const auto p=chooseMetadata();if(!p.isEmpty())render(p);});connect(zoom,&QPushButton::clicked,this,[this]{if(fit)actualSize();else fitImage();});connect(cancel,&QPushButton::clicked,this,[this]{cancelOperation();});
  enhancedRenderDeadline.setSingleShot(true);
  connect(&enhancedRenderDeadline,&QTimer::timeout,this,[this]{
   if(operation=="render"&&renderingEnhanced&&process.state()!=QProcess::NotRunning){
    processReportedError="Enhanced 显影超时，原始数据已保留";
    process.kill();
   }
  });
  connect(&process,&QProcess::readyReadStandardOutput,this,[this]{consume();});
  connect(&process,&QProcess::readyReadStandardError,this,[this]{
   const auto data=process.readAllStandardError();
   processErrorTail=(processErrorTail+data).right(4096);
   const auto s=QString::fromUtf8(data).trimmed();if(!s.isEmpty())append(s);
  });
 connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){if(error==QProcess::FailedToStart){
  enhancedRenderDeadline.stop();
  const auto reason="无法启动程序："+process.errorString();
  if(watchRequested&&(operation=="probe"||operation=="iso"||operation=="recover"||operation=="recover-identity")){
   failArming(reason);
   return;
  }
   if(operation=="render"||operation=="mirror"||operation=="publish")finishFrameDevelopment(false,"无法启动转码或保存程序",reason);
  busy(false);status->setText(reason);if(closing)maybeClose();else advanceJobs();
 }});
 connect(&receiver,&QProcess::readyReadStandardOutput,this,[this]{consumeReceiver();});
  connect(&receiver,&QProcess::readyReadStandardError,this,[this]{
   const auto data=receiver.readAllStandardError();
   receiverErrorTail=(receiverErrorTail+data).right(4096);
   append(QString::fromUtf8(data).trimmed());
  });
 connect(&receiver,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,&Viewer::receiverFinished);
 connect(&receiver,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){if(error==QProcess::FailedToStart){receiverArmed=false;if(closing)maybeClose();else if(watchRequested)failArming("无法启动接收进程："+receiver.errorString());}});
 connect(&process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this](int code,QProcess::ExitStatus exit){enhancedRenderDeadline.stop();consume(true);const QString finishedOp=operation;busy(false);if(closing){maybeClose();return;}
   if(finishedOp=="render"){
    const auto captureTime=lastRenderReport["iiq"].toObject()["jpeg_capture_time"].toObject();
    if(captureTime["status"]=="error"){
     const auto error="JPEG 拍摄时间同步失败："+captureTime["error"].toString();
     status->setText(DisplayPaths::text(error));
     finishFrameDevelopment(false,error);
     advanceJobs();return;
    }
   }
   if(cancelRequested){status->setText(receiveState()+"；后台操作已取消");
    if(finishedOp=="render"||finishedOp=="mirror"||finishedOp=="publish")finishFrameDevelopment(false,"转码或保存已取消");
    if(finishedOp=="render"&&mirrorRenderedFrame())return;advanceJobs();return;}if(code!=0||exit!=QProcess::NormalExit){
     const auto reason=status->text().startsWith("操作失败：")?status->text():QString("后台操作失败，退出码 %1。").arg(code);
     const auto remaining=process.readAllStandardError();
     const auto stderrDetail=QString::fromUtf8(processErrorTail+remaining).trimmed().section('\n',-1);
     const auto webDetail=!processReportedError.isEmpty()?processReportedError:stderrDetail.isEmpty()?reason:stderrDetail;
    status->setText(reason);
    if((finishedOp=="probe"||finishedOp=="recover-identity")&&watchRequested)retryDiscovery();
    else if((finishedOp=="iso"||finishedOp=="recover")&&watchRequested)failArming(reason);
    if(finishedOp=="mirror"){
      finishFrameDevelopment(false,"SD 卡副本保存失败，原始照片已保存到机内",webDetail);
    }
     if(finishedOp=="render")finishFrameDevelopment(false,renderingEnhanced?"Enhanced 显影失败；原始数据保留在接收缓存":"RAW 已保存，可以重新显影",webDetail);
    if(finishedOp=="publish"){
      const auto error=QString::fromUtf8(remaining).trimmed();
      finishFrameDevelopment(false,(error.isEmpty()?QString("照片保存失败"):error)+"\n接收缓存："+outputDirectory,webDetail);
    }
    if(finishedOp=="render"&&mirrorRenderedFrame())return;
    advanceJobs();return;}
  if(finishedOp=="render"){
   if(renderingEnhanced&&
      (!captureFile(lastRenderReport["iiq"].toObject()["output"].toString(),outputDirectory,
                    "capture-preview.IIQ")||
       !captureFile(renderedPath,outputDirectory,"developed.jpg"))&&publishingFrame()){
    finishFrameDevelopment(false,"Enhanced 显影输出缺失，原始数据已保留");
    advanceJobs();return;
   }
   if(publishingFrame()&&lastRenderReport["iiq"].toObject()["status"]!="saved"){
    publishFrame(lastRenderReport);advanceJobs();return;
   }
   QPixmap developed;
   if(renderEmbedded){
    QFile report(renderedPath+".json");
    QJsonObject result;
    if(report.open(QIODevice::ReadOnly))result=QJsonDocument::fromJson(report.readAll()).object()["iiq"].toObject();
    developed=QPixmap::fromImage(PhotoOutput::embedded(result["output"].toString()));
    QFile::remove(renderedPath);
    const auto destination=result["output"].toString();
    if(!developed.isNull())QFile::rename(renderedPath+".json",destination+".json");
    if(developed.isNull()){
     finishFrameDevelopment(false,"IIQ 内嵌预览封装失败，RAW 已保留");
     if(mirrorRenderedFrame())return;
     advanceJobs();return;
    }
    renderedPath=destination;
   }else if(renderingEnhanced){
    QImageReader reader(renderedPath);
    reader.setAutoTransform(true);
    const auto size=reader.size();
    // Keep a decoded main-screen surface bounded for high-resolution backs.
    // The stored JPEG and the album's independent full-resolution path remain unchanged.
    if(size.isValid()&&qint64(size.width())*size.height()>32000000LL)
     reader.setScaledSize(size.scaled(5600,5600,Qt::KeepAspectRatio));
    developed=QPixmap::fromImage(reader.read());
    if(developed.isNull()){
     finishFrameDevelopment(false,"Enhanced JPEG 文件无法读取，原始数据已保留");
     if(mirrorRenderedFrame())return;
     advanceJobs();return;
    }
   }else if(!developed.load(renderedPath)){
    finishFrameDevelopment(false,"JPEG 文件无法读取");
    if(mirrorRenderedFrame())return;
    advanceJobs();return;
   }
   currentMeta=activeRenderMeta;publishedPreview.clear();previewTurns=0;image=std::move(developed);scaleImage();
   playSound(SoundFeedback::Render);
   status->setText(QString("%1已更新 %2 × %3").arg(renderPreviewOnly?"预览":"JPEG").arg(image.width()).arg(image.height())+lastWhiteBalance+lastIiqStatus);
   if(!captureSnapshot.isEmpty())QTimer::singleShot(150,this,[this]{grab().save(captureSnapshot);});
   if(publishingFrame()){if(publishFrame(lastRenderReport))return;advanceJobs();return;}
   if(mirrorRenderedFrame())return;
   finishFrameDevelopment(true);
  }
   else if(finishedOp=="mirror"){++photoRevision;status->setText("SD 卡副本已保存");finishFrameDevelopment(true,{},{},renderPreviewOnly?"raw":"jpeg");}
  else if(finishedOp=="publish"){
   const auto staged=QFileInfo(activeRenderMeta).dir();
   const auto spool=QFileInfo(outputDirectory);
   if(QFileInfo(staged.absolutePath()).absolutePath()==spool.absoluteFilePath()&&
      spool.fileName().startsWith("continuous-")&&!QDir(spool.absoluteFilePath()).removeRecursively())
    append("已保存照片，接收缓存未能清理："+spool.absoluteFilePath());
   publishedPreview=firstPublishedPreview;
   ++photoRevision;
   currentMeta.clear();activeRenderOptions={};renderedPath.clear();
    status->setText("照片已保存"+lastIiqStatus);finishFrameDevelopment(true,{},{},renderPreviewOnly?"raw":"jpeg");
  }
  else if(finishedOp=="probe"&&!cameraPowerOff&&!probeInvalidated){status->setText(QString("探测完成：%1 个后背").arg(devices->count()));if(watchRequested)prepareReceiver();}
  else if(finishedOp=="recover-identity"){status->setText("传输已关闭；正在重新读取后背功能…");if(watchRequested)retryDiscovery();return;}
  else if(finishedOp=="iso"){status->setText("ISO 设置完成");if(watchRequested)startReceiver();}
  advanceJobs();});
#ifdef Q_OS_LINUX
 watchRequested=true;
#endif
 auto *shell=createTouchShell({devices,iso,refresh,setIso,capture,cancel,load,queryFeatures,
     scroll,status,featureSummary,log,cli,
     {wbMode,wbAutoMethod,wbStrength,wbBias,wbTemperature,wbTint,lockWhiteBalance},
     {colorPipeline,cameraProfile},{zoom,rotate,redevelop,neutral},
     [this](QString path){showPreview(path);},
     [this]{
      const bool jobRunning=process.state()!=QProcess::NotRunning;
      const bool preparing=watchRequested&&!receiverArmed&&!frameReceiving;
      QString work,detail;
      if(frameReceiving){work="接收 RAW";detail=QString("第 %1 张").arg(receivedFrames+1);}
      else if(jobRunning&&(operation=="mirror"||operation=="publish")){work="保存照片";detail="正在写入照片卷";}
      else if(!frameBeingDeveloped.isEmpty()||(jobRunning&&operation=="render")){
       work=renderPreviewOnly?"生成预览":"转码 JPEG";detail="RAW 已保存";
      }
      else if(!captureFailure.isEmpty()){work=captureFailure;}
      else if(receiverArmed){work="待拍摄";detail=receivedFrames?QString("本次 %1 张").arg(receivedFrames):"已就绪";}
      else if(preparing){work="正在预位";detail="等待后背就绪";}
      else{work="已暂停";detail="等待拍摄";}
      return QJsonObject{{"has_image",!image.isNull()},
       {"busy",frameReceiving||jobRunning||preparing||!frameBeingDeveloped.isEmpty()},
       {"capture_failed",!captureFailure.isEmpty()},
       {"arm_failed",captureFailure=="预位失败"},
       {"failure_detail",captureFailureDetail},
       {"ready",receiverArmed},{"listening",watchRequested},{"frame_receiving",frameReceiving},
       {"capture_available",canReceive(devices->currentData().toJsonObject())},
       {"single_armed_once",singleArmedOnce},
        {"photo_revision",QString::number(photoRevision)},
        {"capture",captureLifecycle.snapshot()},
       {"frame_publishing",!renderQueue.isEmpty()||!frameBeingDeveloped.isEmpty()||(jobRunning&&(operation=="render"||operation=="mirror"||operation=="publish"))},
       {"work",work},{"detail",detail},
       {"wb",wbMode->currentData().toString()=="custom-temperature"?QString::number(wbTemperature->value())+" K":wbMode->currentText()}};
     },
     [preview](bool p,bool z){preview->setAssist(p,z);},
      [this](QString path,QString duplicate){if(receiver.state()!=QProcess::NotRunning||process.state()!=QProcess::NotRunning||watchRequested||!renderQueue.isEmpty()||!QFileInfo(path).isDir())return false;
       if(path!=qEnvironmentVariable("PHASEONE_PHOTO_DIR")||duplicate!=mirrorRoot)captureLifecycle.reset();
       qputenv("PHASEONE_PHOTO_DIR",path.toUtf8());mirrorRoot=duplicate;return true;},
     [this](bool blocked){
      const bool changed=storageBlocked!=blocked;
      storageBlocked=blocked;
      if(blocked){
       watchRequested=false;nextFramePending=false;pendingIso=0;redevelopRequested=false;
       if(changed&&receiver.state()!=QProcess::NotRunning&&!frameReceiving&&!frameCompletedByReceiver){
        receiverStopping=true;receiver.terminate();
       }
      }
      busy(process.state()!=QProcess::NotRunning);
     },
     [this]{return receiver.state()==QProcess::NotRunning&&process.state()==QProcess::NotRunning&&renderQueue.isEmpty();},[this](double factor,QPoint from,QPoint to){zoomBetween(factor,from,to);},
     [this](bool blocked){powerBlocked=blocked;if(blocked&&(watchRequested||receiver.state()!=QProcess::NotRunning))cancelOperation();busy(process.state()!=QProcess::NotRunning);},[this](bool single){return beginCapture(single);},
     [this](bool enabled){setCameraPowerEnabled(enabled);},
     [this](const QString &medium){
      if(medium.isEmpty())return;
      if((!currentMeta.isEmpty()&&!QFileInfo::exists(currentMeta))||
         (!publishedPreview.isEmpty()&&!QFileInfo::exists(publishedPreview))){
       currentMeta.clear();activeRenderMeta.clear();renderedPath.clear();
       publishedPreview.clear();
       image={};imageLabel->clear();imageLabel->setText("等待第一张照片");
      }
     },
     [this](QString event){playSound(event);},
     [this]{
      if(qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")!=1)return false;
      settings->clear();settings->sync();return settings->status()==QSettings::NoError;
     },
     []{QCoreApplication::exit(75);},
      [this](bool active){setPreviewTouchMotion(active);},
     [this]{if(!fit&&!pickingNeutral)fitImage();},
     [preview](QPoint delta){if(preview->panBy)preview->panBy(delta);},
     std::move(startupBatteryReady)});
  setCentralWidget(shell);
  previewMotionIdle.setSingleShot(true);
  connect(&previewMotionIdle,&QTimer::timeout,this,&Viewer::finishPreviewMotion);
  for(auto *bar:{scroll->horizontalScrollBar(),scroll->verticalScrollBar()})
   connect(bar,&QScrollBar::valueChanged,this,[this]{
    if(!GpuCompositionLayer::availablePlatform()||image.isNull()||pickingNeutral)return;
    if(!previewTouchMotion)previewMotionIdle.start(140);
    refreshPreviewMotion();
   });
 connect(&photoBeep,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{
    const auto waiting=pendingSound;
    pendingSound.clear();
    if(!waiting.isEmpty())playSound(waiting);
 });
 connect(&photoBeep,&QProcess::readyReadStandardError,this,[this]{
    const QString error=QString::fromUtf8(photoBeep.readAllStandardError()).trimmed();
    if(!error.isEmpty())append("拍摄提示音："+error);
 });
 auto *discovery=new QTimer(this);
 discovery->setInterval(1000);
 connect(discovery,&QTimer::timeout,this,&Viewer::checkFireWireDevices);
 discovery->start();
 // Direct touch-point distances drive pinch scaling.
 }

};
QJsonObject renderOptions(const QCommandLineParser &parser){QJsonObject options;if(parser.isSet("render-options")){QJsonParseError error;const auto document=QJsonDocument::fromJson(parser.value("render-options").toUtf8(),&error);if(error.error!=QJsonParseError::NoError||!document.isObject())throw std::runtime_error("--render-options requires a JSON object");options=document.object();}if(parser.isSet("wb")){const auto value=parser.value("wb");if(value.contains(',')){QJsonArray gains;for(const auto &v:value.split(',')){bool ok=false;const double d=v.toDouble(&ok);if(!ok)throw std::runtime_error("Invalid --wb gain");gains.append(d);}options["wb_gains"]=gains;}else if(QStringList{"camera-auto","grayness-index","shades-of-gray","gray-world"}.contains(value)){options["wb_mode"]="auto";options["wb_method"]=value;}else options["wb_mode"]=value;}if(parser.isSet("neutral-box")){QJsonArray box;for(const auto &v:parser.value("neutral-box").split(',')){bool ok=false;const int d=v.toInt(&ok);if(!ok)throw std::runtime_error("Invalid --neutral-box");box.append(d);}options["neutral_box"]=box;}return options;}
int main(int argc,char **argv){QCoreApplication::setAttribute(Qt::AA_CompressHighFrequencyEvents,true);QApplication app(argc,argv);QCoreApplication::setApplicationName("phaseone-viewer");QCommandLineParser parser;parser.setApplicationDescription("Phase One FireWire viewer and GPU full-resolution RAW developer");parser.addHelpOption();parser.addOption({"fullscreen","Show the touch interface fullscreen"});parser.addOption({"paused","Start the UI without continuously listening"});parser.addOption({"keep-open","Keep the viewer open after --snapshot"});parser.addOption({"wb","Preset, auto method, or R,G,B camera gains","method"});parser.addOption({"render-options","JSON render options; --wb and --neutral-box override matching fields","json"});parser.addOption({"neutral-box","Known neutral area in full-sensor coordinates x,y,width,height","box"});parser.addOption({"capture-iso","Preferred ISO after discovery; limited to live camera capabilities","iso"});parser.addOption({"capture-snapshot","Save this app after the next completed render","png"});parser.addOption({"render","Render metadata + sensor-u16le.bin","meta"});parser.addOption({"output","JPEG output path","jpeg"});parser.addOption({"export-iiq","Also save an H25 IIQ beside the RAW after rendering"});parser.addOption({"self-test","Generate and render GPU verification fixtures","directory"});parser.addOption({"snapshot","Save this application's window and exit","png"});parser.addOption({"preview","Open an existing JPEG in the viewer","jpeg"});parser.addOption({"initial-meta","Develop an existing RAW on startup while continuing normal receiver setup","meta"});parser.process(app);
 try{
 if(parser.isSet("self-test")){
  const auto report=runSelfTest(parser.value("self-test"));
  std::cout<<QJsonDocument(report).toJson(QJsonDocument::Compact).constData()<<std::endl;
  return 0;
 }
 if(parser.isSet("render")){
  if(!parser.isSet("output"))throw std::runtime_error("--render requires --output");
  return runRenderWorker(parser.value("render"),parser.value("output"),renderOptions(parser),parser.isSet("export-iiq"));
 }
 QApplication::setOverrideCursor(Qt::BlankCursor);
 const bool fullscreen=parser.isSet("fullscreen");
 const bool waitForBattery=fullscreen&&qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1;
 std::function<void()> presentHome;
 std::function<void(QWidget *)> batteryReady;
 if(waitForBattery)batteryReady=[&](QWidget *warning){
  if(warning)BootSplash::releaseForBatteryWarning(warning);
  else presentHome();
 };
 Viewer viewer(std::move(batteryReady));
 if(parser.isSet("initial-meta"))viewer.setInitialMeta(parser.value("initial-meta"));
 if(parser.isSet("paused"))viewer.setAutomatic(false);
 if(parser.isSet("capture-snapshot"))viewer.setCaptureSnapshot(parser.value("capture-snapshot"));
 if(parser.isSet("capture-iso"))viewer.queueCapture(parser.value("capture-iso").toInt());
 if(fullscreen){
  if(auto *screen=QGuiApplication::primaryScreen()){
   viewer.setGeometry(screen->geometry());
   QObject::connect(screen,&QScreen::geometryChanged,&viewer,[&viewer](const QRect &geometry){
    if(viewer.isFullScreen())viewer.setGeometry(geometry);
   });
  }
 }
 presentHome=[&]{
  if(fullscreen){BootSplash::attach(&viewer);viewer.showFullScreen();}
  else viewer.show();
  if(!parser.isSet("snapshot")||parser.isSet("keep-open"))
   QTimer::singleShot(0,&viewer,[&viewer]{viewer.refreshDevices();});
  if(parser.isSet("preview"))viewer.showPreview(parser.value("preview"));
  if(parser.isSet("snapshot")){
   const auto path=parser.value("snapshot");
   const bool keepOpen=parser.isSet("keep-open");
   QTimer::singleShot(keepOpen?1000:300,&viewer,[&viewer,&app,path,keepOpen]{
    viewer.grab().save(path);
    if(!keepOpen)app.quit();
   });
  }
 };
 if(!waitForBattery)presentHome();
 return app.exec();
 }catch(const std::exception &e){QJsonObject error{{"event","error"},{"message",QString::fromUtf8(e.what())}};std::cerr<<QJsonDocument(error).toJson(QJsonDocument::Compact).constData()<<std::endl;return 1;}}
