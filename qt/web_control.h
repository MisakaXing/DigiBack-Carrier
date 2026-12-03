#pragma once

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QTimer>
#include <functional>

class WebControl final : public QObject {
    QProcess service;
    QString program;
    QString pin;
    std::function<QJsonObject(const QJsonObject &)> handle;

    void start() {
        if(service.state()==QProcess::NotRunning)service.start("python3",{"-B",program});
    }
    void respond() {
        while(service.canReadLine()){
            const auto command=QJsonDocument::fromJson(service.readLine()).object();
            if(!command["id"].isDouble()||!command["request"].isObject())continue;
            const QJsonObject response{{"id",command["id"]},{"result",handle(command["request"].toObject())}};
            service.write(QJsonDocument(response).toJson(QJsonDocument::Compact)+'\n');
        }
    }
public:
    WebControl(QObject *parent,std::function<QJsonObject(const QJsonObject &)> callback)
        :QObject(parent),handle(std::move(callback)){
        program=qEnvironmentVariable("PHASEONE_WEB_HELPER",QCoreApplication::applicationDirPath()+"/../share/tools/web-control.py");
        if(!QFileInfo::exists(program))return;
        pin=QString("%1").arg(QRandomGenerator::system()->bounded(1000000),6,10,QChar('0'));
        connect(&service,&QProcess::started,this,[this]{service.write(pin.toLatin1()+'\n');});
        connect(&service,&QProcess::readyReadStandardOutput,this,[this]{respond();});
        service.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        const auto retry=[this]{QTimer::singleShot(4000,this,[this]{start();});};
        connect(&service,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,retry);
        connect(&service,&QProcess::errorOccurred,this,[retry](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)retry();
        });
        start();
    }
    ~WebControl() override {
        service.disconnect(this);
        if(service.state()!=QProcess::NotRunning){
            service.terminate();
            if(!service.waitForFinished(700)){service.kill();service.waitForFinished(700);}
        }
    }
    QString pairingCode() const {return pin;}
};
