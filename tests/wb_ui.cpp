// Live UI integration: this executable doubles as the spawned RAW renderer.
#define main phaseoneApplicationMain
#include "../qt/main.cpp"
#undef main
#include <QTemporaryDir>
#include <QElapsedTimer>

static void check(bool value,const QString &message){if(!value)throw std::runtime_error(message.toStdString());}
static void writeFile(const QString &path,const QByteArray &bytes){QFile file(path);check(file.open(QIODevice::WriteOnly),"Cannot write "+path);check(file.write(bytes)==bytes.size(),"Short write "+path);}
static QByteArray readFile(const QString &path){QFile file(path);check(file.open(QIODevice::ReadOnly),"Cannot read "+path);return file.readAll();}

int main(int argc,char **argv){
 for(int i=1;i<argc;++i)if(QString::fromLocal8Bit(argv[i])=="--render")return phaseoneApplicationMain(argc,argv);
 QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
 try{
  check(argc==3,"Usage: wb-ui-test fixture-directory report.json");const QDir fixture(QString::fromLocal8Bit(argv[1]));const QString reportPath=QFileInfo(QString::fromLocal8Bit(argv[2])).absoluteFilePath();QTemporaryDir temporary;check(temporary.isValid(),"Cannot create temp directory");const QDir root(temporary.path());
  auto meta=QJsonDocument::fromJson(readFile(fixture.filePath("case0.json"))).object();meta["model"]="LightPhase";meta["serial"]="BB010542";meta["raw_file"]="raw.bin";check(QFile::copy(fixture.filePath("case0.bin"),root.filePath("raw.bin")),"Cannot copy RAW fixture");writeFile(root.filePath("meta.json"),QJsonDocument(meta).toJson());
  const QByteArray backend=R"PY(#!/usr/bin/env python3
import json, shutil, sys, time
from pathlib import Path
root = Path(__file__).resolve().parent
def emit(event, **fields):
    print(json.dumps(dict(event=event, **fields)), flush=True)
def wait_for(flag):
    while not (root / flag).exists():
        time.sleep(.02)
if sys.argv[1]=='probe':
    emit('probe', devices=[dict(device='mock/fw1', model='LightPhase', serial='BB010542',
         guid='mock-lightphase', supported=True, recognized=True, iso_values=[50,100])])
elif sys.argv[1]=='set-iso':
    emit('complete')
elif sys.argv[1]=='listen':
    starts = root / 'starts'
    sequence = int(starts.read_text()) + 1 if starts.exists() else 1
    starts.write_text(str(sequence))
    emit('armed')
    wait_for(f'trigger-{sequence}')
    emit('receiving', sequence=sequence)
    wait_for(f'finish-{sequence}')
    frame = root / f'frame-{sequence}'
    frame.mkdir()
    shutil.copy2(root / 'raw.bin', frame)
    shutil.copy2(root / 'meta.json', frame)
    emit('frame_complete', sequence=sequence, meta=str(frame / 'meta.json'))
    emit('stopped', cleanup_ok=True)
else:
    sys.exit(2)
)PY";
  const auto backendPath=root.filePath("backend.py");writeFile(backendPath,backend);
  check(QFile::setPermissions(backendPath,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner),"Cannot chmod backend");
  qputenv("PHASEONE_CLI",backendPath.toUtf8());
  qputenv("PHASEONE_SETTINGS_FILE",root.filePath("settings.ini").toUtf8());
  qunsetenv("PHASEONE_PHOTO_DIR");
  qputenv("PHASEONE_REARM_DELAY_MS","0");
  qputenv("PHASEONE_RECOVER_STALE","0");
  qputenv("PHASEONE_STORAGE_HELPER","/nonexistent");
  Viewer viewer;viewer.queueCapture(100);viewer.show();viewer.refreshDevices();
  auto *mode=viewer.findChild<QComboBox*>("wbMode");
  auto *log=viewer.findChild<QPlainTextEdit*>();
  check(mode&&log,"Missing UI widgets");
  QElapsedTimer elapsed,settling;elapsed.start();
  QTimer polling;polling.setInterval(30);
  int phase=0;bool closing=false;
  QByteArray firstJpeg;
  QString failure;
  const auto stop=[&]{closing=true;polling.stop();viewer.close();QTimer::singleShot(250,&app,&QCoreApplication::quit);};
  QObject::connect(&polling,&QTimer::timeout,&app,[&]{try{
   if(closing)return;
   const auto entries=log->toPlainText();
   check(elapsed.elapsed()<30000,"Timed out waiting for captures: "+entries.right(1600));
   QJsonArray reports;
   for(const auto &line:entries.split('\n')){
    const auto event=QJsonDocument::fromJson(line.toUtf8()).object();
    if(event["event"]=="render_complete")reports.append(event);
   }
   if(phase==0&&entries.contains("\"event\": \"armed\"")){
    writeFile(root.filePath("trigger-1"),"");++phase;
   }else if(phase==1&&entries.contains("\"event\": \"receiving\"")){
    mode->setCurrentIndex(mode->findData("daylight"));
    writeFile(root.filePath("finish-1"),"");++phase;
   }else if(phase==2&&!reports.isEmpty()){
    const auto first=reports.first().toObject();
    check(reports.size()==1&&first["wb_mode"]=="auto","Preset changed the in-flight frame");
    firstJpeg=readFile(root.filePath("frame-1/developed.jpg"));
    check(!firstJpeg.isEmpty(),"First JPEG missing");
    settling.start();++phase;
   }else if(phase==3&&settling.elapsed()>1200&&readFile(root.filePath("starts")).trimmed()=="2"){
    check(reports.size()==1,"Preset triggered an extra render");
    check(readFile(root.filePath("frame-1/developed.jpg"))==firstJpeg,"First JPEG was rewritten");
    writeFile(root.filePath("trigger-2"),"");writeFile(root.filePath("finish-2"),"");++phase;
   }else if(phase==4&&reports.size()>=2){
    const auto second=reports.last().toObject();
    check(reports.size()==2&&second["wb_mode"]=="daylight","Next exposure did not use new preset");
    check(reports.first().toObject()["gpu"].toBool()&&second["gpu"].toBool(),"GPU render missing");
    check(readFile(root.filePath("frame-1/developed.jpg"))==firstJpeg,"First JPEG was rewritten");
    QSettings saved(root.filePath("settings.ini"),QSettings::IniFormat);
    const auto options=QJsonDocument::fromJson(saved.value("render/options").toString().toUtf8()).object();
    check(options["wb_mode"]=="daylight","Preset was not saved");
    const QJsonObject result{{"test","white-balance-next-capture"},{"passed",true},{"first_frame_mode","auto"},{"second_frame_mode","daylight"},{"existing_jpeg_unchanged",true}};
    writeFile(reportPath,QJsonDocument(result).toJson(QJsonDocument::Indented));
    std::cout<<QJsonDocument(result).toJson(QJsonDocument::Compact).constData()<<std::endl;
    stop();
   }
  }catch(const std::exception &error){failure=QString::fromUtf8(error.what());stop();}});
  polling.start();const int code=app.exec();if(!failure.isEmpty()){std::cerr<<failure.toStdString()<<std::endl;return 1;}return code;
 }catch(const std::exception &error){std::cerr<<error.what()<<std::endl;return 1;}
}
