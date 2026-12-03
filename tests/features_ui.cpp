// Camera-free integration of identification, ISO availability and capture gates.
#define main phaseoneApplicationMain
#include "../qt/main.cpp"
#undef main
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QThread>
static void check(bool v,const char *m){if(!v)throw std::runtime_error(m);}
static void save(const QString &p,const QByteArray &b){QFile f(p);check(f.open(QIODevice::WriteOnly),"write failed");f.write(b);}
static QByteArray read(const QString &p){QFile f(p);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();}
static void waitFor(const std::function<bool()> &fn){QElapsedTimer t;t.start();while(!fn()){QApplication::processEvents();QThread::msleep(5);check(t.elapsed()<5000,"UI operation timeout");}QApplication::processEvents();}
int main(int argc,char **argv){QApplication app(argc,argv);try{
 check(argc==2,"report path required");QTemporaryDir temp;QDir root(temp.path());
 const auto backend=root.filePath("backend.py");
 save(backend,R"PY(#!/usr/bin/env python3
import json,sys
from pathlib import Path
p=Path(__file__).parent
with (p/'calls').open('a') as f:f.write(' '.join(sys.argv[1:])+'\n')
d=json.loads((p/'device.json').read_text())
if sys.argv[1]=='probe':print(json.dumps({'event':'probe','devices':[d]}),flush=True)
elif sys.argv[1]=='features':
 d['iso_values']=[35,50,100];d['features']['iso']['ready']=True
 (p/'device.json').write_text(json.dumps(d))
 print(json.dumps({'event':'features','device':d}),flush=True)
elif sys.argv[1]=='set-iso':
 iso=int(sys.argv[sys.argv.index('--iso')+1]);assert iso in d['iso_values']
 print(json.dumps({'event':'complete','operation':'set-iso','iso':iso}),flush=True)
else:raise SystemExit('capture must never be invoked')
)PY");QFile::setPermissions(backend,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
 qputenv("PHASEONE_CLI",backend.toUtf8());qputenv("PHASEONE_SETTINGS_FILE",root.filePath("settings.ini").toUtf8());
 QJsonObject d{{"device","mock/fw1"},{"guid","test"},{"model","H 25"},{"serial","TEST"},
 {"provider","phase-one-csr"},{"recognized",true},{"supported",false},{"iso_values",QJsonArray{50,100}},
 {"features",QJsonObject{{"protocol","legacy"},{"iso",QJsonObject{{"ready",true},{"advertised_values",QJsonArray{50,100,200,400}}}}}}};
 const auto writeDevice=[&]{save(root.filePath("device.json"),QJsonDocument(d).toJson());};writeDevice();
 Viewer viewer;viewer.setAutomatic(false);viewer.show();
 auto *iso=viewer.findChild<QComboBox*>("iso");auto *apply=viewer.findChild<QPushButton*>("setIso");
 auto *query=viewer.findChild<QPushButton*>("queryFeatures");auto *capture=viewer.findChild<QPushButton*>("startReceiver");
 auto *summary=viewer.findChild<QLabel*>("cameraFeatures");
 check(iso&&apply&&query&&capture&&summary,"missing controls");viewer.refreshDevices();
 waitFor([&]{return apply->isEnabled();});check(!capture->isEnabled(),"Unimplemented H25 capture was enabled");
 check(iso->count()==2,"H25 usable ISO list incorrect");iso->setCurrentIndex(iso->findData(100));apply->click();
 waitFor([&]{return apply->isEnabled();});check(read(root.filePath("calls")).contains("--iso 100"),"ISO blocked by capture gate");
 d["model"]="IQ160";d["iso_values"]=QJsonArray();d["features"]=QJsonObject{{"protocol","enhanced"},{"iso",QJsonObject{{"ready",false}}}};
 writeDevice();viewer.refreshDevices();waitFor([&]{return query->isEnabled()&&summary->text().startsWith("IQ160");});
 check(!iso->isEnabled()&&!apply->isEnabled(),"Unknown-context ISO enabled");
 check(iso->currentData().toInt()==-1,"UI invented ISO50");query->click();waitFor([&]{return apply->isEnabled();});
 check(iso->count()==3&&iso->findData(35)>=0,"Queried ISO35 missing");iso->setCurrentIndex(iso->findData(35));apply->click();
 waitFor([&]{return apply->isEnabled();});check(read(root.filePath("calls")).contains("--iso 35"),"ISO35 command missing");
 d["model"]="Leaf Aptus 22";d["provider"]="leaf-sbp2";d["iso_values"]=QJsonArray();d["features"]=QJsonObject();
 writeDevice();viewer.refreshDevices();waitFor([&]{return summary->text().startsWith("Leaf Aptus 22")&&query->isEnabled();});
 check(query->isEnabled()&&!apply->isEnabled()&&!capture->isEnabled(),"Leaf identity query must be separate from Phase One ISO/capture writes");
 const auto calls=read(root.filePath("calls"));check(!calls.contains("listen "),"Feature operations started capture");
 QJsonObject report{{"passed",true},{"h25_iso_independent_of_capture",true},{"iq_dynamic_query_and_iso35",true},
 {"no_fake_iso50",true},{"leaf_csr_controls_disabled",true},{"commands",QString::fromUtf8(calls)}};
 save(QString::fromLocal8Bit(argv[1]),QJsonDocument(report).toJson());viewer.close();return 0;
 }catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}}
