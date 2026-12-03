#pragma once

#include "option_wheel.h"
#include "operation_feedback.h"
#include "settings_widgets.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

class HdmiSettings final : public QWidget {
public:
    HdmiSettings(){
        state=new QLabel("正在读取 HDMI");
        state->setObjectName("aboutValue");
        choices=new QComboBox(this);
        choices->hide();
        auto *wheel=new OptionWheel("HDMI 分辨率与刷新率",choices,nullptr,74);
        wheel->setObjectName("settingsOptionWheel");
        auto *actions=new QWidget;
        auto *buttons=new QHBoxLayout(actions);
        buttons->setContentsMargins(16,6,16,10);
        enable=new QPushButton("启用画面镜像");
        disable=new QPushButton("关闭 HDMI");
        for(auto *button:{enable,disable}){
            TouchSettings::sizeAction(button);
            button->setEnabled(false);
            buttons->addWidget(button,1);
        }
        enable->setProperty("dialogPrimary",true);
        details=new TouchSettings::ErrorDetails(this);
        expand=new QPushButton("查看 HDMI 错误详情");
        expand->hide();
        connect(expand,&QPushButton::clicked,this,[this]{
            details->setVisible(details->isHidden());
            expand->setText(details->isHidden()?"查看 HDMI 错误详情":"收起 HDMI 错误详情");
        });
        auto *layout=new QVBoxLayout(this);
        layout->setContentsMargins(0,0,0,0);
        layout->addWidget(TouchSettings::section("外接 HDMI",{
            TouchSettings::row("连接状态",state),
            TouchSettings::pickerStack("分辨率 / 刷新率",wheel),actions,expand,details}));
        choices->setEnabled(false);
        connect(enable,&QPushButton::clicked,this,[this]{
            const auto selection=choices->currentData().toStringList();
            if(selection.size()==2)start({"hdmi-mirror",selection[0],selection[1]});
        });
        connect(disable,&QPushButton::clicked,this,[this]{start({"hdmi-off"});});
        connect(&process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{
            completed(QJsonDocument::fromJson(process.readAllStandardOutput()).object());
        });
        connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)completed({});
        });
        connect(&refresh,&QTimer::timeout,this,[this]{start({"hdmi-status"});});
        refresh.setInterval(3500);
    }
protected:
    void showEvent(QShowEvent *event)override{
        QWidget::showEvent(event);
        start({"hdmi-status"});
        refresh.start();
    }
    void hideEvent(QHideEvent *event)override{refresh.stop();QWidget::hideEvent(event);}
private:
    QProcess process;
    QTimer refresh;
    QLabel *state;
    QComboBox *choices;
    QPushButton *enable,*disable,*expand;
    TouchSettings::ErrorDetails *details;
    QJsonArray lastModes;
    bool changing=false;
    QStringList pendingChange;
    QString failure;
    void start(const QStringList &args){
        const bool change=args[0]!="hdmi-status";
        if(process.state()!=QProcess::NotRunning){
            if(change&&!changing)pendingChange=args;
            else return;
        }else changing=change;
        if(change){
            state->setText("正在切换");
            enable->setEnabled(false);disable->setEnabled(false);
        }
        if(!pendingChange.isEmpty())return;
        process.start("python3",QStringList{qEnvironmentVariable("PHASEONE_DISPLAY_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/display-control.py")}+args);
    }
    void completed(const QJsonObject &result){
        if(!pendingChange.isEmpty()){
            auto request=pendingChange;
            pendingChange.clear();
            start(request);
        }else received(result);
    }
    void received(const QJsonObject &result){
        if(!result["connected"].isBool()){
            failure=result["error"].toString("HDMI 状态读取失败");
            state->setText(changing?"切换失败":"读取失败");
            expand->show();details->setError(failure);
            return;
        }
        if(changing){
            failure.clear();details->hide();expand->hide();
        }
        const bool connected=result["connected"].toBool();
        const bool enabled=connected&&!result["geometry"].toArray().isEmpty();
        const auto modes=result["modes"].toArray();
        QString status=connected?enabled?"已启用":"已接入 · 待启用":"未接入";
        if(modes!=lastModes||choices->count()==0){
            const auto previous=choices->currentData();
            choices->clear();
            choices->addItem("自动 · 显示器推荐",QStringList{"auto","auto"});
            for(const auto &item:modes){
                const auto mode=item.toObject();
                choices->addItem(mode["mode"].toString()+" · "+mode["rate"].toString()+" Hz",
                                 QStringList{mode["mode"].toString(),mode["rate"].toString()});
            }
            choices->setCurrentIndex(qMax(0,choices->findData(previous)));
            lastModes=modes;
        }
        if(enabled)for(const auto &item:modes){
            const auto mode=item.toObject();
            if(mode["current"].toBool()){
                status=mode["mode"].toString()+" · "+mode["rate"].toString()+" Hz";
                break;
            }
        }
        state->setText(failure.isEmpty()?status:QString("HDMI 操作失败"));
        choices->setEnabled(connected&&!modes.isEmpty());
        enable->setEnabled(choices->isEnabled());
        disable->setEnabled(enabled);
    }
};
