#include "../qt/operation_feedback.h"
#include "../qt/appliance_settings.h"
#include <QtTest>

namespace {
template<class Device>
auto smokeTouch(QWindow *target,Device *dev) {
    using Seq=decltype(QTest::touchEvent(target,dev,false));
    struct Adapter {
        QWindow *target;
        Seq sequence;
        Adapter &press(int n,QPoint p){sequence.press(n,p,target);return *this;}
        Adapter &move(int n,QPoint p){sequence.move(n,p,target);return *this;}
        Adapter &release(int n,QPoint p){sequence.release(n,p,target);return *this;}
        Adapter &stationary(int n){sequence.stationary(n);return *this;}
        void commit(){sequence.commit();}
    };
    return Adapter{target,QTest::touchEvent(target,dev,false)};
}
}
#include <stdexcept>

namespace {
void check(bool condition,const char *message){
    if(!condition)throw std::runtime_error(message);
}

void wait(int ms){
    QEventLoop loop;
    QTimer::singleShot(ms,Qt::PreciseTimer,&loop,&QEventLoop::quit);
    loop.exec();
}

void until(const std::function<bool()> &condition,const char *message){
    QElapsedTimer time;
    time.start();
    while(!condition()&&time.elapsed()<4000)wait(5);
    check(condition(),message);
}

void write(const QString &path,const QByteArray &value){
    QFile file(path);
    check(file.open(QIODevice::WriteOnly|QIODevice::Truncate),"open fixture for writing");
    check(file.write(value)==value.size(),"write fixture");
}

QByteArray read(const QString &path){
    QFile file(path);
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
}

void knob(QCheckBox &control,bool on,const QColor &color){
    QImage image(control.size(),QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    control.render(&image);
    const auto left=image.pixelColor(28,31);
    const auto right=image.pixelColor(66,31);
    if((on?right:left)!=color||(on?left:right)==color)
        throw std::runtime_error(QString("Expected %1 knob at %2; rendered left %3 and right %4")
            .arg(color.name(),on?"right":"left",left.name(),right.name()).toStdString());
}

void tapNetwork(QListWidget *list){
    auto *viewport=list->viewport();
    const auto local=list->visualItemRect(list->item(0)).center();
    const auto screen=viewport->mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress,local,viewport->mapTo(list->window(),local),screen,
        Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease,local,viewport->mapTo(list->window(),local),screen,
        Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(viewport,&press);
    QApplication::sendEvent(viewport,&release);
}

qulonglong gpuCount(const QOpenGLWidget *gpu,const char *property){
    return gpu?gpu->property(property).toULongLong():0;
}

bool drawingOnGpu(const QOpenGLWidget *gpu){
    return gpu&&gpu->isVisible()&&gpu->isValid()&&gpu->property("fallbackReason").isNull()&&
        gpu->property("scrollFallbackReason").isNull()&&
        GpuCompositionLayer::isHardwareRenderer(gpu->property("renderer").toString());
}

void switchTest(){
    for(bool light:{false,true}){
        QWidget window;
        window.setProperty("albumDialog",true);
        window.setProperty("lightTheme",light);
        QCheckBox source;
        source.setChecked(true);
        auto *control=new TouchSettings::Switch(&source);
        auto *layout=new QVBoxLayout(&window);
        layout->addWidget(control);
        window.show();
        const AlbumTheme theme{light};
        knob(*control,true,theme.accent());
        window.hide();
        control->reflect(false);
        control->reflect(false);
        window.show();
        check(!control->isChecked()&&!source.isChecked(),"off readback is reflected in both models");
        knob(*control,false,theme.muted());
        window.setProperty("albumDialog",false);
        knob(*control,false,Qt::white);
        control->setEnabled(false);
        knob(*control,false,QColor("#bbc0c9"));
        window.setProperty("albumDialog",true);
        knob(*control,false,theme.disabled());
    }
}

class Fixture {
    QTemporaryDir dir{QDir::current().filePath(".wireless-fixture-XXXXXX")};
    QSettings prefs{dir.filePath("prefs.ini"),QSettings::IniFormat};
    QWidget window;
public:
    FirewireBridge::Report bridge;
    ApplianceSettings settings{&window,&window,prefs,[this]{return bridge;}};
    explicit Fixture(QSize size=QSize(1080,950)){
        check(dir.isValid(),"create local wireless fixture");
        qputenv("PHASEONE_SETTINGS_HELPER",dir.filePath("settings.py").toUtf8());
        qputenv("PHASEONE_SHARE_HELPER",dir.filePath("share.py").toUtf8());
        write(dir.filePath("wifi-portal.py"),"print('online')\n");
        write(dir.filePath("share.py"),"print('{}')\n");
        write(dir.filePath("settings.py"),R"PY(import json, sys, time
from pathlib import Path
base = Path(__file__).parent
command = sys.argv[1]
request = json.loads(sys.stdin.read() or "{}")
if command not in ("wifi-status", "wifi-scan", "identity"):
    with (base / "mutations").open("a") as log:
        log.write(command + " " + json.dumps(request) + "\n")
if (base / "hold").read_text() == command:
    (base / "entered").write_text(command)
    emitted = False
    while (base / "hold").read_text() == command:
        if command == "hotspot-start" and (base / "driver-error").exists() and not emitted:
            event = json.dumps({"event": "hotspot-driver-error", "error": "wireless rejected handover"})
            print("unstructured error that must not be displayed", file=sys.stderr, flush=True)
            sys.stderr.write(event[:9]); sys.stderr.flush()
            time.sleep(.05)
            sys.stderr.write(event[9:] + "\n"); sys.stderr.flush()
            emitted = True
        time.sleep(.005)
state = json.loads((base / "state").read_text())
if command == "wifi-status" and "status_reply" in state:
    print(json.dumps(state["status_reply"]))
    sys.exit(0)
if command in ("hotspot-start", "hotspot-stop", "wifi-radio"):
    if (base / "fail").exists() or request["_expected_mode"] != state["role"]:
        print(json.dumps({"error":"Fixture rejected handover"}))
        sys.exit(0)
    state["role"] = ("hotspot" if command == "hotspot-start" else
                     "station" if request.get("enabled") else "off")
    (base / "state").write_text(json.dumps(state))
elif command == "hotspot-save":
    if (base / "fail").exists():
        print(json.dumps({"error":"Fixture rejected save"}))
        sys.exit(0)
    if not (base / "stale-band-readback").exists():
        state["band"] = request.get("band", state.get("band", "5"))
        (base / "state").write_text(json.dumps(state))
elif command == "wifi-connect":
    state["connected"] = request["ssid"]
    (base / "state").write_text(json.dumps(state))
elif command == "identity":
    print(json.dumps({"serial_number":"fixture"}))
    sys.exit(0)
active = state["role"] == "hotspot"
station = state["role"] == "station"
connected = state.get("connected", "")
networks = [{"ssid":state.get("network","Studio"), "bssid":state.get("bssid","02:00:00:00:00:01"),
             "signal":60, "security":state.get("security","")}]
if state.get("empty_scan") or (command == "wifi-status" and state.get("omit_status_scans")):
    networks = []
print(json.dumps({"interface":state.get("interface", "wlan0"), "wifi_enabled":station,
                  "device_state":state.get("device_state","disconnected"),
                  "hotspot_supported":state.get("supported", True), "hotspot_active":active,
                   "hotspot_band":state.get("band","5"), "hotspot_ssid":"Fixture AP", "status":state.get("status", state["role"]),
                  "connected_ssid":connected if station else "",
                  "station_uuid":"connected" if station and connected else "",
                   "networks":networks,
                  "known_networks":[{"ssid":"Saved","security":"wpa-psk"}]}))
)PY");
        put("hold",{});
        state("station");
        window.resize(size);
        auto *layout=new QVBoxLayout(&window);
        for(auto *section:settings.wirelessSections())layout->addWidget(section);
        window.show();
    }
    QWidget &fixtureWindow(){return window;}
    void openAbout(){
        for(auto *section:settings.systemSections()){
            static_cast<QVBoxLayout*>(window.layout())->addWidget(section);
            section->show();
        }
        QApplication::processEvents();
        button<QPushButton>("关于本机     ›")->click();
        QApplication::processEvents();
    }
    QLabel *aboutField(const char *field){
        for(auto *label:window.findChildren<QLabel*>("aboutValue"))
            if(label->property("aboutField").toString()==QString::fromLatin1(field))return label;
        throw std::runtime_error("missing About field");
    }
    void put(const QString &file,const QByteArray &value){write(dir.filePath(file),value);}
    QByteArray get(const QString &file)const{return read(dir.filePath(file));}
    void remove(const QString &file){QFile::remove(dir.filePath(file));}
    void state(const QString &role,QJsonObject data={}){
        data["role"]=role;
        put("state",QJsonDocument(data).toJson());
    }
    void hold(const QByteArray &command,const std::function<void()> &trigger){
        remove("entered");
        put("hold",command);
        trigger();
        until([&]{return get("entered")==command;},"helper reached deterministic hold");
    }
    void release(){put("hold",{});}
    void close(){window.hide();}
    void open(){window.show();}
    void setAppearance(bool light,const QSize &size){
        window.setProperty("lightTheme",light);
        window.resize(size);
    }
    template<class Widget> Widget *named(const QString &name){
        auto *widget=window.findChild<Widget*>(name);
        check(widget,"named wireless widget exists");
        return widget;
    }
    template<class Button> Button *button(const QString &text){
        for(auto *candidate:window.findChildren<Button*>())
            if(candidate->isVisible()&&(candidate->text()==text||candidate->accessibleName()==text))return candidate;
        throw std::runtime_error("missing visible button: "+text.toStdString());
    }
    void refresh(const QString &text){
        settings.selected("无线");
        until([&]{return named<QLabel>("activeWifiName")->text()==text;},"wireless readback");
    }
    void answer(bool accept){
        auto *dialog=QApplication::activeModalWidget();
        check(dialog&&dialog->objectName()=="wirelessModeConfirm","role confirmation visible");
        for(auto *button:dialog->findChildren<QPushButton*>()){
            if(button->property(accept?"dialogPrimary":"dialogCancel").toBool()){
                button->click();
                return;
            }
        }
        throw std::runtime_error("missing confirmation button");
    }
};

void firewireAboutTest(){
    using State=FirewireBridge::State;
    Fixture f;
    f.bridge={State::Ready,"VT6315N","Rev 00","PCIe Gen1 x1"};
    f.put("hold","identity");
    f.openAbout();
    auto *model=f.aboutField("firewire_model"),*rev=f.aboutField("firewire_revision");
    auto *link=f.aboutField("firewire_link"),*status=f.aboutField("firewire_status");
    check(model->text()=="VT6315N"&&rev->text()=="Rev 00"&&link->text()=="PCIe Gen1 x1","bridge data is shown immediately on entry");
    check(model->parentWidget()!=rev->parentWidget()&&rev->parentWidget()!=link->parentWidget()&&
          model->parentWidget()!=link->parentWidget(),"bridge fields occupy separate setting rows");
    check(status->parentWidget()->isHidden(),"healthy bridge has no failure row");
    f.bridge={State::Driver,"VT6315N","Rev 00",{}};
    until([&]{return status->isVisible()&&status->text().contains("OHCI");},"open About page updates even while identity is blocked");
    check(model->text()=="VT6315N"&&rev->text()=="Rev 00"&&link->text()=="—","known chip identity is retained but stale link is cleared");
    f.bridge={State::Missing,{},{},{}};
    until([&]{return model->text()=="—"&&rev->text()=="—"&&link->text()=="—"&&status->text().contains("未检测到");},
          "missing bridge clears all stale details");
    f.bridge={State::Ready,"VT6315N","Rev 01","PCIe Gen1 x1"};
    until([&]{return rev->text()=="Rev 01"&&status->parentWidget()->isHidden();},"recovery updates values and clears fault without re-opening");
    f.release();
}

void missingHardwareTest(){
    Fixture f;
    f.state("station",{{"connected","Router"}});
    f.refresh("Router");
    auto *wifi=f.button<QCheckBox>("无线网络");
    const QString reason="无线接口当前不可用，请检查驱动、射频开关和设备连接";
    f.state("off",{{"status_reply",QJsonObject{{"interface","wlan0"},{"wifi_enabled",false},
        {"hotspot_active",false},{"hardware_fault","unavailable"},{"status",reason}}}});
    f.refresh(reason);
    check(!wifi->isEnabled()&&!wifi->isChecked(),"fault clears old connected Wi-Fi");
    f.button<QPushButton>("个人热点")->click();
    auto *ap=f.button<QCheckBox>("个人热点");
    auto *mark=f.named<QWidget>("hotspotOperationMark");
    check(!ap->isEnabled()&&!ap->isChecked()&&mark->property("operationState").toInt()==TouchSettings::StatusMark::Failure,
          "AP fault is an X, not a spinner or stale active switch");
    bool visibleReason=false;
    for(auto *l:mark->window()->findChildren<QLabel*>())if(l->isVisible()&&l->text()==reason)visibleReason=true;
    check(visibleReason,"AP page visibly explains unavailable hardware");
    f.button<QPushButton>("‹ 无线局域网")->click();
    f.state("off");
    f.refresh("off");
    check(wifi->isEnabled(),"Wi-Fi controls recover after transient hardware failure");
}

void roleTest(){
    Fixture f;
    f.state("station",{{"connected","Router"}});
    f.refresh("Router");
    auto *wifi=f.button<QCheckBox>("无线网络");
    f.hold("wifi-status",[&]{f.button<QPushButton>("个人热点")->click();});
    auto *ap=f.button<QCheckBox>("个人热点");
    auto *progress=f.named<QLabel>("hotspotProgress");
    auto *mark=f.named<QWidget>("hotspotOperationMark");
    check(wifi->isChecked()&&ap->isEnabled()&&!ap->isChecked(),"STA on and supported AP off");
    check(progress->isVisible()&&progress->text()=="未开启","supported inactive AP is labeled off");
    knob(*ap,false,Qt::white);
    ap->click();
    check(!QApplication::activeModalWidget()&&f.get("mutations").isEmpty(),"AP intent waits for background status");
    f.release();
    until([&]{return QApplication::activeModalWidget()!=nullptr;},"AP confirmation");
    check(f.get("mutations").isEmpty(),"no mutation before consent");
    f.answer(false);
    check(f.get("mutations").isEmpty()&&wifi->isChecked()&&!ap->isChecked(),"AP cancellation retains STA");
    ap->click();
    until([&]{return QApplication::activeModalWidget()!=nullptr;},"second AP confirmation");
    f.hold("hotspot-start",[&]{f.answer(true);});
    check(progress->isVisible()&&progress->text()=="正在开启热点…"&&mark->isVisible(),"AP progress on AP page");
    check(!ap->isChecked()&&!ap->isEnabled()&&!wifi->isEnabled(),"no optimistic AP state or repeated switch");
    ap->click();
    f.button<QPushButton>("‹ 无线局域网")->click();
    check(f.named<QLabel>("activeWifiName")->text()=="正在开启热点…","AP progress on Wi-Fi page");
    f.release();
    until([&]{return ap->isChecked()&&!wifi->isChecked()&&wifi->isEnabled();},"AP readback");
    check(f.get("mutations").count("hotspot-start")==1,"one AP command");
    wifi->click();
    check(f.get("mutations").count('\n')==1,"no reverse mutation before consent");
    f.answer(false);
    check(ap->isChecked()&&!wifi->isChecked(),"STA cancellation retains AP");
    wifi->click();
    f.put("fail","1");
    f.hold("wifi-radio",[&]{f.answer(true);});
    check(f.named<QLabel>("activeWifiName")->text()=="正在开启 Wi-Fi…","reverse progress on Wi-Fi page");
    f.button<QPushButton>("个人热点")->click();
    check(progress->isVisible()&&progress->text()=="正在开启 Wi-Fi…"&&mark->isVisible(),"reverse progress on AP page");
    check(!wifi->isChecked()&&!wifi->isEnabled()&&ap->isChecked(),"STA not active before readback");
    f.hold("wifi-status",[]{});
    check(progress->text()=="正在读取无线状态…"&&!ap->isEnabled()&&!wifi->isEnabled(),
          "failed handover remains busy until rollback readback");
    f.release();
    until([&]{return ap->isEnabled()&&ap->isChecked()&&!wifi->isChecked();},"failed handover reads back prior role");
    check(mark->property("operationState").toInt()==TouchSettings::StatusMark::Success,
          "AP remains active after a failed Wi-Fi handover");
    f.remove("fail");
    f.button<QPushButton>("‹ 无线局域网")->click();
    wifi->click();
    f.answer(true);
    until([&]{return wifi->isChecked()&&!ap->isChecked();},"STA readback after reverse switch");
    f.button<QPushButton>("个人热点")->click();
    knob(*ap,false,Qt::white);
    ap->click();
    until([&]{return QApplication::activeModalWidget()!=nullptr;},"AP confirmation uses last readback");
    f.state("off");
    f.answer(true);
    until([&]{return ap->isEnabled()&&!wifi->isChecked()&&!ap->isChecked();},"stale handover reads current role");
    check(QJsonDocument::fromJson(f.get("state")).object()["role"]=="off","stale expected role prevented mutation");
    f.button<QPushButton>("‹ 无线局域网")->click();
    f.state("off",{{"supported",false}});
    f.refresh("off");
    f.button<QPushButton>("个人热点")->click();
    until([&]{return !ap->isEnabled()&&!ap->isChecked()&&progress->text()=="不可用";},"unsupported AP is disabled after readback");
    check(progress->text()=="不可用","unsupported AP is labeled unavailable");
    knob(*ap,false,QColor("#bbc0c9"));
    f.button<QPushButton>("‹ 无线局域网")->click();
    f.state("off");
    f.refresh("off");
    until([&]{return ap->isEnabled();},"supported AP is available while both modes are off");
    f.button<QPushButton>("个人热点")->click();
    ap->click();
    check(!QApplication::activeModalWidget(),"AP from off does not prompt");
    until([&]{return ap->isChecked();},"both-off to AP");
    ap->click();
    until([&]{return !ap->isChecked()&&wifi->isEnabled();},"AP turns off");
    f.button<QPushButton>("‹ 无线局域网")->click();
    wifi->click();
    check(!QApplication::activeModalWidget(),"STA from off does not prompt");
    until([&]{return wifi->isChecked();},"both-off to STA");
}

void hotspotRecoveryTest(){
    using Mark=TouchSettings::StatusMark;
    Fixture f;
    // The fake helper's failure includes "handover"; treat it as the saved
    // passphrase to exercise credential redaction without changing the helper.
    f.state("station",{{"status_reply",QJsonObject{{"interface","wlan0"},{"wifi_enabled",true},
        {"hotspot_active",false},{"hotspot_supported",true},{"hotspot_band","5"},
        {"hotspot_password","handover"},{"status","station"}}}});
    f.refresh("station");
    f.hold("wifi-status",[&]{f.button<QPushButton>("个人热点")->click();});
    auto *ap=f.button<QCheckBox>("个人热点");
    auto *mark=f.named<QWidget>("hotspotOperationMark");
    auto *card=f.named<QWidget>("hotspotFailureCard");
    auto *reason=card->findChild<QTextEdit*>("errorDetails");
    auto *progress=f.named<QLabel>("hotspotProgress");
    const auto state=[&]{return mark->property("operationState").toInt();};
    const auto failed=[&](const QString &message){
        return state()==Mark::Failure&&mark->isVisible()&&card->isVisible()&&reason->isVisible()&&
            reason->toPlainText()==message;
    };
    const QString startFailure="Fixture rejected ••••";
    check(card->findChild<QLabel*>("cardHeading")->text()=="热点操作失败","hotspot failure has a concise heading");
    check(reason->isReadOnly()&&reason->wordWrapMode()==QTextOption::WrapAtWordBoundaryOrAnywhere,
          "hotspot reason is read-only and wraps on the touchscreen");

    ap->click();
    f.release();
    until([]{return QApplication::activeModalWidget()!=nullptr;},"first hotspot tap reaches confirmation");
    f.put("fail","1");
    f.hold("hotspot-start",[&]{f.answer(true);});
    check(state()==Mark::Loading&&card->isHidden(),"confirmed start shows the spinner");
    f.put("driver-error","1");
    until([&]{return failed("wireless rejected ••••");},"early driver stderr morphs into X");
    check(progress->text()=="操作失败"&&!ap->isEnabled()&&!ap->isChecked(),
          "terminal driver event replaces spinner but does not unlock a pending rollback");
    f.remove("driver-error");
    f.hold("wifi-status",[]{});
    check(failed(startFailure)&&progress->text()=="正在读取无线状态…"&&!ap->isEnabled()&&!ap->isChecked(),
          "failed start shows its redacted reason and X before delayed readback finishes");
    ap->click();
    check(f.get("mutations").count("hotspot-start")==1,"recovery readback prevents a duplicate start");
    f.release();
    until([&]{return ap->isEnabled();},"successful readback restores the hotspot switch");
    check(failed(startFailure)&&progress->text()=="未开启","successful status readback leaves the failure latched");

    for(const bool light:{false,true}){
        f.setAppearance(light,light?QSize(1080,1920):QSize(1920,1080));
        const QColor red(light?"#c42e45":"#ff707c");
        until([&]{
            const auto image=mark->grab().toImage().convertToFormat(QImage::Format_RGB32);
            // Sample the X itself, well inside the surrounding ring.
            const auto inside=image.rect().adjusted(image.width()/3,image.height()/3,-image.width()/3,-image.height()/3);
            for(int y=inside.top();y<=inside.bottom();++y)
                for(int x=inside.left();x<=inside.right();++x)
                    if(image.pixelColor(x,y)==red)return true;
            return false;
        },"rendered X uses the theme's failure color");
    }

    auto *pages=f.named<QStackedWidget>({});
    auto *poll=pages->parentWidget()->findChild<QTimer*>(QString(),Qt::FindDirectChildrenOnly);
    check(poll,"wireless polling timer exists");
    f.hold("wifi-status",[&]{QMetaObject::invokeMethod(poll,"timeout");});
    check(failed(startFailure),"wireless polling preserves the latched hotspot failure");
    f.state("station",{{"status","polled"}});
    f.release();
    until([&]{return f.named<QLabel>("activeWifiName")->text()=="polled";},"polling completed");
    check(failed(startFailure),"the original redacted reason survives fresh status");

    f.button<QPushButton>("‹ 无线局域网")->click();
    check(!card->isVisible(),"hotspot failure card belongs to its own page");
    f.hold("wifi-status",[&]{f.button<QPushButton>("个人热点")->click();});
    check(failed(startFailure),"returning to the hotspot page restores the failure while a status refresh runs");
    ap->click();
    f.release();
    until([]{return QApplication::activeModalWidget()!=nullptr;},"one retry tap survives the background reader");
    f.answer(false);
    check(failed(startFailure)&&f.get("mutations").count("hotspot-start")==1,"cancel retains the failure and submits nothing");

    f.remove("fail");
    ap->click();
    f.hold("hotspot-start",[&]{f.answer(true);});
    check(card->isHidden()&&state()==Mark::Loading,"explicit retry clears the latched failure and starts loading");
    f.release();
    until([&]{return ap->isChecked()&&ap->isEnabled();},"explicit retry succeeds");
    check(state()==Mark::Success&&card->isHidden(),"successful hotspot retry shows a check");

    auto *band=f.named<QComboBox>("hotspotBandModel");
    auto *wheel=f.named<QWidget>("settingsOptionWheel");
    auto *name=f.button<QPushButton>("热点名称");
    auto *password=f.button<QPushButton>("密码");
    auto *hint=f.named<QLabel>("hotspotCapabilityHint");
    check(!band->isEnabled()&&!wheel->isEnabled()&&!name->isEnabled()&&!password->isEnabled()&&ap->isEnabled(),
          "active hotspot locks the band, name, and password while allowing stop");
    check(hint->isVisible()&&hint->text().contains("信道固定"),"active hotspot explains why settings are locked");
    f.hold("wifi-status",[&]{f.settings.selected("无线");});
    band->setCurrentIndex(band->findData("2.4"));
    name->click();
    password->click();
    check(!f.get("mutations").contains("hotspot-save")&&band->currentData()=="5",
          "active polling never queues a band or credential edit");
    f.state("hotspot",{{"status","active polled"}});
    f.release();
    until([&]{return f.named<QLabel>("activeWifiName")->text()=="active polled";},"active polling completed");
    check(!f.get("mutations").contains("hotspot-save")&&ap->isChecked()&&!band->isEnabled(),
          "active readback keeps the same band and settings locked");

    f.put("fail","1");
    f.hold("hotspot-stop",[&]{ap->click();});
    f.hold("wifi-status",[]{});
    const QString stopFailure="Fixture rejected handover";
    check(failed(stopFailure)&&ap->isChecked()&&!ap->isEnabled(),"failed stop shows an X without optimistically switching off");
    f.release();
    until([&]{return ap->isEnabled();},"hotspot-stop readback releases controls");
    check(failed(stopFailure)&&progress->text()=="已开启","failed stop stays visible with truthful active status");
    f.remove("fail");
    ap->click();
    until([&]{return !ap->isChecked()&&ap->isEnabled();},"explicit stop retry succeeds");
    check(card->isHidden()&&state()==Mark::Idle,"successful stop clears the failure and leaves the hotspot idle");
    check(band->isEnabled()&&wheel->isEnabled()&&name->isEnabled()&&password->isEnabled(),
          "stopping the hotspot unlocks its settings");

    f.hold("wifi-status",[&]{f.settings.selected("无线");});
    QList<QString> visited;
    QObject watch;
    QObject::connect(band,QOverload<int>::of(&QComboBox::currentIndexChanged),&watch,[&](int){visited<<band->currentData().toString();});
    const auto choose24=[&]{QTest::mouseClick(wheel,Qt::LeftButton,Qt::NoModifier,QPoint(wheel->width()/2,wheel->height()/6));};
    choose24();
    check(band->currentData()=="5"&&wheel->isEnabled()&&!progress->text().contains("正在保存"),
          "wheel starts settling before the save can lock it");
    until([&]{return !wheel->isEnabled();},"settled choice locks during polling");
    check(!f.get("mutations").contains("hotspot-save")&&band->currentData()=="2.4"&&
          progress->text()=="正在保存热点设置…"&&state()==Mark::Loading,
          "pending choice stays displayed and grey while the read is in flight");
    f.hold("hotspot-save",[]{});
    check(band->currentData()=="2.4"&&!wheel->isEnabled()&&visited==QList<QString>{"2.4"},
          "dispatching the queued write never returns to the old band");
    f.put("fail","1");
    f.release();
    until([&]{return failed("Fixture rejected save")&&band->isEnabled();},"failed inactive save restores controls");
    check(!ap->isChecked()&&visited==QList<QString>{"2.4","5"},"only a failed save can restore the previous band");
    f.remove("fail");
    visited.clear();
    f.hold("hotspot-save",choose24);
    check(band->currentData()=="2.4"&&!wheel->isEnabled()&&visited==QList<QString>{"2.4"}&&
          progress->text()=="正在保存热点设置…","direct save keeps the new choice grey and does not jump back");
    const auto slotColor=[&]{return wheel->grab().toImage().pixelColor(20,wheel->height()/2);};
    for(bool light:{false,true}){
        f.setAppearance(light,QSize(1920,1080));
        check(slotColor()==QColor(light?"#e8ebf0":"#313740"),"the settled wheel paints a grey slot while saving");
    }
    QTest::keyClick(wheel,Qt::Key_Down);
    check(band->currentData()=="2.4","another gesture cannot change the band while saving");
    f.release();
    until([&]{return wheel->isEnabled()&&progress->text()=="未开启";},"successful save unlocks controls");
    for(bool light:{false,true}){
        f.setAppearance(light,QSize(1920,1080));
        check(slotColor()==QColor(light?"#e0ecfc":"#304d70"),"successful save restores the enabled slot color");
    }
    check(visited==QList<QString>{"2.4"}&&band->currentData()=="2.4"&&card->isHidden()&&!ap->isChecked(),
          "successful save finishes on the same frequency without restarting the hotspot");
    f.put("stale-band-readback","1");
    QTest::keyClick(wheel,Qt::Key_Down);
    until([&]{return failed("未能确认热点频段已保存，请重试")&&wheel->isEnabled();},"stale success readback is treated as a failure");
    check(band->currentData()=="2.4","mismatched readback restores the confirmed band");
    qInfo("Hotspot recovery: redacted error, delayed readback, polling, navigation, retry, settings lock, and failed stop verified.");
}

void capacityAndHierarchyTest(){
    const bool compact=qEnvironmentVariableIsSet("PHASEONE_TEST_COMPACT");
    const bool light=qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT");
    const auto size=compact?QSize(1280,720):QSize(1920,1080);
    Fixture f(size);
    f.setAppearance(light,size);
    f.state("station",{{"connected","Studio"}});
    f.refresh("Studio");
    auto *wireless=f.named<QLabel>("activeWifiName");
    auto *scan=f.named<QPushButton>("wirelessScan");
    auto *known=f.named<QPushButton>("knownWirelessEntry");
    check(scan->text()=="重新扫描"&&known->text()=="已知网络","nearby scan and known links have distinct labels");
    const auto y=[&](QWidget *w){return w->mapTo(&f.fixtureWindow(),QPoint()).y();};
    check(y(wireless)<y(scan)&&y(scan)<y(known),"order the station summary, nearby list and known network action");
    check(scan->height()>=72&&known->height()>=72,"minimum scan and known-network target size");
    QWidget *station=nullptr,*hotspot=nullptr;
    for(auto *card:f.fixtureWindow().findChildren<QFrame*>()){
        const auto role=card->property("wirelessRoleCard").toString();
        if(role=="station")station=card;
        if(role=="hotspot")hotspot=card;
    }
    check(station&&hotspot&&station->isVisible()&&hotspot->isVisible(),"both wireless role tiles are visible");
    check(station->size()==hotspot->size()&&station->x()==hotspot->x(),"Wi-Fi and hotspot role cards have identical geometry");
    check(station->height()==(compact?112:134),"both role cards were laid out using the intended screen breakpoint");
    check(y(station)<y(hotspot)&&y(hotspot)<y(scan),"same-weight mode cards precede scan");
    auto *hotspotEntry=f.button<QPushButton>("个人热点");
    if(hotspotEntry->geometry()!=hotspot->rect())
        throw std::runtime_error(QString("Hotspot feedback geometry %1,%2 %3x%4 != tile %5x%6")
            .arg(hotspotEntry->x()).arg(hotspotEntry->y()).arg(hotspotEntry->width()).arg(hotspotEntry->height())
            .arg(hotspot->width()).arg(hotspot->height()).toStdString());
    QTest::mousePress(hotspotEntry,Qt::LeftButton,Qt::NoModifier,QPoint(hotspotEntry->width()/2,5));
    check(hotspotEntry->isDown(),"tap by top edge enters pressed state, not just a middle strip");
    QTest::mouseRelease(hotspotEntry,Qt::LeftButton,Qt::NoModifier,QPoint(hotspotEntry->width()/2,5));
    auto *back=f.button<QPushButton>("‹ 无线局域网");
    check(back->isVisible(),"top-edge tap opens the same hotspot subpage");
    back->click();
    until([&]{return hotspotEntry->isVisible();},"return to wireless home after edge activation");
    auto *stationTitle=station->findChild<QLabel*>("cardHeading");
    auto *hotspotTitle=hotspot->findChild<QLabel*>("cardHeading");
    check(stationTitle&&hotspotTitle&&stationTitle->font()==hotspotTitle->font(),"role card titles have the same visual weight");
    auto *old=f.fixtureWindow().layout()->itemAt(0)->widget();
    old->hide();
    auto *layout=static_cast<QVBoxLayout*>(f.fixtureWindow().layout());
    for(auto *page:f.settings.systemSections()){layout->addWidget(page);page->hide();}
    bool remote=false;
    for(auto *page:f.settings.storageSections([&]{remote=true;}))layout->addWidget(page);
    QJsonObject good{{"ready",true},{"present",true},{"free_bytes",24e9},{"total_bytes",48e9}};
    f.settings.storageStatus({{"internal",good},{"sd",QJsonObject{{"present",true},{"ready",false}}}},true,false);
    QApplication::processEvents();
    const auto card=[&](const QString &id){
        for(auto *panel:f.fixtureWindow().findChildren<QFrame*>())if(panel->property("capacityCard")==id)return panel;
        throw std::runtime_error("capacity cards exist independently");
    };
    auto *in=card("internal"),*sd=card("sd");
    check(in->findChild<QLabel*>("storageCapacityPrimary")->text().startsWith("剩余 "), "render real measured free capacity");
    check(in->findChild<QProgressBar*>()->value()==500,"meter shows 50 percent free, not used");
    check(sd->findChild<QLabel*>("storageCapacityPrimary")->text()=="未挂载"&&!sd->findChild<QProgressBar*>()->isEnabled(),"unmounted card retains explicit availability");
    auto *manage=f.button<QPushButton>("管理远程存储");
    manage->click();check(remote,"remote management route retained");
    auto *maintenance=f.button<QPushButton>("格式化机内照片");
    check(y(in)<y(manage)&&y(manage)<y(maintenance),"capacity cards precede remote management and maintenance");
    check(f.button<QPushButton>("格式化 SD 卡")->isEnabled(),"idle present unmounted SD retains its format availability");
    check(f.button<QPushButton>("格式化机内照片")->isEnabled(),"idle mounted internal volume retains its format availability");
    f.settings.storageStatus({{"internal",good},{"sd",QJsonObject{{"present",false},{"ready",false}}}},false,false);
    check(!f.button<QPushButton>("格式化 SD 卡")->isEnabled()&&!f.button<QPushButton>("格式化机内照片")->isEnabled(),"both format tasks keep original busy and presence gates");
}
void keyboardTest(){
    Fixture f;const bool compact=qEnvironmentVariableIsSet("PHASEONE_TEST_COMPACT");
    f.setAppearance(qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT"),compact?QSize(1280,720):QSize(1920,1080));
    f.refresh("station");
    // Use production shell font, edit and button box metrics so default Qt's
    // shorter typography cannot mask a compact-mode clipping regression.
    qApp->setStyleSheet(
        "QWidget{font-size:24px;}"
        "QLineEdit{border:1px solid #444c54;border-radius:12px;padding:10px;min-height:40px;}"
        "QPushButton{border:1px solid #41484e;border-radius:20px;padding:12px 20px;}"
        "QWidget#dialogCard{border:1px solid #4a5058;border-radius:32px;}"
        "QScrollArea{border:0;}");
    auto run=[&](QPushButton *entry,bool hotspot){
        bool checked=false;
        QTimer::singleShot(0,[&]{
            auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            check(dialog,"wireless form is open");
            auto *ssid=dialog->findChild<QLineEdit*>("wirelessSSID");
            auto *password=dialog->findChild<QLineEdit*>("wirelessPassword");
            auto *dock=dialog->findChild<QWidget*>("touchKeyboardDock");
            check(ssid&&password&&dock&&!dock->isVisible(),"wireless fields exist; keyboard starts closed");
            auto *scroll=dialog->findChild<QScrollArea*>();
            check(scroll&&scroll->viewport(),"wireless form scroll viewport exists");
            auto entirelyVisible=[&](QLineEdit *field){
                const QRect viewport(scroll->viewport()->mapToGlobal(QPoint(0,0)),scroll->viewport()->size());
                const QRect editor(field->mapToGlobal(QPoint(0,0)),field->size());
                return viewport.contains(editor);
            };
            auto *motion=dock->findChild<QLabel*>("keyboardMotionKeys");
            auto *live=dock->findChild<QWidget*>("touchKeyboardSurface");
            check(motion&&live,"shared keyboard has a visual motion layer and live keys");
            QTest::mouseClick(ssid,Qt::LeftButton);
            until([&]{return motion->isVisible()&&motion->y()>0&&motion->y()<dock->height();},
                  "wireless keyboard draws an intermediate opening position");
            until([&]{return dock->isVisible()&&live->isVisible()&&!motion->isVisible();},
                  "wireless keyboard finishes opening and live input is ready");
            check(ssid->hasFocus(),"touching network name retains focus");
            check(entirelyVisible(ssid),"entire focused SSID field is inside form viewport");
            auto *next=dock->findChild<QPushButton*>("touchKeyboardNext");
            QTest::mouseClick(next,Qt::LeftButton);wait(30);
            check(password->hasFocus()&&password->echoMode()==QLineEdit::Password,"next selects masked password");
            check(entirelyVisible(password),"entire focused password field is inside form viewport");
            check(password->mapToGlobal(QPoint(0,password->height())).y()<dock->mapToGlobal(QPoint(0,0)).y(),"wireless password above keyboard");
            auto *done=dock->findChild<QPushButton*>("touchKeyboardDone");
            QTest::mouseClick(done,Qt::LeftButton);
            until([&]{return motion->isVisible()&&motion->y()>0&&motion->y()<dock->height();},
                  "wireless keyboard draws an intermediate closing position");
            until([&]{return !dock->isVisible();},"Done dismisses wireless keyboard at the endpoint");
            check(hotspot==dialog->windowTitle().contains("个人热点"),"correct wireless entry route");
            checked=true;dialog->reject();
        });
        entry->click();
        check(checked,"keyboard dialog exercised");
    };
    run(f.button<QPushButton>("手动加入网络"),false);
    f.button<QPushButton>("个人热点")->click();wait(80);
    run(f.button<QPushButton>("热点名称"),true);
    qApp->setStyleSheet({});
    check(!f.get("mutations").contains("hotspot-save")&&!f.get("mutations").contains("wifi-connect"),
          "keyboard Cancel does not change Wi-Fi or hotspot configuration");
}

void listMotionTest(){
    Fixture f;
    f.refresh("station");
    auto *list=f.named<QListWidget>("wirelessNetworks");
    list->setFixedHeight(280);
    for(int row=0;row<24;++row){
        auto *item=new QListWidgetItem(QString("Fixture %1").arg(row),list);
        item->setSizeHint({160,67});
    }
    auto *viewport=list->viewport();
    auto *bar=list->verticalScrollBar();
    QWidget *window=list->window();
    wait(120);
    check(bar->maximum()>200&&viewport->isVisible(),"wireless fixture has a native scroll range");
    auto *device=QTest::createTouchDevice();
    auto touch=smokeTouch(window->windowHandle(),device);
    const auto start=viewport->mapTo(window,QPoint(35,232));
    touch.press(0,start).commit();
    for(int step=1;step<=6;++step){
        wait(26);
        touch.move(0,start-QPoint(0,25*step)).commit();
    }
    wait(18);
    const auto moved=bar->value();
    check(moved>15&&f.get("mutations").isEmpty(),"drag scrolls native Wi-Fi list without selecting an entry");
    auto *gpu=list->findChild<QOpenGLWidget *>("settingsListGpu");
    const bool hardware=qEnvironmentVariableIsSet("PHASEONE_EXPECT_ALBUM_GL");
    check(bool(gpu)==hardware,"expected list backend");
    if(hardware){
        check(gpu->isVisible()&&gpu->property("fallbackReason").isNull()&&
              gpu->property("drawFrames").toULongLong()>=3,"Wi-Fi list moves cached native rows on GL");
        qInfo("Wireless list: GL_RENDERER=%s uploads=%llu drawFrames=%llu",
              qPrintable(gpu->property("renderer").toString()),gpu->property("textureUploads").toULongLong(),
              gpu->property("drawFrames").toULongLong());
    }
    touch.release(0,start-QPoint(0,150)).commit();
    const auto releaseFrames=gpuCount(gpu,"drawFrames");
    until([&]{return QScroller::scroller(viewport)->state()==QScroller::Scrolling;},
          "Wi-Fi list starts genuine release inertia");
    until([&]{return bar->value()>moved;},"Wi-Fi list keeps its QScroller inertia");
    if(hardware)
        until([&]{return drawingOnGpu(gpu)&&gpuCount(gpu,"drawFrames")>releaseFrames;},
              "Wi-Fi list draws on hardware GL after lift");
    check(f.get("mutations").isEmpty(),"scrolling sends no connection command");
}

void errorMotionTest(){
    QWidget window;
    window.resize(880,640);
    window.show();
    window.setStyleSheet("QWidget#dialogCard{background:#292a32;} QTextEdit{background:#15151a;color:#ffa7aa;}");
    TouchSettings::OperationDialog dialog(&window,"Fixture error",{},"OK",{},false);
    QString details;
    for(int row=0;row<48;++row)
        details+=QString("Fixture error line %1 — synthetic diagnostics text\n").arg(row);
    dialog.show();
    dialog.finish(false,details);
    auto *text=dialog.findChild<QTextEdit *>("errorDetails");
    check(text,"find error details");
    for(auto *button:dialog.findChildren<QPushButton *>())
        if(button->text()=="查看详情")button->click();
    auto *viewport=text->viewport();
    auto *bar=text->verticalScrollBar();
    wait(330);
    check(text->isVisible()&&bar->maximum()>200,"error dialog has a real overflowing document");
    auto *device=QTest::createTouchDevice();
    auto touch=smokeTouch(dialog.windowHandle(),device);
    const auto start=viewport->mapTo(&dialog,QPoint(35,viewport->height()-12));
    const auto end=start-QPoint(0,84);
    const auto drag=[&](int direction=1,int stepMs=21){
        const auto from=direction==1?start:end;
        touch.press(0,from).commit();
        for(int step=1;step<=7;++step){
            wait(stepMs);
            touch.move(0,from-QPoint(0,direction*12*step)).commit();
        }
        wait(19);
    };
    const auto stable=[&](const char *message){
        QSignalSpy changes(bar,&QScrollBar::valueChanged);
        wait(340);
        check(changes.isEmpty(),message);
    };
    drag();
    const auto before=bar->value();
    check(before>10,"window touch scrolls the exception text");
    auto *gpu=text->findChild<QOpenGLWidget *>("settingsDocumentGpu");
    const bool hardware=qEnvironmentVariableIsSet("PHASEONE_EXPECT_ALBUM_GL");
    check(bool(gpu)==hardware,"expected error document backend");
    if(hardware){
        qInfo("Error details drag: GL_RENDERER=%s uploads=%llu drawFrames=%llu fallback=%s scrollFallback=%s",
              qPrintable(gpu->property("renderer").toString()),gpuCount(gpu,"textureUploads"),gpuCount(gpu,"drawFrames"),
              qPrintable(gpu->property("fallbackReason").toString()),qPrintable(gpu->property("scrollFallbackReason").toString()));
        check(gpu->isVisible()&&gpu->property("drawFrames").toULongLong()>=2,"error text scroll tiles draw on GL");
    }
    const auto dragUploads=gpuCount(gpu,"textureUploads");
    touch.release(0,end).commit();
    const auto releaseOffset=bar->value();
    const auto releaseFrames=gpuCount(gpu,"drawFrames");
    until([&]{return (bar->value()-qMax(before,releaseOffset))*viewport->devicePixelRatioF()>=3;},
          "error details scrollbar advances after lift");
    check(QScroller::scroller(viewport)->state()==QScroller::Inactive,"only one error detail coast owns release");
    if(hardware){
        until([&]{return drawingOnGpu(gpu)&&gpuCount(gpu,"drawFrames")>=releaseFrames+2;},
              "error detail coast draws multiple frames on hardware GL after lift");
        until([&]{return !gpu->isVisible();},"error detail GPU layer returns to idle");
        // The cache uses 192-logical-pixel strips. Moving forward introduces
        // only the strips newly crossing the lower viewport edge.
        const int bottom=viewport->rect().bottom();
        const int newStrips=(bar->value()+bottom)/192-(before+bottom)/192;
        check(gpuCount(gpu,"textureUploads")<=dragUploads+qulonglong(newStrips),
              "error detail coast reuses already visible textures");
        check(gpu->property("fallbackReason").isNull()&&gpu->property("scrollFallbackReason").isNull(),
              "error detail coast did not fall back to a full raster paint");
    }else wait(340);
    const auto idleFrames=gpuCount(gpu,"drawFrames");
    stable("error detail coast settles");
    check(gpuCount(gpu,"drawFrames")==idleFrames,"idle error details stop drawing on GL");
    if(hardware)
        qInfo("Error detail release: GL_RENDERER=%s delta=%d draws=%llu uploads=%llu",
            qPrintable(gpu->property("renderer").toString()),bar->value()-releaseOffset,
            idleFrames-releaseFrames,gpuCount(gpu,"textureUploads")-dragUploads);

    bar->setValue(bar->minimum());
    wait(170);
    check(bar->value()==0&&!dialog.findChild<QPushButton *>()->isDown(),"document returns to its native top");

    drag();
    wait(190);
    const int held=bar->value();
    check(held>10,"held flick had a real drag");
    touch.release(0,end).commit();
    stable("holding before lift discards stale flick velocity");
    check(bar->value()==held,"held release does not move the scrollbar");

    bar->setValue(0);
    drag(1,115);
    const int slow=bar->value();
    check(slow>10,"slow gesture had a real drag");
    touch.release(0,end).commit();
    stable("slow drag does not coast");
    check(bar->value()==slow,"slow release does not move the scrollbar");

    drag();
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    QTouchEvent cancel(QEvent::TouchCancel,device);
#else
    QTouchEvent cancel(QEvent::TouchCancel,device,Qt::NoModifier,{},{});
#endif
    QApplication::sendEvent(viewport,&cancel);
    const int cancelled=bar->value();
    touch.release(0,end).commit();
    stable("cancelled touch does not coast");
    check(bar->value()==cancelled,"release after cancel does not move the scrollbar");

    bar->setValue(bar->maximum()-95);
    drag();
    check(bar->value()<bar->maximum(),"edge flick starts with room to coast");
    touch.release(0,end).commit();
    until([&]{return bar->value()==bar->maximum();},"error detail flick clamps at the bottom");
    stable("bottom edge does not rebound");

    bar->setValue(bar->maximum()/2);
    TouchMotion::setReduced(true);
    drag(-1);
    const int reduced=bar->value();
    touch.release(0,start).commit();
    TouchMotion::setReduced(false);
    stable("reduced motion suppresses release inertia");
    check(bar->value()==reduced,"reduced-motion release does not move the scrollbar");

    drag();
    touch.release(0,end).commit();
    const int interrupted=bar->value();
    until([&]{return bar->value()>interrupted;},"interruption test starts during an active coast");
    touch.press(0,start).commit();
    stable("new touch stops the running coast");
    touch.release(0,start).commit();

    drag(-1);
    touch.release(0,start).commit();
    const int reverse=bar->value();
    until([&]{return bar->value()<reverse;},"downward flick coasts in reverse");
    text->setPlainText(details+"Fixture update");
    stable("replacing the document stops the running coast");

    dialog.reject();
}

void selectionTest(){
    Fixture f;
    f.refresh("station");
    auto *list=f.named<QListWidget>("wirelessNetworks");
    auto *scan=f.named<QPushButton>("wirelessScan");
    auto *active=f.named<QLabel>("activeWifiName");
    const auto holdStatus=[&]{f.hold("wifi-status",[&]{f.settings.selected("无线");});};
    check(list->count()==1,"fixture network visible");
    holdStatus();
    tapNetwork(list);
    tapNetwork(list);
    check(f.get("mutations").isEmpty(),"no connection submitted while reader holds service");
    f.state("station",{{"omit_status_scans",true}});
    f.hold("wifi-connect",[]{}); // Releases status and holds the replayed connection.
    check(list->isVisible()&&list->count()==1&&list->item(0)->text()=="Studio",
          "status without scan rows still displays the cached target");
    f.release();
    until([&]{return active->text()=="Studio";},"deferred connection readback");
    check(f.get("mutations").count("wifi-connect")==1,"one deferred connection");
    check(f.get("mutations").contains("02:00:00:00:00:01"),"connection retains the selected BSSID");
    f.remove("mutations");
    f.state("station");
    f.refresh("station");
    auto *error=f.named<QTextEdit>("errorDetails");
    for(const auto &reply : {QJsonObject{}, QJsonObject{{"wifi_enabled",true},{"hotspot_active","false"}},
                             QJsonObject{{"wifi_enabled",true},{"hotspot_active",true}}}){
        f.state("station");f.refresh("station");
        holdStatus();
        tapNetwork(list);
        f.state("station",{{"status_reply",reply}});
        f.release();
        until([&]{return active->text()=="无法读取无线状态，请检查无线服务";},"empty or malformed status is a failure");
        check(error->toPlainText()==(reply.isEmpty()?"系统服务暂不可用":"无法确认无线状态"),
              "status failure exposes the appropriate error");
        check(!list->isVisible()&&!scan->isEnabled()&&f.get("mutations").isEmpty(),
              "unverified state hides stale selectable targets and cancels the tap");
    }
    const auto queueScanTap=[&]{
        until([&]{return scan->isEnabled()&&list->isVisible()&&list->count()==1;},"one visible target after asynchronous readback");
        f.hold("wifi-scan",[&]{scan->click();});
        tapNetwork(list);
    };
    f.state("station");
    f.refresh("station");
    queueScanTap();
    f.state("station",{{"empty_scan",true}});
    f.release();
    until([&]{return scan->isEnabled()&&list->count()==0;},"empty scan removes cached target");
    holdStatus();
    check(f.get("mutations").isEmpty(),"empty scan cancels the queued tap");
    f.release();
    until([&]{return active->text()=="station";},"status after empty scan");

    for(const auto &change : {QJsonObject{{"network","Other"}},
                              QJsonObject{{"interface","wlan1"}},
                              QJsonObject{{"device_state","unavailable"}},
                              QJsonObject{{"bssid","02:00:00:00:00:02"}},
                              QJsonObject{{"security","WPA2"}},
                              QJsonObject{{"connected","Studio"}}}){
        f.state("station");
        f.refresh("station");
        queueScanTap();
        f.state("station",change);
        f.release();
        until([&]{return scan->isEnabled();},"background scan returned new target data");
        f.hold("wifi-status",[&]{f.settings.selected("无线");});
        check(f.get("mutations").isEmpty(),"drop stale network, adapter or already connected selection");
        f.release();
        until([&]{return f.named<QLabel>("activeWifiName")->text()!="正在读取无线状态…";},"status barrier released");
    }
    f.state("station");
    f.refresh("station");
    holdStatus();
    tapNetwork(list);
    f.close();
    f.open();
    f.state("station",{{"omit_status_scans",true},{"status","reopened"}});
    f.release();
    until([&]{return active->text()=="reopened";},"status returned after close and reopen");
    check(list->isVisible()&&list->count()==1,"cached target is visible again after reopening");
    holdStatus();
    check(f.get("mutations").isEmpty(),"closing settings invalidates the queued selection");
    f.state("station");
    f.release();
    until([&]{return active->text()=="station";},"station status after reopen");

    queueScanTap();
    f.state("hotspot");
    f.release();
    until([&]{return f.named<QLabel>("activeWifiName")->text()=="hotspot";},"AP readback replaces station");
    check(f.get("mutations").isEmpty(),"role change cancels selection");

    f.state("station",{{"security","WPA2"}});
    f.refresh("station");
    queueScanTap();
    check(!QApplication::activeModalWidget()&&f.get("mutations").isEmpty(),"password form waits for the reader");
    bool sawPasswordForm=false;
    QTimer cancelPasswordForm;
    QObject::connect(&cancelPasswordForm,&QTimer::timeout,[&]{
        if(auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())){
            sawPasswordForm=dialog->windowTitle()=="连接 Wi-Fi";
            dialog->reject();
        }
    });
    cancelPasswordForm.start(5);
    f.release();
    until([&]{return sawPasswordForm;},"deferred secure selection opens a fresh password form");
    cancelPasswordForm.stop();
    check(f.get("mutations").isEmpty(),"canceling password form submits no connection");

    auto *known=f.named<QListWidget>("knownWirelessNetworks");
    f.named<QPushButton>("knownWirelessEntry")->click();
    f.hold("wifi-status",[&]{f.settings.selected("无线");});
    check(known->isVisible()&&known->count()==1,"saved network visible during status");
    tapNetwork(known);
    check(f.get("mutations").isEmpty(),"saved network also waits for status");
    f.release();
    until([&]{return f.get("mutations").contains("wifi-connect");},"deferred saved selection connects");
    const auto payload=QJsonDocument::fromJson(f.get("mutations").mid(QByteArray("wifi-connect ").size())).object();
    check(payload["ssid"]=="Saved"&&payload["bssid"]==""&&payload["password"]=="","saved profile reused without a password");
}
}

int main(int argc,char **argv){
    QApplication app(argc,argv);
    try{
        check(argc==2,"specify a wireless test scenario");
        const QByteArray scenario=argv[1];
        if(scenario=="switch")switchTest();
        else if(scenario=="roles"){roleTest();hotspotRecoveryTest();missingHardwareTest();}
        else if(scenario=="hotspot")hotspotRecoveryTest();
        else if(scenario=="selection")selectionTest();
        else if(scenario=="keyboard"){capacityAndHierarchyTest();keyboardTest();}
        else if(scenario=="list-motion")listMotionTest();
        else if(scenario=="error-motion")errorMotionTest();
        else if(scenario=="firewire-about")firewireAboutTest();
        else throw std::runtime_error("unknown wireless test scenario");
    }catch(const std::exception &error){
        qCritical("%s",error.what());
        return 1;
    }
}
