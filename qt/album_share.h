#pragma once

#include "operation_feedback.h"
#include "option_wheel.h"
#include "settings_widgets.h"
#include "touch_action.h"
#include "settings_list.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <algorithm>

class AlbumShare final : public QObject {
#ifdef PHASEONE_ALBUM_SHARE_FIXTURE
    friend struct AlbumShareFixture;
#endif
    QProcess process;
    QPointer<TouchSettings::OperationDialog> operation;
    QPointer<QDialog> download;
    QByteArray input;
    QWidget *owner;
    QString action,remoteOrigin;
    QJsonObject result;
    std::function<void()> filesChanged;
    bool jobRunning=false,cancelSend=false;
    quint64 sendGeneration=0;
    QElapsedTimer sendClock;
    QJsonObject pendingMeter;
    bool meterScheduled=false;
    void showMeter(){
        meterScheduled=false;
        if(!operation||pendingMeter.isEmpty()||cancelSend)return;
        const auto row=pendingMeter;pendingMeter={};
        operation->transfer(qint64(row["sent_bytes"].toDouble()),qint64(row["total_bytes"].toDouble()),
                            qint64(row["bytes_per_second"].toDouble()));
    }

    static QString tool(){
        return qEnvironmentVariable("PHASEONE_SHARE_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/album-share.py");
    }
    static QPushButton *control(const QString &title){
        auto *button=new TouchAction(title);
        TouchSettings::sizeAction(button,100);
        return button;
    }
    static QProcess *request(QObject *context,const QString &action,const QJsonObject &data,
                        std::function<void(QJsonObject)> completed){
        auto *job=new QProcess(qApp);
        const QPointer<QObject> lifetime(context);
        auto *deadline=new QTimer(job);
        deadline->setSingleShot(true);
        const auto finish=[job,deadline,lifetime,completed=std::move(completed)](QJsonObject result){
            if(job->property("requestComplete").toBool())return;
            job->setProperty("requestComplete",true);
            deadline->stop();
            if(job->state()!=QProcess::NotRunning){
                QObject::connect(job,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),job,&QObject::deleteLater);
                job->kill();
            }else job->deleteLater();
            if(result.isEmpty())result["error"]="共享服务返回异常";
            if(lifetime)completed(std::move(result));
        };
        QObject::connect(job,&QProcess::errorOccurred,job,[finish](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)finish({{"error","共享服务暂不可用"}});
        });
        QObject::connect(job,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),job,
            [job,finish](int code,QProcess::ExitStatus status){
                auto reply=QJsonDocument::fromJson(job->readAllStandardOutput()).object();
                if((status!=QProcess::NormalExit||code!=0)&&!reply.contains("error"))
                    reply={{"error","共享服务中断，请重试"}};
                finish(std::move(reply));
            });
        QObject::connect(deadline,&QTimer::timeout,job,[finish,action]{
            finish({{"error",action=="remote-probe"?"探测超时，临时探测文件的清理状态未知":"远程存储操作超时，请检查网络后重试"}});
        });
        deadline->start(action=="remote-probe"?7000:(action=="remote-browse"||action=="remote-mkdir"||action=="remote-conflicts")?15000:5000);
        job->start("python3",{tool(),action});
        job->write(QJsonDocument(data).toJson(QJsonDocument::Compact));
        job->closeWriteChannel();
        return job;
    }
public:
    static QPixmap qrImage(const QJsonArray &rows){
        const int count=rows.size();
        if(count<21||count>177)return {};
        QImage image((count+8)*6,(count+8)*6,QImage::Format_RGB32);
        image.fill(Qt::white);
        QPainter painter(&image);
        for(int y=0;y<count;++y){
            const auto row=rows[y].toString();
            for(int x=0;x<qMin(count,int(row.size()));++x)
                if(row[x]=='1')painter.fillRect((x+4)*6,(y+4)*6,6,6,Qt::black);
        }
        painter.end();
        return QPixmap::fromImage(image);
    }
private:
    static void styleSharePage(QDialog &dialog){
        const bool light=TouchSettings::lightTheme(dialog.parentWidget());
        dialog.setStyleSheet(dialog.styleSheet()+QStringLiteral(
            "QFrame#shareSource{background:%1;border:1px solid %2;border-radius:22px;}"
            "QFrame#shareStep{background:%3;border:1px solid %2;border-radius:22px;}"
            "QLabel#shareSourceText,QLabel#shareStepTitle{color:%4;font-weight:650;background:transparent;}"
            "QLabel#shareFieldName,QLabel#shareRouteSubtitle{color:%5;background:transparent;}"
            "QPushButton#shareRoute{text-align:left;padding:0 24px;border-radius:20px;}"
            "QPushButton#shareRoute[minor=true]{background:transparent;}"
            "QPushButton#shareRoute[described=true]{padding-bottom:30px;}"
        ).arg(light?"#e7f1ff":"#203954",light?"#c9d6e6":"#435161",light?"#edf2f7":"#303a47",
              light?"#18212b":"#f2f4f6",light?"#536577":"#b8c8d7"));
    }
    static QWidget *shareStep(const QString &title,const QJsonArray &matrix,int size,
                             const QList<QPair<QString,QString>> &fields,bool links){
        auto *card=new QFrame;
        card->setObjectName("shareStep");
        auto *layout=new QVBoxLayout(card);
        layout->setContentsMargins(22,16,22,16);
        layout->setSpacing(10);
        auto *heading=new QLabel(title,card);
        heading->setObjectName("shareStepTitle");
        layout->addWidget(heading);
        auto *code=new QLabel(card);
        code->setObjectName(links?"shareDownloadQr":"shareWifiQr");
        code->setFixedSize(size,size);
        code->setAlignment(Qt::AlignCenter);
        code->setAccessibleName(title+"二维码");
        const auto pixmap=qrImage(matrix);
        if(!pixmap.isNull()){
            const int modules=matrix.size()+8;
            const int pixels=modules*qMax(1,size/modules);
            code->setPixmap(pixmap.scaled(pixels,pixels,Qt::KeepAspectRatio,Qt::FastTransformation));
        }
        layout->addWidget(code,0,Qt::AlignHCenter);
        for(const auto &pair:fields){
            auto *label=new QLabel(pair.first,card);
            label->setObjectName("shareFieldName");
            auto *value=new QLabel(pair.second,card);
            value->setObjectName(links?"shareLink":"shareFieldValue");
            value->setTextFormat(Qt::PlainText);
            value->setTextInteractionFlags(Qt::TextSelectableByMouse);
            value->setWordWrap(true);
            auto *field=new QHBoxLayout;
            field->setSpacing(12);
            label->setWordWrap(false);
            field->addWidget(label,0,Qt::AlignTop);field->addWidget(value,1,Qt::AlignTop);
            layout->addLayout(field);
        }
        layout->addStretch();
        return card;
    }
    void ready(const QJsonObject &data){
        if(!operation||download)return;
        auto *dialog=new TouchSettings::CardDialog(owner,"发送到智能设备",1320);
        dialog->setProperty("albumDialog",true);
        styleSharePage(*dialog);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::ApplicationModal);
        download=dialog;
        auto *hint=new QLabel("先加入本机热点，再扫码或输入地址下载。");
        hint->setObjectName("panelNote");
        hint->setWordWrap(true);
        dialog->body->addWidget(hint);
        auto *columns=new QHBoxLayout;
        columns->setSpacing(18);
        const int qrSize=owner->height()<850?184:qBound(190,owner->width()/6,280);
        columns->addWidget(shareStep("1. 加入热点",data["wifi_qr"].toArray(),qrSize,
            {{"热点名称",data["ssid"].toString()},{"热点密码",data["password"].toString()}},false),1);
        columns->addWidget(shareStep("2. 下载照片",data["qr"].toArray(),qrSize,
            {{"下载地址",data["url"].toString()},{"备用地址",data["ip_url"].toString()}},true),1);
        dialog->body->addLayout(columns);
        auto *stop=control("结束共享");
        stop->setProperty("dialogCancel",true);
        connect(stop,&QPushButton::clicked,dialog,&QDialog::accept);
        auto *footer=new QHBoxLayout;footer->addWidget(stop);dialog->pinActions(footer);
        connect(dialog,&QDialog::finished,this,[this]{
            download.clear();
            if(jobRunning)process.terminate();
        });
        operation->accept();
        operation.clear();
        dialog->open();
    }
    void consume(){
        input+=process.readAllStandardOutput();
        int end=0;
        while((end=input.indexOf('\n'))>=0){
            const auto row=QJsonDocument::fromJson(input.left(end)).object();
            input.remove(0,end+1);
            if(row.isEmpty())continue;
            if(action=="remote-send"&&row["event"].toString()=="transfer"){
                if(!row["sent_bytes"].isDouble()||!row["total_bytes"].isDouble()||!row["bytes_per_second"].isDouble())continue;
                pendingMeter=row;
                if(!meterScheduled){
                    meterScheduled=true;
                    const auto token=sendGeneration;
                    QTimer::singleShot(int(qMax<qint64>(0,200-sendClock.elapsed())),this,[this,token]{
                        if(token==sendGeneration&&jobRunning)showMeter();
                    });
                }
                continue;
            }
            result=row;
            if(row["ready"].toBool())ready(row);
        }
    }
    void finished(bool ok){
        if(!jobRunning)return;
        consume();
        jobRunning=false;
        if(download){auto *dialog=download.data();download.clear();dialog->accept();}
        QString message=result.value("error").toString(ok?(action=="delete"?"照片已删除":"操作完成"):"照片操作未能完成");
        if(action=="remote-send"){
            const int files=result["files"].toInt(-1);
            const bool hasReceipt=files>=0&&result["folder"].isString();
            ok=ok&&!result.contains("error")&&hasReceipt&&files>0;
            const QString folder=result["folder"].toString();
            QString receipt=hasReceipt?QString("已发送 %1 个文件至 %2%3").arg(files).arg(remoteOrigin,folder):QString();
            const QString why=result.value("error").toString("未收到有效的传输完成回执，请检查目的地。");
            if(ok&&operation){
                operation->setTransferDestination(remoteOrigin+folder);
                message=QString("已发送 %1 个文件").arg(files);
            }else message=ok?receipt:(receipt.isEmpty()?why:why+"\n"+receipt);
        }
        if(action=="remote-send"&&operation){
            if(cancelSend && !ok)message="已取消发送。已完成的文件会保留，请检查目标文件夹。";
            const auto panel=operation;
            if(!pendingMeter.isEmpty()){
                const auto sample=pendingMeter;pendingMeter={};
                QTimer::singleShot(int(qMax<qint64>(0,200-sendClock.elapsed())),panel,[panel,sample]{
                    if(panel)panel->transfer(qint64(sample["sent_bytes"].toDouble()),qint64(sample["total_bytes"].toDouble()),
                                             qint64(sample["bytes_per_second"].toDouble()));
                });
            }
            // Even a very small file has three discernible states. Never mark
            // a byte counter as success: only a validated helper receipt can do that.
            QTimer::singleShot(int(qMax<qint64>(150,420-sendClock.elapsed())),panel,[panel,ok,message]{
                if(panel)panel->finish(ok,message);
            });
        }else if(operation)operation->finish(ok,message);
        else if(!ok){
            auto *message=new TouchSettings::OperationDialog(owner,"共享已中断",{}, {},{},false);
            message->setProperty("albumDialog",true);
            message->finish(false,result.value("error").toString("传输服务意外退出"));
            message->open();
        }
        if(ok&&(action=="move"||action=="delete")&&filesChanged)filesChanged();
    }
    void launch(const QString &op,const QString &title,const QString &confirmLabel,
                const QString &description,const QJsonObject &data){
        if(jobRunning)return;
        const bool deleting=op=="delete";
        operation=new TouchSettings::OperationDialog(owner,title,description,confirmLabel,
            [this,op,data,deleting](TouchSettings::OperationDialog *dialog){
                if(jobRunning)return;
                dialog->loading(op=="remote-send"?"准备发送中":deleting?"正在删除照片…":"正在处理照片…");
                if(op=="remote-send"){
                    sendClock.start();++sendGeneration;pendingMeter={};meterScheduled=false;cancelSend=false;
                    dialog->allowTransferCancel([this]{
                        if(!jobRunning||action!="remote-send")return;
                        cancelSend=true;process.terminate();
                        const auto token=sendGeneration;
                        QTimer::singleShot(5000,this,[this,token]{
                            if(jobRunning&&token==sendGeneration&&action=="remote-send"&&cancelSend)process.kill();
                        });
                    });
                }
                action=op;result={};input.clear();jobRunning=true;
                process.start("python3",{tool(),op});
                process.write(QJsonDocument(data).toJson(QJsonDocument::Compact));
                process.closeWriteChannel();
            },deleting,deleting,op=="remote-send"?1024:760,op=="remote-send",
            QString("已选 %1 张照片%2").arg(data["selected"].toArray().size())
                .arg(data["raw"].toBool()?"，包含 RAW":""));
        operation->setProperty("albumDialog",true);
        operation->open();
    }
public:
    explicit AlbumShare(QWidget *parent):QObject(parent),owner(parent){
        connect(&process,&QProcess::readyReadStandardOutput,this,[this]{consume();});
        connect(&process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
            [this](int code,QProcess::ExitStatus how){finished(code==0&&how==QProcess::NormalExit);});
        connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)finished(false);
        });
    }
    bool busy()const{return jobRunning;}
    ~AlbumShare() override{
        process.disconnect(this);
        if(jobRunning){process.terminate();if(!process.waitForFinished(1500))process.kill();}
    }
#include "remote_storage_ui.inc"
    void removePhotos(const QJsonArray &selection,const QString &medium,std::function<void()> onRemoved){
        if(selection.isEmpty()||jobRunning)return;
        filesChanged=std::move(onRemoved);
        launch("delete",QString("删除 %1 张照片？").arg(selection.size()),"按住删除",
            "所选照片的 JPEG 和 RAW 将永久删除。按住红色按钮 2 秒确认。",
            {{"selected",selection},{"medium",medium}});
    }
    void choose(const QJsonArray &selection,const QString &medium,std::function<void()> onMove){
        if(selection.isEmpty()||jobRunning)return;
        filesChanged=std::move(onMove);
        using namespace TouchSettings;
        const bool compact=owner->height()<850;
        CardDialog dialog(owner,QString("共享 %1 张照片").arg(selection.size()),compact?980:1280);
        dialog.setProperty("albumDialog",true);styleSharePage(dialog);
        const bool hasRaw=std::any_of(selection.begin(),selection.end(),[](const QJsonValue &item){
            return !item.toObject()["raw"].toString().isEmpty();
        });
        auto *raw=new QCheckBox("包含 RAW",&dialog);raw->hide();
        auto *toggle=new Switch(raw);toggle->setEnabled(hasRaw);
        auto *source=new QFrame;source->setObjectName("shareSource");
        auto *sourceRow=new QHBoxLayout(source);sourceRow->setContentsMargins(20,4,16,4);
        auto *mediumLabel=new QLabel(medium=="internal"?"机内存储":"SD 卡");
        mediumLabel->setObjectName("shareSourceText");sourceRow->addWidget(mediumLabel,1);
        sourceRow->addWidget(row("包含 RAW",toggle));dialog.body->addWidget(source);
        QString route;
        const auto add=[&](const QString &title,const QString &mode,const QString &caption=QString()){
            auto *button=control(title);button->setObjectName("shareRoute");
            button->setProperty("minor",caption.isEmpty());button->setProperty("described",!caption.isEmpty());
            sizeAction(button,caption.isEmpty()?(compact?60:74):(compact?80:96));
            if(!caption.isEmpty()){
                auto *text=new QLabel(caption,button);text->setObjectName("shareRouteSubtitle");
                text->setAttribute(Qt::WA_TransparentForMouseEvents);text->setAttribute(Qt::WA_AcceptTouchEvents,false);
                auto *binding=new QVBoxLayout(button);binding->setContentsMargins(24,0,24,9);
                binding->addStretch();binding->addWidget(text);
            }
            connect(button,&QPushButton::clicked,&dialog,[&,mode]{route=mode;dialog.accept();});
            dialog.body->addWidget(button);
        };
        add("发送到智能设备","smart","手机或电脑扫码下载");
        add("发送到远程存储","remote-send","选择已保存的服务器和目录");
        add(medium=="internal"?"移动到 SD 卡":"移动到机内存储","move");
        auto *back=control("取消");sizeAction(back,compact?66:80);
        auto *footer=new QHBoxLayout;footer->addWidget(back);dialog.pinActions(footer);
        connect(back,&QPushButton::clicked,&dialog,&QDialog::reject);
        if(dialog.exec()!=QDialog::Accepted)return;
        QJsonObject data{{"selected",selection},{"medium",medium},{"raw",raw->isChecked()}};
        if(route=="smart"){
            launch(route,"发送到智能设备","开启热点","若 Wi-Fi 已开启，将断开 Wi-Fi 并开启本机热点。其他设备可扫码下载所选照片。",data);
        }else if(route=="move"){
            launch(route,"移动照片","移动",medium=="internal"?
                "将整张照片连同已有的 RAW 和 JPEG 移动到 SD 卡。":
                "将整张照片连同已有的 RAW 和 JPEG 移动到机内存储。",data);
        }else if(route=="remote-send"){
            remoteStorage(data);
        }
    }
};
