#pragma once
#include "operation_feedback.h"
#include <QDateTime>

class SoftwareUpdateDialog final : public TouchSettings::CardDialog {
    QProcess process;
    QLabel *message;
    QPushButton *install,*cancel;
    QString filename,helper,digest;
    bool launching=false;
    std::function<bool()> acquire;
    std::function<void()> release;

    void finish(bool ok){
        const auto result=QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        if(launching){
            launching=false;release();
            message->setText(ok?"更新完成":QString("更新未完成，请检查更新包后重试。\n%1")
                .arg(QString::fromUtf8(process.readAllStandardError()).trimmed().left(400)));
            cancel->setEnabled(true);cancel->setText("关闭");install->hide();return;
        }
        digest=result["sha256"].toString();
        if(!ok||digest.size()!=64){
            message->setText(result["error"].toString("无法验证更新包"));return;
        }
        const auto version=result["release"].toString();
        if(result["active"].toBool()){message->setText("当前已运行 "+version);return;}
        const auto built=QDateTime::fromString(result["built_at"].toString(),Qt::ISODate);
        const auto buildTime=built.isValid()?"\n构建时间 "+built.toLocalTime().toString("yyyy-MM-dd HH:mm:ss"):QString();
        message->setText(QString("版本 %1　·　%2 个文件%3\nSHA-256 完整性校验通过")
            .arg(version).arg(result["files"].toInt()).arg(buildTime));
        install->setEnabled(true);
    }
    void startInstall(){
        if(!acquire()){message->setText("请先结束拍摄、保存或 USB 共享，再安装更新。");return;}
        launching=true;install->setEnabled(false);cancel->setEnabled(false);
        message->setText("正在打开更新画面，请勿关机…");
        process.start("/usr/bin/systemd-run",{"--collect","--wait","--unit=phaseone-software-update",
            "--property=RuntimeDirectory=phaseone-software-update","--property=UMask=0077",
            "--setenv=DISPLAY="+qEnvironmentVariable("DISPLAY",":0"),
            "--setenv=XAUTHORITY="+qEnvironmentVariable("XAUTHORITY","/var/run/lightdm/root/:0"),
            "--setenv=LANG=zh_CN.UTF-8","--setenv=XDG_RUNTIME_DIR=/run/user/0",
            "/usr/bin/systemd-inhibit","--what=handle-power-key","--mode=block",
            "--who=DigiBack","--why=正在更新软件","/usr/bin/python3","-B",helper,"apply-sd",filename,digest});
    }
public:
    SoftwareUpdateDialog(QWidget *parent,QString path,std::function<bool()> begin,std::function<void()> end)
        :CardDialog(parent,"安装软件更新",900),filename(path),acquire(begin),release(end){
        setAttribute(Qt::WA_DeleteOnClose);
        helper=QFileInfo(QCoreApplication::applicationDirPath()+"/../share/tools/software_update.py").canonicalFilePath();
        message=new QLabel("正在校验 "+QFileInfo(path).fileName()+"…");
        message->setTextFormat(Qt::PlainText);message->setWordWrap(true);body->addWidget(message);
        auto *buttons=new QHBoxLayout;
        cancel=new TouchAction("取消");install=new TouchAction("安装更新");
        for(auto *b:{cancel,install}){TouchSettings::sizeAction(b);buttons->addWidget(b);}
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
    ~SoftwareUpdateDialog()override{
        process.disconnect(this);
        if(process.state()!=QProcess::NotRunning){process.kill();process.waitForFinished(1000);}
    }
};
