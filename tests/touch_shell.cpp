#include "../qt/touch_shell.h"
#include "../qt/touch_preferences.h"
#include "../qt/album_photo.h"
#include "../qt/album_grid.h"
#include "../qt/board_self_test.h"
#include "../qt/diagnostic_history.h"
#include "../qt/display_paths.h"
#include "../qt/power_menu.h"
#include "../qt/sound_feedback.h"
#include <QtWidgets>
#include <QWindow>
#include <stdexcept>
#include <functional>
static void check(bool b,const char*m){if(!b)throw std::runtime_error(m);}
static void wait(int ms){QEventLoop l;QTimer::singleShot(ms,Qt::PreciseTimer,&l,&QEventLoop::quit);l.exec();}
static void checkEventually(const std::function<bool()> &condition,const char *message,int timeout=6000){
    QElapsedTimer elapsed;elapsed.start();
    while(!condition()&&elapsed.elapsed()<timeout)wait(25);
    check(condition(),message);
}
static QColor outlinePixel(QWidget *capsule){
    const auto image=capsule->grab().toImage();
    return image.pixelColor(image.width()/2,qRound(image.devicePixelRatio()*1.5));
}
static bool redOutline(QWidget *capsule){
    const auto color=outlinePixel(capsule);
    return color.red()>160&&color.green()<120&&color.blue()<120;
}
int main(int argc,char**argv){QApplication app(argc,argv);QTemporaryDir photos;
check(DisplayPaths::file("/mnt/phaseone-sd/Photo Files/001.IIQ")=="/SD卡/Photo Files/001.IIQ",
      "SD display path preserves the relative filename");
check(DisplayPaths::resolveLocation("/机内存储/photo/001.IIQ")=="/mnt/phaseone-internal/photo/001.IIQ",
      "display path resolves to the original volume");
check(DisplayPaths::text("故障：/mnt/phaseone-internal/run/file.log，/dev/fw0")==
      "故障：/机内存储/run/file.log，系统设备（fw0）","error text maps media and device paths");
check(DisplayPaths::text("http://db.link/mnt/phaseone-sd/file.jpg")=="http://db.link/mnt/phaseone-sd/file.jpg",
      "web addresses stay unchanged");
check(!DisplayPaths::text("/mnt/phaseone-sd-copy/log").contains("/SD卡"),
      "only exact media mount prefixes are mapped");
{
    QTemporaryDir fixture;
    const auto path=fixture.filePath("LightPhase.IIQ");
    const QByteArray captured("2040:02:08 14:15:16\0",20);
    QByteArray raw("II*\0",4);
    const auto word=[&](quint16 value){const auto le=qToLittleEndian(value);raw.append(reinterpret_cast<const char *>(&le),2);};
    const auto dword=[&](quint32 value){const auto le=qToLittleEndian(value);raw.append(reinterpret_cast<const char *>(&le),4);};
    const auto field=[&](quint16 tag,quint16 type,quint32 count,quint32 value){
        word(tag);word(type);dword(count);dword(value);
    };
    constexpr quint32 pixels=545*409*3,exif=8+2+10*12+4,date=exif+2+3*12+4,preview=date+20;
    dword(8);word(10);
    field(256,3,1,545);field(257,3,1,409);field(259,3,1,1);
    field(262,3,1,2);field(273,4,1,preview);field(274,3,1,1);field(277,3,1,3);
    field(279,4,1,pixels);field(284,3,1,1);field(34665,4,1,exif);dword(0);
    word(3);field(36867,2,20,date);field(40962,3,1,3056);field(40963,3,1,2032);dword(0);
    raw.append(captured);
    check(raw.size()==preview,"synthetic IIQ TIFF offsets");
    raw.append(QByteArray(pixels,char(65)));
    QFile file(path);
    check(file.open(QIODevice::WriteOnly)&&file.write(raw)==raw.size(),"write synthetic IIQ");
    file.close();
    check(PhotoOutput::captureTime(path).date()==QDate(2040,2,8),"IIQ capture date comes from the original EXIF");
    const auto fitted=PhotoOutput::albumImage({},path,QSize(512,512));
    check(!fitted.isNull()&&qAbs(double(fitted.width())/fitted.height()-3056./2032)<.01&&
          PhotoOutput::embedded(path).size()==QSize(545,409),"gallery extracts the LightPhase frame from the IIQ preview canvas");
    raw[8+2+5*12+8]=6; // TIFF orientation of the same frame, stored sideways.
    check(file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.write(raw)==raw.size(),"write rotated IIQ");
    file.close();
    const auto portrait=PhotoOutput::albumImage({},path,QSize(512,512));
    check(portrait.size()==fitted.size().transposed(),"gallery applies the IIQ orientation tag");
}
qputenv("XDG_CONFIG_HOME",photos.path().toUtf8());
QSettings::setDefaultFormat(QSettings::IniFormat);
for(auto format:{QSettings::IniFormat,QSettings::NativeFormat}){
    QSettings::setPath(format,QSettings::UserScope,photos.path());
    QSettings::setPath(format,QSettings::SystemScope,photos.path()+"/system");
}
auto prefs=touchPreferences();prefs.setValue("medium","internal");prefs.setValue("sleep",60);qputenv("PHASEONE_PHOTO_DIR",photos.path().toUtf8());
const auto photoStem=photos.path()+"/session/frame/developed";
QDir().mkpath(QFileInfo(photoStem).absolutePath());
QImage image(30,20,QImage::Format_RGB32);image.fill(Qt::gray);
{QPainter painter(&image);painter.fillRect(0,0,9,20,Qt::darkCyan);}
check(image.save(photoStem+".jpg"),"write album JPEG fixture");
QFile pairedRaw(photoStem+".IIQ");
check(pairedRaw.open(QIODevice::WriteOnly),"write paired IIQ fixture");pairedRaw.close();
TouchShellControls c{};
int tapSoundEvents=0,wakeSoundEvents=0;
c.sound=[&](const QString &event){
    if(event==SoundFeedback::Tap)++tapSoundEvents;
    if(event==SoundFeedback::Wake)++wakeSoundEvents;
};
c.devices=new QComboBox;c.iso=new QComboBox;c.iso->addItem("50",50);c.iso->addItem("100",100);c.refresh=new QPushButton;c.setIso=new QPushButton;c.capture=new QPushButton;c.cancel=new QPushButton;c.load=new QPushButton;c.features=new QPushButton;c.preview=new QScrollArea;c.preview->setWidget(new QLabel);c.status=new QLabel;c.summary=new QLabel;c.log=new QPlainTextEdit;c.cli=new QLineEdit("/nonexistent");c.whiteBalance={new QComboBox};auto *wb=qobject_cast<QComboBox*>(c.whiteBalance[0]);wb->addItems({"自动","日光","闪光灯"});wb->setCurrentIndex(1);c.color={new QComboBox};QString selected;c.openPhoto=[&](QString s){selected=s;};c.state=[] {return QJsonObject{{"has_image",false}};};
bool listening=false,armed=false,failed=false,publishing=false;int starts=0,stops=0,singles=0;
bool rejectArming=false,armFailed=false;
QString mockWork;
const QString dmaError="Incomplete ISO DMA payload at slot 10201 offset 2064 length 4096; frame discarded\n"
                       "/mnt/phaseone-internal/photos/"+QString(480,'a');
c.startCapture=[&](bool single){if(rejectArming){armFailed=true;return false;}listening=true;if(single)++singles;else ++starts;return true;};
QObject::connect(c.cancel,&QPushButton::clicked,[&]{listening=false;++stops;});
c.state=[&]{return QJsonObject{{"listening",listening},{"has_image",false},{"work",mockWork},{"busy",mockWork=="接收 RAW"||mockWork=="转码 JPEG"},{"ready",armed},{"capture_failed",failed||armFailed},{"arm_failed",armFailed},{"failure_detail",armFailed?QString("后背准备失败：模拟后端错误"):failed?dmaError:QString()},{"frame_receiving",mockWork=="接收 RAW"},{"frame_publishing",publishing}};};
int resetCalls=0,restartCalls=0;
c.resetViewerPreferences=[&]{++resetCalls;return true;};
c.restartViewer=[&]{++restartCalls;};
QFile boardFixture(photos.path()+"/board-fixture");
check(boardFixture.open(QIODevice::WriteOnly),"backlight fixture");
boardFixture.write(R"SH(#!/bin/sh
if [ "$1" = board-status ]; then
    echo '{"backlights":[{"device":"mock","brightness":70,"maximum":100}]}'
elif [ "$1" = board-backlight ]; then
    printf '%s' "$5" > "$(dirname "$0")/brightness-written"
fi
)SH");
boardFixture.close();
check(boardFixture.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner),"backlight fixture executable");
c.cli->setText(boardFixture.fileName());
QFile storageFixture(photos.path()+"/mock-storage.py");
check(storageFixture.open(QIODevice::WriteOnly),"storage fixture");
storageFixture.write(R"PY(import json, sys, time
from pathlib import Path
status = {"internal":{"ready":True,"photo_path":"/internal","free_bytes":38400000000,"total_bytes":64000000000},"sd":{"ready":True,"present":True,"photo_path":"/sd","free_bytes":15500000000,"total_bytes":128000000000}}
command = sys.argv[1]
if command == "status" and Path(__file__).with_name("update-delay-status").exists():
    Path(__file__).with_name("update-status-in-progress").touch()
    time.sleep(1)
failure = Path(__file__).with_name("format-fail")
unmounted = Path(__file__).with_name("internal-unmounted")
host = Path(__file__).with_name("usb-host")
shared = Path(__file__).with_name("usb-shared")
if command == "export":
    shared.touch()
elif command == "end-export":
    shared.unlink(missing_ok=True)
status["host_connected"] = host.exists()
status["exported"] = shared.exists()
if shared.exists():
    status["internal"]["ready"] = False
    if command == "status" and Path(__file__).with_name("usb-delay-status").exists():
        Path(__file__).with_name("usb-status-in-progress").touch()
        time.sleep(1)
elif command == "end-export":
    status["host_connected"] = False  # Original gadget has not re-enumerated yet.
if command != "status":
    Path(__file__).with_name("storage-command").write_text(" ".join(sys.argv[1:]))
if command == "format-medium":
    time.sleep(.15)
    if failure.exists():
        unmounted.touch()
        status = {"error":"照片卷暂时无法重新挂载"}
    else:
        status["formatted_medium"] = sys.argv[2]
elif command == "update-packages":
    status["packages"] = [
        {"name":"release.bin", "path":"/sd/release.bin", "size_bytes":1048576, "release":"v2",
         "built_at":"2026-11-29T11:00:00Z", "latest":True},
        {"name":"legacy.bin", "path":"/sd/legacy.bin", "size_bytes":1048576}]
elif command == "export-logs":
    if Path(__file__).with_name("log-fail").exists():
        status = {"error": "/mnt/phaseone-sd/" + "detail" * 150}
    else:
        mount = "/mnt/phaseone-sd" if sys.argv[2] == "sd" else "/mnt/phaseone-internal"
        status["log_path"] = mount + "/logs/exported.txt"
elif command == "status" and unmounted.exists():
    time.sleep(.4)
    status["internal"]["ready"] = False
if "sd" in status and Path(__file__).with_name("sd-unavailable").exists():
    status["sd"].update(ready=False, present=True, error="SD 卡未找到支持的文件系统")
if "sd" in status and Path(__file__).with_name("sd-absent").exists():
    status["sd"].update(ready=False, present=False, error="已拔出的 SD 卡曾报错")
if "internal" in status and Path(__file__).with_name("internal-unavailable").exists():
    status["internal"].update(ready=False, error="模拟机内卷只读")
print(json.dumps(status))
)PY");
storageFixture.close();
qputenv("PHASEONE_STORAGE_HELPER",storageFixture.fileName().toUtf8());
QString primary,duplicate;
c.selectStorage=[&](QString one,QString two){primary=one;duplicate=two;return true;};
QString formatted;
c.clearAfterFormat=[&](QString medium){formatted=medium;};
bool storageBlocked=false;
c.blockCapture=[&](bool blocked){storageBlocked=blocked;};
int zoomResets=0;
QPoint photoPan;
c.resetPhotoZoom=[&]{++zoomResets;};
c.panPhoto=[&](QPoint delta){photoPan+=delta;};
QFile powerFixture(photos.path()+"/mock-power.py");
check(powerFixture.open(QIODevice::WriteOnly),"power fixture");
powerFixture.write(R"PY(import json
from pathlib import Path
import sys
state = Path(__file__).with_name("power-state")
action = sys.argv[1]
if action in ("on", "off"):
    state.write_text(action)
print(json.dumps({"configured": True, "enabled": not state.exists() or state.read_text() == "on"}))
)PY");
powerFixture.close();
qputenv("PHASEONE_PORT_POWER_HELPER",powerFixture.fileName().toUtf8());
bool blocked=false,workersIdle=true;
c.blockCameraPower=[&](bool value){blocked=value;};
QList<bool> confirmedPower;
c.cameraPowerChanged=[&](bool enabled){confirmedPower.append(enabled);};
c.workersIdle=[&]{return workersIdle;};
QFile batteryFixture(photos.path()+"/mock-battery.py");
check(batteryFixture.open(QIODevice::WriteOnly),"battery fixture");
batteryFixture.write(R"PY(import json, sys
from pathlib import Path
connected = not Path(__file__).with_name("battery-unplugged").exists()
if sys.argv[1:2] == ["--calibrate-voltage"]:
    if connected:
        print(json.dumps({"error": "请拔掉充电器后再校准"}))
        sys.exit(1)
    Path(__file__).with_name("calibration-reference").write_text(sys.argv[2])
    print(json.dumps({"voltage_calibration_factor": int(sys.argv[2]) / 12004}))
    sys.exit(0)
host_power = connected and Path(__file__).with_name("battery-host-power").exists()
sample = {"connected": connected, "charging": connected and not host_power, "millivolts": 11920, "estimate": 72,
          "external_power_only": host_power, "protocol": "无快充协议" if host_power else "USB PD",
          "status": "电池没有在充电" if host_power else "正在充电" if connected else "电池供电",
          "calibration_allowed": not connected, "adc_millivolts": 12004, "voltage_calibration_factor": 0.9929925147}
estimate_file = Path(__file__).with_name("battery-estimate")
if estimate_file.exists():
    sample["estimate"] = int(estimate_file.read_text())
    sample["millivolts"] = 9600 + sample["estimate"] * 180
if host_power:
    sample["soc_estimate"] = 72
    if Path(__file__).with_name("battery-adc-missing").exists():
        del sample["estimate"], sample["millivolts"]
    else:
        sample["estimate"], sample["millivolts"] = 86, 12320
if connected:
    power_file = Path(__file__).with_name("battery-charge-milliwatts")
    charge_power = int(power_file.read_text()) if power_file.exists() else 14304
    sample["charge_milliwatts"] = 0 if host_power else charge_power
else:
    sample["discharge_milliwatts"] = 4200
if Path(__file__).with_name("battery-adc-missing").exists():
    sample.pop("charge_milliwatts", None)
    sample.pop("discharge_milliwatts", None)
print(json.dumps(sample))
)PY");
batteryFixture.close();
qputenv("PHASEONE_BATTERY_HELPER",batteryFixture.fileName().toUtf8());
QFile settingsFixture(photos.path()+"/mock-settings.py");
check(settingsFixture.open(QIODevice::WriteOnly),"settings fixture");
settingsFixture.write(R"PY(import json, sys
from pathlib import Path
command = sys.argv[1]
request = sys.stdin.read() if command in ("wifi-connect", "wifi-radio", "hotspot-start", "hotspot-save", "set-time") else ""
if request:
    Path(__file__).with_name("settings-input").write_text(command + " " + request)
if command == "set-time":
    value = json.loads(request)["unix_seconds"]
    assert type(value) is int
    print(json.dumps({"unix_seconds":value}))
    sys.exit(0)
base = Path(__file__).parent
ap = base / "fixture-hotspot"
wifi_off = base / "fixture-wifi-off"
station = base / "fixture-wifi-station"
band = base / "fixture-hotspot-band"
if command == "wifi-off-all":
    (base / "wifi-power-saver").touch()
    ap.unlink(missing_ok=True)
    station.unlink(missing_ok=True)
    wifi_off.touch()
elif command == "hotspot-start":
    ap.touch()
    wifi_off.touch()
    station.unlink(missing_ok=True)
elif command == "hotspot-stop":
    ap.unlink(missing_ok=True)
elif command == "hotspot-save":
    band.write_text(json.loads(request)["band"])
elif command == "wifi-radio":
    if json.loads(request)["enabled"]:
        ap.unlink(missing_ok=True)
        wifi_off.unlink(missing_ok=True)
    else:
        wifi_off.touch()
        station.unlink(missing_ok=True)
elif command == "wifi-connect":
    station.write_text(json.loads(request)["ssid"])
wireless = {"interface":"wlan0", "wifi_enabled":not wifi_off.exists(),
            "radio_enabled":ap.exists() or not wifi_off.exists(), "hotspot_supported":True,
            "status":"个人热点已开启" if ap.exists() else "Wi-Fi 已关闭" if wifi_off.exists() else "未连接",
            "hotspot_ssid":"DigiBack_Carrier_4567", "hotspot_password":"AB23CD4567",
            "hotspot_active":ap.exists(), "hotspot_band":band.read_text() if band.exists() else "2.4",
            "hotspot_address":"10.42.0.1" if ap.exists() else None}
ssid = station.read_text() if station.exists() else ""
wireless["known_networks"] = [{"ssid":"Saved Nearby", "security":"wpa-psk"},
                              {"ssid":"Saved Away", "security":"wpa-psk"}]
wireless["networks"] = []
if ssid:
    wireless["status"] = "已连接"
    wireless["station_uuid"] = "example-profile"
    wireless["connected_ssid"] = ssid
    wireless["known_networks"].append({"ssid":ssid, "security":""})
    wireless["networks"].extend([{"ssid":ssid, "signal":85, "bssid":"02:00:00:00:00:01", "security":""},
                                 {"ssid":ssid, "signal":42, "bssid":"02:00:00:00:00:02", "security":"", "in_use":True}])
if command == "wifi-scan":
    other = "Fresh Neighbor" if ssid else "Fixture Wi-Fi"
    wireless["networks"].extend([{"ssid":other, "signal":83, "bssid":"02:00:00:00:00:03", "security":""},
                                 {"ssid":"Saved Nearby", "signal":80, "security":"WPA2"},
                                 {"ssid":"Saved Nearby", "signal":15, "security":"WPA2"}])
identity = {"board_model":"TS1F fixture", "cpu":"RK3566", "cpu_cores":4, "serial_number":"AB23CD4567",
            "wireless":{"model":"Realtek RTL8812CU","mac_address":"02:13:24:35:46:57","usb_id":"0bda:c812"}}
if ssid:
    identity["wireless"]["connection"] = {"ssid":ssid, "interface":"wlan0",
        "ipv4":{"addresses":["192.0.2.12/24"], "gateway":"192.0.2.1", "dns":["192.0.2.53"]},
        "ipv6":{"addresses":["2001:db8::12/64"], "gateway":"fe80::1", "dns":["2001:db8::53"]}}
telemetry = {"cpu_percent":17, "gpu_percent":4.2, "temperatures":[{"name":"SoC", "celsius":49.3}]}
print(json.dumps({"identity":identity, "telemetry":telemetry}.get(command,wireless)))
)PY");
settingsFixture.close();
qputenv("PHASEONE_SETTINGS_HELPER",settingsFixture.fileName().toUtf8());
QFile albumFixture(photos.path()+"/mock-album-share.py");
check(albumFixture.open(QIODevice::WriteOnly),"album sharing fixture");
albumFixture.write(R"PY(import json, signal, sys, time
from pathlib import Path
if sys.argv[1] == "delete":
    Path(__file__).with_name("album-delete-request").write_text(sys.stdin.read())
    print(json.dumps({"files": 2}))
elif sys.argv[1] == "ftp-save":
    payload = sys.stdin.read()
    time.sleep(.4)
    Path(__file__).with_name("ftp-config-request").write_text(payload)
    print("{}" if not payload else json.dumps({"saved":True}))
elif sys.argv[1] == "smart":
    sys.stdin.read()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    qr = ["0"*21]*21
    print(json.dumps({"ready":True, "ssid":"DigiBack_Carrier_4567", "password":"AB23CD4567",
                      "url":"http://db.link/a7k2m9", "ip_url":"http://10.42.0.1/a7k2m9",
                      "qr":qr, "wifi_qr":qr}), flush=True)
    time.sleep(20)
)PY");
albumFixture.close();
qputenv("PHASEONE_SHARE_HELPER",albumFixture.fileName().toUtf8());
QFile rotationFixture(photos.path()+"/rotation.py");
check(rotationFixture.open(QIODevice::WriteOnly),"rotation fixture");
rotationFixture.write(R"PY(from pathlib import Path
import json, sys, time
root=Path(__file__).parent
command=sys.argv[1]
if command in ("normal", "reverse"):
    (root/"rotation").write_text(command)
else:
    if command=="hdmi-status" and (root/"hdmi-delay").exists():
        (root/"hdmi-polling").touch()
        time.sleep(.8)
    if command=="hdmi-mirror":
        (root/"hdmi-changed").write_text(sys.argv[2]+" "+sys.argv[3])
    connected=(root/"hdmi-connected").exists()
    modes=[{"mode":"1920x1080","rate":"60.00","current":command=="hdmi-mirror"}] if connected else []
    geometry=[1920,1080,0,0] if connected and command=="hdmi-mirror" else []
    print(json.dumps({"connector":"HDMI-1","connected":connected,"modes":modes,"geometry":geometry}))
)PY");
rotationFixture.close();
qputenv("PHASEONE_DISPLAY_HELPER",rotationFixture.fileName().toUtf8());
QFile displayFixture(photos.path()+"/xset");
check(displayFixture.open(QIODevice::WriteOnly),"display fixture");
displayFixture.write(R"SH(#!/bin/sh
root=$(dirname "$0")
if [ "$1" = q ]; then
    state=On
    if [ -f "$root/display-off" ]; then state=Off; fi
    printf 'Monitor is %s\n' "$state"
    printf '%s' "$state" > "$root/display-observed"
elif [ "$1" = +dpms ] || [ "$1" = -dpms ]; then
    printf '%s' "$*" > "$root/display-timeout"
fi
)SH");
displayFixture.close();
check(displayFixture.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner),"display fixture executable");
qputenv("PATH",photos.path().toUtf8()+":"+qgetenv("PATH"));
const QString batteryProtectionTest=qEnvironmentVariable("PHASEONE_TEST_BATTERY_PROTECTION");
const bool thermalProtectionTest=qEnvironmentVariableIntValue("PHASEONE_TEST_THERMAL_PROTECTION")==1;
const QString shutdownRecord=photos.path()+"/poweroff-called";
auto setBatteryEstimate=[&](int estimate){
    QFile fixture(photos.path()+"/battery-estimate");
    check(fixture.open(QIODevice::WriteOnly),"set battery percentage fixture");
    fixture.write(QByteArray::number(estimate));
};
if(!batteryProtectionTest.isEmpty()||thermalProtectionTest){
    QFile fakePoweroff(photos.path()+"/fake-poweroff");
    check(fakePoweroff.open(QIODevice::WriteOnly),"simulated poweroff program");
    fakePoweroff.write("#!/bin/sh\n[ \"$1\" = poweroff ] || exit 1\nprintf 'poweroff\\n' >> \"$(dirname \"$0\")/poweroff-called\"\n");
    fakePoweroff.close();
    check(fakePoweroff.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner),"mark simulated poweroff executable");
    qputenv("PHASEONE_POWEROFF_TOOL",fakePoweroff.fileName().toUtf8());
    if(!batteryProtectionTest.isEmpty())setBatteryEstimate(batteryProtectionTest=="startup"?1:2);
}
const QString thermalFixture=photos.path()+"/thermal";
qputenv("PHASEONE_THERMAL_ROOT",thermalFixture.toUtf8());
auto writeTemperatureFile=[](const QString &path,const QByteArray &data){
    QFile fixture(path);
    check(fixture.open(QIODevice::WriteOnly),"write simulated thermal sensor file");
    check(fixture.write(data)==data.size(),"store simulated thermal sensor value");
};
auto setCpuTemperature=[&](int value){writeTemperatureFile(thermalFixture+"/thermal_zone1/temp",QByteArray::number(value));};
if(thermalProtectionTest){
    check(QDir().mkpath(thermalFixture+"/thermal_zone0")&&QDir().mkpath(thermalFixture+"/thermal_zone1"),"create fake CPU and GPU thermal zones");
    writeTemperatureFile(thermalFixture+"/thermal_zone0/type","gpu-thermal\n");
    writeTemperatureFile(thermalFixture+"/thermal_zone0/temp","110000\n");
    writeTemperatureFile(thermalFixture+"/thermal_zone1/type","soc-thermal\n");
    setCpuTemperature(79000);
}
auto *root=createTouchShell(c);root->resize(1920,1080);root->show();wait(100);check(root->cursor().shape()==Qt::BlankCursor,"cursor hidden");
if(thermalProtectionTest){
    QPushButton *workCapsule=nullptr;
    for(auto *button:root->findChildren<QPushButton*>())
        if(button->accessibleName()=="待拍摄")workCapsule=button;
    check(workCapsule,"work capsule present for temperature alerts");
    auto spinFrame=[&]{
        return workCapsule->grab(QRect(40,workCapsule->height()/9,workCapsule->width()-80,workCapsule->height()/4)).toImage();
    };
    auto footerHasColor=[&](bool red){
        const auto image=workCapsule->grab().toImage();
        for(int y=image.height()*5/6;y<image.height();++y)
            for(int x=0;x<image.width();++x){
                const auto pixel=image.pixelColor(x,y);
                if(pixel.red()>185&&pixel.blue()<115&&(red?pixel.green()<130:pixel.green()>140))return true;
            }
        return false;
    };
    auto amberOutline=[&]{
        const auto color=outlinePixel(workCapsule);
        return color.red()>165&&color.green()>90&&color.green()<210&&color.blue()<90;
    };
    check(!workCapsule->accessibleDescription().contains("CPU")&&!QFile::exists(shutdownRecord),
          "79 C CPU is below the warning, and high GPU temperature is ignored");
    setCpuTemperature(80000);mockWork="接收 RAW";
    checkEventually([&]{const auto state=workCapsule->accessibleDescription();return state.startsWith("接收 RAW")&&state.endsWith("CPU 温度过高");},"80 C adds a footer to RAW receive");
    const auto receiving=spinFrame();wait(130);
    check(spinFrame()!=receiving&&footerHasColor(false)&&amberOutline(),"the RAW spinner keeps animating with an amber footer and outline");
    mockWork="转码 JPEG";
    checkEventually([&]{return workCapsule->accessibleDescription().startsWith("转码 JPEG");},"JPEG status remains primary when hot");
    mockWork.clear();
    checkEventually([&]{return !storageBlocked&&workCapsule->accessibleDescription().startsWith("单次拍摄");},"single image mode is ready when warm");
    const QPoint center=workCapsule->rect().center();
    const QPoint global=workCapsule->mapToGlobal(center);
    QMouseEvent press(QEvent::MouseButtonPress,center,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(workCapsule,&press);
    wait(240);
    check(workCapsule->property("holdProgress").toReal()>.05,"single-shot hold animates while the temperature footer is visible");
    checkEventually([&]{return singles==1;},"warm single-shot hold completes once");
    QMouseEvent release(QEvent::MouseButtonRelease,center,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(workCapsule,&release);
    listening=false;
    workCapsule->click();
    auto *temperature=root->findChild<QLabel*>("workCpuTemperature");
    checkEventually([&]{return temperature->isVisible()&&temperature->text().contains("80.0 °C")&&
                               temperature->text().contains("性能受限");},"work panel shows CPU temperature and performance limit");
    for(int reading:{79000,81000,79000}){
        setCpuTemperature(reading);
        checkEventually([&]{return temperature->text().contains(QString::number(reading/1000.,'f',1)+" °C");},"sample crossed the warm boundary");
        check(amberOutline()&&workCapsule->accessibleDescription().contains("CPU 温度过高"),"79 and 81 C preserve the warning across threshold jitter");
    }
    setCpuTemperature(90000);
    checkEventually([&]{return workCapsule->accessibleDescription().contains("即将自动关机");},"90 C displays imminent shutdown");
    check(footerHasColor(true)&&redOutline(workCapsule),"90 C uses a red footer and outline even with the panel selected");
    check(!QFile::exists(shutdownRecord),"90 C does not yet power off");
    setCpuTemperature(89000);
    checkEventually([&]{return temperature->text().contains("89.0 °C");},"sample crossed the hot boundary");
    check(redOutline(workCapsule)&&workCapsule->accessibleDescription().contains("即将自动关机"),"89 C preserves the red warning");
    setCpuTemperature(87000);
    checkEventually([&]{return temperature->text().contains("87.0 °C")&&amberOutline();},"87 C returns to amber");
    setCpuTemperature(77000);
    checkEventually([&]{return !workCapsule->accessibleDescription().contains("CPU");},"77 C clears the warning");
    check(!amberOutline()&&!redOutline(workCapsule),"77 C restores the normal outline");
    workersIdle=false;
    setCpuTemperature(95000);
    checkEventually([&]{return QFile::exists(shutdownRecord);},"95 C powers off despite busy receiver",2500);
    QFile record(shutdownRecord);
    check(record.open(QIODevice::ReadOnly)&&record.readAll()=="poweroff\n","thermal shutdown is requested exactly once");
    delete root;
    return 0;
}
if(!batteryProtectionTest.isEmpty()){
    QPushButton *capsule=nullptr;
    for(auto *button:root->findChildren<QPushButton*>())
        if(button->accessibleName()=="电池")capsule=button;
    check(capsule,"battery available");
    auto currentWarning=[&]{return root->findChild<QDialog*>("criticalBatteryScreen");};
    auto iconUsesRed=[&]{
        const auto image=capsule->grab().toImage();
        for(int y=image.height()/6;y<image.height()/3;++y)
            for(int x=0;x<image.width();++x){
                const auto pixel=image.pixelColor(x,y);
                if(pixel.red()>190&&pixel.green()<100&&pixel.blue()<100)return true;
            }
        return false;
    };
    if(batteryProtectionTest=="running"){
        checkEventually([&]{return capsule->accessibleDescription().startsWith("2%");},"2% permits startup");
        check(!currentWarning()&&iconUsesRed()&&redOutline(capsule),"2% shows a red battery and outline without a startup warning");
        setBatteryEstimate(20);
        checkEventually([&]{return capsule->accessibleDescription().startsWith("20%");},"20% sampled");
        check(!iconUsesRed()&&!redOutline(capsule),"20% uses the normal battery icon and outline");
        setBatteryEstimate(19);
        checkEventually([&]{return capsule->accessibleDescription().startsWith("19%");},"19% sampled");
        check(iconUsesRed()&&redOutline(capsule),"19% uses a red battery icon and outline");
        setBatteryEstimate(1);
        checkEventually([&]{return capsule->accessibleDescription().startsWith("1%");},"1% sampled while running");
        check(!currentWarning()&&!QFile::exists(shutdownRecord),"1% does not shut down an already running unit");
        workersIdle=false;
        setBatteryEstimate(0);
    }
    checkEventually([&]{return currentWarning()&&currentWarning()->isVisible();},"critical battery warning is visible");
    check(currentWarning()->isFullScreen()&&currentWarning()->accessibleName()=="电池电压过低",
          "critical battery warning fills the display");
    check(!QFile::exists(shutdownRecord),"warning appears before the forced shutdown request");
    checkEventually([&]{return QFile::exists(shutdownRecord);},"automatic shutdown is sent even if workers are busy",10000);
    QFile record(shutdownRecord);
    check(record.open(QIODevice::ReadOnly)&&record.readAll()=="poweroff\n","poweroff is requested exactly once");
    delete root;
    return 0;
}
const auto click=[&](QString name){for(auto*b:root->findChildren<QPushButton*>())if(b->text()==name||b->accessibleName()==name){b->click();return;}throw std::runtime_error("button missing");};
auto *work=c.capture;
QPushButton *backCapsule=nullptr;
for(auto *candidate:root->findChildren<QPushButton*>()){
    if(candidate->accessibleName()=="待拍摄")work=candidate;
    if(candidate->accessibleName()=="后背")backCapsule=candidate;
}
check(work!=c.capture&&backCapsule,"work and back capsules");
auto workPointer=[&](QEvent::Type type,const QPoint &pos){
    QMouseEvent event(type,pos,work->mapToGlobal(pos),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                      type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(work,&event);
};
const QPoint nearEdge(work->width()-8,work->height()/2),drifted=nearEdge+QPoint(20,6);
workPointer(QEvent::MouseButtonPress,nearEdge);wait(250);
check(work->property("holdProgress").toDouble()>0&&work->property("holdProgress").toDouble()<1,"green ring progresses during hold");
workPointer(QEvent::MouseMove,drifted);
check(work->isDown()&&work->property("holdProgress").toDouble()>0,"light drift outside the capsule retains the press");
wait(470);
check(work->property("holdProgress").toDouble()==1,"long press completes the ring");
workPointer(QEvent::MouseButtonRelease,drifted);
check(singles==1&&!root->findChild<QWidget*>("quickPanel")->isVisible(),"long press arms one shot without opening popup");
listening=false;
const QPoint workCenter=work->rect().center();
workPointer(QEvent::MouseButtonPress,workCenter);wait(140);
workPointer(QEvent::MouseMove,workCenter+QPoint(0,65));
workPointer(QEvent::MouseMove,workCenter);wait(600);
workPointer(QEvent::MouseButtonRelease,workCenter);
check(singles==1&&!work->isDown()&&!root->findChild<QWidget*>("quickPanel")->isVisible(),
      "a clear drag cancels even after moving back and releasing inside");
workPointer(QEvent::MouseButtonPress,workCenter);wait(100);
workPointer(QEvent::MouseButtonRelease,workCenter);wait(650);
check(singles==1&&root->findChild<QWidget*>("quickPanel")->isVisible(),"releasing early only opens the menu");
work->click();listening=true;
mockWork="接收 RAW";wait(300);
check(work->accessibleDescription().contains("接收 RAW"),"home work capsule shows RAW receive");
mockWork="转码 JPEG";wait(300);
check(work->accessibleDescription().contains("转码 JPEG"),"home work capsule shows JPEG processing");
const auto ringPixel=[&]{
    const auto tile=work->grab().toImage();
    const qreal scale=qMin(work->width()/180.,work->height()/300.);
    return tile.pixelColor(qRound((work->width()/2)*tile.devicePixelRatio()),
                           qRound((qRound(work->height()*.27)-26*scale)*tile.devicePixelRatio()));
};
mockWork="待拍摄";armed=true;wait(300);
const auto readyRing=ringPixel();
check(readyRing.green()>readyRing.red()+70,"armed shows green inner ring");
const auto tileGeometry=work->geometry();
mockWork="接收失败";armed=false;failed=true;wait(300);
const auto errorRing=ringPixel();
check(errorRing.red()>errorRing.green()+70,"receive failure shows red inner ring");
check(work->geometry()==tileGeometry&&work->accessibleDescription()=="接收失败 点按查看详情",
      "home keeps the compact error hint");
root->resize(1280,720);wait(100);work->click();wait(250);
auto *workPanel=root->findChild<QWidget*>("quickPanel");
auto *errorDetail=workPanel->findChild<QTextEdit*>("workErrorDetail");
check(errorDetail&&errorDetail->isVisible()&&
      errorDetail->toPlainText()==QString(dmaError).replace("/mnt/phaseone-internal","/机内存储"),
      "capsule keeps the full backend error with a friendly storage path");
check(errorDetail->horizontalScrollBar()->maximum()==0&&errorDetail->verticalScrollBar()->maximum()>0,
      "unbroken diagnostic text wraps and scrolls vertically");
check(root->rect().contains(workPanel->geometry()),"work error panel fits the smaller screen");
root->grab().save("/tmp/phaseone-work-error.png");
work->click();root->resize(1920,1080);wait(100);work->click();wait(250);
mockWork.clear();failed=false;listening=false;wait(300);
check(!errorDetail->isVisible()&&workPanel->height()==490,"clearing the error restores the compact work menu");
auto *mode=root->findChild<QAbstractButton*>("receiveModes");
check(mode&&mode->isVisible(),"receive segment visible");
auto *sound=root->findChild<QAbstractButton*>("captureSoundModes");
check(sound&&sound->isVisible()&&sound->accessibleDescription()=="开启声音","sound defaults to on");
auto *workScroll=root->findChild<QWidget*>("quickPanel")->findChild<QScrollArea*>();
check(workScroll->verticalScrollBarPolicy()==Qt::ScrollBarAlwaysOff,"work panel hides scrollbar");
auto key=[&](QWidget *target,int key){QKeyEvent e(QEvent::KeyPress,key,Qt::NoModifier);QApplication::sendEvent(target,&e);};
key(sound,Qt::Key_Left);check(!prefs.value("captureSound").toBool(),"sound off saved");
key(sound,Qt::Key_Right);check(prefs.value("captureSound").toBool(),"sound on saved");
key(mode,Qt::Key_Left);key(mode,Qt::Key_Left);key(mode,Qt::Key_Right);
check(starts==1&&stops==1&&singles==1,"receive modes commit once and single remains idle until held");
c.devices->addItem("H25",QJsonObject{{"model","H25"},{"recognized",true}});
checkEventually([&]{return backCapsule->accessibleDescription().startsWith("H25\n");},"connected model before power off");
workersIdle=false;key(mode,Qt::Key_Right);wait(300);
check(blocked&&!QFile::exists(photos.path()+"/power-state"),"GPIO stays enabled until workers drain");
check(confirmedPower==QList<bool>{true}&&backCapsule->accessibleDescription().startsWith("H25\n"),
      "draining does not yet report power off");
workersIdle=true;
checkEventually([&]{return blocked&&mode->isEnabled()&&mode->accessibleDescription()=="关闭后背"&&
    QFile::exists(photos.path()+"/power-state");},"GPIO off blocks receive");
check(confirmedPower==QList<bool>{true,false}&&backCapsule->accessibleDescription()=="供电已关\n板载 12 V"&&
      backCapsule->property("lastPaintState").toString().contains("#777b80"),
      "confirmed power off hides a cached model and ISO and grays the connection indicator");
c.devices->clear(); // The viewer drops its old catalog on the confirmed off callback.
checkEventually([&]{
    if(mode->isEnabled()&&mode->accessibleDescription()=="关闭后背")key(mode,Qt::Key_Left);
    return !blocked&&mode->accessibleDescription()=="单次拍摄";
},"GPIO on restores single mode");
check(confirmedPower==QList<bool>{true,false,true}&&backCapsule->accessibleDescription().startsWith("未连接\n"),
      "after restoring power the capsule waits for a fresh model");
root->grab().save("/tmp/phaseone-work-dashboard.png");
work->click();
auto *batteryPanel=root->findChild<QWidget*>("chargePowerGauge");
check(batteryPanel&&!batteryPanel->isVisible(),"closed battery panel");
const QRect uncoveredHome(900,980,20,20);
const auto darkBackground=root->grab(uncoveredHome).toImage();
click("电池");
auto *batteryQuick=root->findChild<QWidget*>("quickPanel");
QPushButton *batteryCapsule=nullptr;
for(auto *candidate:root->findChildren<QPushButton*>())
    if(candidate->accessibleName()=="电池")batteryCapsule=candidate;
check(batteryCapsule,"battery capsule present");
checkEventually([&]{return batteryQuick->isVisible()&&
    batteryQuick->geometry().right()==batteryCapsule->mapTo(root,QPoint()).x()-21;},
    "battery opening animation settles before measuring geometry");
check(batteryPanel->isVisible(),"charge power dial shown while plugged");
check(root->grab(uncoveredHome).toImage()==darkBackground,"opening the battery capsule does not dim the dark preview");
check(batteryCapsule->accessibleDescription()=="72% 电池 · 正在充电",
      "home battery announces its charge state alongside the percentage");
root->grab().save("/tmp/phaseone-battery-dashboard.png");
auto *voltageGauge=root->findChild<QWidget*>("batteryVoltageGauge");
check(voltageGauge&&voltageGauge->isVisible(),"voltage dial shown");
const auto panelGeometry=batteryQuick->geometry();
const int compactHeight=voltageGauge->height();
check(compactHeight==batteryPanel->height()&&voltageGauge->geometry().bottom()<batteryPanel->geometry().top(),
      "two gauges share one vertical column");
auto *batteryScroll=batteryQuick->findChild<QScrollArea*>();
check(batteryScroll->viewport()->isAncestorOf(batteryPanel)&&
      batteryPanel->mapTo(batteryScroll->viewport(),batteryPanel->rect().bottomRight()).y()<batteryScroll->viewport()->height(),
      "both gauges fit inside the battery panel");
const auto checkPowerTransition=[&](const QString &mode){
    checkEventually([&]{return batteryPanel->accessibleName()==mode;},"power dial mode changes live");
    check(batteryPanel->isVisible()&&voltageGauge->height()==compactHeight&&
          batteryQuick->geometry()==panelGeometry,"both gauges and the panel keep their dimensions");
};
QFile unplugged(photos.path()+"/battery-unplugged");
check(unplugged.open(QIODevice::WriteOnly),"unplug charger fixture");unplugged.close();
checkPowerTransition("放电功率");
check(batteryPanel->accessibleDescription()=="4.2 W","discharge gauge uses the measured power");
const auto unpluggedBattery=batteryCapsule->grab().toImage();
check(unplugged.remove(),"plug charger fixture");
checkPowerTransition("充电功率");
check(batteryPanel->accessibleDescription()=="14.3 W","charging gauge uses the measured power");
check(batteryPanel->isVisible(),"power gauge revealed after plug animation");
const auto chargeArcIsFull=[&]{
    const auto image=batteryPanel->grab().toImage();
    const qreal radius=qMin(140.,qMin(batteryPanel->width()/2.-15.,batteryPanel->height()-72.));
    const auto x=qRound((batteryPanel->width()/2.+radius)*image.devicePixelRatio());
    const auto y=qRound((8.+radius)*image.devicePixelRatio());
    const auto color=image.pixelColor(x,y);
    return color.green()>color.red()+30&&color.green()>color.blue()+30;
};
checkEventually(chargeArcIsFull,"above-range charging power fills the gauge without clipping the reading");
QFile chargingFullScale(photos.path()+"/battery-charge-milliwatts");
check(chargingFullScale.open(QIODevice::WriteOnly),"set charging full-scale fixture");
chargingFullScale.write("12000");chargingFullScale.close();
checkEventually([&]{return batteryPanel->accessibleDescription()=="12.0 W"&&chargeArcIsFull();},
                "12 W fills the charging gauge");
check(chargingFullScale.remove(),"restore normal charging fixture");
QFile hostPower(photos.path()+"/battery-host-power");
check(hostPower.open(QIODevice::WriteOnly),"external power fixture");hostPower.close();
checkEventually([&]{return batteryCapsule->accessibleDescription()=="72% 电池 · 电池没有在充电";},
                "capsule distinguishes external power without charging");
bool hostStatus=false,noFastCharge=false;
for(auto *label:batteryQuick->findChildren<QLabel*>())if(label->isVisible()){
    hostStatus|=label->text()=="电池没有在充电";
    noFastCharge|=label->text()=="无快充协议";
}
check(hostStatus&&noFastCharge&&batteryPanel->accessibleDescription()=="0.0 W",
      "expanded battery panel shows external power and no fast-charge agreement");
QFile missingAdc(photos.path()+"/battery-adc-missing");
check(missingAdc.open(QIODevice::WriteOnly),"simulate ADC dropout with adapter attached");
missingAdc.close();
checkEventually([&]{return voltageGauge->accessibleDescription()=="上次 12.32 V"&&
    batteryPanel->accessibleDescription()=="上次 0.0 W";},"ADC dropout identifies the last valid readings");
check(batteryCapsule->accessibleDescription()=="72% 电池 · 电池没有在充电",
      "missing live voltage preserves integrated state of charge");
check(missingAdc.remove(),"restore simulated voltage");
checkEventually([&]{return voltageGauge->accessibleDescription()=="12.32 V"&&
    batteryPanel->accessibleDescription()=="0.0 W";},"fresh readings clear the previous-reading label");
const auto hostBattery=batteryCapsule->grab().toImage();
const QPoint backgroundSample(hostBattery.width()/2,12);
check(hostBattery.pixelColor(backgroundSample)==unpluggedBattery.pixelColor(backgroundSample),
      "battery background follows the theme with or without external power");
check(hostPower.remove(),"clear external power fixture");
for(auto *area:root->findChildren<QAbstractScrollArea*>())
    check(area->horizontalScrollBarPolicy()==Qt::ScrollBarAlwaysOff&&
          area->verticalScrollBarPolicy()==Qt::ScrollBarAlwaysOff,"scroll indicators hidden");
click("电池");
click("—");wait(220);
const auto tiles=root->findChildren<QPushButton*>("gaugeTile");
check(tiles.size()==2&&tiles[0]->isVisible()&&tiles[1]->isVisible(),"clickable storage dials");
checkEventually([&]{return tiles[1]->isEnabled();},"SD dial is enabled");
tiles[1]->click();
checkEventually([&]{return primary=="/internal"&&duplicate=="/sd"&&tiles[0]->isChecked()&&tiles[1]->isChecked();},"dual storage");
root->grab().save("/tmp/phaseone-storage-dashboard.png");
QPushButton *storage=nullptr;
checkEventually([&]{
    for(auto *candidate:root->findChildren<QPushButton*>())
        if(candidate->accessibleDescription().contains("同时保存"))storage=candidate;
    return storage&&storage->accessibleDescription()=="15.5G 同时保存剩余";
},"lesser free capacity for dual storage");
checkEventually([&]{return tiles[0]->isEnabled();},"internal dial is enabled");
tiles[0]->click();
checkEventually([&]{return primary=="/sd"&&duplicate.isEmpty()&&storage->accessibleDescription()=="15.5G SD卡剩余";},"SD free capacity label and unit");
checkEventually([&]{return tiles[0]->isEnabled()&&tiles[1]->isEnabled();},"both dials are enabled");
tiles[0]->click();tiles[1]->click();
checkEventually([&]{return primary=="/internal"&&duplicate.isEmpty()&&storage->accessibleDescription()=="38.4G 机内剩余";},"internal free capacity label and unit");
tiles[0]->click();
check(tiles[0]->isChecked()&&!tiles[1]->isChecked(),"last selected medium cannot be cleared");
storage->click();
auto setStorageFixture=[&](const QString &marker){
    QFile file(photos.path()+"/"+marker);
    check(file.open(QIODevice::WriteOnly),"create unavailable storage fixture");
};
auto *storageDetail=root->findChild<QTextEdit*>("storageErrorDetail");
auto sdDialShows=[&](const QString &reading){
    for(auto *widget:tiles[1]->findChildren<QWidget*>())
        if(widget->accessibleDescription()==reading)return true;
    return false;
};
setStorageFixture("sd-absent");
checkEventually([&]{return !tiles[1]->isEnabled()&&storage->accessibleDescription()=="38.4G 机内剩余";},
                "no card leaves the active internal capacity visible",5000);
storage->click();wait(250);
check(sdDialShows("无SD")&&!storageDetail->isVisible()&&!redOutline(storage),
      "an absent card has a neutral label and suppresses stale SD errors");
QFile::remove(photos.path()+"/sd-absent");
setStorageFixture("sd-unavailable");
checkEventually([&]{return sdDialShows("—")&&storageDetail->isVisible()&&
                          storageDetail->toPlainText().contains("未找到支持的文件系统")&&redOutline(storage);},
                "an inserted unsupported card alerts even when internal storage is selected",5000);
check(storage->accessibleDescription()=="38.4G 机内剩余","a fault on the spare card preserves the active capacity label");
setStorageFixture("internal-unavailable");
checkEventually([&]{return storageBlocked&&storage->accessibleDescription()=="存储不可用 点按查看详情";},
                "both unavailable media surface a compact error",5000);
check(redOutline(storage),"unavailable storage has a red outline");
check(redOutline(storage),"the storage warning outline remains red with the panel selected");
check(tiles[0]->isChecked()&&!tiles[1]->isChecked()&&storageDetail->isVisible()&&
      storageDetail->toPlainText().contains("模拟机内卷只读")&&storageDetail->toPlainText().contains("未找到支持的文件系统"),
      "the retained choice and per-medium errors appear in the expanded capsule");
storage->click();
workPointer(QEvent::MouseButtonPress,workCenter);wait(720);
workPointer(QEvent::MouseButtonRelease,workCenter);
check(work->accessibleDescription().startsWith("正在预位")&&singles==1,"blocked single hold animates and never starts the backend");
checkEventually([&]{return work->accessibleDescription()=="预位失败 点按查看详情";},"blocked single hold settles to failure");
work->click();wait(200);
check(errorDetail->isVisible()&&errorDetail->toPlainText().contains("模拟机内卷只读"),"single failure shows storage reason");
key(mode,Qt::Key_Left);
check(work->accessibleDescription().startsWith("正在预位")&&starts==1,"blocked continuous arming also animates");
checkEventually([&]{return work->accessibleDescription()=="预位失败 点按查看详情";},"blocked continuous arming settles to failure");
QFile::remove(photos.path()+"/internal-unavailable");QFile::remove(photos.path()+"/sd-unavailable");
checkEventually([&]{return !storageBlocked;}, "storage recovery removes the block",5000);
rejectArming=true;
const QPoint continuousSegment(mode->width()/6,mode->height()/2);
for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
    QMouseEvent event(type,continuousSegment,mode->mapToGlobal(continuousSegment),Qt::LeftButton,
                      type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(mode,&event);
}
check(work->accessibleDescription().startsWith("正在预位"),"continuous retry animates after a backend rejection");
checkEventually([&]{return errorDetail->isVisible()&&errorDetail->toPlainText()=="后背准备失败：模拟后端错误";},
                "backend rejection opens with the original reason");
rejectArming=false;armFailed=false;key(mode,Qt::Key_Right);work->click();
root->grab().save("/tmp/phaseone-new-home.png");click("后背");wait(250);check(root->findChild<QWidget*>("isoWheel")->isVisible(),"ISO wheel");auto *wheel=root->findChild<QWidget*>("isoWheel");
int applies=0;QObject::connect(c.setIso,&QPushButton::clicked,[&]{++applies;});
QKeyEvent next(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);QApplication::sendEvent(wheel,&next);
check(c.iso->currentData().toInt()==100&&applies==1,"wheel updates camera once");wait(180);
root->grab().save("/tmp/phaseone-camera-wheel.png");click("后背");check(!root->findChild<QWidget*>("quickPanel")->isVisible(),"capsule dismisses");
for(auto *b:root->findChildren<QPushButton*>())check(b->text()!="⌄ 设置"&&b->text()!="⌃ 相册","unexpected home navigation buttons");
c.devices->addItem("LightPhase",QJsonObject{{"model","LightPhase"},{"recognized",true},{"supported",true}});
checkEventually([&]{return backCapsule->accessibleDescription().startsWith("LightPhase\n");},"full LightPhase model name");
root->resize(1280,720);wait(80);
check(backCapsule->grab().save("/tmp/phaseone-lightphase-capsule.png"),"LightPhase capsule capture");
root->resize(1920,1080);wait(80);
const auto swipe=[&](int dy,QWidget *v=nullptr){
    if(!v)v=c.preview->viewport();
    QPoint start(400,500),end=start+QPoint(0,dy);
    for(auto type:{QEvent::MouseButtonPress,QEvent::MouseMove,QEvent::MouseButtonRelease}){
        QPoint pos=type==QEvent::MouseButtonPress?start:end;
        QMouseEvent ev(type,pos,v->mapToGlobal(pos),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(v,&ev);
    }
};
swipe(270);wait(60);QWidget*settings=nullptr;for(auto*w:root->findChildren<QWidget*>())if(w->property("role")=="settings")settings=w;check(settings&&settings->y()<0,"transition has intermediate position");wait(300);check(settings->geometry()==root->rect(),"settings full screen");check(root->property("currentPage")=="settings","settings page settled");root->grab().save("/tmp/phaseone-new-settings.png");
const auto settingButton=[&](const QString &name){
    for(auto *button:settings->findChildren<QAbstractButton*>())
        if(button->isVisible()&&(button->accessibleName()==name||button->text()==name))return button;
    throw std::runtime_error(("settings control missing: "+name).toStdString());
};
const auto hasSettingsText=[&](const QString &query){
    for(auto *label:settings->findChildren<QLabel*>())if(label->isVisible()&&label->text().contains(query))return true;
    return false;
};
const auto fixtureContents=[&](const char *name){
    QFile file(photos.path()+"/"+name);
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
};
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
const QPointingDevice touchDevice("Settings test touchscreen",1919,QInputDevice::DeviceType::TouchScreen,
    QPointingDevice::PointerType::Finger,QInputDevice::Capability::Position,1,0);
#else
QTouchDevice touchDevice;
touchDevice.setType(QTouchDevice::TouchScreen);
#endif
const auto sendTouch=[&](QWidget *viewport,QEvent::Type type,QPoint position){
    const auto global=viewport->mapToGlobal(position);
    const auto touchState=type==QEvent::TouchBegin?Qt::TouchPointPressed:
        type==QEvent::TouchEnd?Qt::TouchPointReleased:Qt::TouchPointMoved;
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    QTouchEvent event(type,&touchDevice,Qt::NoModifier,
        {QEventPoint(0,static_cast<QEventPoint::State>(touchState),position,global)});
#else
    QTouchEvent::TouchPoint point(0);
    point.setState(touchState);point.setPos(position);point.setScreenPos(global);
    QTouchEvent event(type,&touchDevice,Qt::NoModifier,touchState,{point});
#endif
    QApplication::sendEvent(viewport,&event);
};
const auto touchSwipe=[&](QWidget *target,QPoint start,int dy,int pause=365){
    const auto origin=target->mapToGlobal(start);
    const auto send=[&](QEvent::Type type,int offset){
        sendTouch(target,type,target->mapFromGlobal(origin+QPoint(0,offset)));
    };
    send(QEvent::TouchBegin,0);
    send(QEvent::TouchUpdate,dy/3);
    if(pause)wait(pause);
    send(QEvent::TouchUpdate,dy);
    send(QEvent::TouchEnd,dy);
};
auto *sidebar=settings->findChild<QWidget*>("settingsNav");
const auto entries=sidebar->findChildren<QPushButton*>("moduleEntry",Qt::FindDirectChildrenOnly);
check(entries.size()==9&&entries.last()->geometry().bottom()>=sidebar->height()-16,
      "nine settings groups fill the sidebar");
auto *cameraEntry=settingButton("相机");
const auto center=cameraEntry->rect().center();
const int soundsBeforeSidebar=tapSoundEvents;
sendTouch(cameraEntry,QEvent::TouchBegin,center);
sendTouch(cameraEntry,QEvent::TouchUpdate,center+QPoint(0,30));
sendTouch(cameraEntry,QEvent::TouchEnd,center);
check(!cameraEntry->isChecked(),"sidebar touch drag does not select");
check(tapSoundEvents==soundsBeforeSidebar,"sidebar drag does not play a tap sound");
sendTouch(cameraEntry,QEvent::TouchBegin,center);
sendTouch(cameraEntry,QEvent::TouchUpdate,center+QPoint(4,-20));
sendTouch(cameraEntry,QEvent::TouchEnd,center+QPoint(4,-20));
check(cameraEntry->isChecked(),"sidebar tap with upward finger drift selects");
check(tapSoundEvents==soundsBeforeSidebar+1,"sidebar taps emit exactly one tap sound");
auto *cover=settings->findChild<QLabel*>("settingsTransition");
check(cover&&cover->isVisible(),"settings transitions use a stationary fade");
const auto visibleWheel=[&](QWidget *scope,const QString &name){
    for(auto *wheel:scope->findChildren<QWidget*>("settingsOptionWheel"))
        if(wheel->isVisible()&&wheel->accessibleName()==name)return wheel;
    throw std::runtime_error(("Missing wheel: "+name).toStdString());
};
const auto noVisibleCombo=[&](QWidget *scope){
    for(auto *combo:scope->findChildren<QComboBox*>())
        if(combo->isVisible())return false;
    return true;
};
const auto settingsViewport=[](QWidget *control)->QWidget*{
    for(auto *parent=control->parentWidget();parent;parent=parent->parentWidget())
        if(parent->property("settingsTouchScroll").toBool())
            return static_cast<QScrollArea*>(parent)->viewport();
    throw std::runtime_error("settings touch viewport missing");
};
const auto tapSetting=[&](QWidget *control){
    auto *viewport=settingsViewport(control);
    const auto point=viewport->mapFromGlobal(control->mapToGlobal(control->rect().center()));
    sendTouch(viewport,QEvent::TouchBegin,point);
    sendTouch(viewport,QEvent::TouchEnd,point);
};
auto *formatWheel=visibleWheel(settings,"RAW 接收后");
check(noVisibleCombo(settings)&&formatWheel->accessibleDescription()=="全分辨率 JPEG",
      "initial output is full JPEG with no visible dropdown");
const auto origin=formatWheel->rect().center();
checkEventually([&]{return !settings->findChild<QLabel*>("settingsTransition");},
                "settings fade releases the overlay");
const auto pickerImage=formatWheel->grab().toImage();
const qreal pickerScale=pickerImage.devicePixelRatio();
check(pickerImage.pixelColor(qRound(20*pickerScale),qRound(origin.y()*pickerScale))==QColor("#304d70"),
      "dark wheel uses a dark selection fill even with an unthemed native palette");
check(root->grab().save("/tmp/phaseone-settings-dark-wheel-1920.png"),"dark settings screenshot");
sendTouch(formatWheel,QEvent::TouchBegin,origin);
sendTouch(formatWheel,QEvent::TouchUpdate,origin-QPoint(0,54));
check(!prefs.value("embeddedPreviewOnly",false).toBool(),"wheel changes only on release");
sendTouch(formatWheel,QEvent::TouchEnd,origin-QPoint(0,54));
check(prefs.value("embeddedPreviewOnly").toBool()&&formatWheel->accessibleDescription()=="内嵌预览",
      "vertical touch selects the output mode");
tapSetting(settingButton("后背与感光度"));
checkEventually([&]{return root->findChild<QWidget*>("quickPanel")->isVisible();},"touch opens camera settings");
auto *quickPanel=root->findChild<QWidget*>("quickPanel");
check(noVisibleCombo(quickPanel)&&visibleWheel(quickPanel,"ISO"),"camera options use wheels");
QKeyEvent closeQuick(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
QApplication::sendEvent(root,&closeQuick);
settingButton("显示与亮度")->click();
check(visibleWheel(settings,"显示方向")&&visibleWheel(settings,"自动熄屏"),"display options use wheels");
auto *orientation=visibleWheel(settings,"显示方向");
auto *sleepPicker=visibleWheel(settings,"自动熄屏");
auto *hdmiPicker=visibleWheel(settings,"HDMI 分辨率与刷新率");
for(auto *picker:{orientation,sleepPicker,hdmiPicker}){
    auto *viewport=settingsViewport(picker);
    const auto horizontal=picker->mapTo(viewport,QPoint());
    check(picker->height()>=222&&horizontal.x()>=0&&horizontal.x()+picker->width()<=viewport->width(),
          "display and HDMI wheels fit the width of the scroll viewport");
}
QFile hdmiConnected(photos.path()+"/hdmi-connected");
check(hdmiConnected.open(QIODevice::WriteOnly),"create HDMI hot-plug fixture");
hdmiConnected.close();
auto *mirror=settingButton("启用画面镜像");
checkEventually([&]{return mirror->isEnabled();},"HDMI mirror is available after hot plug");
QFile hdmiDelay(photos.path()+"/hdmi-delay");
check(hdmiDelay.open(QIODevice::WriteOnly),"delay HDMI status fixture");
hdmiDelay.close();
checkEventually([&]{return QFile::exists(photos.path()+"/hdmi-polling");},"HDMI status poll is in flight");
mirror->click();
check(!mirror->isEnabled(),"queued HDMI action is acknowledged immediately");
checkEventually([&]{return fixtureContents("hdmi-changed")=="auto auto";},"HDMI click waits for the status poll");
check(hdmiConnected.remove()&&hdmiDelay.remove(),"simulate HDMI unplug");
checkEventually([&]{return hasSettingsText("未接入")&&!mirror->isEnabled();},"HDMI UI returns to the disconnected state");
const auto rotationCentre=orientation->rect().center();
sendTouch(orientation,QEvent::TouchBegin,rotationCentre);
sendTouch(orientation,QEvent::TouchUpdate,rotationCentre-QPoint(0,58));
sendTouch(orientation,QEvent::TouchEnd,rotationCentre-QPoint(0,58));
checkEventually([&]{return fixtureContents("rotation")=="reverse"&&prefs.value("reverse").toBool()
    &&orientation->isEnabled()&&orientation->accessibleDescription().contains("180");},
    "rotation completes and updates the display control without another gesture");
auto *lightToggle=settingButton("浅色界面");
auto *lightViewport=settingsViewport(lightToggle);
const auto touchAt=lightViewport->mapFromGlobal(lightToggle->mapToGlobal(lightToggle->rect().center()));
sendTouch(lightViewport,QEvent::TouchBegin,touchAt);
sendTouch(lightViewport,QEvent::TouchUpdate,touchAt-QPoint(0,42));
sendTouch(lightViewport,QEvent::TouchEnd,touchAt);
check(!prefs.value("lightTheme",false).toBool(),"drag across a settings toggle does not change its state");
wait(300);
tapSetting(lightToggle);
check(prefs.value("lightTheme").toBool()&&root->property("lightTheme").toBool(),"touch toggles light appearance");
wait(230);
check(root->grab().save("/tmp/phaseone-settings-light-1920.png"),"light settings screenshot");
QApplication::sendEvent(root,&closeQuick);
wait(300);
const auto lightBackground=root->grab(uncoveredHome).toImage();
click("电池");
wait(220);
check(!batteryQuick->mask().contains(QPoint(0,0))&&batteryQuick->mask().contains(batteryQuick->rect().center()),
      "light capsule has no square background outside its rounded corners");
check(root->grab(uncoveredHome).toImage()==lightBackground,"opening the capsule leaves the light preview unchanged");
check(root->grab().save("/tmp/phaseone-r16-battery-light.png"),"light capsule screenshot");
click("屏幕");
check(root->findChild<QPushButton*>("screenFlip")->isVisible()&&!batteryPanel->isVisible(),
    "a second capsule replaces the first panel immediately");
auto *homePreview=c.preview->viewport();
const auto outside=homePreview->mapFromGlobal(root->mapToGlobal(QPoint(450,100)));
sendTouch(homePreview,QEvent::TouchBegin,outside);
sendTouch(homePreview,QEvent::TouchEnd,outside);
check(!batteryQuick->isVisible(),"touch outside dismisses the panel without an overlay widget");
const QPoint previewCenter=homePreview->rect().center();
c.preview->setProperty("zoomed",true);
sendTouch(homePreview,QEvent::TouchBegin,previewCenter);
sendTouch(homePreview,QEvent::TouchUpdate,previewCenter+QPoint(40,0));
sendTouch(homePreview,QEvent::TouchEnd,previewCenter+QPoint(40,0));
check(photoPan==QPoint(40,0)&&zoomResets==0,"one finger drags a zoomed preview without resetting");
sendTouch(homePreview,QEvent::TouchBegin,previewCenter);
sendTouch(homePreview,QEvent::TouchEnd,previewCenter);
check(zoomResets==1,"tap resets the zoomed home preview");
c.preview->setProperty("zoomed",false);
swipe(270);wait(320);
tapSetting(lightToggle);
check(!root->property("lightTheme").toBool(),"dark appearance restores immediately");
root->resize(1280,720);
wait(160);
auto *displayArea=static_cast<QScrollArea*>(lightViewport->parentWidget());
check(displayArea->verticalScrollBar()->maximum()>0,"settings overflow at reduced height");
const QPoint scrollStart(40,lightViewport->height()-40);
sendTouch(lightViewport,QEvent::TouchBegin,scrollStart);
sendTouch(lightViewport,QEvent::TouchUpdate,scrollStart-QPoint(0,80));
sendTouch(lightViewport,QEvent::TouchUpdate,scrollStart-QPoint(0,220));
sendTouch(lightViewport,QEvent::TouchEnd,scrollStart-QPoint(0,220));
checkEventually([&]{return displayArea->verticalScrollBar()->value()>0;},
                "a vertical page drag scrolls when the panel overflows");
check(root->property("currentPage")=="settings","ordinary content scroll stays in settings");
displayArea->verticalScrollBar()->setValue(displayArea->verticalScrollBar()->maximum());
wait(260);
displayArea->verticalScrollBar()->setValue(displayArea->verticalScrollBar()->maximum());
touchSwipe(lightViewport,QPoint(70,lightViewport->height()-45),-95);
checkEventually([&]{return root->property("currentPage")=="home";},"settings content returns from its bottom");
touchSwipe(homePreview,QPoint(390,240),120);
checkEventually([&]{return root->property("currentPage")=="settings";},"swipe reopens settings");
auto *returnEntry=settingButton("电源与电池");
auto *sideArea=qobject_cast<QScrollArea*>(settingsViewport(returnEntry)->parentWidget());
if(sideArea&&sideArea->verticalScrollBar()->maximum()>0){
    touchSwipe(returnEntry,returnEntry->rect().center(),-95);
    check(sideArea->verticalScrollBar()->value()>0&&root->property("currentPage")=="settings",
          "compact sidebar scrolls before returning home");
    sideArea->verticalScrollBar()->setValue(sideArea->verticalScrollBar()->maximum());
}
touchSwipe(returnEntry,returnEntry->rect().center(),-95);
checkEventually([&]{return root->property("currentPage")=="home";},"sidebar touch drag returns home");
touchSwipe(homePreview,QPoint(390,240),120);
checkEventually([&]{return root->property("currentPage")=="settings";},"return gesture leaves touch available");
root->resize(1920,1080);
wait(160);
settingButton("电源与电池")->click();
tapSetting(settingButton("熄屏时关闭后背 12 V"));
check(prefs.value("sleepCutsFirewire").toBool(),"sleep power switch is persisted");
const auto simulateDisplay=[&](bool off){
    QFile observed(photos.path()+"/display-observed");
    observed.remove();
    QFile marker(photos.path()+"/display-off");
    if(off){check(marker.open(QIODevice::WriteOnly),"create display marker");marker.close();}
    else check(marker.remove(),"remove display marker");
    checkEventually([&]{return fixtureContents("display-observed")==QByteArray(off?"Off":"On");},
                    "X11 display power state observed");
};
int powerChanges=confirmedPower.size();
publishing=true;
simulateDisplay(true);
wait(350);
check(!blocked&&confirmedPower.size()==powerChanges,"screen off waits for frame publishing");
publishing=false;
checkEventually([&]{return blocked&&confirmedPower.size()==powerChanges+1&&!confirmedPower.last();},"idle screen sleep powers down the back");
simulateDisplay(false);
checkEventually([&]{return !blocked&&confirmedPower.size()==powerChanges+2&&confirmedPower.last();},"waking restores automatically suspended back");
check(wakeSoundEvents==1,"waking plays exactly one sound");
swipe(-270,settings);wait(300);
checkEventually([&]{return root->property("currentPage")=="home"&&work->isVisible();},
                "settings dismiss before opening manual power controls");
if(!mode->isVisible())work->click();
checkEventually([&]{return mode->isVisible()&&mode->isEnabled();},"manual power controls open");
key(mode,Qt::Key_Right);
checkEventually([&]{return blocked&&mode->isEnabled()&&confirmedPower.size()==powerChanges+3&&!confirmedPower.last();},"manual power off completes");
if(mode->isVisible())work->click();
check(!mode->isVisible(),"manual power controls close before display suspend");
simulateDisplay(true);
simulateDisplay(false);
wait(350);
check(blocked&&confirmedPower.size()==powerChanges+3,"waking leaves a manually switched-off back unpowered");
check(wakeSoundEvents==2,"wake sound is independent of back power");
if(!mode->isVisible())work->click();
checkEventually([&]{return mode->isVisible()&&mode->isEnabled();},"manual power controls are visible");
key(mode,Qt::Key_Left);
checkEventually([&]{return !blocked&&mode->isEnabled()&&confirmedPower.size()==powerChanges+4&&confirmedPower.last();},"restore manual power for remaining tests");
work->click();
swipe(270);wait(300);
settingButton("熄屏时关闭后背 12 V")->click();
auto *sleepChoices=root->findChild<QComboBox*>("screenSleepChoices");
check(sleepChoices,"shared automatic screen-off selector");
const int previousTimeout=sleepChoices->currentIndex();
sleepChoices->setCurrentIndex(sleepChoices->findData(0));
tapSetting(settingButton("省电模式"));
check(prefs.value("powerSaver").toBool(),"power saver switch is persisted");
check(sleepChoices->currentData().toInt()==60&&prefs.value("sleep").toInt()==60,
      "enabling power saver moves Never to one minute in the shared selector and preferences");
checkEventually([&]{return fixtureContents("display-timeout")=="+dpms dpms 0 0 60";},"one-minute screen timeout is applied");
check(TouchMotion::reduced()&&TouchMotion::duration(180)<90,"power saver shortens UI transitions");
checkEventually([&]{return QFileInfo::exists(photos.path()+"/wifi-power-saver");},"power saver requests shutdown of both wireless roles");
sleepChoices->setCurrentIndex(sleepChoices->findData(0));
check(prefs.value("powerSaver").toBool()&&prefs.value("sleep").toInt()==0,"manual Never choice keeps power saver on");
checkEventually([&]{return fixtureContents("display-timeout")=="-dpms";},"manual Never choice disables automatic screen-off in power saver");
settingButton("省电模式")->click();
check(!TouchMotion::reduced()&&TouchMotion::duration(180)==180,"normal motion returns when power saver is disabled");
sleepChoices->setCurrentIndex(previousTimeout);
settingButton("无线")->click();
auto *wifiToggle=settingButton("无线网络");
checkEventually([&]{return wifiToggle->isEnabled()&&hasSettingsText("Wi-Fi 已关闭");},"wifi interface status loaded");
tapSetting(wifiToggle);
check(hasSettingsText("正在开启 Wi-Fi…"),"station switch shows the operation in progress");
checkEventually([&]{return wifiToggle->isChecked()&&hasSettingsText("未连接");},"station mode enabled");
tapSetting(settingButton("个人热点"));
checkEventually([&]{return hasSettingsText("DigiBack_Carrier_4567")&&hasSettingsText("AB23CD4567");},
      "hotspot settings show the factory name and password value");
auto *allowDevices=settingButton("个人热点");
tapSetting(allowDevices);
check(hasSettingsText("正在开启热点…"),"hotspot progress is visible on its own page");
checkEventually([&]{return hasSettingsText("http://db.link/")&&hasSettingsText("http://10.42.0.1/");},
      "hotspot uses the single control origin and shows the fallback address");
auto *bandWheel=visibleWheel(settings,"热点频段");
check(noVisibleCombo(settings)&&bandWheel->accessibleDescription()=="2.4 GHz","hotspot band uses a vertical picker");
const auto bandStart=bandWheel->rect().center();
sendTouch(bandWheel,QEvent::TouchBegin,bandStart);
sendTouch(bandWheel,QEvent::TouchUpdate,bandStart-QPoint(0,54));
sendTouch(bandWheel,QEvent::TouchEnd,bandStart-QPoint(0,54));
checkEventually([&]{return fixtureContents("fixture-hotspot-band")=="5"&&allowDevices->isEnabled();},
                "hotspot band change is submitted on release");
tapSetting(settingButton("‹ 无线局域网"));
checkEventually([&]{return hasSettingsText("5 GHz")&&!wifiToggle->isChecked()&&wifiToggle->isEnabled();},
                "active hotspot shows its band and turns off station mode");
tapSetting(wifiToggle);
checkEventually([&]{return wifiToggle->isChecked()&&hasSettingsText("未连接")&&hasSettingsText("未开启");},
                "turning on Wi-Fi switches off the hotspot");

check(settingButton("添加 FTP 服务器")!=nullptr,"FTP server settings are in the wireless section");
QTimer::singleShot(0,root,[&]{
    auto *dialog=QApplication::activeModalWidget();
    check(dialog&&dialog->windowTitle()=="添加 FTP 服务器","FTP opens the touch form");
    const auto fields=dialog->findChildren<QLineEdit*>();
    check(fields.size()==6,"FTP form exposes the editable fields");
    fields[0]->setText("Studio");
    fields[1]->setText("192.0.2.");
    tapSetting(fields[1]);
    fields[1]->end(false);
    QPushButton *save=nullptr;
    for(auto *control:dialog->findChildren<QPushButton*>()){
        if(control->text()=="1"){
            auto *viewport=settingsViewport(control);
            static_cast<QScrollArea*>(viewport->parentWidget())->ensureWidgetVisible(control);
            tapSetting(control);
        }
        if(control->text()=="保存服务器")save=control;
    }
    check(fields[1]->text()=="192.0.2.1"&&fields[0]->text()=="Studio","touch keypad retains the chosen field");
    check(save&&save->isEnabled(),"valid FTP values enable saving");
    save->click();
    check(!save->isEnabled()&&fixtureContents("ftp-config-request").isEmpty(),"FTP save starts without blocking for the helper");
});
settingButton("添加 FTP 服务器")->click();
check(fixtureContents("ftp-config-request").contains("192.0.2.1"),"FTP form sends edited values");
auto *wifiList=settings->findChild<QListWidget*>("wirelessNetworks");
checkEventually([&]{return wifiList&&wifiList->count()==2;},"nearby networks are scanned automatically and include visible saved networks");
check(wifiList->isVisible(),"scanned Wi-Fi list is visible");
check(wifiList->item(1)->text().contains("已知"),"nearby saved network is identified");
auto *knownWifiList=settings->findChild<QListWidget*>("knownWirelessNetworks");
auto *knownEntry=settings->findChild<QPushButton*>("knownWirelessEntry");
const auto activeSignalArc=[](const QListWidgetItem *item,int y){
    return item->icon().pixmap(68,48).toImage().pixelColor(23,y).alpha()>127;
};
check(knownWifiList&&knownWifiList->count()==2,"saved networks remain listed after scanning");
check(activeSignalArc(knownWifiList->item(0),10),"saved network uses the strongest visible access point");
check(!activeSignalArc(knownWifiList->item(1),26),"unseen saved network has no highlighted signal arc");
check(knownEntry&&knownEntry->isEnabled()&&!knownWifiList->isVisible(),"known networks have their own page");
const auto wifiTouch=[&](QEvent::Type type,QPoint position){sendTouch(wifiList->viewport(),type,position);};
const auto hit=wifiList->visualItemRect(wifiList->item(0)).center();
wifiTouch(QEvent::TouchBegin,hit);
wifiTouch(QEvent::TouchUpdate,hit-QPoint(0,70));
wifiTouch(QEvent::TouchUpdate,hit);
wifiTouch(QEvent::TouchEnd,hit);
wait(350);
check(!fixtureContents("settings-input").startsWith("wifi-connect"),"touch-drag does not accidentally select a network");
wifiTouch(QEvent::TouchBegin,hit);
wifiTouch(QEvent::TouchEnd,hit);
auto *networkName=settings->findChild<QLabel*>("activeWifiName");
checkEventually([&]{return networkName&&networkName->text().contains("Fixture Wi-Fi");},"wifi connection status updates");
check(wifiList->count()==1&&wifiList->item(0)->text().contains("Saved Nearby"),
      "the previous nearby result stays visible during the connection response");
checkEventually([&]{return wifiList->count()==2&&wifiList->item(0)->text()=="Fresh Neighbor";},
      "Wi-Fi refreshes nearby networks while connected");
auto *activeSignal=settings->findChild<QLabel*>("activeWifiSignal");
check(activeSignal&&activeSignal->isVisible(),"the current network row shows signal strength");
knownEntry->click();
check(knownWifiList->isVisible()&&!networkName->isVisible(),"the saved network page is separate from the connection list");
check(knownWifiList->count()==3&&knownWifiList->item(2)->text().startsWith("✓")&&
      activeSignalArc(knownWifiList->item(2),18)&&!activeSignalArc(knownWifiList->item(2),10),
      "connected saved network uses the associated access point signal");
settings->findChild<QPushButton*>("knownWirelessBack")->click();
for(auto *button:settings->findChildren<QPushButton*>())
    if(button->text().contains("认证网页"))check(!button->isVisible(),"ordinary station has no portal action");
check(fixtureContents("settings-input").startsWith("wifi-connect {")&&fixtureContents("settings-input").contains("Fixture Wi-Fi"),"wifi selection passes configuration to the service");
check(root->grab().save("/tmp/phaseone-settings-wireless-1920.png"),"wireless settings screenshot");
settingButton("存储")->click();
auto *format=settingButton("格式化 SD 卡");
checkEventually([&]{return format->isEnabled();},"SD format enabled for present idle card");
check(format->minimumHeight()>=108&&format->property("touchSettingsAction").toBool(),
      "format entry has the shared large touch action style");
const auto answerDialog=[&](const QString &answer){
    for(auto *window:QApplication::topLevelWidgets()){
        if(!window->isVisible()||window->objectName()!="themedDialog")continue;
        for(auto *button:window->findChildren<QPushButton*>())
            if(button->text()==answer&&button->isVisible()){button->click();return;}
    }
    throw std::runtime_error("missing themed dialog button");
};
const auto markState=[]{
    auto *dialog=QApplication::activeModalWidget();
    auto *mark=dialog?dialog->findChild<QWidget*>("operationMark"):nullptr;
    return mark?mark->property("operationState").toInt():0;
};
const auto holdDialog=[&](const QString &label,int duration){
    auto *dialog=QApplication::activeModalWidget();
    check(dialog!=nullptr,"hold-confirmation dialog exists");
    QPushButton *control=nullptr;
    for(auto *button:dialog->findChildren<QPushButton*>())
        if(button->text()==label&&button->isVisible()){control=button;break;}
    check(control!=nullptr,"hold-confirmation button exists");
    sendTouch(control,QEvent::TouchBegin,control->rect().center());
    wait(duration);
    sendTouch(control,QEvent::TouchEnd,control->rect().center());
};
const auto verifyDialogShape=[]{
    auto *window=QApplication::activeModalWidget();
    check(window&&window->objectName()=="themedDialog","themed modal exists");
    const auto area=window->rect().adjusted(1,1,-1,-1);
    const auto shape=window->mask();
    check(shape.contains(area.center())&&!shape.contains(area.topLeft())&&
          !shape.contains(area.topRight())&&!shape.contains(area.bottomLeft())&&
          !shape.contains(area.bottomRight()),"the modal window clips all four native corners");
};
format->click();verifyDialogShape();
{
    auto *modal=QApplication::activeModalWidget();
    int actions=0;
    for(auto *control:modal->findChildren<QPushButton*>()){
        if(control->text()=="取消"||control->text()=="按住格式化"){
            check(control->minimumHeight()>=108,"format modal actions retain a large hit region");
            ++actions;
        }
    }
    check(actions==2,"format confirmation has a separate cancel and hold action");
}
answerDialog("取消");
check(formatted.isEmpty()&&!fixtureContents("storage-command").startsWith("format-medium"),"cancel never starts formatting");
format->click();holdDialog("按住格式化",350);
check(!fixtureContents("storage-command").startsWith("format-medium"),"early release cannot format");
holdDialog("按住格式化",2080);
check(markState()==1||markState()==3,"format shows progress or a themed busy error");
checkEventually([&]{
    if(markState()==3&&hasSettingsText("正忙")&&format->isEnabled()){
        answerDialog("完成");format->click();holdDialog("按住格式化",2080);
    }
    return formatted=="sd"&&hasSettingsText("格式化完成");
},"real confirmation reaches mock SD format and invalidates gallery");
checkEventually([&]{return markState()==2;},"format shows themed success state");
verifyDialogShape();
answerDialog("完成");
check(fixtureContents("storage-command")=="format-medium sd","format targets only requested medium");
QFile failFormat(photos.path()+"/format-fail");
check(failFormat.open(QIODevice::WriteOnly),"format failure fixture");failFormat.close();
auto *internalFormat=settingButton("格式化机内照片卷");
checkEventually([&]{return internalFormat->isEnabled();},"internal format available");
internalFormat->click();holdDialog("按住格式化",2080);
checkEventually([&]{
    if(markState()==3&&hasSettingsText("正忙")&&internalFormat->isEnabled()){
        answerDialog("完成");internalFormat->click();holdDialog("按住格式化",2080);
    }
    return hasSettingsText("格式化失败");
},"format error shown");
checkEventually([&]{return markState()==3;},"format shows themed failure state");
verifyDialogShape();
answerDialog("查看详情");
auto *formatErrorDetail=QApplication::activeModalWidget()->findChild<QTextEdit*>("errorDetails");
check(formatErrorDetail&&formatErrorDetail->isVisible()&&formatErrorDetail->toPlainText().contains("照片卷暂时无法重新挂载"),
      "format error detail expands without overflowing the dialog");
answerDialog("完成");
check(storageBlocked,"format error cannot unblock capture from an old mount snapshot");
checkEventually([&]{return !internalFormat->isEnabled();},"failed format reloads live mount status");
check(storageBlocked,"capture remains blocked while selected photo volume is unmounted");
check(QFile::remove(photos.path()+"/internal-unmounted")&&failFormat.remove(),"recover mock internal volume");
auto device=c.devices->currentData().toJsonObject();
device["back_info"]=QJsonObject{{"firmware_version","1.34"},{"fpga_version","2.01"},
    {"boot_version","1.0.1d3"},{"pavr_version","1.02"},{"lifetime_captures",1734}};
c.devices->setItemData(c.devices->currentIndex(),device);
settingButton("系统")->click();
settingButton("关于本机     ›")->click();
checkEventually([&]{return hasSettingsText("AB23CD4567")&&hasSettingsText("02:13:24:35:46:57")
    &&hasSettingsText("RTL8812CU")&&hasSettingsText("1734 张")&&hasSettingsText("2.01")
    &&hasSettingsText("1.0.1d3")&&hasSettingsText("1.02");},
    "about page renders serial, wireless identity and discovered back metadata in separate rows");
checkEventually([&]{return hasSettingsText("192.0.2.12/24")&&hasSettingsText("192.0.2.1")&&
    hasSettingsText("2001:db8::12/64")&&hasSettingsText("fe80::1")&&
    hasSettingsText("192.0.2.53")&&hasSettingsText("2001:db8::53");},
    "about page shows both address families, gateways and DNS for the active Wi-Fi");
wait(200);
check(root->grab().save("/tmp/phaseone-settings-about-1920.png"),"about settings screenshot");
settingButton("‹ 返回系统")->click();
settingButton("日期与时间     ›")->click();
settingButton("手动设置时间")->click();
checkEventually([]{return QApplication::activeModalWidget()!=nullptr;},"manual clock opens");
{
    auto *dialog=QApplication::activeModalWidget();
    const auto fields=dialog->findChildren<QComboBox*>();
    check(fields.size()==6,"manual clock has six picker columns");
    const auto choose=[&](int field,int value){
        const auto index=fields.at(field)->findData(value);
        check(index>=0,"calendar picker value exists");
        fields.at(field)->setCurrentIndex(index);
    };
    choose(0,2024);choose(1,2);choose(2,29);
    choose(0,2025);
    check(fields.at(2)->count()==28&&fields.at(2)->currentData().toInt()==28,"changing year clamps leap day");
    choose(0,2024);choose(2,29);choose(3,8);choose(4,19);choose(5,36);
    QWidget *seconds=nullptr;
    for(auto *wheel:dialog->findChildren<QWidget*>())
        if(wheel->accessibleName()=="秒")seconds=wheel;
    check(seconds,"seconds picker supports touch");
    const QPoint nextSecond=seconds->rect().center()+QPoint(0,55);
    sendTouch(seconds,QEvent::TouchBegin,nextSecond);
    sendTouch(seconds,QEvent::TouchEnd,nextSecond);
    check(fields.at(5)->currentData().toInt()==37,"one wheel tap sets the adjacent second");
    answerDialog("保存时间");
    checkEventually([&]{return markState()==2;},"manual clock reports success from the helper");
    const auto request=fixtureContents("settings-input");
    const auto expected=QDateTime(QDate(2024,2,29),QTime(8,19,37),Qt::LocalTime).toSecsSinceEpoch();
    check(request.startsWith("set-time ")&&QJsonDocument::fromJson(request.mid(9)).object()
          ["unix_seconds"].toDouble()==expected,"clock applies the picked local time to the exact second");
    answerDialog("完成");
}
settingButton("‹ 返回系统")->click();
settingButton("软件更新     ›")->click();

QFile delayedStatus(photos.path()+"/update-delay-status");
check(delayedStatus.open(QIODevice::WriteOnly),"enable storage polling delay");delayedStatus.close();
checkEventually([&]{return QFileInfo::exists(photos.path()+"/update-status-in-progress");},
                "storage status poll is running");
wait(300);
auto *scanUpdates=settingButton("读取 SD 卡更新包");
check(scanUpdates->isEnabled(),"background storage status does not disable scanning");
scanUpdates->click();
check(!scanUpdates->isEnabled()&&hasSettingsText("正在读取 SD 卡"),"scan waits for the pending storage status");
check(delayedStatus.remove(),"remove storage polling delay");
checkEventually([&]{return hasSettingsText("找到 2 个更新包");},"queued scan runs once the status poll ends");
auto *updatePackages=settings->findChild<QListWidget*>("updatePackageList");
check(updatePackages&&updatePackages->count()==2&&updatePackages->itemWidget(updatePackages->item(0))&&
    updatePackages->item(0)->data(Qt::AccessibleTextRole).toString().contains("最新构建")&&
    !updatePackages->item(1)->data(Qt::AccessibleTextRole).toString().contains("最新构建"),
    "update packages are cards and only the latest build is badged");
settingButton("‹ 返回系统")->click();
settingButton("系统日志     ›")->click();
auto *logs=settingButton("导出到 SD 卡");
checkEventually([&]{return logs->isEnabled();},"SD log export enabled");
checkEventually([&]{
    if(hasSettingsText("/SD卡/logs/exported.txt"))return true;
    if(logs->isEnabled()&&!hasSettingsText("正在导出系统日志"))logs->click();
    return false;
},"log export shows written artifact location");
check(fixtureContents("storage-command")=="export-logs sd","log export targets selected medium");
auto *internalLogs=settingButton("导出到机内照片卷");
checkEventually([&]{
    if(hasSettingsText("/机内存储/logs/exported.txt"))return true;
    if(internalLogs->isEnabled()&&!hasSettingsText("正在导出系统日志"))internalLogs->click();
    return false;
},"internal log export shows its friendly device path");
check(fixtureContents("storage-command")=="export-logs internal","internal log export targets the internal volume");
QFile failLog(photos.path()+"/log-fail");
check(failLog.open(QIODevice::WriteOnly),"log failure fixture");failLog.close();
checkEventually([&]{
    if(hasSettingsText("日志导出失败"))return true;
    if(logs->isEnabled()&&!hasSettingsText("正在导出系统日志"))logs->click();
    return false;
},"log failure shows compact status first");
check(!hasSettingsText("/mnt/phaseone-sd/"),"helper detail stays out of the status label");
settingButton("查看详情")->click();
QTextEdit *logDetail=nullptr;
for(auto *detail:settings->findChildren<QTextEdit*>("errorDetails"))
    if(detail->isVisible())logDetail=detail;
check(logDetail&&logDetail->toPlainText()=="/SD卡/"+QString("detail").repeated(150)
    &&logDetail->horizontalScrollBar()->maximum()==0,"expanded log failure wraps the full helper message");
settingButton("收起详情")->click();
check(!logDetail->isVisible()&&failLog.remove(),"log detail collapses");
settingButton("开发者")->click();
settingButton("系统监控浮窗")->click();
auto *osd=root->findChild<QLabel*>("developerOsd");
checkEventually([&]{return osd&&osd->isVisible()&&osd->text().contains("49.3 °C");},"developer OSD shows live system telemetry");
settingButton("系统监控浮窗")->click();
check(!osd->isVisible(),"developer mode hides the OSD immediately when disabled");
auto *calibration=settingButton("校准电池电压");
check(!calibration->isEnabled()&&hasSettingsText("0.992993")&&hasSettingsText("12.004 V"),
      "developer settings show factor and raw voltage but block calibration while plugged in");
check(unplugged.open(QIODevice::WriteOnly),"unplug for voltage calibration");unplugged.close();
checkEventually([&]{return calibration->isEnabled();},"unplug enables voltage calibration");
calibration->click();
auto *calibrationWindow=qobject_cast<QDialog*>(QApplication::activeModalWidget());
check(calibrationWindow,"calibration opens themed modal");
QPushButton *saveCalibration=nullptr;
for(auto *button:calibrationWindow->findChildren<QPushButton*>())
    if(button->text()=="保存校准")saveCalibration=button;
check(saveCalibration&&saveCalibration->isEnabled(),"calibration save is enabled on battery power");
for(int i=0;i<5;++i)
    check(calibrationWindow->findChild<QWidget*>(QString("calibrationDigit%1").arg(i)),"five voltage digit wheels");
check(unplugged.remove(),"reconnect charger with calibration open");
checkEventually([&]{return !saveCalibration->isEnabled();},"live connection blocks open calibration form");
check(unplugged.open(QIODevice::WriteOnly),"unplug again for calibration");unplugged.close();
checkEventually([&]{return saveCalibration->isEnabled();},"calibration form recovers after unplug");
QKeyEvent advanceDigit(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);
QApplication::sendEvent(calibrationWindow->findChild<QWidget*>("calibrationDigit4"),&advanceDigit);
saveCalibration->click();
checkEventually([&]{return saveCalibration->text()=="完成";},"calibration operation shows completion");
check(fixtureContents("calibration-reference")=="11921","digit wheels send exact millivolts");
saveCalibration->click();
check(unplugged.remove(),"restore plugged-in test configuration");
settingButton("声音")->click();
check(settingButton("收到 RAW 时")->isChecked()&&!settingButton("解码完成时")->isChecked()&&
      !settingButton("按键点击时")->isChecked(),"RAW is the only capture sound enabled by default");
auto *failureSound=settingButton("拍摄失败时");
auto *bootSound=settingButton("开机时");
auto *wakeSound=settingButton("待机唤醒时");
check(failureSound&&bootSound&&wakeSound&&!hasSettingsText("启动与唤醒")&&
      failureSound->mapToGlobal(QPoint()).y()<bootSound->mapToGlobal(QPoint()).y()&&
      bootSound->mapToGlobal(QPoint()).y()<wakeSound->mapToGlobal(QPoint()).y(),
      "boot and wake controls follow the capture failure control in the sound group");
auto *soundSettings=qobject_cast<QScrollArea*>(settingsViewport(wakeSound)->parentWidget());
check(soundSettings,"sound settings scroll area");
const auto tapSoundSetting=[&](QAbstractButton *control){
    soundSettings->ensureWidgetVisible(control);
    tapSetting(control);
};
check(bootSound->isChecked()&&wakeSound->isChecked(),"boot and wake sounds default to on");
tapSoundSetting(bootSound);
check(!SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot)&&
       SoundFeedback::enabled(touchPreferences(),SoundFeedback::Wake),"boot sound is saved independently");
tapSoundSetting(bootSound);
tapSoundSetting(wakeSound);
check(SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot)&&
      !SoundFeedback::enabled(touchPreferences(),SoundFeedback::Wake),"wake sound is saved independently");
tapSoundSetting(wakeSound);
tapSoundSetting(settingButton("开启声音"));
check(!SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot)&&
      !SoundFeedback::enabled(touchPreferences(),SoundFeedback::Wake)&&
      bootSound->isChecked()&&wakeSound->isChecked(),"master mutes boot and wake while preserving event choices");
tapSoundSetting(settingButton("开启声音"));
tapSoundSetting(settingButton("后背预位时"));
check(prefs.value("readySound").toBool(),"sound events are configured independently");
QKeyEvent esc(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
swipe(-270,settings);
checkEventually([&]{return root->property("currentPage")=="home";},"animated return");
swipe(-270);
auto *list=root->findChild<QListView*>("galleryGrid");
checkEventually([&]{return root->property("currentPage")=="gallery"&&list&&list->model()->rowCount()==1;},
                "JPEG and IIQ are grouped in the album",6000);
const auto photoFiles=list->model()->index(0,0).data(Qt::UserRole+1).toJsonObject();
check(photoFiles["jpeg"].toString()==photoStem+".jpg"&&photoFiles["raw"].toString()==photoStem+".IIQ",
      "the album retains both matching files");
const auto tileCenter=list->visualRect(list->model()->index(0,0)).center();
sendTouch(list->viewport(),QEvent::TouchBegin,tileCenter);
const auto driftedCenter=tileCenter+QPoint(12,-7);
sendTouch(list->viewport(),QEvent::TouchUpdate,driftedCenter);
wait(570);
sendTouch(list->viewport(),QEvent::TouchEnd,driftedCenter);
auto *share=root->findChild<QPushButton*>("galleryShare");
check(share&&share->isVisible()&&share->text()=="共享 · 1","long press selects instead of opening the preview");
QTimer::singleShot(0,root,[&]{answerDialog("发送到智能设备");});
share->click();
answerDialog("开启热点");
checkEventually([]{
    auto *dialog=QApplication::activeModalWidget();
    if(!dialog)return false;
    QLabel *domain=nullptr,*ip=nullptr,*title=nullptr;
    for(auto *label:dialog->findChildren<QLabel*>()){
        if(label->text()=="http://db.link/a7k2m9")domain=label;
        if(label->text()=="http://10.42.0.1/a7k2m9")ip=label;
        if(label->text()=="下载地址")title=label;
    }
    const auto *wifiQr=dialog->findChild<QLabel*>("shareWifiQr");
    const auto *downloadQr=dialog->findChild<QLabel*>("shareDownloadQr");
    return domain&&ip&&title&&domain->isVisible()&&ip->isVisible()&&
        title->mapToGlobal(QPoint()).y()<domain->mapToGlobal(QPoint()).y()&&
        domain->mapToGlobal(QPoint()).y()<ip->mapToGlobal(QPoint()).y()&&
        wifiQr&&downloadQr&&wifiQr->width()>=280&&downloadQr->size()==wifiQr->size();
},"share dialog has two large QR codes and stacked domain/IP lines");
QApplication::activeModalWidget()->grab().save("/tmp/phaseone-album-share-dialog.png");
answerDialog("结束共享");
wait(350);
auto *deletePhotos=root->findChild<QPushButton*>("galleryDelete");
check(deletePhotos&&deletePhotos->isVisible()&&deletePhotos->width()>=264&&deletePhotos->height()>=92&&
      share->size()==deletePhotos->size()&&deletePhotos->y()==share->y(),
      "selected photos have large equal-sized delete and share targets");
deletePhotos->click();verifyDialogShape();
holdDialog("按住删除",480);
check(fixtureContents("album-delete-request").isEmpty(),"early release cannot delete photos");
holdDialog("按住删除",2080);
checkEventually([&]{return markState()==2;},"two-second hold deletes the selection");
check(fixtureContents("album-delete-request").contains("developed.jpg")&&
      fixtureContents("album-delete-request").contains("developed.IIQ"),"deletion requests both files in the pair");
answerDialog("完成");
checkEventually([&]{return list->model()->rowCount()==1;},"successful delete reloads gallery");
check(!deletePhotos->isVisible(),"successful delete clears multi-select");
const auto mouseHold=[&](QEvent::Type type){
    QMouseEvent event(type,QPointF(tileCenter),QPointF(list->viewport()->mapToGlobal(tileCenter)),
                      Qt::LeftButton,type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(list->viewport(),&event);
};
mouseHold(QEvent::MouseButtonPress);
wait(570);
mouseHold(QEvent::MouseButtonRelease);
check(share->isVisible(),"mouse hold enters selection without re-opening the photo on release");
auto *done=root->findChild<QPushButton*>("gallerySelect");
sendTouch(done,QEvent::TouchBegin,done->rect().center());
sendTouch(done,QEvent::TouchEnd,done->rect().center());
check(done->text()=="选择"&&!share->isVisible(),"a touch on Done exits album selection");
root->grab().save("/tmp/phaseone-new-gallery.png");
emit list->clicked(list->model()->index(0,0));wait(300);
check(selected.isEmpty()&&root->property("currentPage")=="gallery","album preview stays in gallery");
for(auto *control:root->findChildren<QPushButton*>())
    if(control->isVisible()&&(control->text()=="上一张"||control->text()=="下一张"))
        check(!control->isEnabled(),"single-photo album disables both boundary controls");
AlbumPhoto *album=nullptr;
for(auto *widget:root->findChildren<QWidget*>())
    if(auto *preview=dynamic_cast<AlbumPhoto*>(widget))album=preview;
check(album&&album->isVisible(),"album photo viewer is open");
const auto fitted=album->grab().toImage();
const QPointF albumCenter=album->rect().center();
QWheelEvent zoomAlbum(albumCenter,album->mapToGlobal(albumCenter.toPoint()),{},QPoint(0,480),
                      Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
QApplication::sendEvent(album,&zoomAlbum);
check(album->grab().toImage()!=fitted,"album zoom changes the fitted preview");
sendTouch(album,QEvent::TouchBegin,albumCenter.toPoint());
sendTouch(album,QEvent::TouchEnd,albumCenter.toPoint());
check(album->grab().toImage()==fitted,"single tap restores the original album preview size");
click("‹  相册");
touchSwipe(list->viewport(),QPoint(145,90),105);
checkEventually([&]{return root->property("currentPage")=="home";},"downward touch from gallery grid returns home");
{
    QStringList reviewPhotos;
    const auto add=[&](const QString &name,const QDate &date,QSize size){
        QImage fixture(size,QImage::Format_RGB32);
        fixture.fill(Qt::darkCyan);
        const auto path=photos.filePath(name+".jpg");
        check(fixture.save(path),"write month index fixture");
        QFile photo(path);
        check(photo.open(QIODevice::ReadOnly)&&photo.setFileTime(QDateTime(date,QTime(12,0)),QFileDevice::FileModificationTime),
              "date month index fixture");
        reviewPhotos<<path;
    };
    for(int i=0;i<12;++i)add(QString("month-new-%1").arg(i),QDate(2045,2,12),QSize(96,72));
    for(int i=0;i<3;++i)add(QString("month-old-%1").arg(i),QDate(2001,7,12),QSize(72,96));
    swipe(-270);
    auto *model=dynamic_cast<AlbumGridModel *>(list->model());
    auto *timeline=root->findChild<QWidget *>("galleryTimeline");
    auto *month=root->findChild<QLabel *>("galleryMonth");
    auto *bubble=root->findChild<QLabel *>("galleryDateBubble");
    checkEventually([&]{return root->property("currentPage")=="gallery"&&model->photoCount()==16&&
          timeline&&timeline->isVisible()&&month->text()=="2045年2月";},"gallery indexes both old and new photos");
    const auto first=list->visualRect(model->index(0));
    const auto fourth=list->visualRect(model->index(3));
    const auto fifth=list->visualRect(model->index(4));
    check(first.y()==fourth.y()&&fifth.y()>first.y()&&qAbs(list->gridSize().height()*2-list->viewport()->height())<=1,
          "landscape gallery fits four columns and two rows in the viewport");
    const QPoint newest(timeline->width()/2,52),oldest(timeline->width()/2,timeline->height()-52);
    sendTouch(timeline,QEvent::TouchBegin,newest);
    sendTouch(timeline,QEvent::TouchUpdate,oldest);
    check(bubble->isVisible()&&bubble->text()=="2001年7月"&&list->verticalScrollBar()->value()==0,
          "drag shows the candidate month without scrolling the grid");
    sendTouch(timeline,QEvent::TouchEnd,oldest);
    checkEventually([&]{return !bubble->isVisible()&&month->text()=="2001年7月"&&
           list->visualRect(model->index(model->months().last().row)).top()<=2;},
          "releasing jumps to the oldest month even when it has only one photo row");
    sendTouch(timeline,QEvent::TouchBegin,newest);
    sendTouch(timeline,QEvent::TouchEnd,newest);
    checkEventually([&]{return list->verticalScrollBar()->value()==0;}, "timeline can jump directly back to the latest month");
    touchSwipe(list->viewport(),QPoint(145,90),105);
    checkEventually([&]{return root->property("currentPage")=="home";},"month jump preserves the return gesture");
    for(const auto &path:reviewPhotos)check(QFile::remove(path),"remove month index fixtures");
}
QFile usbHost(photos.path()+"/usb-host");
QFile delayUsbStatus(photos.path()+"/usb-delay-status");
check(delayUsbStatus.open(QIODevice::WriteOnly),"delay storage polling during USB export");delayUsbStatus.close();
check(usbHost.open(QIODevice::WriteOnly),"usb host fixture");usbHost.close();
checkEventually([&]{return QApplication::activeModalWidget()!=nullptr;},"USB consent appears",4300);
answerDialog("允许读取");
checkEventually([&]{
    auto *dialog=QApplication::activeModalWidget();
    return dialog&&dialog->windowTitle()=="电脑可以读取照片";
},"share session stays in foreground");
auto *accessDialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
accessDialog->reject();
check(accessDialog->isVisible()&&storageBlocked,"escape cannot dismiss USB access or unblock capture");
check(!accessDialog->close(),"external close cannot dismiss USB access");
checkEventually([&]{return QFile::exists(photos.path()+"/usb-status-in-progress");},
                "status request is in flight during disconnect",4300);
QPushButton *disconnectUsb=nullptr;
for(auto *button:accessDialog->findChildren<QPushButton*>())
    if(button->isVisible()&&button->text()=="断开电脑")disconnectUsb=button;
check(disconnectUsb,"USB dialog has a disconnect action");
auto *usbWindow=accessDialog->windowHandle();
check(usbWindow,"USB dialog has its own native window");
const auto usbClick=disconnectUsb->mapToGlobal(disconnectUsb->rect().center());
for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
    QMouseEvent event(type,usbWindow->mapFromGlobal(usbClick),usbClick,Qt::LeftButton,
                      type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
    QCoreApplication::sendEvent(usbWindow,&event);
}
check(markState()==1&&storageBlocked,"disconnect shows immediate progress without unlocking capture");
checkEventually([&]{return !QApplication::activeModalWidget()&&!storageBlocked;},"explicit disconnect unlocks UI and capture");
check(fixtureContents("storage-command")=="end-export","waiting disconnect executes after the status request");
wait(3300);
check(!QApplication::activeModalWidget(),"USB re-enumeration with the same cable does not reopen consent");
check(usbHost.remove(),"remove USB host fixture");
click("屏幕");wait(250);check(root->findChild<QPushButton*>("screenFlip")->isVisible(),"screen flip in capsule");auto *sleep=root->findChild<QWidget*>("sleepWheel");
auto *slider=root->findChild<QWidget*>("quickPanel")->findChild<QSlider*>("brightnessSlider");
check(slider&&slider->height()>=72&&slider->isEnabled(),"large capsule brightness target");
auto *brightnessViewport=settingsViewport(slider);
const auto sliderPoint=brightnessViewport->mapFromGlobal(slider->mapToGlobal(slider->rect().center()));
QFile::remove(photos.path()+"/brightness-written");
sendTouch(brightnessViewport,QEvent::TouchBegin,sliderPoint);
sendTouch(brightnessViewport,QEvent::TouchUpdate,sliderPoint+QPoint(85,0));
checkEventually([&]{return !fixtureContents("brightness-written").isEmpty();},
    "hardware brightness changes with finger still down");
sendTouch(brightnessViewport,QEvent::TouchEnd,sliderPoint+QPoint(85,0));
check(sleep&&sleep->isVisible(),"vertical screen timeout selector");
key(sleep,Qt::Key_Down);check(prefs.value("sleep").toInt()==300,"screen timeout wheel updates setting");
root->grab().save("/tmp/phaseone-new-quick.png");click("屏幕");
// The visible page must track each motion while the finger is still down.
QWidget *galleryPage=nullptr;
for(auto *page:root->findChildren<QWidget*>())
    if(page->property("role")=="gallery")galleryPage=page;
check(galleryPage!=nullptr,"find the gallery page itself");
auto *viewport=c.preview->viewport();
const QPoint swipeOrigin(400,500);
const int height=root->height();
sendTouch(viewport,QEvent::TouchBegin,swipeOrigin);
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin+QPoint(0,32));
check(settings->isVisible()&&settings->y()==-height+32,"settings follows the first downward motion");
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin+QPoint(0,5));
check(settings->y()==-height+5,"settings follows the finger backwards");
sendTouch(viewport,QEvent::TouchEnd,swipeOrigin+QPoint(0,5));
checkEventually([&]{return !settings->isVisible();},"a short reversed swipe closes settings");
sendTouch(viewport,QEvent::TouchBegin,swipeOrigin);
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin-QPoint(0,45));
check(galleryPage->isVisible()&&galleryPage->y()==height-45,"album follows the first upward motion");
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin-QPoint(0,260));
check(galleryPage->y()==height-260,"album keeps up before release");
sendTouch(viewport,QEvent::TouchEnd,swipeOrigin-QPoint(0,260));
checkEventually([&]{return root->property("currentPage")=="gallery";},"drag settles");
QApplication::sendEvent(root,&esc);
wait(300);
swipe(270);
wait(350);
settingButton("系统")->click();
if(!hasSettingsText("恢复出厂设置"))settingButton("‹ 返回系统")->click();
listening=false;workersIdle=true;publishing=false;
auto *reset=settingButton("恢复出厂设置");
reset->click();answerDialog("取消");
check(resetCalls==0&&prefs.value("readySound").toBool(),"cancel preserves user settings");
reset->click();answerDialog("恢复设置");
checkEventually([&]{
    if(markState()==3){
        for(auto *lbl:QApplication::activeModalWidget()->findChildren<QLabel*>())qWarning().noquote()<<lbl->text();
        throw std::runtime_error("factory reset was refused");
    }
    return markState()==2;
},"factory reset reports success");
check(resetCalls==1&&restartCalls==0&&!prefs.contains("readySound")&&
    QFileInfo::exists(photos.path()+"/session/frame/developed.jpg"),"reset only clears preferences");
answerDialog("完成");
check(restartCalls==1,"restart follows the reset acknowledgement");
{
    PowerMenu menu(root);
    int blanks=0, shutdowns=0;
    menu.displayOff=[&]{++blanks;};
    menu.shutdown=[&]{++shutdowns;};
    menu.present();wait(220);
    auto *slider=menu.findChild<QWidget*>("shutdownSlider");
    auto *sleep=menu.findChild<QPushButton*>("displaySleepAction");
    auto *powerCard=menu.findChild<QWidget*>("dialogCard");
    check(powerCard&&powerCard->width()>700&&menu.rect().contains(powerCard->geometry()),
          "power menu uses the wider card and fits the screen");
    check(slider&&sleep&&slider->size()==sleep->size()&&slider->height()>=120,
          "shutdown and sleep controls have equal large touch targets");
    const auto knob=QPoint(slider->height()/2,slider->height()/2);
    sendTouch(slider,QEvent::TouchBegin,knob);
    sendTouch(slider,QEvent::TouchUpdate,slider->rect().center());
    sendTouch(slider,QEvent::TouchEnd,slider->rect().center());
    wait(210);
    check(shutdowns==0&&menu.isVisible(),"partial shutdown slide returns without powering off");
    sendTouch(&menu,QEvent::TouchBegin,QPoint(15,15));
    checkEventually([&]{return !menu.isVisible();},"touch outside fades the power menu out");
    menu.present();wait(200);
    sendTouch(sleep,QEvent::TouchBegin,sleep->rect().center());
    sendTouch(sleep,QEvent::TouchEnd,sleep->rect().center());
    checkEventually([&]{return blanks==1&&!menu.isVisible();},"display sleep fires after fade-out");
    menu.present();wait(200);
    const auto end=QPoint(slider->width()-20,knob.y());
    QMouseEvent pressed(QEvent::MouseButtonPress,knob,slider->mapToGlobal(knob),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(slider,&pressed);
    QMouseEvent moved(QEvent::MouseMove,end,slider->mapToGlobal(end),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(slider,&moved);
    QMouseEvent released(QEvent::MouseButtonRelease,end,slider->mapToGlobal(end),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(slider,&released);
    checkEventually([&]{return shutdowns==1&&!menu.isVisible();},"full shutdown slide fires once");
}
{
    QFile backend(photos.path()+"/diagnostics-fixture.py");
    check(backend.open(QIODevice::WriteOnly),"diagnostics fixture");
    backend.write(R"PY(import json,sys,time
from pathlib import Path
command=sys.argv[1]
root=Path(__file__).parent
ready=(root/"diagnostic-peripherals").is_file()
hdmi=(root/"diagnostic-hdmi").is_file()
if command=="board":
    (root/"diagnostic-args").write_text(" ".join(sys.argv[2:]))
if command=="save-report":
    report=json.load(sys.stdin)
    (root/"diagnostic-report").write_text(json.dumps(report,ensure_ascii=False))
    time.sleep(0.35)
    if not (root/"report-writable").exists():
        print(json.dumps({"event":"error","detail":"机内存储暂不可写"}))
        sys.exit(1)
responses={
  "ready":[{"event":"ready","sd_present":ready,"sd_ready":ready,"back_present":ready,"hdmi_present":hdmi}],
  "board":[{"event":"result","name":"板载扫描样例","status":"pass","detail":"fixture","measurements":{"fault_flags":0}},{"event":"inventory","devices":[{"address":"0-0020","chip":"rk809"}]},{"event":"done"}],
  "charger":[{"event":"charger","connected":True,"ok":True,"pd_ok":True,"detail":"正在充电 12.0 V","protocol":"USB PD","measurements":{"CH224A":{"register":"0x09","raw":136},"input_mv":11850}}],
  "beep":[{"event":"beep"}],
  "capture":[{"event":"armed","iso":50},{"event":"raw","packets":4820,"width":4000,"height":5000,"size":40000000}],
  "save-report":[{"event":"report-saved","path":"/mnt/phaseone-internal/Test_Results/report.json"}],
  "list-reports":[{"event":"report-entry","date":"2026-11-29T09:30:00","medium":"internal","name":"report.json"},
                  {"event":"report-entry","date":"2026-11-28T09:30:00","medium":"sd","name":"older.pdf"}],
  "read-report":[{"event":"report-detail","text":"SD 卡旧报告中文明细"}] if sys.argv[2:]==["sd","older.pdf"] else
                [{"event":"report-detail","report":json.loads((root/"diagnostic-report").read_text())}] if command=="read-report" else [],
}
for row in responses.get(command,[]):print(json.dumps(row))
)PY");
    backend.close();
    qputenv("PHASEONE_DIAGNOSTICS_HELPER",backend.fileName().toUtf8());
    bool captureBlocked=false;
    auto *wizard=new BoardSelfTest(root,"/nonexistent",[&](bool held){captureBlocked=held;},[]{return true;});
    wizard->open();
    const auto diagnosticButton=[&](const QString &label){
        for(auto *control:wizard->findChildren<QPushButton*>())
            if(control->isVisible()&&control->text()==label)return control;
        return static_cast<QPushButton*>(nullptr);
    };
    const auto confirm=[&](const QString &label){
        const auto missing=("diagnostic step ready: "+label).toStdString();
        checkEventually([&]{const auto b=diagnosticButton(label);return b&&b->isEnabled();},missing.c_str());
        diagnosticButton(label)->click();
    };
    for(auto *source:wizard->findChildren<QCheckBox*>())
        if(source->text()=="检测 SD 卡"||source->text()=="检测后背"||source->text()=="检测 HDMI")source->setChecked(true);
    check(wizard->height()<900,"diagnostic preparation fits its optional switches without a tall blank area");
    check(!diagnosticButton("开始自检")->isEnabled(),"diagnostic interlock blocks missing optional peripherals");
    QFile connected(photos.path()+"/diagnostic-peripherals");
    check(connected.open(QIODevice::WriteOnly),"attach diagnostic fixture");connected.close();
    wait(1200);
    check(!diagnosticButton("开始自检")->isEnabled(),"selected HDMI requires a connected display");
    QFile hdmiFixture(photos.path()+"/diagnostic-hdmi");
    check(hdmiFixture.open(QIODevice::WriteOnly),"attach HDMI diagnostic fixture");hdmiFixture.close();
    confirm("开始自检");
    checkEventually([&]{return captureBlocked;},"diagnostics pauses formal capture");
    checkEventually([&]{return fixtureContents("diagnostic-args").contains("--hdmi");},
                    "selected HDMI reaches the board scan");
    const auto openPatterns=[&]{
        checkEventually([&]{return diagnosticButton("开始色卡")!=nullptr;},"display test actions are available");
        auto *start=diagnosticButton("开始色卡");
        check(wizard->width()>1100&&wizard->height()>650&&
              wizard->rect().contains(QRect(start->mapTo(wizard,QPoint()),start->size())),
              "large diagnostic wizard keeps the display action inside its viewport");
        confirm("开始色卡");
        checkEventually([]{return dynamic_cast<DisplayPatterns*>(QApplication::activeModalWidget())!=nullptr;},
                        "color test enters the fullscreen pattern window");
        auto *patterns=QApplication::activeModalWidget();
        check(patterns->geometry()==patterns->windowHandle()->screen()->geometry(),
              "color test covers its entire screen");
        return patterns;
    };
    auto *patterns=openPatterns();
    for(auto *button:patterns->findChildren<QPushButton*>()){
        if(button->text()!="退出色卡")continue;
        sendTouch(button,QEvent::TouchBegin,button->rect().center());
        sendTouch(button,QEvent::TouchEnd,button->rect().center());
    }
    check(QApplication::activeModalWidget()==wizard&&!diagnosticButton("画面正常")->isEnabled(),
          "touch exit returns to the wizard without confirming the display");
    openPatterns();
    check(wizard->powerKey()&&QApplication::activeModalWidget()==wizard,
          "short power press exits the fullscreen pattern window");
    patterns=openPatterns();
    const QPoint colorSample=patterns->rect().center();
    for(const QColor color:{QColor(Qt::red),QColor(Qt::green),QColor(Qt::blue),
                            QColor(Qt::white),QColor(Qt::black),QColor("#808080")}){
        check(patterns->grab().toImage().pixelColor(colorSample)==color,"one touch advances exactly one color");
        sendTouch(patterns,QEvent::TouchBegin,colorSample);
        sendTouch(patterns,QEvent::TouchEnd,colorSample);
    }
    confirm("画面正常");
    confirm("开始触摸测试");
    auto *trace=dynamic_cast<DiagnosticTouchTest*>(QApplication::activeModalWidget());
    check(trace&&trace->geometry()==trace->windowHandle()->screen()->geometry(),
          "touch test covers its entire screen");
    const qreal left=.5/qBound(6,trace->width()/64,36),top=.5/qBound(5,trace->height()/64,36);
    const QPointF tl(left,top),tr(1-left,top),bl(left,1-top),br(1-left,1-top);
    const auto screenPoint=[trace](const QPointF &point){
        return QPoint(qRound(point.x()*trace->width()),qRound(point.y()*trace->height()));
    };
    sendTouch(trace,QEvent::TouchBegin,screenPoint(tl));
    sendTouch(trace,QEvent::TouchEnd,screenPoint(br));
    wait(580);
    check(QApplication::activeModalWidget()==trace,"distant touches cannot complete the track");
    const auto stroke=[&](const QVector<QPointF> &route){
        sendTouch(trace,QEvent::TouchBegin,screenPoint(route.first()));
        for(int segment=1;segment<route.size();++segment)
            for(int step=1;step<=128;++step)
                sendTouch(trace,QEvent::TouchUpdate,screenPoint(route[segment-1]+(route[segment]-route[segment-1])*(step/128.)));
        sendTouch(trace,QEvent::TouchEnd,screenPoint(route.last()));
    };
    stroke({tl,br});stroke({tr,bl});
    wait(580);
    check(QApplication::activeModalWidget()==trace,"both diagonals still require the perimeter");
    stroke({tl,tr,br,bl,tl});
    checkEventually([&]{return QApplication::activeModalWidget()==wizard;},
                    "completed tiles automatically return to the diagnostic wizard");
    confirm("确认并继续");
    confirm("播放提示音");confirm("听到了");
    check(wizard->powerKey(),"power key is consumed by the diagnostic step");
    confirm("继续");confirm("画面正常");
    checkEventually([&]{return diagnosticButton("保存报告")&&diagnosticButton("完成");},
                    "results offer report saving beside finish");
    check(qAbs(diagnosticButton("保存报告")->width()-diagnosticButton("完成")->width())<=1&&
          diagnosticButton("保存报告")->height()==diagnosticButton("完成")->height(),
          "save and finish have equal dimensions");
    const auto reportMark=[&]{
        for(auto *widget:wizard->findChildren<QWidget*>()){
            const auto state=widget->property("operationState");
            if(state.isValid())return state.toInt();
        }
        return -1;
    };
    const auto pathShown=[&](const QString &value){
        for(auto *label:wizard->findChildren<QLabel*>())
            if(label->isVisible()&&label->text().contains(value))return true;
        return false;
    };
    confirm("保存报告");
    check(reportMark()==int(TouchSettings::StatusMark::Loading)&&!diagnosticButton("完成")->isEnabled(),
          "report saving enters animated progress");
    checkEventually([&]{return reportMark()==int(TouchSettings::StatusMark::Failure)&&
       pathShown("机内存储暂不可写")&&diagnosticButton("保存报告")->isEnabled();},"failed save can be retried");
    QFile reportWritable(photos.path()+"/report-writable");
    check(reportWritable.open(QIODevice::WriteOnly),"restore report volume");reportWritable.close();
    confirm("保存报告");
    checkEventually([&]{return reportMark()==int(TouchSettings::StatusMark::Success)&&
       pathShown("/机内存储/Test_Results/report.json")&&diagnosticButton("完成")->isEnabled();},"saved report shows exact path");
    const auto written=fixtureContents("diagnostic-report");
    check(written.contains("fault_flags")&&written.contains("rk809")&&written.contains("11850")&&written.contains("0x09")&&written.contains("RAW 图像检查")&&!written.contains("硬件复位")&&!written.contains("双电池"),
          "report includes verified tests and omits the untestable row");
    confirm("完成");
    check(!captureBlocked,"finishing diagnostics releases formal capture");
    auto *history=new DiagnosticHistory(root);
    history->open();
    auto *records=history->findChild<QListWidget*>("diagnosticReportList");
    checkEventually([&]{return records&&records->count()==2;},"diagnostic history loads both volumes");
    check(records->item(0)->text().contains("机内存储")&&records->item(1)->text().contains("SD 卡"),
          "diagnostic list sorts by date and displays its source");
    history->grab().save("/tmp/phaseone-diagnostic-history.png");
    const QPoint card=records->visualItemRect(records->item(0)).center();
    touchSwipe(records->viewport(),card,70,25);
    check(records->isVisible()&&records->selectedItems().isEmpty(),"swiping a report card leaves the list open");
    QScroller::scroller(records->viewport())->stop();
    sendTouch(records->viewport(),QEvent::TouchBegin,card);
    sendTouch(records->viewport(),QEvent::TouchEnd,card);
    auto *recordDetail=history->findChild<QTextBrowser*>("diagnosticReportDetail");
    checkEventually([&]{return recordDetail&&recordDetail->toPlainText().contains("CH224A 协议识别");},"structured report renders the chip results");
    history->grab().save("/tmp/phaseone-diagnostic-detail.png");
    auto *reportView=recordDetail->viewport();
    auto *reportBar=recordDetail->verticalScrollBar();
    const QPoint start=reportView->rect().center();
    touchSwipe(reportView,start,-155,35);
    checkEventually([&]{return reportBar->value()>0;},"touch swipe scrolls diagnostic text");
    QScroller::scroller(reportView)->stop();
    check(!recordDetail->textCursor().hasSelection(),"touch scrolling leaves diagnostic text unselected");
    reportBar->setValue(reportBar->maximum());
    const int beforeDrag=reportBar->value();
    const auto mouseInput=[&](QEvent::Type type,QPoint point){
        QMouseEvent event(type,point,reportView->mapToGlobal(point),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                          type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(reportView,&event);
    };
    mouseInput(QEvent::MouseButtonPress,start);
    mouseInput(QEvent::MouseMove,start+QPoint(0,50));wait(35);
    mouseInput(QEvent::MouseMove,start+QPoint(0,150));wait(35);
    mouseInput(QEvent::MouseButtonRelease,start+QPoint(0,150));
    checkEventually([&]{return reportBar->value()<beforeDrag;},"X11 mouse drag scrolls diagnostic text");
    check(!recordDetail->textCursor().hasSelection(),"mouse drag leaves diagnostic text unselected");
    QScroller::scroller(reportView)->stop();
    reportBar->setValue(reportBar->maximum());
    const auto entry=recordDetail->document()->find("总线设备清单");
    const auto linkPoint=recordDetail->cursorRect(entry).center()-QPoint(5,0);
    check(recordDetail->anchorAt(linkPoint)=="entry:devices","inventory link is visible");
    sendTouch(reportView,QEvent::TouchBegin,linkPoint);
    sendTouch(reportView,QEvent::TouchEnd,linkPoint);
    check(recordDetail->toPlainText().contains("rk809"),"expanding inventory renders device measurements");
    for(auto *button:history->findChildren<QPushButton*>())if(button->text()=="返回列表")button->click();
    checkEventually([&]{return records->isVisible()&&records->count()==2;},
                    "report list is available again");
    wait(250);
    records->itemClicked(records->item(1));
    checkEventually([&]{return recordDetail&&recordDetail->toPlainText().contains("SD 卡旧报告中文明细");},
                    "opening a diagnostic record passes its filename and source to the helper");
    history->reject();
    qunsetenv("PHASEONE_DIAGNOSTICS_HELPER");
}
delete root;wait(50);}
