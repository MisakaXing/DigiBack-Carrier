#pragma once

#include "option_wheel.h"
#include "operation_feedback.h"
#include "settings_widgets.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <limits>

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
            if(enable->isEnabled()&&selection.size()==2)change({"hdmi-mirror",selection[0],selection[1]});
        });
        connect(disable,&QPushButton::clicked,this,[this]{if(disable->isEnabled())change({"hdmi-off"});});
        connect(&process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int exitCode,QProcess::ExitStatus exitStatus){
            const auto reply=QJsonDocument::fromJson(process.readAllStandardOutput());
            const auto stderrText=QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
            const auto helperError=reply.object()["error"].toString().trimmed();
            QString error;
            if(!helperError.isEmpty())error=helperError;
            else if(exitStatus!=QProcess::NormalExit||exitCode!=0)
                error=stderrText.isEmpty()?QString("显示控制程序异常退出"):stderrText;
            else if(!reply.isObject()||reply.object().contains("error"))
                error="显示控制程序未返回可识别的 HDMI 状态";
            completed(reply.object(),error);
        });
        connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)completed({},"无法启动显示控制程序："+process.errorString());
        });
        connect(&refresh,&QTimer::timeout,this,[this]{readStatus();});
        refresh.setInterval(3500);
    }
protected:
    void showEvent(QShowEvent *event)override{
        QWidget::showEvent(event);
        clearReadback();
        state->setText("正在读取 HDMI");
        readStatus();
        refresh.start();
    }
    void hideEvent(QHideEvent *event)override{
        refresh.stop();
        discardStatus=running.value(0)=="hdmi-status";
        if(!pendingChange.isEmpty())actionError="离开设置页前操作尚未执行，请重新确认";
        pendingChange.clear();
        setControls(false,false);
        QWidget::hideEvent(event);
    }
private:
    struct Status {
        bool connected=false;
        QString connector;
        QList<QStringList> modes;
        QStringList current;
    };
    QProcess process;
    QTimer refresh;
    QLabel *state;
    QComboBox *choices;
    QPushButton *enable,*disable,*expand;
    TouchSettings::ErrorDetails *details;
    Status lastStatus,actionDisplay;
    QStringList running,pendingChange,verifyingChange;
    bool discardStatus=false;
    QString readError,actionError;

    void start(const QStringList &args){
        running=args;
        process.start("python3",QStringList{qEnvironmentVariable("PHASEONE_DISPLAY_HELPER",
             QCoreApplication::applicationDirPath()+"/../share/tools/display-control.py")}+args);
    }
    void readStatus(){
        if(isVisible()&&running.isEmpty())start({"hdmi-status"});
    }
    void setControls(bool canMirror,bool canOff){
        choices->setEnabled(canMirror);
        enable->setEnabled(canMirror);
        disable->setEnabled(canOff);
    }
    void clearReadback(){
        setControls(false,false);
        choices->clear();
        lastStatus={};
    }
    void change(const QStringList &args){
        actionDisplay=lastStatus;
        actionError.clear();
        updateErrors();
        state->setText("正在切换 HDMI");
        setControls(false,false);
        if(running.isEmpty())start(args);
        else pendingChange=args;
    }
    static bool parseStatus(const QJsonObject &result,Status &status){
        if(!result["connected"].isBool()||!result["geometry"].isArray()||!result["modes"].isArray())
            return false;
        status.connected=result["connected"].toBool();
        const auto geometry=result["geometry"].toArray();
        const auto modes=result["modes"].toArray();
        if(!status.connected)return geometry.isEmpty()&&modes.isEmpty();

        status.connector=result["connector"].toString();
        if(!geometry.isEmpty()){
            if(geometry.size()!=4)return false;
            for(int i=0;i<4;++i){
                const auto coordinate=geometry[i];
                const double value=coordinate.toDouble();
                if(!coordinate.isDouble()||value!=std::floor(value)||
                   value<(i<2?1:std::numeric_limits<int>::min())||value>std::numeric_limits<int>::max())
                    return false;
            }
        }
        static const QRegularExpression connectorPattern(R"(\AHDMI-\S+\z)");
        static const QRegularExpression modePattern(R"(\A([0-9]+)x([0-9]+)\z)");
        static const QRegularExpression ratePattern(R"(\A[0-9]+(?:\.[0-9]+)?\z)");
        if(!connectorPattern.match(status.connector).hasMatch())return false;
        for(const auto &item:modes){
            const auto entry=item.toObject();
            const auto mode=entry["mode"].toString(),rate=entry["rate"].toString();
            const auto size=modePattern.match(mode);
            bool rateOk=false;
            const double hz=rate.toDouble(&rateOk);
            if(!size.hasMatch()||size.captured(1).toInt()<=0||size.captured(2).toInt()<=0||
               !ratePattern.match(rate).hasMatch()||!rateOk||!std::isfinite(hz)||hz<=0||
               !entry["current"].isBool())return false;
            const QStringList timing{mode,rate};
            if(!status.modes.contains(timing))status.modes.append(timing);
            if(entry["current"].toBool()){
                if(!status.current.isEmpty()&&status.current!=timing)return false;
                status.current=timing;
            }
        }
        // RandR geometry describes the scanout, which can be transformed. The
        // current mode supplies the actual resolution and refresh rate.
        return geometry.isEmpty()==status.current.isEmpty();
    }
    static QString timingText(const QStringList &timing){
        return timing[0]+" · "+timing[1]+" Hz";
    }
    static bool sameDisplay(const Status &a,const Status &b){
        if(!a.connected||!b.connected||a.connector!=b.connector||a.modes.size()!=b.modes.size())return false;
        return std::all_of(a.modes.cbegin(),a.modes.cend(),[&b](const QStringList &mode){return b.modes.contains(mode);});
    }
    void showReadback(const Status &status,bool syncSelection){
        const bool same=sameDisplay(lastStatus,status);
        const auto previous=choices->currentData();
        if(status.modes!=lastStatus.modes){
            choices->clear();
            if(!status.modes.isEmpty()){
                choices->addItem("自动 · 显示器推荐",QStringList{"auto","auto"});
                for(const auto &mode:status.modes)choices->addItem(timingText(mode),mode);
            }
        }
        if(choices->count()){
            const QVariant selection=same&&!syncSelection&&status.current==lastStatus.current
                ?previous:QVariant(status.current);
            choices->setCurrentIndex(qMax(0,choices->findData(selection)));
        }
        if(!status.connected)state->setText("未接入");
        else if(!status.current.isEmpty())state->setText(timingText(status.current));
        else if(status.modes.isEmpty())state->setText("已接入 · 无可用模式");
        else state->setText("已接入 · 待启用");
        setControls(!status.modes.isEmpty(),!status.current.isEmpty());
        lastStatus=status;
    }
    void updateErrors(){
        QStringList messages;
        if(!actionError.isEmpty())messages<<"HDMI 操作失败，请确认连接后重试。\n"+actionError;
        if(!readError.isEmpty())messages<<"无法确认 HDMI 状态，请检查连接，等待自动刷新。\n"+readError;
        details->setError(messages.join("\n\n"));
        expand->setVisible(!messages.isEmpty());
        if(messages.isEmpty()){
            details->hide();
            expand->setText("查看 HDMI 错误详情");
        }
    }
    void verify(const QStringList &request,const Status &status){
        if(!status.connected)actionError="切换后未检测到 HDMI 显示器，请重新连接";
        else if(!sameDisplay(actionDisplay,status))actionError="切换后 HDMI 连接或可用模式已变化，请重新确认";
        else if(request[0]=="hdmi-off"){
            if(!status.current.isEmpty())actionError="HDMI 仍在输出，请重试关闭";
        }else if(status.current.isEmpty())actionError="镜像未启用，请重试或选择其他显示模式";
        else if(request[1]!="auto"&&status.current!=request.mid(1))
            actionError="未切换到所选分辨率或刷新率，请尝试自动模式";
    }
    void completed(const QJsonObject &result,QString error){
        if(running.isEmpty())return;
        const auto request=running;
        running.clear();
        if(request[0]=="hdmi-status"&&discardStatus){
            discardStatus=false;
            readStatus();
            return;
        }
        Status status;
        if(error.isEmpty()&&!parseStatus(result,status))error="HDMI 状态数据缺失或无效";
        if(request[0]!="hdmi-status"){
            // Even a successful command reply may describe a screen that has
            // since been unplugged. Only a separate status read drives the UI.
            actionError=error;
            verifyingChange=request;
            clearReadback();
            state->setText("正在确认 HDMI 状态");
            updateErrors();
            readStatus();
            return;
        }
        if(!pendingChange.isEmpty()){
            const auto next=pendingChange;
            pendingChange.clear();
            if(error.isEmpty()&&sameDisplay(lastStatus,status)&&
               (next[0]=="hdmi-mirror"||!status.current.isEmpty())){
                start(next);
                return;
            }
            actionError="HDMI 状态或连接已变化，未执行操作，请重新确认";
        }
        if(!verifyingChange.isEmpty()&&actionError.isEmpty()){
            if(error.isEmpty())verify(verifyingChange,status);
            else actionError="无法确认切换结果，请在状态恢复后重试";
        }
        if(error.isEmpty())showReadback(status,!verifyingChange.isEmpty());
        else{
            clearReadback();
            state->setText("HDMI 状态未知");
        }
        verifyingChange.clear();
        actionDisplay={};
        readError=error;
        updateErrors();
    }
};
