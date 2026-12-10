#pragma once

#include "operation_feedback.h"
#include "option_wheel.h"
#include "settings_widgets.h"
#include "touch_action.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <algorithm>

class AlbumShare final : public QObject {
    QProcess process;
    QPointer<TouchSettings::OperationDialog> operation;
    QPointer<QDialog> download;
    QByteArray input;
    QWidget *owner;
    QString action;
    QJsonObject result;
    std::function<void()> filesChanged;
    bool jobRunning=false;

    static QString tool(){
        return qEnvironmentVariable("PHASEONE_SHARE_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/album-share.py");
    }
    static QPushButton *control(const QString &title){
        auto *button=new TouchAction(title);
        TouchSettings::sizeAction(button,100);
        return button;
    }
    static void request(QWidget *context,const QString &action,const QJsonObject &data,
                        std::function<void(QJsonObject)> completed){
        auto *job=new QProcess(context);
        auto *deadline=new QTimer(job);
        deadline->setSingleShot(true);
        const auto finish=[job,deadline,completed=std::move(completed)](QJsonObject result){
            if(job->property("requestComplete").toBool())return;
            job->setProperty("requestComplete",true);
            deadline->stop();
            if(job->state()!=QProcess::NotRunning)job->kill();
            job->deleteLater();
            if(result.isEmpty())result["error"]="共享服务返回异常";
            completed(std::move(result));
        };
        QObject::connect(job,&QProcess::errorOccurred,context,[finish](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)finish({{"error","共享服务暂不可用"}});
        });
        QObject::connect(job,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),context,
            [job,finish]{finish(QJsonDocument::fromJson(job->readAllStandardOutput()).object());});
        QObject::connect(deadline,&QTimer::timeout,context,[finish]{
            finish({{"error","FTP 设置操作超时，请重试"}});
        });
        deadline->start(5000);
        job->start("python3",{tool(),action});
        job->write(QJsonDocument(data).toJson(QJsonDocument::Compact));
        job->closeWriteChannel();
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
    static QWidget *shareStep(const QString &title,const QJsonArray &matrix,int size,
                             const QList<QPair<QString,QString>> &fields,bool links){
        auto *card=new QFrame;
        card->setObjectName("shareStep");
        auto *layout=new QVBoxLayout(card);
        layout->setContentsMargins(26,20,26,20);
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
            layout->addWidget(label);
            layout->addWidget(value);
        }
        layout->addStretch();
        return card;
    }
    void ready(const QJsonObject &data){
        if(!operation||download)return;
        auto *dialog=new TouchSettings::CardDialog(owner,"发送到智能设备",1320);
        dialog->setProperty("albumDialog",true);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::ApplicationModal);
        download=dialog;
        auto *hint=new QLabel("先加入本机热点，再扫码或输入地址下载。");
        hint->setObjectName("panelNote");
        hint->setWordWrap(true);
        dialog->body->addWidget(hint);
        auto *columns=new QHBoxLayout;
        columns->setSpacing(18);
        const int qrSize=qBound(190,owner->width()/6,312);
        columns->addWidget(shareStep("1. 加入热点",data["wifi_qr"].toArray(),qrSize,
            {{"热点名称",data["ssid"].toString()},{"密码",data["password"].toString()}},false),1);
        columns->addWidget(shareStep("2. 下载照片",data["qr"].toArray(),qrSize,
            {{"下载地址",data["url"].toString()},{"备用地址",data["ip_url"].toString()}},true),1);
        dialog->body->addLayout(columns);
        auto *stop=control("结束共享");
        stop->setProperty("dialogCancel",true);
        connect(stop,&QPushButton::clicked,dialog,&QDialog::accept);
        dialog->body->addWidget(stop);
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
            result=row;
            if(row["ready"].toBool())ready(row);
        }
    }
    void finished(bool ok){
        if(!jobRunning)return;
        consume();
        jobRunning=false;
        if(download){auto *dialog=download.data();download.clear();dialog->accept();}
        if(operation)
            operation->finish(ok,result["error"].toString(ok?(action=="delete"?"照片已删除":"操作完成"):"照片操作未能完成"));
        else if(!ok){
            auto *message=new TouchSettings::OperationDialog(owner,"共享已中断",{}, {},{},false);
            message->setProperty("albumDialog",true);
            message->finish(false,result["error"].toString("传输服务意外退出"));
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
                dialog->loading(deleting?"正在删除照片…":"正在处理照片…");
                action=op;result={};input.clear();jobRunning=true;
                process.start("python3",{tool(),op});
                process.write(QJsonDocument(data).toJson(QJsonDocument::Compact));
                process.closeWriteChannel();
            },deleting,deleting);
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
    void addFtp(std::function<void()> onSaved={}){
        using namespace TouchSettings;
        CardDialog dialog(owner,"添加 FTP 服务器",1200);
        dialog.setProperty("albumDialog",true);
        auto *name=new QLineEdit;
        auto *host=new QLineEdit;
        auto *port=new QLineEdit("21");
        port->setValidator(new QIntValidator(1,65535,port));
        auto *user=new QLineEdit;
        auto *password=new QLineEdit;
        password->setEchoMode(QLineEdit::Password);
        auto *directory=new QLineEdit("/");
        auto *tls=new QCheckBox("显式 FTPS");
        auto *error=new ErrorDetails;
        auto *form=new QGridLayout;
        const QList<QPair<QString,QLineEdit*>> fields{{"名称",name},{"主机地址",host},{"端口",port},
            {"用户名",user},{"密码",password},{"远程目录",directory}};
        QList<QLineEdit*> inputs;
        for(int i=0;i<fields.size();++i){
            const auto entry=fields[i];
            auto *field=new QVBoxLayout;
            field->addWidget(new QLabel(entry.first));
            entry.second->setContextMenuPolicy(Qt::NoContextMenu);
            field->addWidget(entry.second);
            form->addLayout(field,i/2,i%2);
            inputs.append(entry.second);
        }
        dialog.body->addLayout(form);
        dialog.body->addWidget(row("TLS 加密",new Switch(tls)));
        tls->setParent(&dialog);tls->hide();
        dialog.body->addWidget(error);
        auto *cancel=control("取消");auto *save=control("保存服务器");
        save->setProperty("dialogPrimary",true);
        dialog.body->addLayout(touchKeyboard(&dialog,dialog.body,inputs,name));
        auto *buttons=new QHBoxLayout;
        cancel->setProperty("dialogCancel",true);
        buttons->addWidget(cancel,1);buttons->addWidget(save,1);dialog.pinActions(buttons);
        auto *state=new QLabel;
        state->setWordWrap(true);
        dialog.body->addWidget(state);
        state->hide();
        const auto validate=[=]{
            save->setEnabled(!name->text().trimmed().isEmpty()&&!host->text().trimmed().isEmpty()&&
                             port->hasAcceptableInput());
        };
        for(auto *field:{name,host,port})connect(field,&QLineEdit::textChanged,&dialog,validate);
        validate();
        connect(cancel,&QPushButton::clicked,&dialog,&QDialog::reject);
        connect(save,&QPushButton::clicked,&dialog,[&,state,validate]{
            save->setEnabled(false);
            for(auto *field:inputs)field->setEnabled(false);
            state->show();state->setText("正在保存 FTP 服务器…");error->hide();
            request(&dialog,"ftp-save",{{"name",name->text().trimmed()},{"host",host->text().trimmed()},
                {"port",port->text().toInt()},{"user",user->text().isEmpty()?"anonymous":user->text()},
                {"password",password->text()},{"directory",directory->text().isEmpty()?"/":directory->text()},{"tls",tls->isChecked()}},
                [&,state,validate](QJsonObject result){
                    if(!result.contains("error")){dialog.accept();return;}
                    for(auto *field:inputs)field->setEnabled(true);
                    state->setText("保存失败，可以修改后重试。");
                    error->setError(result["error"].toString());
                    error->show();validate();
                });
        });
        name->setFocus();
        if(dialog.exec()==QDialog::Accepted&&onSaved)QTimer::singleShot(0,this,std::move(onSaved));
    }
    void chooseFtp(QJsonObject data){
        using namespace TouchSettings;
        auto *loading=new OperationDialog(owner,"FTP 服务器",{}, {},{},false);
        loading->setProperty("albumDialog",true);
        loading->loading("正在读取 FTP 服务器…");
        loading->open();
        request(loading,"ftp-list",{},[this,loading,data](QJsonObject result)mutable{
            if(result.contains("error")){loading->finish(false,result["error"].toString());return;}
            loading->accept();
            const auto servers=result["servers"].toArray();
            if(servers.isEmpty()){
                auto *message=new OperationDialog(owner,"FTP 服务器","请先添加一个 FTP 服务器。","添加服务器",
                    [this,data](OperationDialog *dialog){dialog->accept();addFtp([this,data]{chooseFtp(data);});},false);
                message->setProperty("albumDialog",true);
                message->open();
                return;
            }
            CardDialog picker(owner,"选择 FTP 服务器",850);
            picker.setProperty("albumDialog",true);
            auto *server=new QComboBox(&picker);server->hide();
            for(const auto &entry:servers){
                const auto item=entry.toObject();
                server->addItem(item["name"].toString()+" · "+item["host"].toString(),item["id"].toString());
            }
            picker.body->addWidget(new OptionWheel("FTP 服务器",server,nullptr,74));
            auto *send=control("发送");auto *cancel=control("取消");
            send->setProperty("dialogPrimary",true);cancel->setProperty("dialogCancel",true);
            auto *buttons=new QHBoxLayout;
            buttons->addWidget(cancel,1);buttons->addWidget(send,1);picker.body->addLayout(buttons);
            connect(cancel,&QPushButton::clicked,&picker,&QDialog::reject);
            connect(send,&QPushButton::clicked,&picker,&QDialog::accept);
            if(picker.exec()!=QDialog::Accepted)return;
            data["server"]=server->currentData().toString();
            launch("ftp-send","发送到 FTP","开始发送","使用当前 Wi-Fi 将照片发送到所选服务器。",data);
        });
    }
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
        CardDialog dialog(owner,QString("共享 %1 张照片").arg(selection.size()),820);
        dialog.setProperty("albumDialog",true);
        const bool hasRaw=std::any_of(selection.begin(),selection.end(),[](const QJsonValue &item){
            return !item.toObject()["raw"].toString().isEmpty();
        });
        auto *raw=new QCheckBox("包含 RAW", &dialog);
        raw->hide();
        auto *toggle=new Switch(raw);
        toggle->setEnabled(hasRaw);
        dialog.body->addWidget(row("包含 RAW",toggle));
        QString route;
        const auto add=[&](const QString &title,const QString &mode){
            auto *button=control(title);
            connect(button,&QPushButton::clicked,&dialog,[&,mode]{route=mode;dialog.accept();});
            dialog.body->addWidget(button);
        };
        add("发送到智能设备","smart");
        add("发送到 FTP 服务器","ftp-send");
        add(medium=="internal"?"移动到 SD 卡":"移动到机内存储","move");
        auto *back=control("取消");dialog.body->addWidget(back);
        connect(back,&QPushButton::clicked,&dialog,&QDialog::reject);
        if(dialog.exec()!=QDialog::Accepted)return;
        QJsonObject data{{"selected",selection},{"medium",medium},{"raw",raw->isChecked()}};
        if(route=="smart"){
            launch(route,"发送到智能设备","开启热点","若 Wi-Fi 已开启，将断开 Wi-Fi 并开启本机热点。其他设备可扫码下载所选照片。",data);
        }else if(route=="move"){
            launch(route,"移动照片","移动",medium=="internal"?
                "将整张照片连同已有的 RAW 和 JPEG 移动到 SD 卡。":
                "将整张照片连同已有的 RAW 和 JPEG 移动到机内存储。",data);
        }else if(route=="ftp-send"){
            chooseFtp(data);
        }
    }
};
