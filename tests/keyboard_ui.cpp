// Keyboard and ISO integration against a backend that records every real CLI call.
#define main phaseoneApplicationMain
#include "../qt/main.cpp"
#undef main
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QThread>

static void check(bool value,const QString &message){if(!value)throw std::runtime_error(message.toStdString());}
static void writeFile(const QString &path,const QByteArray &bytes){QFile f(path);check(f.open(QIODevice::WriteOnly),"Cannot write "+path);check(f.write(bytes)==bytes.size(),"Short write");}
static QByteArray readFile(const QString &path){QFile f(path);if(!f.open(QIODevice::ReadOnly))return {};return f.readAll();}
static void waitFor(const std::function<bool()> &condition,const QString &message){QElapsedTimer timer;timer.start();while(!condition()){QApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(5);check(timer.elapsed()<5000,message);}QApplication::processEvents();}
static void key(int value,Qt::KeyboardModifiers modifiers=Qt::NoModifier){auto *focus=QApplication::focusWidget();check(focus,"No focused widget");QKeyEvent press(QEvent::KeyPress,value,modifiers);QApplication::sendEvent(focus,&press);QKeyEvent release(QEvent::KeyRelease,value,modifiers);QApplication::sendEvent(focus,&release);QApplication::processEvents();}
int main(int argc,char **argv){
 QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
 try{
  check(argc==2||(argc==3&&QString::fromLocal8Bit(argv[2])=="--countdown-only"),"Usage: keyboard-ui-test report.json [--countdown-only]");QTemporaryDir temporary;check(temporary.isValid(),"No temporary directory");QDir root(temporary.path());const auto path=root.filePath("backend.py");
  writeFile(path,R"PY(#!/usr/bin/env python3
import json,os,signal,sys,time
from pathlib import Path
root=Path(__file__).resolve().parent
with (root/'calls').open('a') as output: output.write(' '.join(sys.argv[1:])+'\n')
def emit(x): print(json.dumps(x),flush=True)
def stopped(*args):
 with (root/'stops').open('a') as output: output.write(str(os.getpid())+'\n')
 emit({'event':'stopped','cleanup_ok':True});sys.exit(0)
signal.signal(signal.SIGTERM,stopped)
if sys.argv[1]=='probe': emit({'event':'probe','devices':[{'device':'mock/fw1','model':'LightPhase','serial':'TEST','guid':'test','supported':True,'recognized':True,'iso_values':[50,100],'capabilities':{'base_iso':50,'gain_word':1}}]})
elif sys.argv[1]=='set-iso':
 if os.environ.get('PHASEONE_MOCK_ISO_FAIL')=='1': sys.exit(3)
 emit({'event':'complete','operation':'set-iso','iso':int(sys.argv[sys.argv.index('--iso')+1])})
elif sys.argv[1]=='listen':
 emit({'event':'armed'})
 sent=False
 while True:
  if (root/'initial-delay-request').exists():
   emit({'event':'rearm_delay','remaining_ms':5000,'initial_arm':True,'after_sequence':0,'receiver_still_armed':False})
   (root/'initial-delay-request').unlink()
  if (root/'delay-request').exists() and not sent:
   emit({'event':'rearm_delay','remaining_ms':5000,'delay_ms':5000,'receiver_still_armed':False})
   sent=True
  if (root/'rearm-request').exists() and sent:
   emit({'event':'armed'})
   (root/'delay-request').unlink(missing_ok=True)
   (root/'rearm-request').unlink(missing_ok=True)
  time.sleep(.02)
else: sys.exit(2)
)PY");check(QFile::setPermissions(path,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner),"Cannot chmod backend");qputenv("PHASEONE_CLI",path.toUtf8());qputenv("PHASEONE_SETTINGS_FILE",root.filePath("settings.ini").toUtf8());
  Viewer viewer;viewer.setAutomatic(true);viewer.show();viewer.activateWindow();viewer.raise();viewer.refreshDevices();auto *iso=viewer.findChild<QComboBox*>("iso");auto *wb=viewer.findChild<QComboBox*>("wbMode");auto *apply=viewer.findChild<QPushButton*>("setIso");auto *status=viewer.findChild<QLabel*>("receiverStatus");auto *preview=static_cast<PreviewLabel*>(viewer.findChild<QLabel*>("preview"));check(iso&&wb&&apply&&status&&preview,"Missing controls");
  const auto calls=[&]{return QString::fromUtf8(readFile(root.filePath("calls"))).split('\n',Qt::SkipEmptyParts);};const auto countCalls=[&](const QString &prefix){int n=0;for(const auto &line:calls())if(line.startsWith(prefix))++n;return n;};
  waitFor([&]{return status->text().startsWith("持续接收已就绪");},"Default listener never armed");check(iso->currentData().toInt()==50,"Hardware ISO100 overrode default ISO50");check(calls().size()==3&&calls()[1].startsWith("set-iso ")&&calls()[1].contains("--iso 50")&&calls()[2].startsWith("listen ")&&calls()[2].contains("--iso 50"),"ISO50 must be written successfully before listener startup");
  check(calls().last().contains("--rearm-delay-ms 5000"),"Default five-second delay missing from backend command");
  writeFile(root.filePath("delay-request"),"1");waitFor([&]{return status->text().startsWith("拍后等待 5 秒");},"Countdown not displayed");check(countCalls("listen ")==1,"Cooldown restarted receiver");writeFile(root.filePath("rearm-request"),"1");waitFor([&]{return status->text().startsWith("持续接收已就绪");},"Armed event did not clear countdown");
  if(argc==3){
   writeFile(root.filePath("initial-delay-request"),"1");waitFor([&]{return status->text().startsWith("预位前等待 5 秒");},"Initial arm countdown missing");check(countCalls("listen ")==1,"Initial wait restarted receiver");
   writeFile(root.filePath("rearm-request"),"1");waitFor([&]{return status->text().startsWith("持续接收已就绪");},"Initial arm did not become ready");
   viewer.setAutomatic(false);viewer.close();waitFor([&]{return readFile(root.filePath("stops")).count('\n')>=1;},"Countdown test receiver did not stop");
   writeFile(QString::fromLocal8Bit(argv[1]),"{\"passed\":true,\"scope\":\"initial and between-frame countdown integration; real camera unverified\"}\n");return 0;
  }
  iso->setFocus();key(Qt::Key_B,Qt::ControlModifier);check(wb->hasFocus(),"Ctrl+B did not focus white balance");key(Qt::Key_Down);check(wb->currentData().toString()=="daylight","Arrow key did not select daylight");key(Qt::Key_I,Qt::ControlModifier);check(iso->hasFocus(),"Ctrl+I did not focus ISO");key(Qt::Key_Tab);check(apply->hasFocus(),"Tab did not skip disabled refresh");key(Qt::Key_Backtab,Qt::ShiftModifier);check(iso->hasFocus(),"Shift+Tab did not return to ISO");check(countCalls("listen ")==1,"WB navigation restarted receiver");
  key(Qt::Key_Down);check(iso->currentData().toInt()==100,"Arrow key did not select ISO100");key(Qt::Key_Tab);key(Qt::Key_Return);waitFor([&]{return countCalls("listen ")==2&&status->text().startsWith("持续接收已就绪");},"Enter did not apply ISO and rearm");check(calls().last().contains("--iso 100"),"ISO100 listener missing");
  key(Qt::Key_Space,Qt::ControlModifier);waitFor([&]{return status->text().startsWith("接收已暂停");},"Ctrl+Space did not pause listener");key(Qt::Key_Space,Qt::ControlModifier);waitFor([&]{return countCalls("listen ")==3&&status->text().startsWith("持续接收已就绪");},"Ctrl+Space did not resume listener");check(calls().last().contains("--iso 100"),"Resume discarded user's ISO selection");
  auto *zoom=viewer.findChild<QPushButton*>("previewZoom");check(zoom,"Missing zoom control");zoom->setFocus();key(Qt::Key_Space);check(zoom->text()=="适合窗口","Space did not activate focused button");key(Qt::Key_0,Qt::ControlModifier);check(zoom->text()=="显示 100%","Ctrl+0 did not fit image");key(Qt::Key_1,Qt::ControlModifier);check(zoom->text()=="适合窗口","Ctrl+1 did not show actual size");
  key(Qt::Key_F11);check(viewer.isFullScreen(),"F11 did not enter full screen");key(Qt::Key_F11);check(!viewer.isFullScreen(),"F11 did not exit full screen");
  key(Qt::Key_Space,Qt::ControlModifier);waitFor([&]{return status->text().startsWith("接收已暂停");},"Final pause failed");
  QElapsedTimer settle;settle.start();waitFor([&]{return settle.elapsed()>400;},"Debounce settlement failed");QImage image(320,240,QImage::Format_RGB32);image.fill(Qt::gray);check(image.save(root.filePath("test.png")),"Cannot save preview");writeFile(root.filePath("meta.json"),"{\"crop\":[0,0,320,240]}");viewer.showPreview(root.filePath("test.png"));key(Qt::Key_G,Qt::ControlModifier);check(preview->hasFocus()&&preview->keyboardPicking,"Ctrl+G did not activate keyboard neutral picker");const auto before=preview->pickPoint;key(Qt::Key_Right);key(Qt::Key_Down,Qt::ShiftModifier);check(preview->pickPoint==before+QPoint(16,1),"Neutral crosshair arrows failed");key(Qt::Key_Escape);check(!preview->keyboardPicking,"Escape did not cancel neutral picker");
  check(countCalls("listen ")==3,"Keyboard display controls restarted listener");viewer.close();qputenv("PHASEONE_MOCK_ISO_FAIL","1");Viewer failed;failed.setAutomatic(true);failed.show();failed.refreshDevices();auto *failedStatus=failed.findChild<QLabel*>("receiverStatus");waitFor([&]{return failedStatus->text().contains("退出码 3");},"ISO failure not reported");check(countCalls("listen ")==3,"Failed ISO write still started receiver");failed.close();qunsetenv("PHASEONE_MOCK_ISO_FAIL");QJsonObject report{{"test","keyboard-default-iso"},{"passed",true},{"default_iso_written_before_listen",50},{"initial_hardware_iso",100},{"user_iso_preserved_on_resume",100},{"tab_backtab_arrows_enter_space",true},{"iso_failure_blocks_receiver",true},{"shortcuts",true},{"neutral_picker_keyboard",true},{"commands",QJsonArray::fromStringList(calls())}};writeFile(QString::fromLocal8Bit(argv[1]),QJsonDocument(report).toJson(QJsonDocument::Indented));viewer.close();std::cout<<QJsonDocument(report).toJson(QJsonDocument::Compact).constData()<<std::endl;return 0;
 }catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}
}
