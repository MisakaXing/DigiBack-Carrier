#pragma once

#include "settings_widgets.h"
#include "current_page_stack.h"
#include "firewire_bridge.h"
#include "software_update.h"
#include "album_share.h"
#include "operation_feedback.h"
#include "settings_list.h"
#include "option_wheel.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProgressBar>
#include <QTimeZone>
#include <algorithm>
#include <functional>
#include <optional>

class ApplianceSettings : public QObject {
    class TouchList final : public SettingsList {
        QPersistentModelIndex pressed;
        QPointF start,last;
        QElapsedTimer inputClock;
        bool tracking=false, moved=false;
        const bool wirelessNative;
    public:
        explicit TouchList(bool wireless=false):wirelessNative(wireless){
            setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
            // These embedded touch lists never expose a native draggable track.
            setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
        }
    protected:
        void scrollContentsBy(int dx,int dy) override {
            // These four-row nested network lists must not promote the live
            // top-level backing store to a new OpenGL surface mid-gesture.
            if(wirelessNative){QListWidget::scrollContentsBy(dx,dy);return;}
            SettingsList::scrollContentsBy(dx,dy);
        }
        bool viewportEvent(QEvent *event) override {
            const auto type=event->type();
            if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&
               type!=QEvent::TouchEnd&&type!=QEvent::TouchCancel)
                return SettingsList::viewportEvent(event);
            const auto *touch=static_cast<QTouchEvent*>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
            const auto points=touch->points();
            const auto local=[&]{return viewport()->mapFromGlobal(points.first().globalPosition());};
#else
            const auto points=touch->touchPoints();
            const auto local=[&]{return QPointF(viewport()->mapFromGlobal(points.first().screenPos().toPoint()));};
#endif
            auto *scroller=QScroller::scroller(viewport());
            if(type==QEvent::TouchBegin&&points.size()==1){
                if(!inputClock.isValid())inputClock.start();
                tracking=true;
                start=last=local();
                const bool edge=verticalScrollBar()->maximum()>0&&start.x()>=viewport()->width()-12;
                pressed=edge?QPersistentModelIndex{}:QPersistentModelIndex(indexAt(start.toPoint()));
                moved=scroller->state()!=QScroller::Inactive;
                // Start the new touch with a new scroll baseline. Letting
                // QScroller infer flick braking can keep the last gesture's
                // direction and discard the first reversed drag.
                if(wirelessNative&&moved)scroller->stop();
                scroller->handleInput(QScroller::InputPress,start,inputClock.elapsed());
            }else if(tracking){
                if(!points.isEmpty())last=local();
                moved|=points.size()>1||QLineF(start,last).length()>=QApplication::startDragDistance();
                if(type==QEvent::TouchUpdate){
                    if(moved)scroller->handleInput(QScroller::InputMove,last,inputClock.elapsed());
                }else{
                    tracking=false;
                    if(type==QEvent::TouchCancel)scroller->stop();
                    else{
                        scroller->handleInput(QScroller::InputRelease,last,inputClock.elapsed());
                        if(!moved&&pressed.isValid()&&pressed==indexAt(last.toPoint())){
                            auto *selected=item(pressed.row());
                            if(selected&&(selected->flags()&Qt::ItemIsEnabled)){
                                setCurrentItem(selected);
                                emit itemClicked(selected);
                            }
                        }
                    }
                }
            }
            event->accept();
            return true;
        }
    };

    QProcess service,monitor,portalCheck,portalBrowser;
    QPushButton *portalButton=nullptr;
    QString checkedStation,checkingStation,promptedStation,portalState,portalUrl;
    QElapsedTimer probeAge;
    QString portalHelper() const {return QFileInfo(settingsHelperPath()).dir().filePath("wifi-portal.py");}
    void checkPortal(){
        const auto station=wireless["station_uuid"].toString();
        if(station.isEmpty()||(station==checkedStation&&probeAge.isValid()&&probeAge.elapsed()<(portalState=="online"?120000:30000))||!wirelessPages->isVisible()||
           portalCheck.state()!=QProcess::NotRunning||portalBrowser.state()!=QProcess::NotRunning)return;
        checkingStation=station;
        portalCheck.start("python3",{portalHelper(),"check",wireless["interface"].toString(),station});
    }
    void openPortal(){
        const auto station=wireless["station_uuid"].toString();
        if((!running.isEmpty()&&running!="wifi-status")||station.isEmpty()||portalState!="portal"||portalUrl.isEmpty()||portalBrowser.state()!=QProcess::NotRunning)return;
        wirelessFailure->setError({});
        portalButton->setEnabled(false);
        // Release directories are private to the updater. Pass the read-only script
        // on stdin so the browser user never needs access to the release tree.
        portalBrowser.setStandardInputFile(portalHelper());
        portalBrowser.start("/usr/sbin/runuser",{"-u","linaro","--","/usr/bin/python3","-I","-",
            "open",wireless["interface"].toString(),station,portalUrl});
    }
    QTimer serviceTimeout,wifiScanRetry,wirelessEntryRefresh;
    QString running, connectingSsid, wifiPasswordRetry;
    QSettings &prefs;
    QWidget *owner;
    QJsonObject wireless, identity;
    QLabel *wifiState=nullptr,*wifiSignal=nullptr,*nearbyStatus=nullptr;
    QLabel *hotspotName=nullptr,*hotspotPassword=nullptr;
    QProcess aboutProbe;
    QTimer aboutTimeout;
    QElapsedTimer aboutAge;
    bool aboutFailed=false;
    QHash<QString,QLabel*> aboutValues;
    std::function<FirewireBridge::Report()> readFirewire;
    QListWidget *wifiList=nullptr, *knownWifiList=nullptr, *packages=nullptr;
    struct CapacityCard {QLabel *primary=nullptr,*detail=nullptr;QProgressBar *bar=nullptr;};
    CapacityCard internalCapacity,sdCapacity;
    QLabel *storageFeedback=nullptr, *updateFeedback=nullptr, *logFeedback=nullptr;
    TouchSettings::StatusMark *wirelessMark=nullptr,*hotspotMark=nullptr,*updatesMark=nullptr,*logMark=nullptr;
    TouchSettings::FailureDisclosure *wirelessFailure=nullptr,*updatesFailure=nullptr,*logFailure=nullptr;
    QWidget *hotspotFailure=nullptr;
    TouchSettings::ErrorDetails *hotspotError=nullptr;
    QString hotspotRequestPassword;
    QByteArray serviceStderrLine;
    bool serviceStderrOverflow=false;
    QPointer<TouchSettings::OperationDialog> formatDialog;
    bool updateCardReady=false,scanningUpdateMedia=false;
    quint64 mediaGeneration=0,scanGeneration=0;QString sdIdentity;
    QPushButton *scanPackages=nullptr,*internalFormat=nullptr, *sdFormat=nullptr, *internalLogs=nullptr, *sdLogs=nullptr;
    QCheckBox *radio=nullptr, *hotspot=nullptr;
    QLabel *hotspotCapabilityHint=nullptr;
    QLabel *hotspotSummary=nullptr,*hotspotProgress=nullptr,*webUrl=nullptr,*webIp=nullptr,*webCode=nullptr,*webQr=nullptr;
    QComboBox *hotspotBand=nullptr;
    OptionWheel *hotspotBandWheel=nullptr;
    QWidget *networksGroup=nullptr,*webGroup=nullptr,*wirelessIndex=nullptr;
    QStackedWidget *wirelessPages=nullptr;
    QPushButton *knownWifiEntry=nullptr,*wifiScanButton=nullptr;
    QList<QPushButton*> hotspotEditors;
    QString wirelessProgress;
    bool modeReadbackPending=false;
    struct WifiSelection {
        QString ssid,bssid,security,interface;
        bool saved,knownPage;
    };
    std::optional<WifiSelection> pendingWifiSelection;
    QJsonArray nearbyNetworks;
    QElapsedTimer wifiScanAge,nearbyNetworkAge;
    bool automaticWifiScan=false;
    bool wifiRefreshQueued=false, webQrLoading=false;
    bool syncingHotspotBand=false;
    bool modePrompt=false;
    QString pendingMode, modeGoal;
    QString pendingHotspotBand,savingHotspotBand;
    bool pendingOn=false;
    QString expectedMode() const {
        return wireless["hotspot_active"].toBool()?"hotspot":wireless["wifi_enabled"].toBool()?"station":"off";
    }
    bool apMayStart() const {
        return wireless["hotspot_active"].toBool()||wireless["hotspot_supported"].toBool()
            ||wireless["hotspot_capability"].toString()=="unknown";
    }
    bool readerBusy() const {return running=="wifi-status"||running=="wifi-scan"||running=="identity";}
    void requestMode(const QString &role,bool on){
        if(modePrompt||modeReadbackPending||wifiOffAttempts||wireless["role_unverified"].toBool()||
            wireless["interface"].toString().isEmpty())return;
        pendingWifiSelection.reset();
        pendingHotspotBand.clear();
        if(!running.isEmpty()){
            if(readerBusy()){pendingMode=role;pendingOn=on;}
            return;
        }
        const QString previous=expectedMode();
        if((previous==role)==on || (role=="hotspot"&&on&&!apMayStart()))return;
        const bool ap=role=="hotspot";
        const auto issue=[this,ap,on,previous]{
            QJsonObject input{{"_expected_mode",previous}};
            if(!ap)input["enabled"]=on;
            modeGoal=on?(ap?"hotspot":"station"):"off";
            if(!wirelessRun(ap?(on?"hotspot-start":"hotspot-stop"):"wifi-radio",input)){
                modeGoal.clear();
                syncWireless();
            }
        };
        if(!on||previous=="off"){issue();return;}
        modePrompt=true;
        auto *dialog=new TouchSettings::OperationDialog(owner,ap?"切换到个人热点？":"切换到 Wi-Fi？",
            ap?"当前 Wi-Fi 将断开，其他设备可以加入本机热点。":"个人热点将关闭，已加入的设备会断开连接。",
            ap?"切换到热点":"切换到 Wi-Fi",[issue](TouchSettings::OperationDialog *d){d->accept();issue();},false);
        dialog->setObjectName("wirelessModeConfirm");
        connect(dialog,&QDialog::finished,this,[this]{modePrompt=false;syncWireless();});
        syncWireless();
        dialog->open();
    }
    bool startHotspotBandSave(const QString &band){
        savingHotspotBand=band;
        if(wirelessRun("hotspot-save",{{"band",band},{"_expected_mode",expectedMode()}}))return true;
        savingHotspotBand.clear();
        return false;
    }
    bool requestHotspotBand(const QString &band){
        if(band.isEmpty()||band==wireless["hotspot_band"].toString("2.4")||
           !hotspotBand->isEnabled()||!pendingMode.isEmpty())return false;
        if(readerBusy()){
            pendingHotspotBand=band;
            setHotspotError({});
            syncWireless();
            return true;
        }
        return startHotspotBandSave(band);
    }
    int wifiOffAttempts=0;
    TouchSettings::Switch *radioSwitch=nullptr, *hotspotSwitch=nullptr;
    QLabel *overlay;
    QJsonObject battery, board, telemetry;
    QElapsedTimer sample;
    QLabel *rawVoltage=nullptr,*correctedVoltage=nullptr,*voltageFactor=nullptr,*calibrationStatus=nullptr;
    QPushButton *calibrationButton=nullptr;
    QPointer<TouchSettings::OperationDialog> calibrationDialog;
    QPointer<QWidget> calibrationForm;
    QPointer<QLabel> calibrationHint;
    int referenceMillivolts=0;

    static QLabel *details(const QString &initial={}) {
        auto *label=new QLabel(initial);
        label->setObjectName("settingsDetails");
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        return label;
    }
    static QString value(const QJsonValue &v, const QString &suffix={}, double scale=1., int precision=0) {
        return v.isDouble()?QString::number(v.toDouble()/scale,'f',precision)+suffix:QString("—");
    }
    static QString gigabytes(const QJsonValue &v) {return value(v," GB",1e9,1);}
    static QString settingsHelperPath(){
        return qEnvironmentVariable("PHASEONE_SETTINGS_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/settings-service.py");
    }
    static QPushButton *action(const QString &text, QWidget *parent=nullptr) {
        auto *button=new QPushButton(text,parent);
        TouchSettings::sizeAction(button);
        return button;
    }
    static QString part(const QJsonObject &v,const QString &k) {return v[k].toString("—");}

    void submitSystemTime(TouchSettings::OperationDialog *dialog,qint64 seconds){
        dialog->loading("正在设置系统时间…");
        auto *process=new QProcess(dialog);
        connect(process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),dialog,
                [dialog,process,seconds](int code,QProcess::ExitStatus exit){
            const auto result=QJsonDocument::fromJson(process->readAllStandardOutput()).object();
            const bool ok=exit==QProcess::NormalExit&&code==0&&result["unix_seconds"].toDouble(-1)==seconds;
            dialog->finish(ok,ok?QString("系统时间已更新"):result["error"].toString("未能设置系统时间"));
        });
        connect(process,&QProcess::errorOccurred,dialog,[dialog](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)dialog->finish(false,"系统设置服务暂不可用");
        });
        process->start("python3",{settingsHelperPath(),"set-time"});
        process->write(QJsonDocument(QJsonObject{{"unix_seconds",double(seconds)}}).toJson(QJsonDocument::Compact));
        process->closeWriteChannel();
        QTimer::singleShot(8000,process,[process]{
            if(process->state()!=QProcess::NotRunning)process->kill();
        });
    }
    void openSystemTime(){
        using namespace TouchSettings;
        constexpr int firstYear=1970,lastYear=2199;
        const auto now=QDateTime::currentDateTime();
        const auto date=now.date();
        const auto time=now.time();
        struct Field { QString label; int first,last,selected; };
        const Field fields[]={
            {"年",firstYear,lastYear,date.year()}, {"月",1,12,date.month()},
            {"日",1,date.daysInMonth(),date.day()}, {"时",0,23,time.hour()},
            {"分",0,59,time.minute()}, {"秒",0,59,time.second()}
        };
        auto *form=new QWidget;
        auto *columns=new QHBoxLayout(form);
        columns->setContentsMargins(0,0,0,0);
        columns->setSpacing(16);
        const bool compact=owner->width()<=1400;
        QHBoxLayout *wheels=nullptr;
        int fieldIndex=0;
        QList<QComboBox*> models;
        for(const auto &field:fields){
            if(fieldIndex%3==0){
                auto *group=new QVBoxLayout;
                auto *name=new QLabel(fieldIndex==0?"日期":"时间",form);
                name->setObjectName("settingsSection");
                group->addWidget(name);
                auto *card=new QFrame(form);
                card->setObjectName("settingsGroup");
                wheels=new QHBoxLayout(card);
                wheels->setContentsMargins(12,8,12,8);
                wheels->setSpacing(4);
                group->addWidget(card);
                columns->addLayout(group,1);
            }
            ++fieldIndex;
            auto *model=new QComboBox(form);
            model->hide();
            for(int n=field.first;n<=field.last;++n)
                model->addItem(QString("%1").arg(n,2,10,QChar('0')),n);
            model->setCurrentIndex(qBound(field.first,field.selected,field.last)-field.first);
            models<<model;
            auto *column=new QVBoxLayout;
            auto *name=new QLabel(field.label,form);
            name->setAlignment(Qt::AlignCenter);
            column->addWidget(name);
            auto *wheel=new OptionWheel(field.label,model,nullptr,compact?54:74);
            wheel->setMinimumWidth(field.first==firstYear?120:104);
            column->addWidget(wheel);
            wheels->addLayout(column,1);
        }
        const auto number=[models](int field){return models.at(field)->currentData().toInt();};
        const auto selection=[number]{
            const QDate date(number(0),number(1),number(2));
            const QTime time(number(3),number(4),number(5));
            const QDateTime selected(date,time,Qt::LocalTime);
            return selected.isValid()&&selected.date()==date&&selected.time()==time
                &&selected.toSecsSinceEpoch()>=0?selected:QDateTime();
        };
        auto *dialog=new OperationDialog(owner,"手动设置时间",
            "编辑本机日期和时间  ·  "+QString::fromUtf8(QTimeZone::systemTimeZoneId()),"保存时间",
            [this,form,selection](OperationDialog *dialog){
                const auto selected=selection();
                if(!selected.isValid())return;
                form->hide();
                submitSystemTime(dialog,selected.toSecsSinceEpoch());
            },false,false,qMin(owner->width()-96,compact?1040:1480));
        const auto updateDays=[models,number]{
            auto *days=models.at(2);
            const int count=QDate(number(0),number(1),1).daysInMonth();
            while(days->count()>count)days->removeItem(days->count()-1);
            for(int day=days->count()+1;day<=count;++day)
                days->addItem(QString("%1").arg(day,2,10,QChar('0')),day);
        };
        for(int i=0;i<2;++i)
            connect(models.at(i),QOverload<int>::of(&QComboBox::currentIndexChanged),dialog,updateDays);
        const auto refresh=[dialog,selection]{dialog->setConfirmEnabled(selection().isValid());};
        for(auto *model:models)
            connect(model,QOverload<int>::of(&QComboBox::currentIndexChanged),dialog,refresh);
        dialog->body->insertWidget(dialog->body->count()-1,form);
        updateDays();
        refresh();
        dialog->open();
    }

    bool canCalibrateVoltage() const {
        return battery["calibration_allowed"].toBool()&&battery["adc_millivolts"].isDouble();
    }
    void updateVoltageCalibration() {
        if(!calibrationButton)return;
        const auto set=[](QLabel *label,const QString &text){
            if(label&&label->text()!=text)label->setText(text);
        };
        const bool available=canCalibrateVoltage();
        const auto status=battery["calibration_allowed"].isBool()&&!battery["calibration_allowed"].toBool()
            ?QString("请拔掉充电器后再校准")
            :available?QString("纯电池供电，可以校准"):QString("等待有效的电池读数");
        set(rawVoltage,value(battery["adc_millivolts"]," V",1000.,3));
        set(correctedVoltage,value(battery["millivolts"]," V",1000.,3));
        set(voltageFactor,value(battery["voltage_calibration_factor"]," ×",1.,6));
        set(calibrationStatus,status);
        calibrationButton->setEnabled(available);
        if(calibrationForm&&!calibrationForm->isHidden()){
            const bool inRange=referenceMillivolts>=8000&&referenceMillivolts<=13200;
            calibrationDialog->setConfirmEnabled(available&&inRange);
            set(calibrationHint,available&&!inRange?QString("实测电压范围为 08.000–13.200 V"):status);
        }
    }
    void saveVoltageCalibration(TouchSettings::OperationDialog *dialog) {
        if(!canCalibrateVoltage()||referenceMillivolts<8000||referenceMillivolts>13200)return;
        calibrationForm->hide();
        dialog->loading("正在采样并保存…");
        auto *process=new QProcess(dialog);
        connect(process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),dialog,
                [dialog,process](int code,QProcess::ExitStatus exit){
            const auto result=QJsonDocument::fromJson(process->readAllStandardOutput()).object();
            const auto factor=result["voltage_calibration_factor"];
            const bool ok=exit==QProcess::NormalExit&&code==0&&factor.isDouble();
            dialog->finish(ok,ok?QString("校准已保存 · %1").arg(value(factor," ×",1.,6)):
                           result["error"].toString("电池电压校准未完成"));
        });
        connect(process,&QProcess::errorOccurred,dialog,[dialog](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)dialog->finish(false,"电池读取服务暂不可用");
        });
        process->start("python3",{qEnvironmentVariable("PHASEONE_BATTERY_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/battery_adc.py"),
            "--calibrate-voltage",QString::number(referenceMillivolts)});
        QTimer::singleShot(8000,process,[process]{
            if(process->state()!=QProcess::NotRunning)process->kill();
        });
    }
    void openVoltageCalibration() {
        if(!canCalibrateVoltage()||calibrationDialog)return;
        using namespace TouchSettings;
        auto *dialog=new OperationDialog(owner,"校准电池电压",
            "用万用表测量电池母线对地电压，拨到实测数值后保存。","保存校准",
            [this](OperationDialog *dialog){saveVoltageCalibration(dialog);},false,false,900);
        calibrationDialog=dialog;
        auto *form=new QWidget(dialog);
        calibrationForm=form;
        auto *layout=new QVBoxLayout(form);
        layout->setContentsMargins(0,0,0,0);
        auto *digits=new QHBoxLayout;
        digits->setSpacing(5);
        layout->addLayout(digits);
        const auto initial=QString("%1").arg(battery["millivolts"].toInt(),5,10,QChar('0'));
        QList<QComboBox*> models;
        const QStringList placeNames={"十位","个位","十分位","百分位","千分位"};
        for(int i=0;i<5;++i){
            if(i==2){
                auto *dot=new QLabel(".",form);
                dot->setAlignment(Qt::AlignCenter);
                digits->addWidget(dot);
            }
            auto *model=new QComboBox(form);
            model->hide();
            for(int n=0;n<=(i==0?1:9);++n)model->addItem(QString::number(n));
            model->setCurrentIndex(initial.at(i).digitValue());
            models<<model;
            auto *wheel=new OptionWheel(placeNames.at(i),model,nullptr,74);
            wheel->setObjectName(QString("calibrationDigit%1").arg(i));
            wheel->setMinimumWidth(112);
            digits->addWidget(wheel,1);
        }
        auto *unit=new QLabel("V",form);
        unit->setAlignment(Qt::AlignCenter);
        digits->addWidget(unit);
        calibrationHint=details();
        calibrationHint->setAlignment(Qt::AlignCenter);
        layout->addWidget(calibrationHint);
        const auto changed=[this,models]{
            referenceMillivolts=0;
            for(auto *model:models)referenceMillivolts=10*referenceMillivolts+model->currentIndex();
            updateVoltageCalibration();
        };
        for(auto *model:models)connect(model,QOverload<int>::of(&QComboBox::currentIndexChanged),dialog,changed);
        dialog->body->insertWidget(dialog->body->count()-1,form);
        changed();
        dialog->open();
    }
    static QWidget *feedbackRow(const QString &name,QLabel *label,TouchSettings::StatusMark **mark){
        auto *content=new QWidget;
        auto *layout=new QHBoxLayout(content);
        layout->setContentsMargins(0,0,0,0);
        layout->addWidget(label);
        *mark=new TouchSettings::StatusMark(content,38);
        layout->addWidget(*mark);
        return TouchSettings::row(name,content);
    }

    void requestNearbyScan(){
        if(wifiOffAttempts||!wireless["wifi_enabled"].toBool()||wireless["interface"].toString().isEmpty()||
            !wirelessPages->isVisible()||wirelessPages->currentWidget()!=wirelessIndex)return;
        if(!running.isEmpty()||QApplication::activeModalWidget()){
            wifiScanRetry.start();
            return;
        }
        automaticWifiScan=run("wifi-scan");
    }

    bool nearbyNetworksValid() const {
        return nearbyNetworkAge.isValid()&&nearbyNetworkAge.elapsed()<60000;
    }

    void updateNearbyNetworks(const QJsonObject &data,const QString &completed){
        if(!data["wifi_enabled"].toBool()||data["interface"]!=wireless.value("interface")){
            nearbyNetworks={};
            nearbyNetworkAge.invalidate();
            if(completed!="wifi-scan")wifiScanAge.invalidate();
        }
        if(!data["wifi_enabled"].toBool())return;

        const auto observed=data["networks"].toArray();
        const auto ssid=data["connected_ssid"].toString();
        bool hasNearby=false;
        for(const auto &entry:observed){
            const auto name=entry.toObject()["ssid"].toString();
            if(!name.isEmpty()&&name!=ssid){hasNearby=true;break;}
        }
        // A status reply immediately after association may contain only the current AP.
        if(completed=="wifi-scan"||hasNearby){
            nearbyNetworks=observed;
            nearbyNetworkAge.restart();
        }else if(!nearbyNetworksValid()){
            nearbyNetworks={};
            nearbyNetworkAge.invalidate();
        }
    }

    void setHotspotError(const QString &reason,const QJsonObject &reply={}) {
        auto text=reason.trimmed();
        const QStringList secrets={hotspotRequestPassword,wireless["hotspot_password"].toString(),
            wireless["hotspot_default_password"].toString(),identity["serial_number"].toString(),
            reply["hotspot_password"].toString(),reply["hotspot_default_password"].toString()};
        for(const auto &secret:secrets)
            if(!secret.isEmpty())text.replace(secret,QString("••••"));
        hotspotError->setError(text);
        hotspotError->setVisible(!text.isEmpty());
        hotspotFailure->setVisible(!text.isEmpty());
    }

    void readServiceFeedback() {
        const auto bytes=service.readAllStandardError();
        if(!running.startsWith("hotspot"))return;
        // This is a bounded JSON-lines event pipe, never a raw log display.
        for(const char byte:bytes){
            if(byte=='\n'){
                const auto event=serviceStderrOverflow?QJsonObject():
                    QJsonDocument::fromJson(serviceStderrLine).object();
                serviceStderrLine.clear();serviceStderrOverflow=false;
                const auto reason=event.value("error").toString().trimmed();
                if(event.value("event")=="hotspot-driver-error"&&!reason.isEmpty()&&reason.size()<=512){
                    setHotspotError(reason);
                    syncWireless();
                }
            }else if(serviceStderrLine.size()<4096&&!serviceStderrOverflow){
                serviceStderrLine.append(byte);
            }else{
                serviceStderrOverflow=true;
                serviceStderrLine.clear();
            }
        }
    }

    void finish(bool processOk) {
        readServiceFeedback();
        serviceTimeout.stop();
        auto data=QJsonDocument::fromJson(service.readAllStandardOutput()).object();
        const auto completed=running;
        const bool backgroundScan=automaticWifiScan&&completed=="wifi-scan";
        automaticWifiScan=false;
        running.clear();
        const bool completedMode=!modeGoal.isEmpty();
        const bool completedReadback=modeReadbackPending;
        const bool completedHotspot=completed.startsWith("hotspot");
        const auto hotspotActive=data.value("hotspot_active");
        const auto wifiEnabled=data.value("wifi_enabled");
        const auto roleUnverified=data.value("role_unverified");
        const bool hasRoles=hotspotActive.isBool()&&wifiEnabled.isBool()&&
            !(hotspotActive.toBool()&&wifiEnabled.toBool())&&(roleUnverified.isUndefined()||roleUnverified.isBool());
        if(data.isEmpty()||(completedHotspot&&!processOk&&!data.contains("error")))data["error"]="系统服务暂不可用";
        if(completedMode){
            const QString actual=hotspotActive.toBool()?"hotspot":wifiEnabled.toBool()?"station":"off";
            if(!data.contains("error")&&(actual!=modeGoal||!hasRoles||roleUnverified.toBool()))
                data["error"]="无线模式未按预期切换，正在刷新实际状态";
            modeGoal.clear();
        }
        if(completed!="identity"&&!data.contains("error")&&!hasRoles)data["error"]="无法确认无线状态";
        if(completed=="hotspot-save"&&!savingHotspotBand.isEmpty()){
            if(!data.contains("error")&&(roleUnverified.toBool()||data["hotspot_band"].toString()!=savingHotspotBand))
                data["error"]="未能确认热点频段已保存，请重试";
            savingHotspotBand.clear();
        }
        modeReadbackPending=completedMode&&data.contains("error");
        wirelessProgress=modeReadbackPending?QString("正在读取无线状态…"):QString();
        if(!pendingMode.isEmpty()){
            const QString role=pendingMode;
            const bool on=pendingOn;
            pendingMode.clear();
            if(!data.contains("error"))QTimer::singleShot(0,this,[this,role,on]{
                if(wirelessPages->isVisible())requestMode(role,on);
            });
        }
        if(!pendingHotspotBand.isEmpty()){
            const auto band=pendingHotspotBand;
            if(data.contains("error")){
                pendingHotspotBand.clear();
                setHotspotError("未能读取无线状态，频段未保存",data);
                if(completed=="identity")syncWireless();
            }else{
                const auto interface=wireless.value("interface").toString();
                const auto role=expectedMode();
                // Keep the proposed band on screen through this reader's
                // sync and through the dispatch of the actual write.
                QTimer::singleShot(0,this,[this,band,interface,role]{
                    if(pendingHotspotBand!=band)return;
                    pendingHotspotBand.clear();
                    const bool sameTarget=hotspotBandWheel->isVisible()&&
                        wireless["interface"].toString()==interface&&expectedMode()==role&&role!="hotspot"&&
                        wireless["hardware_fault"].toString().isEmpty()&&!wireless["role_unverified"].toBool()&&apMayStart();
                    if(sameTarget&&wireless["hotspot_band"].toString("2.4")==band){syncWireless();return;}
                    if(sameTarget&&startHotspotBandSave(band))return;
                    if(hotspotBandWheel->isVisible())setHotspotError("无线状态已变化，频段未保存，请重试");
                    syncWireless();
                });
            }
        }
        if(pendingWifiSelection){
            if(data.contains("error"))pendingWifiSelection.reset();
            // Let the updated network data and lists settle before a connection
            // request can open its password dialog.
            else QTimer::singleShot(0,this,[this,completed]{
                if(!pendingWifiSelection||!running.isEmpty())return;
                if(completed=="identity"){
                    if(!run("wifi-status"))pendingWifiSelection.reset();
                }else replayWifiSelection();
            });
        }
        if(completed=="wifi-scan"){
            wifiScanButton->setText("重新扫描");
            wifiScanButton->setEnabled(true);
        }
        if(wifiOffAttempts>0)QTimer::singleShot(400,this,[this]{applyWirelessDefault();});
        else if(wifiRefreshQueued){
            wifiRefreshQueued=false;
            QTimer::singleShot(0,this,[this]{if(wirelessPages->isVisible()&&running.isEmpty())run("wifi-status");});
        }
        if(completed=="identity"){
            if(!data.contains("error"))identity=data;
            refreshIdentity();
            if(hotspotName&&wireless.isEmpty()){
                hotspotName->setText(identity["hotspot_default_ssid"].toString("—"));
                hotspotPassword->setText(identity["serial_number"].toString("—"));
            }
            return;
        }
        if(data.contains("error")){
            if(completedReadback||completed=="wifi-status"){
                // A failed observation is not the previous successful state.
                wireless=QJsonObject{{"interface",QJsonValue::Null},{"wifi_enabled",false},
                    {"hotspot_active",false},{"hardware_fault","read_error"},
                    {"status","无法读取无线状态，请检查无线服务"}};
            }
            if(completedHotspot){
                const auto reason=data.value("error").toString().trimmed();
                setHotspotError(reason.isEmpty()?QString("系统服务暂不可用"):reason,data);
                hotspotRequestPassword.clear();
            }
            syncWireless();
            if(modeReadbackPending){
                if(!run("wifi-status")){
                    modeReadbackPending=false;
                    wirelessProgress.clear();
                    syncWireless();
                }
            }else if(completedHotspot||completed=="wifi-off-all")
                QTimer::singleShot(0,this,[this]{if(wirelessPages->isVisible()&&running.isEmpty())run("wifi-status");});
            if(completedHotspot){
                if(!modeReadbackPending)wirelessMark->setState(TouchSettings::StatusMark::Idle);
                return;
            }
            if(completed=="wifi-scan")nearbyStatus->setText("暂未能更新附近网络");
            if(backgroundScan)return;
            const bool passwordFailed=completed=="wifi-connect"&&data.value("error_code")=="wifi-password";
            if(passwordFailed)wifiPasswordRetry=connectingSsid;
            if(!modeReadbackPending&&completed!="wifi-status")wifiState->setText(passwordFailed?"密码验证失败 · 请重新输入":"无线操作失败");
            wirelessFailure->setError(data.value("error").toString());
            if(!modeReadbackPending)wirelessMark->setState(TouchSettings::StatusMark::Failure);
            return;
        }
        if(completedHotspot){hotspotRequestPassword.clear();setHotspotError({});}
        if(completed=="wifi-radio"&&wireless["hotspot_active"].toBool()&&wifiEnabled.toBool())
            setHotspotError({});
        if(completed=="wifi-connect"&&wifiPasswordRetry==connectingSsid)wifiPasswordRetry.clear();
        const auto oldNearby=nearbyNetworks;
        updateNearbyNetworks(data,completed);
        if(completed=="wifi-connect"||(completed=="wifi-radio"&&wifiEnabled.toBool()))wifiScanAge.invalidate();
        const bool stationChanged=data.value("station_uuid")!=wireless.value("station_uuid");
        const bool refreshNetworks=data.value("networks")!=wireless.value("networks")||
            nearbyNetworks!=oldNearby||stationChanged||
            data.value("known_networks")!=wireless.value("known_networks")||
            data.value("connected_ssid")!=wireless.value("connected_ssid");
        if(stationChanged){
            checkedStation.clear();promptedStation.clear();checkingStation.clear();portalState.clear();portalUrl.clear();
        }
        if(wireless.value("hardware_fault").toString()=="read_error"&&!data.contains("hardware_fault"))
            wirelessFailure->setError({});
        wireless=data;
        if(completed=="wifi-off-all")wifiOffAttempts=0;
        if(hotspotName){
            const auto plannedName=data.value("hotspot_ssid").toString("—");
            hotspotName->setText(hotspotActive.toBool()
                ?data.value("hotspot_live_ssid").toString(plannedName):plannedName);
            hotspotPassword->setText(data.value("hotspot_password").toString("—"));
        }
        if(refreshNetworks){
            const int nearbyOffset=wifiList->verticalScrollBar()->value();
            const int knownOffset=knownWifiList->verticalScrollBar()->value();
            const auto connectedSsid=data.value("connected_ssid").toString();
            const bool stationConnected=!data.value("station_uuid").toString().isEmpty();
            QJsonObject currentAccessPoint;
            for(const auto &network:data.value("networks").toArray()){
                const auto accessPoint=network.toObject();
                if(accessPoint["ssid"].toString()==connectedSsid&&accessPoint["in_use"].toBool()){
                    currentAccessPoint=accessPoint;
                    break;
                }
            }
            const int currentSignal=currentAccessPoint["signal"].toInt(-1);
            const auto currentSecurity=currentAccessPoint["security"].toString();
            wifiSignal->setPixmap(signalIcon(currentSignal,!currentSecurity.isEmpty()&&currentSecurity!="--").pixmap(59,41));

            QHash<QString,QJsonObject> strongest;
            QStringList orderedNames;
            for(const auto &network:nearbyNetworks){
                const auto accessPoint=network.toObject();
                const auto ssid=accessPoint["ssid"].toString();
                if(ssid.isEmpty()||ssid==connectedSsid)continue;
                if(!strongest.contains(ssid))orderedNames<<ssid;
                else if(accessPoint["signal"].toInt(-1)<=strongest.value(ssid)["signal"].toInt(-1))continue;
                strongest.insert(ssid,accessPoint);
            }
            QSet<QString> savedNames;
            QStringList knownOrder;
            for(const auto &profile:data.value("known_networks").toArray()){
                const auto key=profile.toObject()["ssid"].toString();
                if(!key.isEmpty()&&!knownOrder.contains(key))knownOrder<<key;
            }
            // A status poll frequently changes RSSI only. Don't destroy live
            // rows, persistent press indexes or scroll position in that case.
            auto sameOrder=[](QListWidget *list,const QStringList &keys){
                if(list->count()!=keys.size())return false;
                for(int i=0;i<keys.size();++i)
                    if(list->item(i)->data(Qt::UserRole).toJsonObject()["ssid"].toString()!=keys[i])return false;
                return true;
            };
            const bool keepKnown=sameOrder(knownWifiList,knownOrder);
            const bool keepNearby=sameOrder(wifiList,orderedNames);
            if(!keepKnown)knownWifiList->clear();
            if(!keepNearby)wifiList->clear();
            int knownRow=0,nearbyRow=0;
            for(const auto &network:data.value("known_networks").toArray()){
                const auto v=network.toObject();
                const auto ssid=v["ssid"].toString();
                if(ssid.isEmpty()||savedNames.contains(ssid))continue;
                savedNames.insert(ssid);
                const bool connected=stationConnected&&ssid==connectedSsid;
                const int strength=connected?currentSignal:strongest.value(ssid)["signal"].toInt(-1);
                auto *item=keepKnown?knownWifiList->item(knownRow++):new QListWidgetItem(knownWifiList);
                item->setText(connected?QString("✓  ")+ssid:ssid);
                item->setIcon(signalIcon(strength,!v["security"].toString().isEmpty()));
                item->setData(Qt::UserRole,v);
                item->setSizeHint(QSize(300,88));
            }
            knownWifiList->setFixedHeight(qMin(knownWifiList->count(),5)*88+4);
            for(const auto &ssid:orderedNames){
                auto v=strongest.value(ssid);
                const bool saved=savedNames.contains(ssid);
                v["saved"]=saved;
                auto *item=keepNearby?wifiList->item(nearbyRow++):new QListWidgetItem(wifiList);
                item->setText(saved?ssid+"  ·  已知":ssid);
                const auto security=v["security"].toString();
                item->setIcon(signalIcon(v["signal"].toInt(-1),!security.isEmpty()&&security!="--"));
                item->setData(Qt::UserRole,v);
                item->setSizeHint(QSize(300,88));
            }
            wifiList->setFixedHeight(qMin(wifiList->count(),4)*88+4);
            if(!keepKnown){knownWifiList->doItemsLayout();knownWifiList->verticalScrollBar()->setValue(knownOffset);}
            if(!keepNearby){wifiList->doItemsLayout();wifiList->verticalScrollBar()->setValue(nearbyOffset);}
        }
        syncWireless();
        checkPortal();
        if(completed!="wifi-status"&&!backgroundScan)wirelessFailure->setError({});
        wirelessMark->setState(!data.value("hardware_fault").toString().isEmpty()?TouchSettings::StatusMark::Failure:data.value("station_uuid").toString().isEmpty()?TouchSettings::StatusMark::Idle:TouchSettings::StatusMark::Success);
        if(!wifiScanAge.isValid()&&wifiEnabled.toBool())wifiScanRetry.start();
    }
    static QIcon signalIcon(int strength,bool secure){
        QPixmap image(68,48);image.fill(Qt::transparent);
        QPainter painter(&image);painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor("#5aaeff"),3,Qt::SolidLine,Qt::RoundCap));
        for(int i=0;i<3;++i){
            const qreal r=9+8*i;
            painter.setOpacity(strength>=i*30?1.:.32);
            painter.drawArc(QRectF(23-r,35-r,r*2,r*2),42*16,96*16);
        }
        painter.setOpacity(strength>=0?1.:.32);painter.drawPoint(QPointF(23,34));
        painter.setOpacity(1.);
        if(secure){
            painter.drawRoundedRect(QRectF(46,23,16,13),3,3);
            painter.drawArc(QRectF(49,13,10,17),0,180*16);
        }
        return QIcon(image);
    }
    void syncWireless() {
        if(foregroundChanged)foregroundChanged(wirelessPages);
        const auto name=wireless["interface"].toString();
        const bool active=wireless["hotspot_active"].toBool();
        const bool wifi=!active&&wireless["wifi_enabled"].toBool();
        const bool hardwareFault=!wireless["hardware_fault"].toString().isEmpty();
        const bool available=!hardwareFault&&!name.isEmpty()&&!wireless["role_unverified"].toBool();
        const bool selectingBand=!pendingHotspotBand.isEmpty()||!savingHotspotBand.isEmpty();
        const bool busy=selectingBand||modePrompt||modeReadbackPending||wifiOffAttempts>0||(!running.isEmpty()&&!readerBusy());
        const bool ready=available&&!busy;
        const bool hotspotAvailable=available&&apMayStart();
        const bool canUseHotspot=ready&&hotspotAvailable;
        if(hotspotCapabilityHint)hotspotCapabilityHint->setText(!available?
            wireless["status"].toString("正在检测无线网卡…"):
            active?"本次热点信道固定。关闭热点后可修改设置。":
            !apMayStart()?"当前无线网卡未报告热点能力，无法开启个人热点。":
            "开启个人热点会断开 Wi-Fi，仅提供相册共享和本地控制。");
        radioSwitch->reflect(available&&wifi);
        hotspotSwitch->reflect(available&&active);
        radioSwitch->setEnabled(ready);
        hotspotSwitch->setEnabled(canUseHotspot);
        hotspotBand->setEnabled(canUseHotspot&&!active);
        hotspotBandWheel->setEnabled(hotspotBand->isEnabled());
        for(auto *editor:hotspotEditors)editor->setEnabled(ready&&!active);
        const auto shownBand=!savingHotspotBand.isEmpty()?savingHotspotBand:
            !pendingHotspotBand.isEmpty()?pendingHotspotBand:wireless["hotspot_band"].toString("2.4");
        const int bandIndex=hotspotBand->findData(shownBand);
        syncingHotspotBand=true;
        hotspotBand->setCurrentIndex(qMax(0,bandIndex));
        syncingHotspotBand=false;
        const bool showingHotspotProgress=selectingBand||!modeGoal.isEmpty()||modeReadbackPending||running.startsWith("hotspot");
        const QString hotspotStatus=running.startsWith("hotspot")&&!hotspotFailure->isHidden()?QString("操作失败"):
            selectingBand?QString("正在保存热点设置…"):showingHotspotProgress?wirelessProgress:
            !hotspotAvailable?(wireless.contains("interface")?QString("不可用"):QString("正在检查无线接口…")):
            active?QString("已开启"):QString("未开启");
        hotspotProgress->setText(hotspotStatus);
        using Mark=TouchSettings::StatusMark;
        hotspotMark->setState(hardwareFault||!hotspotFailure->isHidden()?Mark::Failure:showingHotspotProgress?Mark::Loading:
            hotspotAvailable&&active?Mark::Success:Mark::Idle);
        hotspotSummary->setText(!showingHotspotProgress&&hotspotAvailable&&active?hotspotBand->currentText():hotspotStatus);
        const auto ssid=wireless["connected_ssid"].toString();
        const bool station=available&&wifi&&!wireless["station_uuid"].toString().isEmpty();
        const auto current=ssid.isEmpty()?QString("已连接"):ssid;
        wifiState->setText(station?current:wireless["status"].toString("正在检查无线接口…"));
        wifiSignal->setVisible(station&&wirelessProgress.isEmpty());
        portalButton->setVisible(station&&portalState=="portal"&&wirelessProgress.isEmpty());
        portalButton->setEnabled(station&&portalBrowser.state()==QProcess::NotRunning);
        if(station&&portalState=="online")wifiState->setText(current+"  ·  已联网");
        if(station&&portalState=="portal")wifiState->setText(current+"  ·  需要网页认证");
        if(station&&portalState=="limited")wifiState->setText(current+"  ·  互联网尚未连通");
        if(!wirelessProgress.isEmpty())wifiState->setText(wirelessProgress);
        wifiState->setToolTip(wifiState->text());
        hotspotSummary->setToolTip(hotspotSummary->text());
        const auto address=wireless["hotspot_address"].toString();
        webIp->setText(address.isEmpty()?"正在获取地址…":QString("http://%1/").arg(address));
        webUrl->setText(wireless["portal_url"].toString("http://db.link/"));
        networksGroup->setVisible(wifi&&available);
        wifiList->setVisible(wifiList->count()>0);
        nearbyStatus->setVisible(wifiList->count()==0);
        nearbyStatus->setText(running=="wifi-scan"||!wifiScanAge.isValid()?"正在搜索附近网络…":"未发现其他网络");
        networksGroup->setEnabled(ready);
        knownWifiList->setEnabled(ready&&wifi);
        knownWifiEntry->setEnabled(ready&&wifi&&knownWifiList->count()>0);
        wifiScanButton->setEnabled(ready&&running!="wifi-scan");
        webGroup->setVisible(available&&active&&!showingHotspotProgress);
    }
    void applyWirelessDefault() {
        if(!wifiOffAttempts||service.state()!=QProcess::NotRunning)return;
        --wifiOffAttempts;
        if(!wirelessRun("wifi-off-all"))QTimer::singleShot(450,this,[this]{applyWirelessDefault();});
    }
    bool run(const QString &command,const QJsonObject &input={}) {
        if(service.state()!=QProcess::NotRunning)return false;
        serviceStderrLine.clear();serviceStderrOverflow=false;
        running=command;
        if(command=="wifi-scan"){
            wifiScanRetry.stop();
            wifiScanAge.restart();
            wifiScanButton->setEnabled(false);
            wifiScanButton->setText("正在扫描…");
            nearbyStatus->setText("正在搜索附近网络…");
        }
        service.start("python3",{settingsHelperPath(),command});
        if(!input.isEmpty())service.write(QJsonDocument(input).toJson(QJsonDocument::Compact));
        service.closeWriteChannel();
        serviceTimeout.start(command=="wifi-connect"||command=="wifi-radio"||command.startsWith("hotspot")?95000:22000);
        return true;
    }
    bool wirelessRun(const QString &command,const QJsonObject &input={}) {
        if(!run(command,input)){
            wifiState->setText("无线服务正忙，请稍后重试。");
            return false;
        }
        wirelessFailure->setError({});
        if(command=="wifi-scan")return true;
        if(command.startsWith("hotspot")){
            setHotspotError({});
            hotspotRequestPassword=input["password"].toString();
            if(modeGoal.isEmpty()&&wireless["hotspot_active"].toBool())modeGoal="hotspot";
        }
        if(!readerBusy())pendingWifiSelection.reset();
        QString progress="正在读取无线状态…";
        if(command=="wifi-connect")progress="正在连接 Wi-Fi…";
        else if(command=="wifi-radio")progress=input["enabled"].toBool()?"正在开启 Wi-Fi…":"正在关闭 Wi-Fi…";
        else if(command=="wifi-off-all")progress="正在关闭无线功能…";
        else if(command=="hotspot-start")progress="正在开启热点…";
        else if(command=="hotspot-stop")progress="正在关闭热点…";
        else if(command=="hotspot-save")progress="正在保存热点设置…";
        wirelessProgress=progress;
        syncWireless();
        wirelessMark->setState(TouchSettings::StatusMark::Loading);
        return true;
    }

    // The shared keyboard reserves bottom space without obscuring the form.
    QJsonObject networkForm(bool accessPoint,QString name={},QString bssid={}) {
        TouchSettings::CardDialog dialog(owner,accessPoint?"个人热点":"连接 Wi-Fi",1200,false);
        auto *scroll=new SettingsScroll;
        scroll->enableScrollPosition(true);
        auto *form=new QWidget;
        auto *layout=new QVBoxLayout(form);
        scroll->setWidget(form);
        scroll->setMinimumHeight(110);
        dialog.body->addWidget(scroll,1);
        auto *ssid=new QLineEdit(name);
        ssid->setObjectName("wirelessSSID");ssid->setAccessibleName("网络名称");
        ssid->setContextMenuPolicy(Qt::NoContextMenu);
        ssid->setPlaceholderText("网络名称");
        ssid->setMaxLength(32);
        auto *password=new QLineEdit;
        password->setObjectName("wirelessPassword");password->setAccessibleName("密码");
        password->setContextMenuPolicy(Qt::NoContextMenu);
        password->setEchoMode(QLineEdit::Password);
        password->setMaxLength(64);
        password->setPlaceholderText(accessPoint?"密码 · 留空沿用当前密码":"密码 · 开放网络可留空");
        layout->addWidget(TouchSettings::row("网络名称",ssid));
        layout->addWidget(TouchSettings::row("密码",password));
        auto *reveal=action("显示密码");
        reveal->setCheckable(true);
        connect(reveal,&QPushButton::toggled,password,[reveal,password](bool on){
            password->setEchoMode(on?QLineEdit::Normal:QLineEdit::Password);
            reveal->setText(on?"隐藏密码":"显示密码");
            password->setFocus();
        });
        layout->addWidget(reveal);
        auto *buttons=new QHBoxLayout;
        auto *cancel=action("取消"),*apply=action(accessPoint?"保存":"连接");
        apply->setProperty("dialogPrimary",true);apply->setAutoDefault(false);
        cancel->setAutoDefault(false);
        cancel->setProperty("dialogCancel",true);
        buttons->addWidget(cancel,1);buttons->addWidget(apply,1);
        dialog.pinActions(buttons);
        auto *keyboard=TouchSettings::dockKeyboard(&dialog,static_cast<QVBoxLayout*>(dialog.layout()),scroll,{ssid,password});
        connect(reveal,&QPushButton::clicked,keyboard,[keyboard,password]{keyboard->openFor(password);});
        const auto valid=[=]{
            const int bytes=password->text().toUtf8().size();
            apply->setEnabled(!ssid->text().isEmpty()&&ssid->text().toUtf8().size()<=32&&
                (!accessPoint||bytes==0||(bytes>=8&&bytes<=63)));
        };
        connect(ssid,&QLineEdit::textChanged,&dialog,valid);
        connect(password,&QLineEdit::textChanged,&dialog,valid);
        valid();
        connect(cancel,&QPushButton::clicked,&dialog,&QDialog::reject);
        connect(apply,&QPushButton::clicked,&dialog,[&]{if(!ssid->text().isEmpty())dialog.accept();});
        // Let the user's tap choose the first field; prevent the default
        // window focus from raising the keyboard before then.
        cancel->setFocus(Qt::OtherFocusReason);
        if(dialog.exec()!=QDialog::Accepted)return {};
        QJsonObject input{{"ssid",ssid->text()}};
        if(!password->text().isEmpty()||!accessPoint)input["password"]=password->text();
        if(!bssid.isEmpty()&&ssid->text()==name)input["bssid"]=bssid;
        return input;
    }
    void editHotspot(){
        if(wireless["hotspot_active"].toBool())return;
        const auto role=expectedMode();
        auto input=networkForm(true,wireless["hotspot_ssid"].toString(identity["hotspot_default_ssid"].toString()));
        if(!input.isEmpty()&&!wireless["hotspot_active"].toBool()){
            input["_expected_mode"]=role;
            wirelessRun("hotspot-save",input);
        }
    }
    void requestControlQr(){
        if(webQrLoading||webCode->text()=="—"||webQr->property("ready").toBool())return;
        webQrLoading=true;
        auto *process=new QProcess(this);
        connect(process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this,process](int code){
            webQrLoading=false;
            const auto data=QJsonDocument::fromJson(process->readAllStandardOutput()).object();
            if(code==0){
                const auto qr=AlbumShare::qrImage(data["qr"].toArray());
                if(!qr.isNull()){
                    webQr->setPixmap(qr.scaled(166,166,Qt::KeepAspectRatio,Qt::FastTransformation));
                    webQr->setProperty("ready",true);
                    webQr->show();
                }
            }
            process->deleteLater();
        });
        connect(process,&QProcess::errorOccurred,this,[this,process](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart){webQrLoading=false;process->deleteLater();}
        });
        process->start("python3",{"-B",qEnvironmentVariable("PHASEONE_SHARE_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/album-share.py"),"control-qr"});
        process->closeWriteChannel();
    }
    void connectWifi(const QString &name={},const QString &bssid={},bool open=false) {
        const auto adapter=wireless["interface"].toString();
        if(!running.isEmpty()||!stationAvailable(adapter))return;
        const bool needsPassword=!name.isEmpty()&&name==wifiPasswordRetry;
        auto input=open&&!needsPassword?QJsonObject{{"ssid",name},{"bssid",bssid},{"password",""}}:networkForm(false,name,bssid);
        if(input.isEmpty()||!running.isEmpty()||!wirelessPages->isVisible()||!stationAvailable(adapter))return;
        input["_expected_mode"]="station";
        if(wirelessRun("wifi-connect",input))connectingSsid=input["ssid"].toString();
    }
    bool stationAvailable(const QString &adapter) const {
        const auto deviceState=wireless["device_state"].toString();
        return !adapter.isEmpty()&&wireless["interface"].toString()==adapter&&expectedMode()=="station"&&
            deviceState!="unavailable"&&deviceState!="unmanaged"&&
            !wireless["role_unverified"].toBool()&&!wifiOffAttempts&&!modePrompt&&!modeReadbackPending;
    }
    void selectWifi(const QJsonObject &row,bool knownPage) {
        WifiSelection intent{row["ssid"].toString(),row["bssid"].toString(),row["security"].toString(),
            wireless["interface"].toString(),knownPage||row["saved"].toBool(),knownPage};
        if(intent.ssid.isEmpty()||intent.ssid==wireless["connected_ssid"].toString()||
            !stationAvailable(intent.interface)||!pendingMode.isEmpty())return;
        if(readerBusy()){
            pendingWifiSelection=intent;
            return;
        }
        if(running.isEmpty())connectSelectedWifi(intent);
    }
    void connectSelectedWifi(const WifiSelection &intent) {
        const bool open=intent.security.isEmpty()||intent.security=="--";
        connectWifi(intent.ssid,intent.saved?QString():intent.bssid,intent.saved||open);
    }
    void replayWifiSelection() {
        const auto intent=*pendingWifiSelection;
        pendingWifiSelection.reset();
        const auto *list=intent.knownPage?knownWifiList:wifiList;
        if(!list->isVisible()||QApplication::activeModalWidget()||!stationAvailable(intent.interface)||
            intent.ssid==wireless.value("connected_ssid").toString())return;
        if(!intent.knownPage){
            // Status can omit scan rows; a real scan replaces the cache, even when empty.
            if(!nearbyNetworksValid()||std::none_of(nearbyNetworks.cbegin(),nearbyNetworks.cend(),[&](const QJsonValue &entry){
                const auto network=entry.toObject();
                return network["ssid"].toString()==intent.ssid&&network["bssid"].toString()==intent.bssid&&
                    network["security"].toString()==intent.security;
            }))return;
        }
        if(intent.saved){
            const auto profiles=wireless.value("known_networks").toArray();
            if(std::none_of(profiles.cbegin(),profiles.cend(),[&](const QJsonValue &entry){
                const auto profile=entry.toObject();
                return profile["ssid"].toString()==intent.ssid&&
                    (!intent.knownPage||profile["security"].toString()==intent.security);
            }))return;
        }
        connectSelectedWifi(intent);
    }
protected:
    bool eventFilter(QObject *target,QEvent *event) override {
        if(event->type()==QEvent::Hide&&pendingWifiSelection&&
            target==(pendingWifiSelection->knownPage?knownWifiList:wifiList))pendingWifiSelection.reset();
        return QObject::eventFilter(target,event);
    }
private:
    QList<QWidget*> aboutRows(std::initializer_list<std::pair<const char*,const char*>> fields) {
        QList<QWidget*> rows;
        for(const auto &field:fields){
            auto *reading=new QLabel("—");
            reading->setObjectName("aboutValue");
            reading->setProperty("aboutField",QString::fromLatin1(field.first));
            reading->setTextFormat(Qt::PlainText);
            reading->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
            reading->setMaximumWidth(680);
            reading->setWordWrap(true);
            aboutValues.insert(QString::fromLatin1(field.first),reading);
            auto *item=TouchSettings::row(QString::fromUtf8(field.second),reading);
            static_cast<QHBoxLayout*>(item->layout())->setStretch(1,1);
            item->setMinimumHeight(54);
            rows<<item;
        }
        return rows;
    }
    QWidget *aboutGroup(const QString &title,std::initializer_list<std::pair<const char*,const char*>> fields) {
        return TouchSettings::section(title,aboutRows(fields));
    }
    void setAbout(const QString &key,const QString &text) {
        if(auto *value=aboutValues.value(key))
            if(value->text()!=text){
                if(foregroundChanged)foregroundChanged(value);
                value->setText(text);
            }
    }
    void setAboutNetwork(const QString &key,const QString &text){
        auto *label=aboutValues.value(key);
        if(!label)return;
        setAbout(key,text);
        label->parentWidget()->setVisible(!text.isEmpty());
    }
    void refreshFirewireAbout() {
        const auto info=readFirewire();
        setAbout("firewire_model",info.model.isEmpty()?"—":info.model);
        setAbout("firewire_revision",info.revision.isEmpty()?"—":info.revision);
        setAbout("firewire_link",info.link.isEmpty()?"—":info.link);
        const QString reason=info.state==FirewireBridge::State::Ready?QString():FirewireBridge::text(info.state);
        if(auto *status=aboutValues.value("firewire_status")){
            setAbout("firewire_status",reason);
            status->parentWidget()->setVisible(!reason.isEmpty());
        }
    }
    // Device identity is read at viewer startup, independently of Wi-Fi commands.
    void consumeAboutSnapshot() {
        while(aboutProbe.canReadLine()){
            const auto obj=QJsonDocument::fromJson(aboutProbe.readLine()).object();
            if(obj.isEmpty()||obj.contains("error")||!obj.contains("board_model"))continue;
            identity=obj;
            aboutFailed=false;
            refreshIdentity();
            if(hotspotName&&hotspotPassword&&wireless.isEmpty()){
                hotspotName->setText(identity["hotspot_default_ssid"].toString("—"));
                hotspotPassword->setText(identity["serial_number"].toString("—"));
            }
        }
    }
    void startAboutProbe(){
        if(aboutProbe.state()!=QProcess::NotRunning)return;
        if(aboutAge.isValid()&&aboutAge.elapsed()<30000)return;
        aboutAge.start();
        auto env=QProcessEnvironment::systemEnvironment();
        env.insert("PHASEONE_IDENTITY_STREAM","1");
        aboutProbe.setProcessEnvironment(env);
        aboutProbe.start("python3",{settingsHelperPath(),"identity"});
        aboutProbe.closeWriteChannel();
        aboutTimeout.start(22000);
    }
    QWidget *aboutPage() {
        auto *page=new QWidget;
        auto *groups=new QVBoxLayout(page);
        groups->setContentsMargins(0,0,0,0);
        groups->setSpacing(20);
        groups->addWidget(aboutGroup("设备",{{"model","设备型号"},{"serial","序列号"},{"cpu","处理器"},{"memory","内存"}}));
        groups->addWidget(aboutGroup("系统与存储",{{"app","应用版本"},{"os","系统版本"},{"kernel","内核版本"},
            {"emmc_model","eMMC 型号"},{"emmc_life","eMMC 可用寿命"},{"disk","内置容量"},{"usable","可用照片空间"}}));
        auto *networkDetails=new QWidget;
        auto *networkRows=new QVBoxLayout(networkDetails);
        networkRows->setContentsMargins(0,0,0,0);networkRows->setSpacing(0);
        for(auto *row:aboutRows({{"wifi_ssid","当前 Wi-Fi"},{"ipv4","IPv4 地址"},{"gateway4","IPv4 网关"},
                                {"ipv6","IPv6 地址"},{"gateway6","IPv6 网关"},{"dns","DNS 服务器"}}))
            networkRows->addWidget(row);
        auto wifiRows=aboutRows({{"wireless_status","模块状态"},{"wireless_model","模块型号"},{"mac","Wi-Fi MAC 地址"},{"usb","USB ID"}});
        wifiRows<<networkDetails;
        groups->addWidget(TouchSettings::section("无线模块",wifiRows));
        groups->addWidget(aboutGroup("火线控制器",{{"firewire_model","火线桥"},{"firewire_revision","芯片版本"},
            {"firewire_link","连接链路"},{"firewire_status","状态"}}));
        groups->addWidget(aboutGroup("数码后背",{{"back","型号"},{"back_serial","后背序列号"},{"exposures","累计拍摄"}}));
        groups->addWidget(aboutGroup("后背固件",{{"firmware","主固件 · Main"},{"boot","启动固件 · Boot"},
            {"fpga","FPGA"},{"cpld","CPLD"},{"pavr","PAVR"},{"uavr","UAVR / UIFC"},{"tgen","TGEN"}}));
        refreshIdentity();
        backStatus({},false);
        auto *timer=new QTimer(page);
        connect(timer,&QTimer::timeout,this,[this,page]{if(page->isVisible())startAboutProbe();});
        timer->start(30000);
        // Do not wait for the separate system identity process to report a bridge fault.
        auto *bridgeTimer=new QTimer(page);
        connect(bridgeTimer,&QTimer::timeout,this,[this,page]{if(page->isVisible())refreshFirewireAbout();});
        bridgeTimer->start(2000);
        return page;
    }
    void refreshIdentity() {
        if(identity.isEmpty()){
            const QString state=aboutFailed?QStringLiteral("读取失败"):QStringLiteral("读取中…");
            for(const auto &k:{"model","serial","cpu","memory","disk","emmc_model","emmc_life","os","kernel","app","wireless_status","wireless_model","mac","usb"})setAbout(k,state);
            return;
        }
        const auto cpu=part(identity,"cpu");
        const auto cores=value(identity["cpu_cores"]," 核");
        const auto wifi=identity["wireless"].toObject();
        setAbout("model",part(identity,"board_model"));
        setAbout("serial",part(identity,"serial_number"));
        setAbout("cpu",cores=="—"?cpu:cpu+" · "+cores);
        setAbout("memory",gigabytes(identity["memory_total_bytes"]));
        setAbout("disk",gigabytes(identity["storage_total_bytes"]));
        const auto emmc=identity["emmc"].toObject();
        setAbout("emmc_model",part(emmc,"model"));
        const auto remaining=emmc["remaining_percent"].toArray();
        QString life=emmc.isEmpty()?"—":"未报告";
        if(emmc["life_exceeded"].toBool())life="已超出估算寿命";
        else if(remaining.size()==2&&remaining.at(0).isDouble()&&remaining.at(1).isDouble())
            life=QString("约 %1–%2%").arg(remaining.at(0).toInt()).arg(remaining.at(1).toInt());
        const auto reserve=emmc["reserve_state"].toString();
        if(reserve=="normal")life+=" · 备用块正常";
        else if(reserve=="warning")life+=" · 备用块预警";
        else if(reserve=="urgent")life+=" · 备用块紧急";
        setAbout("emmc_life",life);
        setAbout("os",part(identity,"os_version"));
        setAbout("kernel",part(identity,"kernel_version"));
        setAbout("app",identity["app_version"].toString("开发构建"));
        setAbout("wireless_status",wifi.isEmpty()?(aboutFailed?QStringLiteral("读取失败"):QStringLiteral("读取中…")):part(wifi,"hardware_status"));
        setAbout("wireless_model",part(wifi,"model"));
        setAbout("mac",part(wifi,"mac_address"));
        setAbout("usb",part(wifi,"usb_id"));
        const auto connection=wifi["connection"].toObject();
        const auto ipv4=connection["ipv4"].toObject(),ipv6=connection["ipv6"].toObject();
        const auto entries=[](const QJsonValue &value){
            QStringList addresses;
            for(const auto &entry:value.toArray())if(entry.isString())addresses<<entry.toString();
            return addresses;
        };
        setAboutNetwork("wifi_ssid",connection["ssid"].toString());
        setAboutNetwork("ipv4",entries(ipv4["addresses"]).join("\n"));
        setAboutNetwork("gateway4",ipv4["gateway"].toString());
        setAboutNetwork("ipv6",entries(ipv6["addresses"]).join("\n"));
        setAboutNetwork("gateway6",ipv6["gateway"].toString());
        setAboutNetwork("dns",(entries(ipv4["dns"])+entries(ipv6["dns"])).join("\n"));
    }
    void updateOverlay() {
        if(!overlay->isVisible())return;
        QStringList temperatures;
        for(const auto &entry:telemetry["temperatures"].toArray()){
            const auto v=entry.toObject();
            temperatures<<part(v,"name")+" "+value(v["celsius"]," °C",1.,1);
        }
        const auto load=telemetry["load_average"].toArray();
        QStringList loads;
        for(const auto &value:load)if(value.isDouble())loads<<QString::number(value.toDouble(),'f',2);
        const QString frequency=value(telemetry["cpu_frequency_hz"]," MHz",1e6);
        const double memoryTotal=telemetry["memory_total_bytes"].toDouble();
        const QString memoryUse=memoryTotal>0
            ?QString::number(telemetry["memory_used_bytes"].toDouble()/memoryTotal*100,'f',0)+"%":QString("—");
        overlay->setText(QString("SYS  /  LIVE\nCPU   %1   %2\nGPU   %3   %4\nMEM   %5   %6 / %7\nSWAP  %8 / %9\nTEMP  %10\nLOAD  %11  ·  UP %12\nBAT   %13   %14\nCHG   %15   %16   %17\nFW    %18")
            .arg(value(telemetry["cpu_percent"],"%",1.,1)).arg(frequency)
            .arg(value(telemetry["gpu_percent"],"%",1.,1)).arg(value(telemetry["gpu_frequency_hz"]," MHz",1e6))
            .arg(memoryUse).arg(gigabytes(telemetry["memory_used_bytes"])).arg(gigabytes(telemetry["memory_total_bytes"]))
            .arg(gigabytes(telemetry["swap_used_bytes"])).arg(gigabytes(telemetry["swap_total_bytes"]))
            .arg(temperatures.isEmpty()?"—":temperatures.join("  ·  "))
            .arg(loads.isEmpty()?"—":loads.join(" / ")).arg(value(telemetry["uptime_seconds"]," min",60.))
            .arg(value(battery["millivolts"]," V",1e3,2)).arg(value(battery["battery_milliamps"]," mA"))
            .arg(value(battery["charge_milliamps"]," mA")).arg(value(battery["charge_milliwatts"]," W",1e3,1))
            .arg(part(battery,"protocol")).arg(part(board,"firewire_power")));
        overlay->adjustSize();
        if(auto *parent=overlay->parentWidget()){
            overlay->resize(qMin(overlay->width(),qMax(1,parent->width()-44)),overlay->height());
            overlay->raise();
        }
    }
public:
    QString rollbackHostEntry="/opt/phaseone/update-v2/entry.py",updateVerifyHelper,updateSystemdRunner="/usr/bin/systemd-run";
    using StorageAction=std::function<bool(QString,QString)>;
    StorageAction storageAction;
    std::function<bool()> acquireUpdate;
    std::function<void()> releaseUpdate;
    std::function<QString()> resetReadiness,resetPreferences;
    std::function<void()> restartApplication;
    std::function<void(QWidget *)> foregroundChanged;

    ApplianceSettings(QWidget *parent,QWidget *canvas,QSettings &settings,
                      std::function<FirewireBridge::Report()> bridgeProbe=[] {return FirewireBridge::report();})
        :QObject(parent),prefs(settings),owner(parent),readFirewire(std::move(bridgeProbe)),overlay(new QLabel(canvas)){
        overlay->setObjectName("developerOsd");
        overlay->setTextFormat(Qt::PlainText);
        overlay->setWordWrap(true);
        overlay->setMinimumWidth(480);
        overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
        overlay->move(22,22);
        overlay->setVisible(prefs.value("developerMode",false).toBool());
        connect(&monitor,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{
            const auto data=QJsonDocument::fromJson(monitor.readAllStandardOutput()).object();
            if(!data.isEmpty()&&!data.contains("error"))telemetry=data;
            updateOverlay();
        });
        aboutTimeout.setSingleShot(true);
        connect(&aboutTimeout,&QTimer::timeout,&aboutProbe,&QProcess::kill);
        connect(&aboutProbe,&QProcess::readyReadStandardOutput,this,[this]{consumeAboutSnapshot();});
        connect(&aboutProbe,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this](int code,QProcess::ExitStatus status){
            aboutTimeout.stop();consumeAboutSnapshot();
            aboutFailed=code!=0||status!=QProcess::NormalExit||identity.isEmpty();
            if(aboutFailed){identity.remove("wireless");refreshIdentity();}
        });
        connect(&aboutProbe,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){
            if(e==QProcess::FailedToStart){aboutTimeout.stop();aboutFailed=true;identity.remove("wireless");refreshIdentity();}
        });
        QTimer::singleShot(0,this,[this]{startAboutProbe();refreshFirewireAbout();});
        connect(&service,&QProcess::readyReadStandardError,this,[this]{readServiceFeedback();});
        connect(&service,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
            [this](int code,QProcess::ExitStatus status){finish(code==0&&status==QProcess::NormalExit);});
        connect(&service,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){if(e==QProcess::FailedToStart)finish(false);});
        connect(&portalCheck,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{
            const auto result=QString::fromLatin1(portalCheck.readAllStandardOutput()).trimmed();
            if((running.isEmpty()||running=="wifi-status")&&!checkingStation.isEmpty()&&checkingStation==wireless["station_uuid"].toString()){
                checkedStation=checkingStation;probeAge.restart();
                portalState=result.section(' ',0,0);portalUrl=result.section(' ',1,1);
                syncWireless();
                if(portalState=="portal"&&promptedStation!=checkedStation&&wirelessPages->isVisible()
                   &&wirelessPages->currentIndex()==0&&!QApplication::activeModalWidget()){
                    promptedStation=checkedStation;openPortal();
                }
            }
        });
        connect(&portalBrowser,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this](int code,QProcess::ExitStatus){
            checkedStation.clear();portalState.clear();syncWireless();
            owner->window()->raise();owner->window()->activateWindow();
            if(code)wirelessFailure->setError("认证浏览器无法打开，请确认 Wi-Fi 仍已连接。");
            if(running.isEmpty())run("wifi-status");
        });
        connect(&portalBrowser,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){
            if(e==QProcess::FailedToStart){syncWireless();wirelessFailure->setError("无法启动认证浏览器。");}
        });
        serviceTimeout.setSingleShot(true);
        connect(&serviceTimeout,&QTimer::timeout,&service,&QProcess::kill);
        wirelessEntryRefresh.setSingleShot(true);
        connect(&wirelessEntryRefresh,&QTimer::timeout,this,[this]{
            if(!wirelessPages||!wirelessPages->isVisible())return;
            // A slow transition can outlast the nominal duration. Do not
            // invalidate its snapshots on the transition's finishing frame.
            if(owner->findChild<QWidget *>("settingsTransition")){
                wirelessEntryRefresh.start(38);
                return;
            }
            wifiScanAge.invalidate();
            if(!running.isEmpty())wifiRefreshQueued=true;
            else wirelessRun("wifi-status");
        });
        wifiScanRetry.setSingleShot(true);
        wifiScanRetry.setInterval(350);
        connect(&wifiScanRetry,&QTimer::timeout,this,[this]{requestNearbyScan();});
    }
    ~ApplianceSettings() override {
        portalBrowser.disconnect(this);
        if(portalBrowser.state()!=QProcess::NotRunning){portalBrowser.terminate();portalBrowser.waitForFinished(3500);}
        for(auto *process:{&service,&monitor,&portalCheck,&aboutProbe}){
            process->disconnect(this);
            if(process->state()!=QProcess::NotRunning){process->kill();process->waitForFinished(500);}
        }
    }
    bool formatDialogVisible()const{return formatDialog&&formatDialog->isVisible();}
    void setWebPairCode(const QString &code){webCode->setText(code.isEmpty()?"—":code);}
    void defaultWirelessOff(){wifiOffAttempts=3;applyWirelessDefault();}
    void discardWifiSelection(){pendingWifiSelection.reset();}
    QList<QWidget*> wirelessSections(){
        using namespace TouchSettings;
        wifiState=details("正在检查无线接口…");wifiState->setTextFormat(Qt::PlainText);
        wirelessFailure=new FailureDisclosure;
        hotspotSummary=details("未开启");
        hotspotName=details("—");
        hotspotPassword=details("—");
        webUrl=details("http://db.link/");
        webIp=details("—");
        webCode=details("—");
        webQr=new QLabel;
        webQr->hide();
        for(auto *label:{hotspotName,hotspotPassword,webUrl,webIp,webCode})
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        radio=new QCheckBox("无线网络",owner);radio->hide();
        hotspot=new QCheckBox("个人热点",owner);hotspot->hide();
        radioSwitch=new Switch(radio,Switch::Interaction::Request);
        hotspotSwitch=new Switch(hotspot,Switch::Interaction::Request);
        radioSwitch->setEnabled(false);hotspotSwitch->setEnabled(false);
        connect(radioSwitch,&QCheckBox::clicked,this,[this](bool checked){requestMode("station",!checked);});
        connect(hotspotSwitch,&QCheckBox::clicked,this,[this](bool checked){requestMode("hotspot",!checked);});
        wifiScanButton=action("重新扫描");
        auto *manual=action("手动加入网络");
        knownWifiEntry=action("已知网络");
        knownWifiEntry->setObjectName("knownWirelessEntry");
        knownWifiEntry->setEnabled(false);
        connect(wifiScanButton,&QPushButton::clicked,this,[this]{wirelessRun("wifi-scan");});
        connect(manual,&QPushButton::clicked,this,[this]{connectWifi();});
        wifiList=new TouchList(true);
        wifiList->installEventFilter(this);
        wifiList->setObjectName("wirelessNetworks");
        wifiList->setIconSize(QSize(59,41));
        wifiList->hide();
        wifiList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        wifiList->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        connect(wifiList,&QListWidget::itemClicked,this,[this](QListWidgetItem *item){
            selectWifi(item->data(Qt::UserRole).toJsonObject(),false);
        });
        knownWifiList=new TouchList(true);
        knownWifiList->installEventFilter(this);
        knownWifiList->setObjectName("knownWirelessNetworks");
        knownWifiList->setIconSize(QSize(59,41));
        knownWifiList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        knownWifiList->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        connect(knownWifiList,&QListWidget::itemClicked,this,[this](QListWidgetItem *item){
            selectWifi(item->data(Qt::UserRole).toJsonObject(),true);
        });
        auto *hotspotEntry=new QPushButton;
        hotspotEntry->setAccessibleName("个人热点");
        hotspotEntry->setObjectName("wirelessLink");
        // The card owns the approved size. A textless QPushButton defaults
        // to a fixed-height native size hint, shrinking focus and pressed paint.
        hotspotEntry->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        wifiState->setObjectName("activeWifiName");
        const bool compact=owner->height()<850;
        const int roleTileHeight=compact?112:134;
        const auto roleCard=[roleTileHeight](const QString &role){
            auto *card=new QFrame;
            card->setObjectName("settingsGroup");
            card->setProperty("wirelessRoleCard",role);
            card->setFixedHeight(roleTileHeight);
            return card;
        };
        const auto roleLayout=[compact](QWidget *surface,QVBoxLayout *&textColumn){
            auto *layout=new QHBoxLayout(surface);
            layout->setContentsMargins(24,compact?5:10,24,compact?5:10);
            layout->setSpacing(16);
            textColumn=new QVBoxLayout;
            textColumn->setContentsMargins(0,0,0,0);
            textColumn->setSpacing(2);
            layout->addLayout(textColumn,1);
            return layout;
        };
        const auto roleText=[compact](QVBoxLayout *column,const QString &title,QLabel *status){
            auto *heading=new QLabel(title);
            heading->setObjectName("cardHeading");
            heading->setStyleSheet(QString("font-size:%1px;font-weight:600;padding:0;").arg(compact?24:30));
            status->setStyleSheet(QString("font-size:%1px;font-weight:400;padding:0;").arg(compact?21:25));
            status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            status->setWordWrap(false);
            for(auto *label:{heading,status})label->setAttribute(Qt::WA_TransparentForMouseEvents);
            column->addStretch();
            column->addWidget(heading);
            column->addWidget(status);
            column->addStretch();
        };
        auto *currentNetwork=roleCard("station");
        auto *heroLayout=new QVBoxLayout(currentNetwork);
        heroLayout->setContentsMargins(0,0,0,0);
        auto *switchRow=new SwitchTapRow(radioSwitch);
        heroLayout->addWidget(switchRow);
        QVBoxLayout *stationText=nullptr;
        auto *currentLayout=roleLayout(switchRow,stationText);
        roleText(stationText,"无线局域网",wifiState);
        wifiSignal=new QLabel;
        wifiSignal->setObjectName("activeWifiSignal");
        wifiSignal->setAttribute(Qt::WA_TransparentForMouseEvents);
        wifiSignal->hide();
        currentLayout->addWidget(wifiSignal);
        wirelessMark=new StatusMark(currentNetwork,38);
        wirelessMark->setAttribute(Qt::WA_TransparentForMouseEvents);
        currentLayout->addWidget(wirelessMark);
        currentLayout->addWidget(radioSwitch,0,Qt::AlignVCenter);
        portalButton=action("打开 Wi-Fi 认证网页");
        portalButton->hide();
        connect(portalButton,&QPushButton::clicked,this,[this]{openPortal();});
        networksGroup=new QWidget;
        auto *networkLayout=new QVBoxLayout(networksGroup);
        networkLayout->setContentsMargins(0,0,0,0);networkLayout->setSpacing(8);
        auto *networkHeading=new QHBoxLayout;
        auto *available=new QLabel("附近网络");
        available->setObjectName("settingsSection");
        wifiScanButton->setObjectName("wirelessScan");
        wifiScanButton->setMinimumHeight(compact?72:84);wifiScanButton->setFixedWidth(compact?170:220);
        networkHeading->addWidget(available,1);
        networkHeading->addWidget(wifiScanButton);
        networkLayout->addLayout(networkHeading);
        auto *networkRows=new QFrame;
        networkRows->setObjectName("settingsGroup");
        auto *rows=new QVBoxLayout(networkRows);
        rows->setContentsMargins(6,5,6,5);rows->setSpacing(0);
        nearbyStatus=details("正在搜索附近网络…");
        nearbyStatus->setContentsMargins(24,0,24,0);
        nearbyStatus->setMinimumHeight(74);
        rows->addWidget(nearbyStatus);
        rows->addWidget(wifiList);
        networkLayout->addWidget(networkRows);
        auto *actionsCard=new QFrame;actionsCard->setObjectName("settingsGroup");
        auto *actionsLayout=new QVBoxLayout(actionsCard);
        actionsLayout->setContentsMargins(5,3,5,3);actionsLayout->setSpacing(0);
        const auto link=[compact,actionsLayout](QPushButton *button){
            button->setMinimumHeight(compact?72:91);
            auto *line=new QHBoxLayout(button);
            line->setContentsMargins(18,0,24,0);
            line->addStretch();
            auto *arrow=details("›");
            arrow->setAttribute(Qt::WA_TransparentForMouseEvents);
            line->addWidget(arrow);
            actionsLayout->addWidget(button);
        };
        link(manual);link(knownWifiEntry);
        networkLayout->addWidget(actionsCard);
        auto *pageStack=new CurrentPageStack;
        wirelessPages=pageStack->pages();
        wirelessIndex=new QWidget;
        auto *indexLayout=new QVBoxLayout(wirelessIndex);
        indexLayout->setContentsMargins(0,0,0,0);indexLayout->setSpacing(compact?10:18);
        auto *hotspotCard=roleCard("hotspot");
        auto *hotspotCardLayout=new QVBoxLayout(hotspotCard);
        hotspotCardLayout->setContentsMargins(0,0,0,0);
        hotspotCardLayout->addWidget(hotspotEntry);
        QVBoxLayout *hotspotText=nullptr;
        auto *hotspotLayout=roleLayout(hotspotEntry,hotspotText);
        roleText(hotspotText,"个人热点",hotspotSummary);
        auto *disclosure=details("›");
        disclosure->setStyleSheet("font-size:36px;padding:0;");
        disclosure->setAlignment(Qt::AlignCenter);
        disclosure->setFixedWidth(radioSwitch->width());
        disclosure->setAttribute(Qt::WA_TransparentForMouseEvents);
        hotspotLayout->addWidget(disclosure,0,Qt::AlignVCenter);
        for(auto *item:QList<QWidget*>{currentNetwork,portalButton,hotspotCard,networksGroup})
            if(item)indexLayout->addWidget(item);
        networksGroup->hide();
        indexLayout->addStretch();
        auto *access=new QWidget;
        auto *accessLayout=new QVBoxLayout(access);
        accessLayout->setContentsMargins(0,0,0,0);accessLayout->setSpacing(16);
        auto *back=new QPushButton("‹ 无线局域网");sizeAction(back,82);back->setFixedWidth(260);
        accessLayout->addWidget(back,0,Qt::AlignLeft);
        const auto editable=[this](const QString &name,QLabel *value){
            auto *entry=new QPushButton(name);
            entry->setObjectName("wirelessLink");entry->setMinimumHeight(88);
            auto *line=new QHBoxLayout(entry);line->setContentsMargins(230,0,25,0);
            line->addStretch();line->addWidget(value);
            auto *arrow=details("›");line->addWidget(arrow);
            for(auto *label:{value,arrow})label->setAttribute(Qt::WA_TransparentForMouseEvents);
            connect(entry,&QPushButton::clicked,this,[this]{editHotspot();});
            hotspotEditors<<entry;
            return entry;
        };
        hotspotBand=new QComboBox(access);
        hotspotBand->setObjectName("hotspotBandModel");
        hotspotBand->addItem("2.4 GHz","2.4");hotspotBand->addItem("5 GHz","5");
        hotspotBand->setEnabled(false);hotspotBand->hide();
        auto *bandWheel=hotspotBandWheel=new OptionWheel("热点频段",hotspotBand);
        bandWheel->setObjectName("settingsOptionWheel");
        bandWheel->settleBeforeCommit();
        bandWheel->setEnabled(false);
        connect(hotspotBand,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int index){
            if(!syncingHotspotBand&&!requestHotspotBand(hotspotBand->itemData(index).toString()))syncWireless();
        });
        hotspotProgress=details("正在检查无线接口…");
        hotspotProgress->setObjectName("hotspotProgress");
        auto *hotspotStatus=new QWidget;
        auto *statusLayout=new QVBoxLayout(hotspotStatus);
        statusLayout->setContentsMargins(0,0,0,0);statusLayout->setSpacing(0);
        statusLayout->addWidget(feedbackRow("状态",hotspotProgress,&hotspotMark));
        hotspotMark->setObjectName("hotspotOperationMark");
        hotspotFailure=new QWidget;
        hotspotFailure->setObjectName("hotspotFailureCard");
        auto *failureLayout=new QVBoxLayout(hotspotFailure);
        failureLayout->setContentsMargins(26,0,22,12);
        auto *failureHeading=new QLabel("热点操作失败");
        failureHeading->setObjectName("cardHeading");
        failureLayout->addWidget(failureHeading);
        hotspotError=new ErrorDetails(hotspotFailure);
        failureLayout->addWidget(hotspotError);
        hotspotFailure->hide();
        statusLayout->addWidget(hotspotFailure);
        accessLayout->addWidget(section("个人热点",{row("允许设备加入",hotspotSwitch),hotspotStatus,
            row("热点频段",bandWheel),editable("热点名称",hotspotName),editable("密码",hotspotPassword)}));
        auto *exclusiveHint=hotspotCapabilityHint=details("开启个人热点会断开 Wi-Fi，仅提供相册共享和本地控制。");
        exclusiveHint->setObjectName("hotspotCapabilityHint");
        exclusiveHint->setWordWrap(true);accessLayout->addWidget(exclusiveHint);
        auto *links=new QWidget;
        auto *linksLayout=new QHBoxLayout(links);linksLayout->setContentsMargins(0,0,22,0);linksLayout->setSpacing(22);
        auto *info=new QVBoxLayout;info->setContentsMargins(0,0,0,0);info->setSpacing(0);
        info->addWidget(row("控制页",webUrl));info->addWidget(row("备用地址",webIp));info->addWidget(row("控制验证码",webCode));
        linksLayout->addLayout(info,1);linksLayout->addWidget(webQr);
        webGroup=section("智能设备控制",{links});webGroup->hide();accessLayout->addWidget(webGroup);
        accessLayout->addStretch();
        auto *savedNetworks=new QWidget;
        auto *savedLayout=new QVBoxLayout(savedNetworks);
        savedLayout->setContentsMargins(0,0,0,0);savedLayout->setSpacing(16);
        auto *backFromSaved=action("‹ 无线局域网");
        backFromSaved->setObjectName("knownWirelessBack");
        backFromSaved->setFixedWidth(260);
        savedLayout->addWidget(backFromSaved,0,Qt::AlignLeft);
        savedLayout->addWidget(section("已知网络",{knownWifiList}));
        savedLayout->addStretch();
        wirelessPages->addWidget(wirelessIndex);wirelessPages->addWidget(access);wirelessPages->addWidget(savedNetworks);
        auto *container=new QWidget;
        auto *layout=new QVBoxLayout(container);layout->setContentsMargins(0,0,0,0);layout->setSpacing(12);
        layout->addWidget(wirelessFailure);layout->addWidget(pageStack);
        const auto navigate=[this](QWidget *page,bool animate=true){
            for(auto *w=wirelessPages->parentWidget();w;w=w->parentWidget()){
                if(w->property("settingsTouchScroll").toBool()){
                    static_cast<QScrollArea*>(w)->verticalScrollBar()->setValue(0);
                    break;
                }
            }
            if(animate) switchPage(wirelessPages,page);
            else wirelessPages->setCurrentWidget(page);
        };
        connect(hotspotEntry,&QPushButton::clicked,access,[this,navigate,access]{
            navigate(access);requestControlQr();
            if(running.isEmpty())run("wifi-status");else wifiRefreshQueued=true;
        });
        connect(back,&QPushButton::clicked,wirelessIndex,[this,navigate]{navigate(wirelessIndex);});
        connect(knownWifiEntry,&QPushButton::clicked,savedNetworks,[navigate,savedNetworks]{navigate(savedNetworks);});
        connect(backFromSaved,&QPushButton::clicked,wirelessIndex,[this,navigate]{
            navigate(wirelessIndex);
            if(!wifiScanAge.isValid())requestNearbyScan();
        });
        auto *wirelessTimer=new QTimer(pageStack);
        connect(wirelessTimer,&QTimer::timeout,this,[this]{
            if(!wirelessPages->isVisible()||wifiOffAttempts||wirelessEntryRefresh.isActive()||
                !running.isEmpty()||QApplication::activeModalWidget())return;
            if(wireless["wifi_enabled"].toBool()&&wirelessPages->currentWidget()==wirelessIndex&&(!wifiScanAge.isValid()||wifiScanAge.elapsed()>=45000))
                requestNearbyScan();
            else run("wifi-status");
        });
        wirelessTimer->start(6500);
        return {container};
    }
    QList<QWidget*> storageSections(std::function<void()> openRemote={}){
        using namespace TouchSettings;
        const bool compact=owner->height()<850;
        storageFeedback=details();storageFeedback->hide();
        auto *overview=new QWidget;
        auto *cards=new QHBoxLayout(overview);cards->setContentsMargins(0,0,0,0);cards->setSpacing(16);
        const auto addCapacity=[&,compact](const QString &title,CapacityCard &view,const char *id){
            auto *card=new QFrame;
            card->setObjectName("settingsGroup");
            card->setProperty("capacityCard",id);
            auto *column=new QVBoxLayout(card);
            column->setContentsMargins(22,compact?15:22,22,compact?15:22);
            column->setSpacing(compact?4:8);
            auto *heading=new QLabel(title);heading->setObjectName("cardHeading");
            view.primary=new QLabel("正在读取…");
            auto font=view.primary->font();font.setBold(true);font.setPixelSize(compact?30:42);view.primary->setFont(font);
            view.primary->setObjectName("storageCapacityPrimary");
            view.detail=details("容量稍后显示");
            view.detail->setObjectName("storageCapacityDetail");
            view.bar=new QProgressBar;view.bar->setTextVisible(false);view.bar->setRange(0,1000);
            view.bar->setFixedHeight(compact?12:15);
            view.bar->setAccessibleName(title+"可用空间比例");
            view.bar->setStyleSheet("QProgressBar{background:rgba(124,145,170,0.24);border:0;border-radius:6px;}QProgressBar::chunk{background:#0a78db;border-radius:6px;}");
            view.bar->setEnabled(false);
            for(auto *widget:QList<QWidget*>{heading,view.primary,view.detail,view.bar})column->addWidget(widget);
            cards->addWidget(card,1);
        };
        addCapacity("机内照片卷",internalCapacity,"internal");
        addCapacity("SD 卡",sdCapacity,"sd");
        internalFormat=action("格式化机内照片");
        sdFormat=action("格式化 SD 卡");
        for(auto *button:{internalFormat,sdFormat})button->setProperty("destructive",true);
        const auto confirm=[this](const QString &key,const QString &title){
            formatDialog=new OperationDialog(owner,"格式化 "+title,
                title+"中的照片和导出文件将永久删除。按住红色按钮 2 秒确认。","按住格式化",[this,key](OperationDialog *dialog){
                    if(storageAction&&storageAction("format-medium",key)){
                        storageFeedback->setText("正在格式化…");storageFeedback->show();
                        dialog->loading("正在格式化并重新挂载…");
                    }else dialog->finish(false,"存储正忙，请稍后重试");
                },true,true);
            formatDialog->open();
        };
        connect(internalFormat,&QPushButton::clicked,this,[=]{confirm("internal","机内照片卷");});
        connect(sdFormat,&QPushButton::clicked,this,[=]{confirm("sd","SD 卡");});
        QList<QWidget*> result{overview};
        const auto trailing=[](QPushButton *button,const QString &label){
            auto *line=new QHBoxLayout(button);
            line->setContentsMargins(20,0,24,0);line->addStretch();
            auto *hint=details(label);
            hint->setAttribute(Qt::WA_TransparentForMouseEvents);
            line->addWidget(hint);
            return hint;
        };
        if(openRemote){
            auto *manage=action("管理远程存储");
            connect(manage,&QPushButton::clicked,manage,std::move(openRemote));
            trailing(manage,"›");result<<manage;
        }
        result<<section("设备维护",{internalFormat,sdFormat,storageFeedback});
        return result;
    }
    QList<QWidget*> systemSections(){
        using namespace TouchSettings;
        internalLogs=action("导出到机内照片卷");sdLogs=action("导出到 SD 卡");
        const auto exportLogs=[this](QString key){
            const bool started=storageAction&&storageAction("export-logs",key);
            logFeedback->setText(started?"正在导出系统日志…":"存储正忙，请稍后重试");
            logFailure->setError({});
            logMark->setState(started?StatusMark::Loading:StatusMark::Failure);
        };
        connect(internalLogs,&QPushButton::clicked,this,[=]{exportLogs("internal");});
        connect(sdLogs,&QPushButton::clicked,this,[=]{exportLogs("sd");});
        packages=new TouchList;
        packages->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        packages->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        packages->setObjectName("updatePackageList");
        packages->setSelectionMode(QAbstractItemView::NoSelection);
        packages->setSpacing(5);
        packages->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        packages->hide();
        connect(packages,&QListWidget::itemClicked,this,[this](QListWidgetItem *item){
            if(acquireUpdate&&releaseUpdate){
                auto *dialog=new SoftwareUpdateDialog(owner,item->data(Qt::UserRole).toString(),acquireUpdate,releaseUpdate,updateVerifyHelper,updateSystemdRunner);
                dialog->open();
            }
        });
        scanPackages=action("查找更新包");UpdateUI::cta(scanPackages);scanPackages->setObjectName("updateScan");scanPackages->setEnabled(false);
        connect(scanPackages,&QPushButton::clicked,this,[this]{
            if(scanningUpdateMedia)return;
            scanGeneration=mediaGeneration;scanningUpdateMedia=true;packages->clear();packages->hide();
            const bool started=storageAction&&storageAction("update-packages",{});
            if(!started)scanningUpdateMedia=false;
            updateFeedback->setText(started?"正在读取 SD 卡…":"存储正忙，请稍后重试");
            updatesFailure->setError({});
            updatesMark->setState(started?StatusMark::Loading:StatusMark::Failure);
            if(started)scanPackages->setEnabled(false);
        });
        updateFeedback=details("将 .bin 放入 SD 卡根目录或 updates 目录，再读取更新包");
        auto *pageStack=new CurrentPageStack;
        auto *pages=pageStack->pages();
        auto *index=new QWidget;
        auto *list=new QVBoxLayout(index);
        list->setContentsMargins(0,0,0,0);
        list->setSpacing(14);
        pages->addWidget(index);
        const auto navigate=[pages](QWidget *page){
            for(auto *parent=pages->parentWidget();parent;parent=parent->parentWidget()){
                if(parent->property("settingsTouchScroll").toBool()){
                    static_cast<QScrollArea*>(parent)->verticalScrollBar()->setValue(0);
                    break;
                }
            }
            switchPage(pages,page);
        };
        const auto addPage=[pages,list,index,navigate](QString title,QWidget *contents,std::function<void()> onOpen={}){
            auto *entry=action(title+"     ›");
            list->addWidget(entry);
            auto *body=new QWidget;
            auto *layout=new QVBoxLayout(body);
            layout->setContentsMargins(0,0,0,0);
            auto *back=action("‹ 返回系统");
            back->setFixedWidth(205);
            if(title=="软件更新"){back->setObjectName("updateBack");back->setMinimumHeight(76);}
            auto *pageHeading=new QLabel(title);
            pageHeading->setObjectName("moduleTitle");
            auto *header=new QHBoxLayout;
            header->setSpacing(24);
            header->addWidget(back);
            header->addWidget(pageHeading,1);
            layout->addLayout(header);
            layout->addWidget(contents);
            layout->addStretch();
            pages->addWidget(body);
            connect(entry,&QPushButton::clicked,body,[=]{if(onOpen)onOpen();navigate(body);});
            connect(back,&QPushButton::clicked,index,[=]{navigate(index);});
        };
        addPage("关于本机",aboutPage(),[this]{startAboutProbe();});
        auto *clock=details();
        auto *editTime=new TouchAction("手动设置时间");
        sizeAction(editTime);
        connect(editTime,&QPushButton::clicked,this,[this]{openSystemTime();});
        const auto refreshClock=[clock]{if(clock->isVisible())clock->setText(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));};
        auto *clockTimer=new QTimer(clock);
        connect(clockTimer,&QTimer::timeout,clock,refreshClock);
        clockTimer->start(1000);
        auto *netTimeValue=new QCheckBox("联网时自动同步",owner);netTimeValue->hide();
        auto *netTime=new Switch(netTimeValue,Switch::Interaction::Request);
        netTime->setObjectName("networkTimeSync");
        netTime->setEnabled(false);
        auto *syncRetry=action("重新读取时间同步状态");syncRetry->hide();
        auto *syncError=details();syncError->setTextFormat(Qt::PlainText);syncError->setWordWrap(true);syncError->hide();
        const auto requestTime=[this,netTime,syncError,syncRetry](bool write){
            if(netTime->property("busy").toBool())return;
            netTime->setProperty("busy",true);netTime->setEnabled(false);syncError->hide();syncRetry->hide();
            auto *proc=new QProcess(netTime);
            const bool target=!netTime->isChecked();
            const auto done=[netTime,syncError,syncRetry,proc,write,target](bool started){
                if(proc->property("handled").toBool())return;
                proc->setProperty("handled",true);
                auto obj=QJsonDocument::fromJson(proc->readAllStandardOutput()).object();
                const bool ok=started&&proc->exitStatus()==QProcess::NormalExit&&proc->exitCode()==0
                    &&obj["enabled"].isBool()&&(!write||obj["enabled"].toBool()==target);
                if(ok)netTime->reflect(obj["enabled"].toBool());
                else{syncError->setText(obj["error"].toString("未能读取或切换时间同步设置"));syncError->show();syncRetry->show();}
                netTime->setProperty("busy",false);netTime->setEnabled(ok);proc->deleteLater();
            };
            connect(proc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),netTime,[done](int,QProcess::ExitStatus){done(true);});
            connect(proc,&QProcess::errorOccurred,netTime,[done](QProcess::ProcessError e){if(e==QProcess::FailedToStart)done(false);});
            proc->start("python3",{settingsHelperPath(),write?"auto-time-set":"auto-time-status"});
            if(write)proc->write(QJsonDocument(QJsonObject{{"enabled",target}}).toJson(QJsonDocument::Compact));
            proc->closeWriteChannel();
            QTimer::singleShot(30000,proc,[proc]{if(proc->state()!=QProcess::NotRunning)proc->kill();});
        };
        connect(netTime,&QCheckBox::clicked,this,[requestTime]{requestTime(true);});
        connect(syncRetry,&QPushButton::clicked,this,[requestTime]{requestTime(false);});
        addPage("日期与时间",section("系统时钟",{row("当前时间",clock),row("联网时自动同步",netTime),syncError,syncRetry,editTime}),[clock,requestTime]{
            requestTime(false);
            clock->setText(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));
        });
        updatesFailure=new FailureDisclosure;
        auto *updatePage=new QWidget;updatePage->setObjectName("updateHubContents");
        auto *updateLayout=new QVBoxLayout(updatePage);
        updateLayout->setContentsMargins(0,0,0,0);updateLayout->setSpacing(12);
        auto *activeVersion=UpdateUI::label("正在读取…","updateActiveVersion");
        updateLayout->setSpacing(18);
        updateLayout->addWidget(UpdateUI::row(UpdateUI::Chip,"当前运行版本",activeVersion));
        updateFeedback->setObjectName("updateFeedback");updateFeedback->setMinimumWidth(0);
        updateFeedback->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        updateLayout->addWidget(UpdateUI::row(UpdateUI::SD,"从 SD 卡更新",updateFeedback,scanPackages,"updateSdSurface"));
        updatesMark=new StatusMark;
        static_cast<QHBoxLayout*>(updateFeedback->parentWidget()->layout())->insertWidget(2,updatesMark);
        updateLayout->addWidget(updatesFailure);
        updateLayout->addWidget(packages);
        auto *rollback=new RollbackPanel([this]{return acquireUpdate&&releaseUpdate&&acquireUpdate();},
            [this]{if(releaseUpdate)releaseUpdate();},updatePage,rollbackHostEntry,
            [activeVersion](QString value){activeVersion->setText(value.isEmpty()?QStringLiteral("无法读取"):value);});
        updateLayout->addWidget(rollback);
        addPage("软件更新",updatePage,[rollback]{rollback->refresh();});
        logFeedback=details();
        logFailure=new FailureDisclosure;
        addPage("系统日志",section("导出当前启动日志",{internalLogs,sdLogs,feedbackRow("状态",logFeedback,&logMark),logFailure}));
        auto *reset=action("恢复出厂设置");
        reset->setProperty("destructive",true);
        list->addWidget(section("重置",{reset}));
        connect(reset,&QPushButton::clicked,this,[this]{
            auto *dialog=new OperationDialog(owner,"恢复出厂设置",
                "将重置拍摄、显示、声音、存储偏好和电池电压校准（恢复 1×）。照片、相机校准和已保存的网络会保留。",
                "恢复设置",[this](OperationDialog *dialog){
                    dialog->loading("正在恢复默认设置…");
                    const auto blocked=resetReadiness?resetReadiness():QString("重置服务暂不可用");
                    if(!blocked.isEmpty()){dialog->finish(false,blocked);return;}
                    auto *proc=new QProcess(dialog);
                    connect(proc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),dialog,
                            [this,proc,dialog](int code,QProcess::ExitStatus status){
                        const auto obj=QJsonDocument::fromJson(proc->readAllStandardOutput()).object();
                        if(status!=QProcess::NormalExit||code!=0||!obj.value("reset").toBool()){
                            dialog->finish(false,obj.value("error").toString("无法重建电池电源配置；未重置其他偏好。"));return;
                        }
                        const auto err=resetPreferences?resetPreferences():QString("重置服务暂不可用");
                        dialog->finish(err.isEmpty(),err.isEmpty()?"设置已恢复，点按完成后重新启动应用。":
                            QString("电池配置已重置；其他设置未全部完成：")+err);
                        if(err.isEmpty()&&restartApplication)connect(dialog,&QDialog::finished,this,restartApplication);
                    });
                    connect(proc,&QProcess::errorOccurred,dialog,[dialog](QProcess::ProcessError error){
                        if(error==QProcess::FailedToStart)dialog->finish(false,"无法启动电池配置服务。");
                    });
                    proc->start("python3",{qEnvironmentVariable("PHASEONE_BATTERY_HELPER",
                        QCoreApplication::applicationDirPath()+"/../share/tools/battery_adc.py"),"--factory-reset-device-power"});
                });
            dialog->open();
        });
        list->addStretch();
        return {pageStack};
    }
    QWidget *developerToggle() {
        auto *check=new QCheckBox("系统监控浮窗",owner);
        check->hide();
        check->setChecked(prefs.value("developerMode",false).toBool());
        connect(check,&QCheckBox::toggled,this,[this](bool enabled){
            prefs.setValue("developerMode",enabled);
            overlay->setVisible(enabled);
            if(enabled){overlay->raise();sample.invalidate();}
        });
        return new TouchSettings::Switch(check);
    }
    QWidget *voltageCalibrationSection() {
        using namespace TouchSettings;
        rawVoltage=details("—");
        correctedVoltage=details("—");
        voltageFactor=details("—");
        calibrationStatus=details("等待有效的电池读数");
        calibrationButton=action("校准电池电压");
        calibrationButton->setObjectName("settingsAction");
        calibrationButton->setEnabled(false);
        connect(calibrationButton,&QPushButton::clicked,this,[this]{openVoltageCalibration();});
        return section("电池电压校准",{row("原始 ADC",rawVoltage),row("校准后电压",correctedVoltage),
            row("显示校准系数",voltageFactor),row("校准状态",calibrationStatus),calibrationButton});
    }
    void selected(const QString &title) {
        wirelessEntryRefresh.stop();
        if(title=="无线"){
            // Leave the click path free to paint the destination pane before
            // starting the helper or updating the network controls.
            wirelessEntryRefresh.start(190);
        }
        // System navigation must not synchronously probe hardware or start a duplicate reader.
    }
    void backStatus(const QJsonObject &device,bool connected) {
        const auto info=device["back_info"].toObject();
        setAbout("back",connected?part(device,"model"):QString("未连接"));
        setAbout("back_serial",connected?part(device,"serial"):QString("—"));
        setAbout("firmware",connected?part(info,"firmware_version"):QString("—"));
        setAbout("fpga",connected?part(info,"fpga_version"):QString("—"));
        setAbout("boot",connected?part(info,"boot_version"):QString("—"));
        setAbout("cpld",connected?part(info,"cpld_version"):QString("—"));
        setAbout("pavr",connected?part(info,"pavr_version"):QString("—"));
        setAbout("uavr",connected?info["uavr_version"].toString(part(info,"uifc_version")):QString("—"));
        setAbout("tgen",connected?part(info,"tgen_version"):QString("—"));
        setAbout("exposures",connected?value(info["lifetime_captures"]," 张"):QString("—"));
    }
    void observe(const QJsonObject &b,const QString &power,bool screenAwake){
        if(battery!=b){battery=b;updateVoltageCalibration();}
        board["firewire_power"]=power;
        if(overlay->isVisible()&&screenAwake&&(!sample.isValid()||sample.elapsed()>=2000)){
            if(monitor.state()==QProcess::NotRunning){
                monitor.start("python3",{qEnvironmentVariable("PHASEONE_SETTINGS_HELPER",
                    QCoreApplication::applicationDirPath()+"/../share/tools/settings-service.py"),"telemetry"});
                sample.start();
            }
        }
    }
    void storageStatus(const QJsonObject &data,bool idle,bool canScanUpdates) {
        if(!internalCapacity.primary)return;
        const auto in=data["internal"].toObject(),sd=data["sd"].toObject();
        setAbout("usable",gigabytes(in["free_bytes"]));
        const auto present=[this](const QJsonObject &volume,CapacityCard &view){
            const auto total=volume["total_bytes"].toDouble(),free=volume["free_bytes"].toDouble();
            const bool ready=volume["ready"].toBool();
            const bool measured=ready&&volume["free_bytes"].isDouble()&&total>0&&free>=0&&free<=total;
            const auto primary=volume.isEmpty()?QString("正在读取…"):
                ready?(measured?"剩余 "+gigabytes(volume["free_bytes"]):QString("已挂载")):
                volume["present"].toBool()?QString("未挂载"):QString("未检测到");
            const auto detail=measured?"总容量 "+gigabytes(volume["total_bytes"]):
                ready?QString("容量暂不可用"):volume.isEmpty()?QString("容量稍后显示"):QString("无可用容量");
            const auto value=measured?qRound(free/total*1000):0;
            if(view.primary->text()!=primary){if(foregroundChanged)foregroundChanged(view.primary);view.primary->setText(primary);}
            if(view.detail->text()!=detail){if(foregroundChanged)foregroundChanged(view.detail);view.detail->setText(detail);}
            if(view.bar->value()!=value||view.bar->isEnabled()!=measured){
                if(foregroundChanged)foregroundChanged(view.bar);
                view.bar->setEnabled(measured);view.bar->setValue(value);
            }
        };
        present(in,internalCapacity);present(sd,sdCapacity);
        internalFormat->setEnabled(idle&&in["ready"].toBool());
        sdFormat->setEnabled(idle&&sd["present"].toBool());
        internalLogs->setEnabled(idle&&in["ready"].toBool());
        sdLogs->setEnabled(idle&&sd["ready"].toBool());
        const bool ready=sd["ready"].toBool();
        const QString id=sd["device_id"].toString();
        const bool changed=(ready!=updateCardReady||id!=sdIdentity);
        if(changed){++mediaGeneration;sdIdentity=id;packages->clear();packages->hide();updatesFailure->setError({});updatesMark->setState(TouchSettings::StatusMark::Idle);}
        scanPackages->setVisible(ready);
        scanPackages->setEnabled(canScanUpdates&&ready&&!scanningUpdateMedia);
        if(ready&&changed)updateFeedback->setText("从根目录或 updates 文件夹查找 .bin");
        updateCardReady=ready;
        if(!ready){
            packages->clear();packages->hide();updatesFailure->setError({});
            updatesMark->setState(TouchSettings::StatusMark::Idle);
            updateFeedback->setText(sd["present"].toBool()?"等待 SD 卡挂载":"插入含 .bin 更新包的 SD 卡");
        }
    }
    void storageResult(const QString &command,const QJsonObject &data) {
        if(command=="format-medium"){
            if(foregroundChanged)foregroundChanged(storageFeedback);
            const bool ok=!data.contains("error");
            storageFeedback->setText(ok?"格式化完成":"格式化失败");storageFeedback->show();
            if(formatDialog)formatDialog->finish(ok,data["error"].toString(storageFeedback->text()));
        }
        if(command=="export-logs"){
            if(foregroundChanged)foregroundChanged(logFeedback);
            const bool failed=data.contains("error");
            const auto path=DisplayPaths::file(data["log_path"].toString());
            logFeedback->setText(failed?"日志导出失败":path.isEmpty()?"日志已导出":"日志已导出\n"+path);
            logFailure->setError(data["error"].toString());
            logMark->setState(failed?TouchSettings::StatusMark::Failure:TouchSettings::StatusMark::Success);
        }
        if(command=="update-packages"){
            scanningUpdateMedia=false;
            const auto reported=data["sd"].toObject();
            const bool changed=data.contains("sd")&&(!reported["ready"].toBool()||reported["device_id"].toString()!=sdIdentity);
            if(!updateCardReady||scanGeneration!=mediaGeneration||changed){
                packages->clear();packages->hide();updatesMark->setState(TouchSettings::StatusMark::Idle);
                return;
            }
            if(foregroundChanged)foregroundChanged(updateFeedback);
            packages->clear();
            const bool light=TouchSettings::lightTheme(owner);
            packages->setStyleSheet(QString("QListWidget{background:transparent;border:0} "
                "QListWidget::item{color:transparent} QFrame#updateCard{border-radius:16px;background:%1;border:1px solid %2}")
                .arg(light?"#f2f4f7":"#2b3037",light?"#d8dfe7":"#424a54"));
            for(const auto &entry:data["packages"].toArray()){
                const auto v=entry.toObject();
                const auto date=QDateTime::fromString(v["built_at"].toString(),Qt::ISODate);
                const auto version=v["release"].toString();
                const auto name=part(v,"name");
                const auto title=date.isValid()?version+"　·　"+date.toLocalTime().toString("yyyy-MM-dd HH:mm:ss"):
                    (v["invalid_header"].toBool()?QString("包头无法识别"):QString("旧版更新包 · 无构建时间"));
                const auto file=name+"　·　"+value(v["size_bytes"]," MB",1e6,1);
                const bool latest=v["latest"].toBool();
                auto *item=new QListWidgetItem(title+"\n"+file,packages);
                item->setData(Qt::AccessibleTextRole,latest?title+" 最新构建 "+file:item->text());
                item->setData(Qt::UserRole,v["path"].toString());
                item->setSizeHint(QSize(0,110));
                auto *card=new QFrame;
                card->setObjectName("updateCard");
                card->setAttribute(Qt::WA_TransparentForMouseEvents);
                auto *row=new QHBoxLayout(card);
                row->setContentsMargins(20,8,20,8);row->setSpacing(16);
                auto *dot=new QLabel("●");
                dot->setStyleSheet(QString("color:%1;font-size:26px")
                    .arg(latest?(light?"#0865ae":"#79bfff"):(light?"#727e8c":"#a6b2bf")));
                row->addWidget(dot);
                auto *stack=new QVBoxLayout;
                stack->setSpacing(2);
                auto *heading=new QLabel(title);heading->setTextFormat(Qt::PlainText);heading->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);heading->setMinimumWidth(0);heading->setToolTip(title);stack->addWidget(heading);
                auto *caption=new QLabel(file);caption->setTextFormat(Qt::PlainText);caption->setObjectName("panelNote");
                caption->setMinimumWidth(0);caption->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
                stack->addWidget(caption);row->addLayout(stack,1);
                auto *badge=new QLabel(latest?"最新构建　›":"›");
                badge->setStyleSheet(QString("color:%1").arg(light?"#0865ae":"#79bfff"));
                row->addWidget(badge);
                packages->setItemWidget(item,card);
            }
            packages->setFixedHeight(qMin(packages->count(),4)*120+4);
            packages->setVisible(packages->count()>0);
            const bool failed=data.contains("error");
            updateFeedback->setText(failed?"读取更新包失败":packages->count()
                ?QString("找到 %1 个更新包 · 点选校验完整性").arg(packages->count()):"没有找到更新包");
            updatesFailure->setError(data["error"].toString());
            updatesMark->setState(failed?TouchSettings::StatusMark::Failure:TouchSettings::StatusMark::Idle);
        }
    }
};
