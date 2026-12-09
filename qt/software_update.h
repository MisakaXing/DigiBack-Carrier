#pragma once
#include "operation_feedback.h"
#include "settings_widgets.h"
#include "update_presentation.h"
#include <QDateTime>

class SoftwareUpdateDialog final : public TouchSettings::CardDialog {
    QProcess process;
    QLabel *message,*versionTitle,*verdict;
    TouchSettings::StatusMark *mark;
    QPushButton *install,*cancel;
    QString filename,helper,digest,runner;
    bool launching=false;
    std::function<bool()> acquire;
    std::function<void()> release;

    void fitAfterChange(){
        // QScrollArea keeps the native sheet at its preflight size. Recompute
        // after newly-visible release text is laid out, not before style polish.
        QTimer::singleShot(0,this,[this]{body->invalidate();body->activate();
            auto *card=body->parentWidget();const auto hint=sizeHint();
            const int h=body->hasHeightForWidth()?body->heightForWidth(qMax(1,card->width())):0;
            const int cap=parentWidget()?parentWidget()->height()-44:1080;
            resize(hint.width(),qBound(280,qMax(hint.height(),h+10),qMax(280,cap)));});
    }
    void finish(bool ok){
        fitAfterChange();
        const auto result=QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        if(launching){
            launching=false;release();
            mark->setState(ok?TouchSettings::StatusMark::Success:TouchSettings::StatusMark::Failure);
            message->setText(ok?"更新包已安装并通过启动检查":QString("更新未完成，请检查更新包后重试。\n%1")
                .arg(QString::fromUtf8(process.readAllStandardError()).trimmed().left(400)));
            cancel->setEnabled(true);cancel->setText("关闭");install->hide();return;
        }
        digest=result["sha256"].toString();
        if(!ok||!QRegularExpression("^[a-f0-9]{64}$").match(digest).hasMatch()||result["release"].toString().isEmpty()||!result["active"].isBool()){
            mark->setState(TouchSettings::StatusMark::Failure);
            message->setText(result["error"].toString("无法验证更新包"));return;
        }
        mark->setState(TouchSettings::StatusMark::Success);
        const auto version=result["release"].toString();
        versionTitle->setText(version);versionTitle->show();
        if(result["active"].toBool()){message->setText("当前已运行 "+version);return;}
        verdict->setText("更新包已通过兼容性与完整性检查");verdict->show();
        message->setText("安装期间应用会重启。\n请勿关机或拔出 SD 卡。");
        install->setEnabled(true);
    }
    void startInstall(){
        if(launching||digest.isEmpty()||process.state()!=QProcess::NotRunning)return;
        if(!acquire()){fitAfterChange();mark->setState(TouchSettings::StatusMark::Failure);message->setText("请先结束拍摄、保存或 USB 共享，再安装更新。");return;}
        launching=true;install->setEnabled(false);cancel->setEnabled(false);
        verdict->hide();mark->setState(TouchSettings::StatusMark::Loading);
        message->setText("正在启动安装与校验。应用会重启，请勿关机或拔卡。");
        process.start(runner,{"--collect","--wait","--unit=phaseone-software-update",
            "--property=RuntimeDirectory=phaseone-software-update","--property=UMask=0077",
            "--setenv=DISPLAY="+qEnvironmentVariable("DISPLAY",":0"),
            "--setenv=XAUTHORITY="+qEnvironmentVariable("XAUTHORITY","/var/run/lightdm/root/:0"),
            "--setenv=LANG=zh_CN.UTF-8","--setenv=XDG_RUNTIME_DIR=/run/user/0",
            "/usr/bin/systemd-inhibit","--what=handle-power-key","--mode=block",
            "--who=DigiBack","--why=正在更新软件","/usr/bin/python3","-B",helper,"apply-sd",filename,digest});
    }
public:
    SoftwareUpdateDialog(QWidget *parent,QString path,std::function<bool()> begin,std::function<void()> end,
                         QString verifyHelper={},QString systemdRunner="/usr/bin/systemd-run")
        :CardDialog(parent,"安装软件更新",980),filename(path),helper(verifyHelper),runner(systemdRunner),acquire(begin),release(end){
        setAttribute(Qt::WA_DeleteOnClose);
        if(helper.isEmpty())helper=QFileInfo(QCoreApplication::applicationDirPath()+"/../share/tools/software_update.py").canonicalFilePath();
        setObjectName("updateInstallSheet");setProperty("albumDialog",true);
        auto *heading=findChild<QLabel*>("cardHeading");heading->setAlignment(Qt::AlignCenter);
        mark=new TouchSettings::StatusMark(this,72);body->insertWidget(0,mark,0,Qt::AlignHCenter);
        versionTitle=UpdateUI::label({},"updateTarget");versionTitle->setAlignment(Qt::AlignCenter);body->addWidget(versionTitle);versionTitle->hide();
        verdict=UpdateUI::label({},"updateVerified");verdict->setAlignment(Qt::AlignCenter);body->addWidget(verdict);verdict->hide();
        body->addSpacing(16);
        mark->setState(TouchSettings::StatusMark::Loading);
        message=new QLabel("正在校验 "+QFileInfo(path).fileName()+"…");
        message->setMinimumHeight(84);message->setObjectName("updateSheetBody");message->setTextFormat(Qt::PlainText);message->setWordWrap(true);body->addWidget(message);
        auto *buttons=new QHBoxLayout;
        cancel=new TouchAction("取消");install=new TouchAction("安装更新");
        for(auto *b:{cancel,install}){TouchSettings::sizeAction(b);buttons->addWidget(b);}
        cancel->setProperty("dialogCancel",true);install->setObjectName("updateInstall");cancel->setAutoDefault(false);install->setAutoDefault(false);cancel->setFocus();
        install->setProperty("dialogPrimary",true);install->setEnabled(false);body->addLayout(buttons);
        connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
        connect(install,&QPushButton::clicked,this,[this]{startInstall();});
        connect(&process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int code,QProcess::ExitStatus state){finish(code==0&&state==QProcess::NormalExit);});
        connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)finish(false);
        });
        process.start("/usr/bin/python3",{"-B",helper,"verify-sd",filename});
    }
    void reject()override{if(!launching)QDialog::reject();}
    void closeEvent(QCloseEvent *e)override{if(launching)e->ignore();else CardDialog::closeEvent(e);}
    ~SoftwareUpdateDialog()override{
        process.disconnect(this);
        if(process.state()!=QProcess::NotRunning){process.kill();process.waitForFinished(1000);}
    }
};

// Preview remains bound to the two exact releases the host returned. The protected
// helper rechecks both under its transaction lock immediately before mutation.
class RollbackSheet final:public TouchSettings::CardDialog{
    QLabel *message,*warning;
    TouchSettings::StatusMark *mark;
    QWidget *summary,*glyph;
    QPushButton *cancel,*go;
    bool busy=false,complete=false;
public:
    RollbackSheet(QWidget *parent,const QString &from,const QString &to,std::function<void(RollbackSheet*)> apply)
      :CardDialog(parent,"回滚软件",parent&&parent->width()<=1400?960:1180){
        const bool compact=parent&&parent->width()<=1400;
        setObjectName("rollbackSheet");setProperty("albumDialog",true);setAttribute(Qt::WA_DeleteOnClose);
        setProperty("rollbackCompact",compact);
        body->setContentsMargins(compact?32:44,compact?26:38,compact?32:44,compact?30:42);
        body->setSpacing(compact?16:22);
        auto *heading=findChild<QLabel*>("cardHeading");body->removeWidget(heading);
        heading->setObjectName("rollbackHeading");
        auto *header=new QHBoxLayout;header->setSpacing(22);
        glyph=new UpdateUI::Glyph(UpdateUI::Undo,false,compact?62:75);header->addWidget(glyph);
        mark=new TouchSettings::StatusMark(this,compact?62:75);header->addWidget(mark);
        header->addWidget(heading,1);body->addLayout(header);
        auto *box=new QWidget;summary=box;
        auto *pair=new QHBoxLayout(box);pair->setContentsMargins(0,0,0,0);pair->setSpacing(15);
        const auto version=[pair,compact](QString label,QString id,bool target){
            auto *card=new QFrame;card->setObjectName(target?"rollbackTargetCard":"rollbackCurrentCard");
            auto *col=new QVBoxLayout(card);col->setContentsMargins(compact?20:24,compact?16:20,compact?20:24,compact?16:20);col->setSpacing(6);
            col->addWidget(UpdateUI::label(label,target?"rollbackTargetCaption":"rollbackCaption"));
            col->addWidget(UpdateUI::label(id,target?"rollbackToVersion":"rollbackFromVersion"));
            pair->addWidget(card,1);
        };
        version("当前版本",from,false);
        auto *arrow=new QLabel(QStringLiteral("→"));arrow->setObjectName("rollbackArrow");arrow->setAlignment(Qt::AlignCenter);arrow->setFixedWidth(46);pair->addWidget(arrow);
        version("回滚到",to,true);body->addWidget(box);
        message=UpdateUI::label("照片和设置将保留。","updateSheetBody");body->addWidget(message);
        warning=UpdateUI::label("回滚成功后，这份回滚包将不可再用。","rollbackWarning");body->addWidget(warning);
        auto *copy=new QVBoxLayout;copy->setSpacing(5);
        body->removeWidget(message);body->removeWidget(warning);
        for(auto *line:{message,warning}){line->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);copy->addWidget(line);}
        body->addLayout(copy);
        auto *actions=new QHBoxLayout;actions->setSpacing(20);cancel=new TouchAction("取消");go=new TouchAction("确认回滚");
        for(auto *b:{cancel,go}){TouchSettings::sizeAction(b,compact?94:110);b->setAutoDefault(false);actions->addWidget(b,1);}
        cancel->setObjectName("cancelRollback");cancel->setProperty("dialogCancel",true);cancel->setFocus();go->setObjectName("confirmRollback");go->setProperty("dialogPrimary",true);
        body->addSpacing(compact?5:8);body->addLayout(actions);
        connect(cancel,&QPushButton::clicked,this,&QDialog::reject);connect(go,&QPushButton::clicked,this,[this,apply]{
            if(complete){accept();return;}if(!busy)apply(this);
        });
    }
    QSize sizeHint()const override{
        auto hint=CardDialog::sizeHint();
        const int cap=parentWidget()?qMax(280,parentWidget()->height()-44):1036;
        const int height=body->heightForWidth(hint.width()-2);
        if(height>0)hint.setHeight(qMin(height+4,cap));
        return hint;
    }
    void defer(){glyph->hide();mark->setState(TouchSettings::StatusMark::Failure);
        message->setText("当前暂不便回滚。请结束拍摄、保存或 USB 共享，或稍候再点确认。");
        go->setProperty("rollbackDeferred",true);adjustSize();}
    void loading(QString note){go->setProperty("rollbackDeferred",false);busy=true;glyph->hide();mark->setState(TouchSettings::StatusMark::Loading);
        warning->hide();message->setText(note);go->hide();cancel->hide();}
    void finish(bool ok,QString note){busy=false;complete=true;glyph->hide();warning->hide();
        mark->setState(ok?TouchSettings::StatusMark::Success:TouchSettings::StatusMark::Failure);
        message->setText(note);go->setText("完成");go->show();cancel->hide();adjustSize();}
    void reject()override{if(!busy)QDialog::reject();}
    void closeEvent(QCloseEvent *e)override{if(busy)e->ignore();else CardDialog::closeEvent(e);}
};

// The rollback slot belongs to the host updater, not the running viewer or the SD card.
class RollbackPanel final : public QWidget {
    QLabel *status;
    QPushButton *button,*retry;
    std::function<void(QString)> reportActive;
    QProcess job;
    QString active, previous, entry;
    std::function<bool()> acquire;
    std::function<void()> release;
    QPointer<RollbackSheet> confirmation;
    bool executing=false;
    void done(bool ok){
        const auto raw=job.readAllStandardOutput();
        const auto error=QString::fromUtf8(job.readAllStandardError()).trimmed().right(280);
        const auto obj=QJsonDocument::fromJson(raw).object();
        if(executing){
            executing=false;release();
            if(confirmation)confirmation->finish(ok,ok?QStringLiteral("已完成回滚"):QStringLiteral("回滚未完成。")+error);
            refresh();return;
        }
        active=obj["active"].toString();previous=obj["previous"].toString();
        const bool valid=ok&&!active.isEmpty()&&(obj["previous"].isNull()||!previous.isEmpty())&&obj.contains("previous");
        if(reportActive)reportActive(valid?active:QString());
        retry->setVisible(!valid);
        if(!valid){previous.clear();status->setText("无法核验回滚包。"+error);}
        else status->setText(previous.isEmpty()?QStringLiteral("无回滚包可用"):previous);
        button->setEnabled(valid&&!previous.isEmpty());button->setVisible(valid&&!previous.isEmpty());
    }
public:
    RollbackPanel(std::function<bool()> begin,std::function<void()> end,QWidget *parent=nullptr,
                  QString hostEntry="/opt/phaseone/update-v2/entry.py",std::function<void(QString)> onActive={})
        :QWidget(parent),reportActive(std::move(onActive)),entry(std::move(hostEntry)),acquire(std::move(begin)),release(std::move(end)){
        auto *box=new QVBoxLayout(this);box->setContentsMargins(0,0,0,0);
        status=UpdateUI::label({},"rollbackStatus");
        button=new TouchAction("查看回滚");button->setObjectName("rollbackAction");UpdateUI::cta(button);button->hide();
        retry=new TouchAction("重新核验");retry->setObjectName("rollbackRetry");UpdateUI::cta(retry);retry->hide();
        auto *actions=new QWidget;auto *buttons=new QVBoxLayout(actions);buttons->setContentsMargins(0,0,0,0);
        buttons->setSpacing(0);buttons->addWidget(button);buttons->addWidget(retry);
        box->addWidget(UpdateUI::row(UpdateUI::Undo,"上一版本",status,actions));
        connect(retry,&QPushButton::clicked,this,[this]{refresh();});
        connect(&job,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
            [this](int code,QProcess::ExitStatus exit){done(code==0&&exit==QProcess::NormalExit);});
        connect(&job,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){if(e==QProcess::FailedToStart)done(false);});
        connect(button,&QPushButton::clicked,this,[this]{
            if(previous.isEmpty()||executing||confirmation)return;
            const auto from=active,to=previous;
            confirmation=new RollbackSheet(window(),from,to,
                [this,from,to](RollbackSheet *d){
                    if(executing)return;
                    if(!acquire()){d->defer();return;}
                    executing=true;button->setEnabled(false);d->loading("正在回滚并检查软件，请勿关机…");
                    job.start("/usr/bin/python3",{"-I","-B",entry,"apply-rollback",from,to});
                });
            // Production nests the themed Shell inside the unstyled Viewer.
            // Keep the Viewer as the owner for modality/geometry, but explicitly
            // inherit presentation from the Shell that actually opened this sheet.
            confirmation->setProperty("lightTheme",TouchSettings::lightTheme(this));
            for(auto *source=static_cast<QWidget*>(this);source;source=source->parentWidget()){
                if(source->property("lightTheme").isValid()&&!source->styleSheet().isEmpty()){
                    confirmation->setStyleSheet(source->styleSheet());
                    break;
                }
            }
            confirmation->open();
        });
    }
    void refresh(){
        if(executing||job.state()!=QProcess::NotRunning)return;
        retry->hide();button->hide();previous.clear();status->setText("正在核验回滚版本…");
        job.start("/usr/bin/python3",{"-I","-B",entry,"rollback-info"});
    }
    ~RollbackPanel() override {job.disconnect(this);if(confirmation)delete confirmation.data();}
};
