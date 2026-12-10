#pragma once

#include "diagnostic_touch_test.h"
#include "operation_feedback.h"
#include "settings_widgets.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QDateTime>
#include <QProcess>
#include <QScreen>
#include <QWindow>

class DisplayPatterns final : public QDialog {
    const QList<QColor> colors{Qt::red,Qt::green,Qt::blue,Qt::white,Qt::black,QColor("#808080")};
    QLabel *step;
    int index=0;
    bool touchDown=false,mouseDown=false;
    void showStep(){
        step->setText(QString("%1 / %2  ·  轻点切换").arg(index+1).arg(colors.size()));
        update();
    }
    void advance(){
        if(++index==colors.size())accept();
        else showStep();
    }
public:
    explicit DisplayPatterns(QWidget *parent):QDialog(parent,Qt::Dialog|Qt::FramelessWindowHint){
        setWindowTitle("屏幕色卡");
        setAttribute(Qt::WA_AcceptTouchEvents);
        setModal(true);
        const bool compact=parent&&parent->height()<850;
        auto *layout=new QGridLayout(this);
        const int margin=compact?26:32;
        layout->setContentsMargins(margin,margin,margin,margin);
        layout->setColumnStretch(1,1);layout->setRowStretch(1,1);
        step=new QLabel(this);
        step->setObjectName("displayPatternStep");
        step->setAttribute(Qt::WA_TransparentForMouseEvents);
        step->setStyleSheet(QString("color:white;background:#20252a;border-radius:22px;padding:14px 24px;font-size:%1px;font-weight:650;")
            .arg(compact?28:32));
        layout->addWidget(step,0,0,Qt::AlignLeft|Qt::AlignTop);
        auto *exit=new TouchAction("退出色卡",this);
        exit->setObjectName("displayPatternExit");
        exit->setAutoDefault(false);
        exit->setMinimumSize(compact?200:232,compact?88:96);
        exit->setStyleSheet(QString("QPushButton{color:white;background:#20252a;border:2px solid transparent;border-radius:24px;font-size:%1px;font-weight:650;}"
                            "QPushButton:pressed{background:#41434c;} QPushButton:focus{border-color:#8dc7ff;}")
                            .arg(compact?29:32));
        connect(exit,&QPushButton::clicked,this,&QDialog::reject);
        layout->addWidget(exit,2,2,Qt::AlignRight|Qt::AlignBottom);
        showStep();
    }
    void present(){presentDiagnosticFullscreen(this);}
protected:
    void paintEvent(QPaintEvent*)override{QPainter painter(this);painter.fillRect(rect(),colors.at(qMin(index,int(colors.size())-1)));}
    void mousePressEvent(QMouseEvent *event)override{
        mouseDown=event->button()==Qt::LeftButton;
        event->accept();
    }
    void mouseReleaseEvent(QMouseEvent *event)override{
        if(event->button()!=Qt::LeftButton||!mouseDown)return;
        mouseDown=false;
        advance();
    }
    void keyPressEvent(QKeyEvent *event)override{
        if(event->key()==Qt::Key_Space||event->key()==Qt::Key_Return){
            if(!event->isAutoRepeat())advance();
        }
        else QDialog::keyPressEvent(event);
    }
    bool event(QEvent *event)override{
        switch(event->type()){
        case QEvent::TouchBegin:
            touchDown=true;
            break;
        case QEvent::TouchUpdate:
            break;
        case QEvent::TouchEnd:
        case QEvent::TouchCancel:{
            const bool change=touchDown&&event->type()==QEvent::TouchEnd;
            touchDown=false;
            if(change)advance();
            break;
        }
        default:
            return QDialog::event(event);
        }
        event->accept();
        return true;
    }
};

class BoardSelfTest final : public TouchSettings::CardDialog {
    enum Stage { Prepare, Automatic, Display, Touch, Charger, Buzzer, Key, Camera, Results };
    Stage stage=Prepare;
    QLabel *heading,*message,*summary;
    QProgressBar *progress;
    TouchSettings::StatusMark *mark;
    QVBoxLayout *content;
    QHBoxLayout *actions;
    QPointer<QPushButton> begin,yes;
    QPointer<QPushButton> saveReport,finishResult;
    QCheckBox *sd,*back,*hdmi;
    QTimer interval,deadline;
    QElapsedTimer cameraWait,reportWait;
    QProcess helper;
    QByteArray pending;
    QString task,cli;
    QString error;
    QString startedAt,finishedAt;
    bool reportSaved=false;
    QString savedReportPath;
    QJsonObject readiness,charger;
    QJsonArray results,inventory,boardPlan;
    QPointer<DisplayPatterns> patterns;
    QPointer<DiagnosticTouchTest> touchTest;
    bool ending=false,heldCapture=false,sdSelected=false,backSelected=false,hdmiSelected=false;
    bool framePreview=false;
    std::function<void(bool)> hold;
    std::function<bool()> idle;
    std::function<void()> enableBack;
    QVariantAnimation reveal;
    QGraphicsOpacityEffect *headingFade,*messageFade;

    static QString helperPath(){
        return qEnvironmentVariable("PHASEONE_DIAGNOSTICS_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/board-diagnostics.py");
    }
    QPushButton *action(const QString &text,std::function<void()> callback,bool primary=false){
        auto *button=new TouchAction(text);
        TouchSettings::sizeAction(button,100);
        if(primary)button->setProperty("dialogPrimary",true);
        connect(button,&QPushButton::clicked,button,[callback]{callback();});
        button->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        actions->addWidget(button,1);
        return button;
    }
    void showStage(Stage next,const QString &title,const QString &detail,TouchSettings::StatusMark::State state){
        stage=next;
        interval.stop();
        for(auto *section:QList<QLayout*>{actions,content}){
            while(auto *item=section->takeAt(0)){
                if(auto *widget=item->widget()){widget->hide();widget->deleteLater();}
                delete item;
            }
        }
        yes.clear();
        begin.clear();
        progress->setValue(int(next));
        heading->setText(title);message->setText(DisplayPaths::text(detail));summary->clear();
        mark->setState(state);
        reveal.stop();reveal.setDuration(TouchMotion::duration(230));reveal.start();
        place();
    }
    void place(){
        const auto available=parentWidget()->size();
        resize(sizeHint());
        move(parentWidget()->mapToGlobal(QPoint((available.width()-width())/2,(available.height()-height())/2)));
    }
    void addResult(const QString &name,const QString &status,const QString &detail,QJsonObject evidence={}){
        const bool external=evidence.value("group")=="external"||stage==Camera||name.startsWith("SD 卡")||name=="HDMI / DDC"||name=="后背";
        const auto group=external?QString("external"):evidence["group"].toString(stage==Automatic?"board":"manual");
        evidence.remove("event");
        evidence["name"]=name;evidence["status"]=status;evidence["detail"]=detail;evidence["group"]=group;
        if(!evidence.contains("measured_at"))evidence["measured_at"]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        results.append(evidence);
        if(stage==Automatic||stage==Camera)summary->setText(name+" · "+label(status));
    }
    static QString label(const QString &status){
        return status=="pass"?"通过":status=="fail"?"异常":"已跳过";
    }
    void call(const QString &name,QStringList parameters={},const QByteArray &input={}){
        if(helper.state()!=QProcess::NotRunning)return;
        task=name;error.clear();pending.clear();
        helper.start("python3",QStringList{helperPath(),name}+parameters);
        if(!input.isEmpty()){helper.write(input);helper.closeWriteChannel();}
        deadline.start(name=="capture"?150000:name=="board"?45000:name=="save-report"?25000:6000);
    }
    void applyReadiness(){
        if(stage!=Prepare||!begin)return;
        const bool needsSd=sd->isChecked()&&!readiness["sd_ready"].toBool();
        const bool needsBack=back->isChecked()&&!readiness["back_present"].toBool();
        QStringList waiting;
        if(needsSd)waiting<< (readiness["sd_present"].toBool()?"等待 SD 卡挂载":"插入 SD 卡");
        if(needsBack)waiting<<"接上已供电的后背";
        if(hdmi->isChecked()&&!readiness["hdmi_present"].toBool())waiting<<"接上 HDMI 显示器";
        begin->setEnabled(waiting.isEmpty());
        message->setText(waiting.isEmpty()?"已就绪。测试照片使用内存临时区。":"请"+waiting.join("、")+"。");
    }
    void consume(bool final=false){
        pending+=helper.readAllStandardOutput();
        while(pending.contains('\n')||(final&&!pending.isEmpty())){
            const int end=pending.indexOf('\n');
            const auto row=QJsonDocument::fromJson(end<0?pending:pending.left(end)).object();
            pending.remove(0,end<0?pending.size():end+1);
            const auto event=row["event"].toString();
            if(event=="error")error=DisplayPaths::text(row["detail"].toString());
            else if(event=="ready"){readiness=row;applyReadiness();}
            else if(event=="plan")boardPlan=row["names"].toArray();
            else if(event=="inventory")inventory=row["devices"].toArray();
            else if(event=="result")addResult(row["name"].toString(),row["status"].toString(),row["detail"].toString(),row);
            else if(event=="report-saved"&&task=="save-report"){
                reportSaved=true;
                savedReportPath=DisplayPaths::file(row["path"].toString());
            }
            else if(event=="charger"&&stage==Charger){
                charger=row;summary->setText(DisplayPaths::text(row["detail"].toString()));
                if(yes)yes->setEnabled(row["connected"].toBool());
                mark->setState(row["connected"].toBool()?(row["ok"].toBool()?TouchSettings::StatusMark::Success:TouchSettings::StatusMark::Failure):TouchSettings::StatusMark::Loading);
            }else if(event=="beep"&&stage==Buzzer){if(yes)yes->setEnabled(true);}
            else if(event=="armed"&&stage==Camera){
                message->setText(QString("ISO %1 已预位。请对着明亮场景拍一张。").arg(row["iso"].toInt()));
            }else if(event=="receiving"&&stage==Camera)message->setText("正在接收 RAW 并检查包序与长度…");
            else if(event=="raw"&&stage==Camera)confirmRaw(row);
        }
    }
    void released(){
        if(heldCapture){heldCapture=false;if(hold)hold(false);}
        QDialog::reject();
    }
    void completed(bool ok){
        deadline.stop();consume(true);
        const auto name=task;
        task.clear();
        if(ending){released();return;}
        if(!ok&&error.isEmpty())error="检测进程未能完成";
        if(name=="save-report"){
            const bool saved=ok&&reportSaved;
            const auto failure=error.isEmpty()?QString("未收到保存确认"):error;
            const auto shown=savedReportPath.isEmpty()?DisplayPaths::internalLabel+"/Test_Results":savedReportPath;
            QTimer::singleShot(qMax(0,320-int(reportWait.elapsed())),this,[this,saved,failure,shown]{
                mark->setState(saved?TouchSettings::StatusMark::Success:TouchSettings::StatusMark::Failure);
                summary->setText(saved?"已保存到\n"+shown:"保存报告失败 · "+failure);
                if(saveReport)saveReport->setEnabled(!saved);
                if(finishResult)finishResult->setEnabled(true);
            });
        }else if(name=="board"){
            if(!ok)addResult("板载扫描","fail",error);
            QTimer::singleShot(300,this,[this]{if(stage==Automatic)displayStep();});
        }else if(name=="capture"&&!framePreview&&stage==Camera){
            addResult("RAW 接收与包完整性","fail",error);
            message->setText("本次拍摄未通过，可查看检测详情。");
            summary->setText(error);
            mark->setState(TouchSettings::StatusMark::Failure);
            action("查看结果",[this]{resultsStep();},true);
        }else if(!ok&&(name=="ready"||name=="charger"||name=="beep")){
            if(name=="ready"&&stage==Prepare&&(sd->isChecked()||back->isChecked()||hdmi->isChecked()))message->setText(error);
            if(name=="charger"&&stage==Charger){charger={{"detail",error}};if(yes)yes->setEnabled(false);summary->setText(error);}
            if(name=="beep"&&stage==Buzzer){summary->setText(error);mark->setState(TouchSettings::StatusMark::Failure);}
        }
    }
    void automatic(){
        if(stage!=Prepare||!begin||!begin->isEnabled())return;
        if(helper.state()!=QProcess::NotRunning){
            interval.stop();QTimer::singleShot(200,this,[this]{automatic();});
            return;
        }
        startedAt=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        sdSelected=sd->isChecked();backSelected=back->isChecked();hdmiSelected=hdmi->isChecked();
        showStage(Automatic,"正在检查硬件","读取总线与设备状态，校验照片卷读写。",TouchSettings::StatusMark::Loading);
        heldCapture=true;if(hold)hold(true);
        action("取消自检",[this]{reject();});
        cameraWait.start();
        interval.start(250);
    }
    void scanBoard(){
        QStringList args{QCoreApplication::applicationFilePath()};
        if(sdSelected)args<<"--sd";
        if(hdmiSelected)args<<"--hdmi";
        interval.stop();
        call("board",args);
    }
    void displayStep(){
        showStage(Display,"显示屏","打开全屏色卡。每个颜色轻点一下继续，最后确认画面是否正常。",TouchSettings::StatusMark::Idle);
        action("开始色卡",[this]{
            if(patterns)return;
            patterns=new DisplayPatterns(this);patterns->setAttribute(Qt::WA_DeleteOnClose);
            connect(patterns,&QDialog::finished,this,[this](int result){
                patterns.clear();
                if(result==QDialog::Accepted&&yes)yes->setEnabled(true);
            });
            patterns->present();
        },true);
        yes=action("画面正常",[this]{addResult("屏幕色卡","pass","红、绿、蓝、白、黑、灰人工确认");touchStep();});
        yes->setEnabled(false);
        action("画面有异常",[this]{addResult("屏幕色卡","fail","用户观察到显示异常");touchStep();});
        action("取消自检",[this]{reject();});
    }
    void touchStep(){
        showStage(Touch,"触摸屏","进入全屏，依次划过两条对角线，再沿四周划一圈。",TouchSettings::StatusMark::Idle);
        action("开始触摸测试",[this]{
            if(touchTest)return;
            touchTest=new DiagnosticTouchTest(this);
            touchTest->setAttribute(Qt::WA_DeleteOnClose);
            connect(touchTest,&QDialog::finished,this,[this](int result){
                const int sampled=touchTest?touchTest->sampledCells():0;
                const int bridged=touchTest?touchTest->bridgedCells():0;
                touchTest.clear();
                if(result==QDialog::Accepted){
                    addResult("触摸轨迹","pass",QString("两条对角线和四条边均已覆盖（直接采样 %1 格，连续轨迹补齐 %2 格）").arg(sampled).arg(bridged));
                    chargerStep();
                }
            });
            touchTest->present();
        },true);
        action("无法完成",[this]{addResult("触摸轨迹","fail","部分区域未收到触摸或用户报告故障");chargerStep();});
        action("取消自检",[this]{reject();});
    }
    void recordUnconfirmedProtocol(){
        addResult("CH224A 协议识别","skip",charger["protocol"].toString("本次未取得读数"),
                  {{"measurements",charger["measurements"].toObject()["CH224A"]}});
    }
    void chargerStep(){
        showStage(Charger,"充电与协议","插入充电器，观察输入、充电状态和 PD／QC 协议。",TouchSettings::StatusMark::Loading);
        charger={};
        yes=action("确认并继续",[this]{
            addResult("充电输入",charger["ok"].toBool()?"pass":"fail",charger["detail"].toString(),charger);
            addResult("CH224A 协议识别",charger["pd_ok"].toBool()?"pass":"fail",charger["protocol"].toString(),{{"measurements",charger["measurements"].toObject()["CH224A"]}});
            buzzerStep();
        },true);
        yes->setEnabled(false);
        action("无法充电",[this]{addResult("充电输入","fail","用户未能完成充电输入验证",charger);recordUnconfirmedProtocol();buzzerStep();});
        action("跳过充电测试",[this]{addResult("充电输入","skip","用户跳过",charger);recordUnconfirmedProtocol();buzzerStep();});
        interval.start(1100);call("charger");
    }
    void buzzerStep(){
        showStage(Buzzer,"蜂鸣器","点按播放后，请确认是否听到两声短鸣。",TouchSettings::StatusMark::Idle);
        action("播放提示音",[this]{mark->setState(TouchSettings::StatusMark::Loading);call("beep");},true);
        yes=action("听到了",[this]{addResult("蜂鸣器","pass","人工确认两声短鸣");keyStep();});
        yes->setEnabled(false);
        action("没有声音",[this]{addResult("蜂鸣器","fail","未听到提示音");keyStep();});
    }
    void keyStep(){
        showStage(Key,"电源键","轻按一下机身电源键，检测按下与松开事件。",TouchSettings::StatusMark::Loading);
        yes=action("继续",[this]{if(backSelected)cameraStep();else resultsStep();},true);
        yes->setEnabled(false);
        action("没有响应",[this]{addResult("电源键事件","fail","未观察到短按事件");if(backSelected)cameraStep();else resultsStep();});
    }
    void cameraStep(){
        showStage(Camera,"后背与 RAW","正在等正式接收退出。随后读取后背版本和机内校准，再预位单张。",TouchSettings::StatusMark::Loading);
        framePreview=false;
        cameraWait.start();
        interval.start(250);
        action("取消自检",[this]{reject();});
    }
    void confirmRaw(const QJsonObject &row){
        framePreview=true;
        showStage(Camera,"RAW 已接收",QString("%1 × %2 · %3 个图像包 · %4 MB")
            .arg(row["width"].toInt()).arg(row["height"].toInt()).arg(row["packets"].toInt())
            .arg(row["size"].toDouble()/1000000.,0,'f',1),TouchSettings::StatusMark::Success);
        const auto gray=QPixmap::fromImage(QImage::fromData(QByteArray::fromBase64(row["preview"].toString().toLatin1()),"JPEG"));
        if(!gray.isNull()){
            auto *preview=new QLabel;
            preview->setAlignment(Qt::AlignCenter);preview->setPixmap(gray.scaled(820,qMax(90,height()-440),Qt::KeepAspectRatio,Qt::SmoothTransformation));
            content->addWidget(preview,1);
        }
        const QString detail=message->text()+" · 包序、尺寸和像素检查通过";
        addResult("RAW 接收与包完整性","pass",detail,{{"measurements",row["measurements"]}});
        summary->setText("请确认内存中的灰度预览没有明显条纹或错位。");
        action("画面正常",[this]{addResult("RAW 图像检查","pass","人工确认");resultsStep();},true);
        action("画面有异常",[this]{addResult("RAW 图像检查","fail","用户观察到图像异常");resultsStep();});
    }
    void resultsStep(){
        QSet<QString> recorded;
        for(const auto &result:results)recorded.insert(result.toObject()["name"].toString());
        const auto missing=[&](const QString &name,const QString &group,const QString &reason){
            if(!recorded.contains(name)){recorded.insert(name);addResult(name,"skip",reason,{{"group",group}});}
        };
        for(const auto &name:boardPlan)missing(name.toString(),"board","板载扫描未完成");
        for(const auto &name:QStringList{"屏幕色卡","触摸轨迹","充电输入","CH224A 协议识别","蜂鸣器","电源键事件"})
            missing(name,"manual","前序步骤未完成");
        missing("SD 卡 / SDMMC0","external",sdSelected?"板载扫描未完成":"本次未选");
        missing("HDMI / DDC","external",hdmiSelected?"板载扫描未完成":"本次未选");
        for(const auto &name:QStringList{"后背型号与版本","机内校准数据","RAW 接收与包完整性","RAW 图像检查"})
            missing(name,"external",backSelected?"前序步骤未完成":"本次未选");
        finishedAt=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        int passed=0,failed=0,skipped=0;
        for(const auto &item:results){
            const auto status=item.toObject()["status"].toString();
            if(status=="pass")++passed;else if(status=="fail")++failed;else ++skipped;
        }
        showStage(Results,"自检完成",QString("%1 项通过 · %2 项异常 · %3 项跳过").arg(passed).arg(failed).arg(skipped),
                  failed?TouchSettings::StatusMark::Failure:TouchSettings::StatusMark::Success);
        auto *list=new SettingsScroll(nullptr,SettingsScroll::Input::Native);
        QScroller::grabGesture(list->viewport(),QScroller::TouchGesture);
        auto *rows=new QWidget;auto *layout=new QVBoxLayout(rows);layout->setContentsMargins(0,0,0,0);
        for(const auto &item:results){
            const auto row=item.toObject();
            const auto status=row["status"].toString();
            auto *text=new QLabel(row["name"].toString()+"   "+label(status)+"\n"+DisplayPaths::text(row["detail"].toString()));
            text->setTextFormat(Qt::PlainText);text->setWordWrap(true);text->setMinimumHeight(68);
            text->setStyleSheet(status=="fail"?"color:#e9505d":status=="pass"?"color:#2ba36b":"color:#8e8e93");
            layout->addWidget(text);
        }
        list->setWidget(rows);content->addWidget(list,1);
        saveReport=action("保存报告",[this]{
            if(helper.state()!=QProcess::NotRunning)return;
            reportSaved=false;
            savedReportPath.clear();
            saveReport->setEnabled(false);finishResult->setEnabled(false);
            summary->setText("正在保存 JSON 报告…");
            mark->setState(TouchSettings::StatusMark::Loading);
            reportWait.start();
            const QJsonObject report{{"started_at",startedAt},{"finished_at",finishedAt},{"results",results},
                {"devices",inventory},{"selected",QJsonObject{{"sd",sdSelected},{"hdmi",hdmiSelected},{"camera",backSelected}}},
                {"readiness",readiness}};
            call("save-report",{},QJsonDocument(report).toJson(QJsonDocument::Compact));
        });
        finishResult=action("完成",[this]{reject();},true);
    }
public:
    BoardSelfTest(QWidget *owner,QString command,std::function<void(bool)> holdCapture,std::function<bool()> workersIdle,
                  std::function<void()> turnOnBack={})
        :CardDialog(owner,"硬件自检",1500,false),cli(std::move(command)),hold(std::move(holdCapture)),
         idle(std::move(workersIdle)),enableBack(std::move(turnOnBack)){
        setProperty("boardSelfTest",true);
        setAttribute(Qt::WA_DeleteOnClose);
        heading=new QLabel("选择检测项目");heading->setObjectName("cardHeading");
        message=new QLabel;summary=new QLabel;
        for(auto *text:{message,summary}){text->setTextFormat(Qt::PlainText);text->setWordWrap(true);}
        progress=new QProgressBar;
        progress->setTextVisible(false);progress->setRange(0,8);progress->setFixedHeight(8);
        progress->setStyleSheet("QProgressBar{background:#737581;border:0;border-radius:4px}QProgressBar::chunk{background:#1687ff;border-radius:4px}");
        mark=new TouchSettings::StatusMark(this,72);
        body->addWidget(progress);body->addWidget(mark,0,Qt::AlignCenter);body->addWidget(heading);
        body->addWidget(message);body->addWidget(summary);
        content=new QVBoxLayout;content->setSpacing(12);body->addLayout(content,1);
        actions=new QHBoxLayout;actions->setSpacing(14);body->addLayout(actions);
        headingFade=new QGraphicsOpacityEffect(heading);heading->setGraphicsEffect(headingFade);
        messageFade=new QGraphicsOpacityEffect(message);message->setGraphicsEffect(messageFade);
        reveal.setStartValue(0.);reveal.setEndValue(1.);reveal.setDuration(230);
        connect(&reveal,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){
            headingFade->setOpacity(v.toReal());messageFade->setOpacity(v.toReal());
        });
        headingFade->setOpacity(1);messageFade->setOpacity(1);
        sd=new QCheckBox("检测 SD 卡",this);back=new QCheckBox("检测后背",this);
        hdmi=new QCheckBox("检测 HDMI",this);
        for(auto *source:{sd,back,hdmi}){
            source->hide();
            content->addWidget(TouchSettings::row(source->text(),new TouchSettings::Switch(source)));
            connect(source,&QCheckBox::toggled,this,[this]{applyReadiness();call("ready");});
        }
        begin=action("开始自检",[this]{automatic();},true);
        if(enableBack){
            auto *power=action("开启后背 12 V",[this]{if(back->isChecked())enableBack();});
            power->hide();
            connect(back,&QCheckBox::toggled,power,&QWidget::setVisible);
        }
        action("取消",[this]{reject();});applyReadiness();
        connect(&helper,&QProcess::readyReadStandardOutput,this,[this]{consume();});
        connect(&helper,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
            [this](int code,QProcess::ExitStatus exit){completed(code==0&&exit==QProcess::NormalExit);});
        connect(&helper,&QProcess::errorOccurred,this,[this](QProcess::ProcessError what){
            if(what==QProcess::FailedToStart){error="无法启动检测助手";completed(false);}
        });
        deadline.setSingleShot(true);
        connect(&deadline,&QTimer::timeout,this,[this]{
            error=task=="capture"?"等待后背或 RAW 超时":task=="save-report"?"生成报告超时":"检测超时";
            const qint64 processId=helper.processId();
            helper.terminate();
            QTimer::singleShot(7000,this,[this,processId]{if(processId&&helper.processId()==processId)helper.kill();});
        });
        connect(&interval,&QTimer::timeout,this,[this]{
            if(stage==Prepare){if(sd->isChecked()||back->isChecked()||hdmi->isChecked())call("ready");}
            else if(stage==Charger)call("charger");
            else if(stage==Automatic){
                if(!idle||idle())scanBoard();
                else if(cameraWait.elapsed()>20000){
                    interval.stop();addResult("板载扫描","fail","正式接收或保存未能在 20 秒内退出");resultsStep();
                }
            }
            else if(stage==Camera&&!framePreview){
                if(!idle||idle()){interval.stop();call("capture",{cli});}
                else if(cameraWait.elapsed()>20000){
                    interval.stop();addResult("后背测试","fail","正式接收未能在 20 秒内退出");resultsStep();
                }
            }
        });
        interval.start(850);
    }
    QSize sizeHint()const override{
        const auto available=parentWidget()->size();
        if(stage==Prepare){
            const int compact=qMax(585,CardDialog::sizeHint().height());
            return {qMin(1260,available.width()-48),qMin(compact,available.height()-48)};
        }
        return {qMin(1500,available.width()-48),available.height()-48};
    }
protected:
    void showEvent(QShowEvent *event)override{
        CardDialog::showEvent(event);
        place();
    }
public:
    ~BoardSelfTest()override{
        helper.disconnect(this);
        if(helper.state()!=QProcess::NotRunning){helper.terminate();if(!helper.waitForFinished(6000))helper.kill();}
        if(heldCapture&&hold)hold(false);
    }
    bool powerKey(){
        if(patterns&&patterns->isVisible()){patterns->reject();return true;}
        if(touchTest&&touchTest->isVisible()){touchTest->reject();return true;}
        if(stage!=Key||!yes||yes->isEnabled())return false;
        addResult("电源键事件","pass","收到 RK809 KEY_POWER 按下和松开");
        message->setText("已检测到一次电源键短按。");
        mark->setState(TouchSettings::StatusMark::Success);
        yes->setEnabled(true);return true;
    }
    void reject()override{
        if(ending||(stage==Results&&finishResult&&!finishResult->isEnabled()))return;
        interval.stop();
        if(helper.state()==QProcess::NotRunning){released();return;}
        ending=true;helper.terminate();
        QTimer::singleShot(7500,this,[this]{if(helper.state()!=QProcess::NotRunning)helper.kill();});
    }
};
