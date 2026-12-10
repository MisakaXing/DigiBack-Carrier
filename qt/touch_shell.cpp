#include "touch_shell.h"
#include "touch_preferences.h"
#include "album_photo.h"
#include "album_grid.h"
#include "album_share.h"
#include "option_wheel.h"
#include "settings_widgets.h"
#include "settings_motion_snapshot.h"
#include "settings_reveal_xcb.h"
#include "settings_scroll.h"
#include "appliance_settings.h"
#include "web_control.h"
#include "status_controls.h"
#include "sound_feedback.h"
#include "gpu_composition_layer.h"
#include "hdmi_settings.h"
#include "power_menu.h"
#include "board_self_test.h"
#include "diagnostic_history.h"
#include "battery_runtime.h"
#include <QtWidgets>
#include <QWindow>
#include <QBackingStore>
#include <QPaintEngine>
#include <QPlatformSurfaceEvent>
#include <QDebug>
#include <QJsonArray>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QProcess>
#include <QThread>
#include <QCache>
#include <QPointer>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <memory>
#include <optional>

namespace {
const QString blue="#0089ff";
const QColor batteryWarningRed("#ff453a");
constexpr int cpuWarmMilliC=80000;
constexpr int cpuWarmClearMilliC=77000;
constexpr int cpuHotMilliC=90000;
constexpr int cpuHotClearMilliC=87000;
constexpr int cpuPoweroffMilliC=95000;

// The expanded storage view alone uses rectangular capacity cards.
class QuickStorageCard final : public QPushButton {
    QString name,reading="—",totalLabel;
    double remaining=-1.;
public:
    QuickStorageCard(const QString &label,QWidget *parent):QPushButton(parent),name(label){
        setAccessibleName(label);
        setAccessibleDescription(reading);
        setObjectName("gaugeTile");
        setCheckable(true);
        setMinimumHeight(232);
    }
    void setVolume(const QJsonObject &volume,const QString &placeholder){
        const double total=volume["total_bytes"].toDouble(),free=volume["free_bytes"].toDouble();
        const bool ready=volume["ready"].toBool()&&total>0.;
        const auto format=[](double bytes){return QString::number(bytes/1e9,'f',1)+" GB";};
        const QString value=ready?format(free):placeholder;
        const QString detail=ready?QString("总容量 ")+format(total):QString();
        const double fill=ready?qBound(0.,free/total,1.):-1.;
        if(reading==value&&totalLabel==detail&&remaining==fill)return;
        reading=value;totalLabel=detail;remaining=fill;
        setAccessibleDescription(reading);
        update();
    }
protected:
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool light=TouchSettings::lightTheme(this), selected=isChecked(), enabled=isEnabled();
        const QColor blue(light?"#075cba":"#78b7ff"), ink(light?"#17202b":"#f2f4f6");
        const QColor muted(light?"#526173":"#b9c7d7"), rail(light?"#d3ddea":"#3c495a");
        const QColor edge=selected||hasFocus()?blue:QColor(light?"#c9d6e6":"#485668");
        const QColor surface(isDown()?(light?"#d2e4fb":"#254c72"):selected?
                             (light?"#e7f1ff":"#203954"):(light?"#f7f9fc":"#2a323d"));
        p.setBrush(surface);
        p.setPen(QPen(edge,selected||hasFocus()?3:2));
        p.drawRoundedRect(QRectF(rect()).adjusted(1.5,1.5,-1.5,-1.5),23,23);
        const auto line=[&](const QString &value,QRect area,int px,bool bold,const QColor &color){
            auto f=font();f.setPixelSize(px);f.setBold(bold);p.setFont(f);p.setPen(color);
            p.drawText(area,Qt::AlignLeft|Qt::AlignVCenter,QFontMetrics(f).elidedText(value,Qt::ElideRight,area.width()));
        };
        const int span=qMax(1,width()-48);
        line(name,QRect(24,19,span-(selected?40:0),37),30,true,selected?blue:ink);
        if(selected){
            const QPointF center(width()-37,38);
            p.setPen(Qt::NoPen);p.setBrush(QColor("#0868cf"));p.drawEllipse(center,15,15);
            p.setPen(QPen(Qt::white,3,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            p.drawPolyline(QPolygonF({center+QPointF(-6,0),center+QPointF(-2,4),center+QPointF(7,-5)}));
        }
        line(reading=="无SD"?QString("未插入 SD 卡"):reading,QRect(24,63,span,61),
             remaining>=0.?49:33,true,remaining>=0.?ink:muted);
        line(remaining>=0.?QString("剩余  /  ")+totalLabel:QString(),QRect(24,132,span,39),25,false,muted);
        const QRectF track(24,height()-42,span,12);
        p.setPen(Qt::NoPen);p.setBrush(rail);p.drawRoundedRect(track,6,6);
        if(remaining>0.){
            p.setBrush(enabled?blue:muted);
            p.drawRoundedRect(QRectF(track.topLeft(),QSizeF(track.width()*remaining,track.height())),6,6);
        }
    }
};

enum class CapsuleAlert { None, Warning, Critical };

QColor capsuleAlertColor(CapsuleAlert alert,bool light){
    if(alert==CapsuleAlert::Critical)return QColor(light?"#bd3535":"#ff5c58");
    if(alert==CapsuleAlert::Warning)return QColor(light?"#b87500":"#f5bd2e");
    return {};
}

int cpuTemperatureMilliC(){
    const QDir thermal(qEnvironmentVariable("PHASEONE_THERMAL_ROOT","/sys/class/thermal"));
    int hottest=-1;
    for(const auto &entry:thermal.entryList({"thermal_zone*"},QDir::Dirs|QDir::NoDotAndDotDot)){
        QFile type(thermal.filePath(entry+"/type"));
        if(!type.open(QIODevice::ReadOnly))continue;
        const auto name=type.readAll().trimmed().toLower();
        if(name!="soc-thermal"&&!name.startsWith("cpu")&&!name.startsWith("bigcore")&&!name.startsWith("littlecore"))continue;
        QFile temperature(thermal.filePath(entry+"/temp"));
        if(!temperature.open(QIODevice::ReadOnly))continue;
        bool valid=false;
        const int value=temperature.readAll().trimmed().toInt(&valid);
        if(valid&&value>=0&&value<=150000)hottest=qMax(hottest,value);
    }
    return hottest;
}

class CriticalBatteryScreen final : public QDialog {
    const int millivolts;
    QString status="系统即将自动关机，请先充电再开机。";
public:
    CriticalBatteryScreen(QWidget *parent,int voltage)
        :QDialog(parent,Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint),millivolts(voltage){
        setObjectName("criticalBatteryScreen");
        setAccessibleName("电池电压过低");
        setWindowModality(Qt::ApplicationModal);
        setCursor(Qt::BlankCursor);
    }
    void setStatus(const QString &message){status=message;update();}
    void reject()override{}
protected:
    void paintEvent(QPaintEvent *)override{
        QPainter p(this);
        p.fillRect(rect(),QColor("#101114"));
        p.setRenderHint(QPainter::Antialiasing);
        const qreal scale=qMin(width()/1920.,height()/1080.);
        p.translate(width()/2.,height()/2.);p.scale(scale,scale);
        p.setPen(QPen(batteryWarningRed,7,Qt::SolidLine,Qt::RoundCap));
        p.drawRoundedRect(QRectF(-92,-151,172,82),16,16);
        p.drawLine(92,-125,92,-95);
        p.setPen(Qt::NoPen);p.setBrush(batteryWarningRed);
        p.drawRoundedRect(QRectF(-77,-136,14,52),4,4);
        auto font=p.font();font.setBold(true);font.setPixelSize(54);p.setFont(font);
        p.setPen(Qt::white);
        p.drawText(QRectF(-700,-42,1400,80),Qt::AlignCenter,"电池电压过低");
        font.setBold(false);font.setPixelSize(28);p.setFont(font);
        p.setPen(QColor("#aeb4bf"));
        if(millivolts>0)
            p.drawText(QRectF(-700,44,1400,42),Qt::AlignCenter,
                       QString("电池组电压 %1 V").arg(millivolts/1000.,0,'f',2));
        p.drawText(QRectF(-700,95,1400,50),Qt::AlignCenter,status);
    }
};

QIcon glyph(const QString &name,bool light=false) {
    QPixmap im(88,88);im.fill(Qt::transparent);QPainter p(&im);p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(light?"#26394e":"#f1f3f5"),3,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    if(name=="back") {for(int i=0;i<3;++i)p.drawRoundedRect(QRectF(14+i*7,18-i*6,48,45),5,5);}
    else if(name=="battery"){p.drawRoundedRect(QRectF(12,26,59,34),6,6);p.drawLine(77,36,77,50);p.fillRect(QRectF(20,34,41,18),QColor(light?"#26394e":"#f1f3f5"));}
    else if(name=="storage"){QPolygonF a;a<<QPointF(16,43)<<QPointF(27,20)<<QPointF(62,20)<<QPointF(73,43)<<QPointF(73,65)<<QPointF(16,65)<<QPointF(16,43);p.drawPolyline(a);p.drawLine(16,43,73,43);p.drawEllipse(QPointF(62,54),2,2);}
    else if(name=="screen"){p.drawRoundedRect(QRectF(12,16,64,45),5,5);p.drawLine(44,62,44,73);p.drawLine(28,73,60,73);}
    else if(name=="assist"){for(int i=0;i<4;i++){p.save();p.translate(44,44);p.rotate(i*90);p.drawLine(-28,-12,-28,-25);p.drawLine(-28,-25,-15,-25);p.restore();}p.drawLine(33,44,55,44);p.drawLine(44,33,44,55);}
    else if(name=="photo"){p.drawRoundedRect(QRectF(10,10,58,56),6,6);p.drawLine(22,74,77,74);p.drawLine(77,74,77,23);p.drawEllipse(QPointF(53,26),6,6);QPolygonF a;a<<QPointF(15,57)<<QPointF(31,39)<<QPointF(43,51)<<QPointF(51,44)<<QPointF(65,60);p.drawPolyline(a);}
    else if(name=="radio"){for(int i=0;i<3;++i){const int d=72-i*20;p.drawArc(QRectF(44-d/2,56-d/2,d,d),40*16,100*16);}p.drawEllipse(QPointF(44,57),3,3);}
    else if(name=="sun"){p.drawEllipse(QPointF(44,44),14,14);for(int i=0;i<8;i++){p.save();p.translate(44,44);p.rotate(i*45);p.drawLine(0,-25,0,-34);p.restore();}}
    else if(name=="sound"){
        p.drawPolyline(QPolygonF({{16,35},{28,35},{43,24},{43,64},{28,53},{16,53},{16,35}}));
        p.drawArc(QRectF(36,30,30,28),-56*16,112*16);
        p.drawArc(QRectF(29,20,54,48),-56*16,112*16);
    }
    else {p.drawArc(QRectF(18,18,52,52),20*16,290*16);}
    return QIcon(im);
}
class Capsule:public QPushButton {
public:
    QString symbol,title,detail;QColor dot;bool working=false,storageUnavailable=false,externalPowerOnly=false;int angle=0;int batteryPercent=-1;
    QString batteryRuntimeText;
    Capsule(QString s,QString label,QWidget *p):QPushButton(p),symbol(s),title(label){
        setAccessibleName(s=="battery"?QString("电池"):label);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Expanding);
        setCursor(Qt::BlankCursor);
        if(symbol=="work"){
            workOutcome.setDuration(240);
            workOutcome.setStartValue(0.);
            workOutcome.setEndValue(1.);
            workOutcome.setEasingCurve(QEasingCurve::OutCubic);
            connect(&workOutcome,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){
                outcomeProgress=v.toReal();update();
            });
        }
    }
    QColor workRingColor="#d9dde0";
    CapsuleAlert thermalAlert=CapsuleAlert::None;
    QString thermalFooter;
    QVariantAnimation workOutcome;
    qreal outcomeProgress=1;
    void setWorkRingColor(QColor color){
        if(workRingColor==color)return;
        workRingColor=color;
        workOutcome.stop();
        if(workRingColor!=QColor("#d9dde0")){
            workOutcome.setDuration(TouchMotion::duration(240));
            workOutcome.start();
        }
        else update();
    }
    QVariantAnimation chargeFade;
    qreal chargeMix=0;
    void setChargerActive(bool on){
        if(working==on)return;
        working=on;
        if(!chargeFade.property("initialized").toBool()){
            chargeFade.setProperty("initialized",true);
            connect(&chargeFade,&QVariantAnimation::valueChanged,this,[this](QVariant v){chargeMix=v.toReal();update();});
            chargeFade.setDuration(260);chargeFade.setEasingCurve(QEasingCurve::InOutCubic);
        }
        chargeFade.stop();chargeFade.setDuration(TouchMotion::duration(260));
        chargeFade.setStartValue(chargeMix);chargeFade.setEndValue(on?1.:0.);chargeFade.start();
    }
protected:
    CapsuleAlert frameAlert()const{
        if(symbol=="work")return thermalAlert;
        if((symbol=="battery"&&batteryPercent>=0&&batteryPercent<20)||
           (symbol=="storage"&&storageUnavailable))return CapsuleAlert::Critical;
        return CapsuleAlert::None;
    }
    void paintFrame(QPainter &p){
        p.setRenderHint(QPainter::Antialiasing);
        const auto status=frameAlert();
        const QRectF r=QRectF(rect()).adjusted(1.5,1.5,-1.5,-1.5);
        const bool light=property("light").toBool();
        QLinearGradient g(r.topLeft(),r.bottomRight());
        g.setColorAt(0,light?QColor(isDown()?"#d4e2f4":"#ffffff"):QColor(isDown()?"#293139":"#202222"));
        g.setColorAt(1,light?QColor("#e5eaf2"):QColor("#141616"));
        const QColor edge=isChecked()?QColor(blue):hasFocus()?QColor("#808890"):QColor(light?"#becad9":"#343737");
        p.setBrush(g);
        p.setPen(status==CapsuleAlert::None?QPen(edge,isChecked()?3:1.3):QPen(capsuleAlertColor(status,light),3));
        p.drawRoundedRect(r,34,34);
        if(status!=CapsuleAlert::None&&(isChecked()||hasFocus())){
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(edge,isChecked()?2:1.3));
            p.drawRoundedRect(r.adjusted(7,7,-7,-7),27,27);
        }
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);paintFrame(p);
        const bool light=property("light").toBool();
        const QColor textInk(light?"#17202b":"#f2f4f6");
        const qreal k=qMin(width()/180.,height()/300.);const int size=qRound(76*k);const int cy=qRound(height()*.27);
        if(symbol=="work"){
            const QRectF ring(-26*k,-26*k,52*k,52*k);
            p.save();p.translate(width()/2,cy);
            p.setPen(QPen(working?QColor(light?"#adbed0":"#38404a"):light&&workRingColor==QColor("#d9dde0")?QColor("#68798b"):workRingColor,6*k,Qt::SolidLine,Qt::RoundCap));
            p.drawEllipse(ring);
            if(working){p.rotate(angle);p.setPen(QPen(QColor(blue),6*k,Qt::SolidLine,Qt::RoundCap));p.drawArc(ring,0,235*16);}
            else if(workRingColor!=QColor("#d9dde0")){
                p.setOpacity(outcomeProgress);
                p.setPen(QPen(workRingColor,4*k,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
                TouchSettings::drawOutcome(p,{},k,workRingColor==QColor("#43df8d"));
            }
            p.restore();
        }
        else if(symbol=="battery"){
            p.save();p.translate(width()/2.,cy);p.scale(k,k);
            if(externalPowerOnly)p.translate(-19,0);
            const qreal mix=externalPowerOnly?0:chargeMix;
            const bool low=batteryPercent>=0&&batteryPercent<20;
            const QColor ink=low?batteryWarningRed:QColor(qRound(textInk.red()*(1-mix)+18*mix),qRound(textInk.green()*(1-mix)+173*mix),qRound(textInk.blue()*(1-mix)+86*mix));
            p.setPen(QPen(ink,3));p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(-37,-17,68,34),6,6);p.drawLine(36,-6,36,6);
            if(batteryPercent>=0){
                const qreal progress=batteryPercent/100.;
                p.setPen(Qt::NoPen);p.setBrush(ink);
                p.drawRoundedRect(QRectF(-32,-12,58*progress,24),3,3);
            }
            if(mix>0){p.setOpacity(mix);p.setPen(QPen(QColor("#0d2213"),2));p.setBrush(Qt::white);
                p.drawPolygon(QPolygonF({QPointF(2,-15),QPointF(-10,2),QPointF(-2,2),QPointF(-5,15),QPointF(9,-4),QPointF(1,-4)}));}
            if(externalPowerOnly){
                p.setPen(QPen(textInk,2.6,Qt::SolidLine,Qt::RoundCap));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(QRectF(49,-16,28,32),6,6);
                p.drawLine(QPointF(58,-7),QPointF(58,-2));
                p.drawLine(QPointF(68,-7),QPointF(68,-2));
                p.drawLine(QPointF(63,5),QPointF(63,8));
            }
            p.restore();
        }
        else if(symbol=="storage"&&storageUnavailable){
            p.save();p.translate(width()/2,cy);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(light?"#bd3535":"#ff5c58"),5*k,Qt::SolidLine,Qt::RoundCap));
            p.drawEllipse(QRectF(-26*k,-26*k,52*k,52*k));
            TouchSettings::drawOutcome(p,{},k,false);
            p.restore();
        }
        else glyph(symbol,light).paint(&p,QRect((width()-size)/2,cy-size/2,size,size));
        QFont f=font();f.setBold(true);
        const QRectF titleBand(0,height()*.43,width(),53*k);
        const qreal inset=qMax(8.,12*k);
        const qreal radius=dot.isValid()?6*k:0;
        const qreal badge=radius>0?2*radius+9*k:0;
        const qreal available=titleBand.width()-2*inset-badge;
        int pixels=qMax(1,qRound(34*k));
        qreal textWidth=0;
        do {
            f.setPixelSize(pixels);
            const QFontMetricsF metrics(f);
            textWidth=std::ceil(qMax(metrics.horizontalAdvance(title),metrics.boundingRect(title).width()))+3;
            if((textWidth<=available&&metrics.height()<=titleBand.height())||pixels==1)break;
            --pixels;
        } while(true);
        const qreal groupLeft=(width()-textWidth-badge)/2;
        if(radius>0){
            p.setBrush(dot);p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(groupLeft+radius,titleBand.center().y()),radius,radius);
        }
        p.setFont(f);p.setPen(textInk);
        p.drawText(QRectF(groupLeft+badge,titleBand.y(),textWidth,titleBand.height()),
                   Qt::AlignCenter|Qt::TextSingleLine,title);
        f.setPixelSize(qMax(1,qRound(23*k)));f.setBold(false);p.setFont(f);p.setPen(QColor(light?"#45566a":"#d0d3d6"));
        QRect detailBand(8,qRound(height()*.63),width()-16,qRound(height()*.31));
        if(!thermalFooter.isEmpty()){
            QFont footerFont=f;
            footerFont.setPixelSize(qMax(1,qRound(17*k)));
            footerFont.setBold(true);
            const auto lines=thermalFooter.split('\n');
            const QFontMetrics metrics(footerFont);
            const int lineHeight=metrics.lineSpacing();
            const int bottom=height()-qRound(12*k);
            const int top=bottom-lines.size()*lineHeight;
            detailBand.setBottom(qMin(detailBand.bottom(),top-qRound(7*k)));
            p.save();p.setFont(footerFont);
            const QColor warningInk=capsuleAlertColor(thermalAlert,light).darker(light?130:100);
            p.setPen(warningInk);
            for(int row=0;row<lines.size();++row)
                p.drawText(QRect(8,top+row*lineHeight,width()-16,lineHeight),Qt::AlignCenter|Qt::TextSingleLine,
                           metrics.elidedText(lines[row],Qt::ElideRight,width()-16));
            p.restore();
        }
        if(symbol=="work"||symbol=="storage"){
            p.setClipRect(detailBand);
            const QFontMetrics metrics(f);
            int top=detailBand.top();
            for(const auto &line:detail.split('\n')){
                if(top+metrics.height()>detailBand.top()+detailBand.height())break;
                p.drawText(QRect(detailBand.left(),top,detailBand.width(),metrics.height()),
                           Qt::AlignHCenter|Qt::AlignTop|Qt::TextSingleLine,
                           metrics.elidedText(line,Qt::ElideRight,detailBand.width()));
                top+=metrics.lineSpacing();
            }
        }else p.drawText(detailBand,Qt::AlignHCenter|Qt::AlignTop,detail);
        if(symbol=="battery"&&!batteryRuntimeText.isEmpty()){
            const int inset=8;
            const QRectF runtimeBand(inset,height()*.745,width()-2*inset,33*k);
            int pixels=qMax(1,qRound(20*k));
            f.setPixelSize(pixels);
            while(pixels>1&&QFontMetrics(f).horizontalAdvance(batteryRuntimeText)>runtimeBand.width())
                f.setPixelSize(--pixels);
            p.setFont(f);p.setPen(QColor(light?"#53667c":"#aebbc9"));
            p.drawText(runtimeBand,Qt::AlignCenter|Qt::TextSingleLine,batteryRuntimeText);
        }
    }
};
class BatteryCapsule final:public Capsule {
public:
    bool plugged=false;
    explicit BatteryCapsule(QWidget *parent):Capsule("battery","—",parent){}
};
class WorkCapsule final:public Capsule {
    QVariantAnimation hold;
    QTimer completed;
    qreal progress=0;
    bool swallowRelease=false;
    QPoint pressedAt;
    void showProgress(qreal value){
        progress=value;
        setProperty("holdProgress",value);
        update();
    }
    void clearProgress(){
        hold.stop();
        completed.stop();
        showProgress(0);
    }
public:
    std::function<bool()> canArmSingle,armSingle;
    explicit WorkCapsule(QWidget *parent):Capsule("work","待拍摄",parent){
        hold.setDuration(650);
        hold.setStartValue(0.);
        hold.setEndValue(1.);
        completed.setSingleShot(true);
        completed.setInterval(220);
        connect(&hold,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){showProgress(value.toReal());});
        connect(&hold,&QVariantAnimation::finished,this,[this]{
            if(!isDown()){clearProgress();return;}
            swallowRelease=true;
            setDown(false);
            if(armSingle&&armSingle())completed.start();
            else clearProgress();
        });
        connect(&completed,&QTimer::timeout,this,[this]{clearProgress();});
    }
protected:
    void paintEvent(QPaintEvent *event)override{
        Capsule::paintEvent(event);
        if(progress<=0)return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor("#43df8d"),4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        const QRectF edge=QRectF(rect()).adjusted(4,4,-4,-4);
        QPainterPath border;
        const qreal r=30;
        border.moveTo(edge.center().x(),edge.top());
        border.lineTo(edge.right()-r,edge.top());
        border.quadTo(edge.topRight(),QPointF(edge.right(),edge.top()+r));
        border.lineTo(edge.right(),edge.bottom()-r);
        border.quadTo(edge.bottomRight(),QPointF(edge.right()-r,edge.bottom()));
        border.lineTo(edge.left()+r,edge.bottom());
        border.quadTo(edge.bottomLeft(),QPointF(edge.left(),edge.bottom()-r));
        border.lineTo(edge.left(),edge.top()+r);
        border.quadTo(edge.topLeft(),QPointF(edge.left()+r,edge.top()));
        border.lineTo(edge.center().x(),edge.top());
        const qreal length=border.length()*progress;
        const int parts=qMax(1,qCeil(length/5));
        QPolygonF lit;
        for(int i=0;i<=parts;++i)lit<<border.pointAtPercent(border.percentAtLength(length*i/parts));
        painter.drawPolyline(lit);
    }
    void mousePressEvent(QMouseEvent *event)override{
        Capsule::mousePressEvent(event);
        if(event->button()!=Qt::LeftButton)return;
        clearProgress();
        swallowRelease=false;
        pressedAt=event->pos();
        if(isDown()&&canArmSingle&&canArmSingle())hold.start();
    }
    void mouseMoveEvent(QMouseEvent *event)override{
        if(hold.state()==QAbstractAnimation::Running){
            const int tolerance=qBound(24,width()/5,40);
            const QPointF offset=event->pos()-pressedAt;
            if(!(event->buttons()&Qt::LeftButton)||QPointF::dotProduct(offset,offset)>tolerance*tolerance){
                clearProgress();
                setDown(false);
                swallowRelease=true;
            }
            // Keep the press while the pointer jitters just outside the capsule.
            // The ordinary button hit area still determines where a press starts.
            event->accept();
            return;
        }
        if(swallowRelease){event->accept();return;}
        Capsule::mouseMoveEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event)override{
        if(swallowRelease&&event->button()==Qt::LeftButton){swallowRelease=false;event->accept();return;}
        clearProgress();
        Capsule::mouseReleaseEvent(event);
    }
};
class EmptyPhoto:public QWidget {
public:QString message="请连接后背，准备好后开始接收";
    explicit EmptyPhoto(QWidget *p):QWidget(p){setAttribute(Qt::WA_TransparentForMouseEvents);}
    void paintEvent(QPaintEvent*)override{QPainter p(this);const bool light=property("light").toBool();p.fillRect(rect(),QColor(light?"#edf0f5":"#050608"));const double k=qMin(width()/1400.,height()/1000.);int cy=height()/2;glyph("photo",light).paint(&p,QRect(width()/2-65*k,cy-175*k,130*k,130*k));QFont f=font();f.setPixelSize(48*k);f.setBold(true);p.setFont(f);p.setPen(QColor(light?"#18212b":"#ffffff"));p.drawText(QRect(10,cy-10*k,width()-20,75*k),Qt::AlignCenter,"等待第一张照片");f.setPixelSize(28*k);f.setBold(false);p.setFont(f);p.setPen(QColor(light?"#57677a":"#b9bec4"));p.drawText(QRect(35,cy+75*k,width()-70,100*k),Qt::AlignHCenter|Qt::AlignTop|Qt::TextWordWrap,message);}
};
QPushButton *button(QString text,std::function<void()> call,QWidget *p=nullptr){auto *b=new QPushButton(text,p);b->setMinimumHeight(64);QObject::connect(b,&QPushButton::clicked,b,std::move(call));return b;}
QPushButton *albumButton(const QString &text,std::function<void()> call){
    auto *control=new TouchAction(text);
    control->setMinimumHeight(64);
    QObject::connect(control,&QPushButton::clicked,control,std::move(call));
    return control;
}
void hideScrollIndicators(QAbstractScrollArea *area){
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
}
void kinetic(QAbstractScrollArea *area){QScroller::grabGesture(area->viewport(),QScroller::TouchGesture);auto *s=QScroller::scroller(area->viewport());auto p=s->scrollerProperties();p.setScrollMetric(QScrollerProperties::MousePressEventDelay,0.);p.setScrollMetric(QScrollerProperties::DragStartDistance,.003);p.setScrollMetric(QScrollerProperties::FrameRate,QScrollerProperties::Fps60);s->setScrollerProperties(p);}
class SettingsModuleButton final : public QPushButton {
    bool tracking=false, moved=false, returning=false;
    QPointF start, last;
    QElapsedTimer touchClock;
    bool releasedOverOtherRow() const {
        if(rect().contains(mapFromGlobal(last.toPoint()))||!parentWidget())return false;
        // Preserve tolerance in the neutral gap, never activate the previous
        // row if the release is geometrically over a different visible row.
        const auto rows=parentWidget()->findChildren<QPushButton *>(
            QStringLiteral("moduleEntry"),Qt::FindDirectChildrenOnly);
        for(auto *row:rows)
            if(row!=this&&row->isVisible()&&row->rect().contains(row->mapFromGlobal(last.toPoint())))return true;
        return false;
    }
public:
    std::function<void(QEvent::Type,const QPoint &,qint64)> returnPage;
    std::function<bool()> sidebarScrollable;
    std::function<bool()> stopSidebarCoast;
    std::function<void()> tapFeedback;
    SettingsModuleButton(){
        setAttribute(Qt::WA_AcceptTouchEvents);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    }

protected:
    bool event(QEvent *event) override {
        const auto type=event->type();
        if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&
           type!=QEvent::TouchEnd&&type!=QEvent::TouchCancel)
            return QPushButton::event(event);

        const auto *touch=static_cast<QTouchEvent*>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        const auto points=touch->points();
        if(!points.isEmpty())last=points.first().globalPosition();
#else
        const auto points=touch->touchPoints();
        if(!points.isEmpty())last=points.first().screenPos();
#endif
        if(type==QEvent::TouchBegin){
            touchClock.start();
            tracking=points.size()==1&&rect().contains(mapFromGlobal(last.toPoint()));
            returning=false;
            if(stopSidebarCoast)stopSidebarCoast();
            moved=false; // Stopping prior inertia is not movement of this finger.
            start=last;
            setDown(tracking&&!moved);
        }else if(tracking){
            if(type==QEvent::TouchCancel||points.size()>1){
                tracking=false;
                setDown(false);
                if(returning)returnPage(QEvent::TouchCancel,last.toPoint(),touchClock.elapsed());
                returning=false;
            }else{
                const auto delta=last-start;
                const bool scroll=sidebarScrollable&&sidebarScrollable();
                if(!returning&&returnPage&&(scroll?qAbs(delta.y()):-delta.y())>32&&qAbs(delta.y())>qAbs(delta.x())*1.45){
                    returning=true;
                    returnPage(QEvent::TouchBegin,start.toPoint(),0);
                }
                moved|=returning||QLineF(start,last).length()>24||
                    !rect().adjusted(-14,-14,14,14).contains(mapFromGlobal(last.toPoint()));
                if(type==QEvent::TouchUpdate){
                    setDown(!moved);
                    if(returning)returnPage(type,last.toPoint(),touchClock.elapsed());
                }else{
                    tracking=false;
                    setDown(false);
                    if(returning)returnPage(type,last.toPoint(),touchClock.elapsed());
                    else if(!moved&&isEnabled()&&!releasedOverOtherRow()){
                        if(tapFeedback)tapFeedback();
                        click();
                    }
                    returning=false;
                }
            }
        }
        event->accept();
        return true;
    }
};

class SettingsModuleIcon final : public QWidget {
    QIcon icon;
    QColor color;
public:
    SettingsModuleIcon(const QString &name,const QColor &color,QWidget *parent)
        : QWidget(parent),icon(glyph(name)),color(color){
        setFixedWidth(76);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const int side=qMin(72,qMin(width(),height()));
        const QRect square((width()-side)/2,(height()-side)/2,side,side);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRoundedRect(square,side*.24,side*.24);
        icon.paint(&painter,square.adjusted(side/10,side/10,-side/10,-side/10));
    }
};

class OpaqueSettingsPage final : public QWidget {
public:
    using QWidget::QWidget;
    std::function<void()> afterBackingPaint;

    void setBackground(const QColor &color){
        background=color.toRgb();
        background.setAlpha(255);
        setAttribute(Qt::WA_OpaquePaintEvent);
        update();
    }

protected:
    void paintEvent(QPaintEvent *)override{
        bool backingPaint=false;
        {
            QPainter painter(this);
            // The paint system clips this to the dirty region. Fill even when
            // Qt skips propagating the parent's backing-store background.
            painter.fillRect(rect(),background);
            if(afterBackingPaint&&painter.isActive()){
                auto *store=backingStore();
                backingPaint=store&&painter.paintEngine()->paintDevice()==store->paintDevice();
            }
        }
        if(backingPaint)afterBackingPaint();
    }

private:
    QColor background;
};

class SettingsRevealStrip final : public QWidget {
public:
    explicit SettingsRevealStrip(QWidget *owner):QWidget(owner){
        setObjectName("settingsFirstReveal");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setFocusPolicy(Qt::NoFocus);
        hide();
    }
    QImage source;
    int rows=0;
    std::function<void()> firstPaint;
protected:
    void paintEvent(QPaintEvent *)override{
        if(source.isNull())return;
        {
            QPainter p(this);
            p.drawImage(QPoint(0,height()-rows),source);
        }
        if(firstPaint)std::exchange(firstPaint,{})();
    }
};

class Shell:public QWidget {
    TouchShellControls c;
    AlbumPhoto *albumPhoto;
    QWidget *photoPanel=nullptr;
    QLabel *quickProtocol,*quickCharge; QLabel *settingsBattery,*settingsVoltage,*settingsProtocol,*settingsSoc;
    QProgressBar *settingsSocBar;
    QProcess batteryAdc,powerProc,displayPoll;
    ApplianceSettings *advanced=nullptr;
    QJsonObject batteryState;
    BatteryTelemetryDebounce batteryTelemetry;
    QElapsedTimer lastBatterySample;
    QTimer batteryFreshnessDeadline, batteryEstimateDeadline;
    QTimer *batteryTimer=nullptr,*hardwareTimer=nullptr;
    bool displayAwake=true,sleepPowerCut=false,cutRetried=false;
    bool displayWasOff=false,ignoreDisplayPoll=false,displayCommandOn=false;
    bool powerKeyReady=false,screenGuardRequested=false;
    QProcess displayCommand;
    int restoreBrightness=-1;
    int resumeMode=0;
    bool powerAvailable=false,powerOn=false,awaitingOff=false,turning=false,rotating=false;
    QElapsedTimer drainTime;
    QString powerAction;
    enum ShootMode { Continuous, Single, PowerOff };
    ShootMode mode=Single;
    int deferredMode=-1;
    bool startContinuous=false;
    QDeadlineTimer startAfter;
    QElapsedTimer armFailureAnimation;
    QString armRejection;
    QElapsedTimer bridgeAge;
    FirewireBridge::State bridgeState=FirewireBridge::State::Unknown;
    QLabel *modeDescription;
    TouchSettings::ErrorDetails *workError,*storageError;
    QLabel *workCpuTemperature;
    QString powerError;
    QPushButton *flipButton;
    QLabel *screenSun=nullptr,*settingsBrightness=nullptr,*sleepLimit=nullptr;
    QLabel *touchWakeNote=nullptr;
    QPointer<TouchSettings::OperationDialog> shutdownFeedback;
    QComboBox *sleepValues;
    QWidget *screenControls,*sleepWheel;
    QComboBox *orientationValues=nullptr;
    StatusGauge *batteryGauge,*chargeGauge;
    QuickStorageCard *internalGauge,*sdGauge;
    QWidget *batteryDetails;
    static constexpr int batteryGaugeStackHeight=290;
    double lastBatteryVolts=-1.;
    std::optional<double> lastBatteryWatts;
    BatteryRuntime batteryRuntime;
    QElapsedTimer batteryRuntimeClock;
    static QString batteryRuntimeLabel(const BatteryRuntimeReading &reading){
        if(reading.flow==BatteryFlow::Outlet)return {};
        const bool charging=reading.flow==BatteryFlow::Charging;
        const QString suffix=charging?"充满":"续航";
        const auto minutes=reading.minutes;
        if(!minutes)return "估算中";
        if(!*minutes)return charging?"10 分钟内充满":"续航不足 10 分钟";
        if(*minutes<60)return QString("约 %1 分钟%2").arg(*minutes).arg(suffix);
        if(*minutes%60==0)return QString("约 %1 小时%2").arg(*minutes/60).arg(suffix);
        return QString("约 %1 小时 %2 分%3").arg(*minutes/60).arg(*minutes%60).arg(suffix);
    }
    void displayBatteryReadings(const QJsonObject &state,bool connected,bool full=false,bool countGap=true){
        if(connected!=battery->plugged)lastBatteryWatts.reset();
        const auto voltage=state["millivolts"];
        const auto charging=state["charge_milliwatts"],discharging=state["discharge_milliwatts"];
        std::optional<double> watts;
        if(charging.isDouble()||discharging.isDouble())
            watts=(charging.toDouble()-discharging.toDouble())/1000.;
        if(voltage.isDouble())lastBatteryVolts=voltage.toDouble()/1000.;
        if(watts)lastBatteryWatts=watts;
        const bool staleVoltage=!voltage.isDouble()&&lastBatteryVolts>=0;
        const QString voltageText=lastBatteryVolts>=0?QString::number(lastBatteryVolts,'f',2)+" V":"—";
        batteryGauge->setReading(voltageText,battery->batteryPercent/100.,staleVoltage);
        QString detail=lastBatteryVolts>=0?QString::number(lastBatteryVolts,'f',3)+" V":"—";
        if(staleVoltage)detail+=" · 上次";
        settingsVoltage->setText("电池组电压  "+detail); refreshSettingsSoc();
        if(!batteryRuntimeClock.isValid())batteryRuntimeClock.start();
        const auto reading=batteryRuntime.update(battery->batteryPercent,watts,connected,full,batteryRuntimeClock.elapsed(),countGap);
        if(!watts&&reading.flow==BatteryFlow::Unknown)lastBatteryWatts.reset();
        chargeGauge->setPowerReading(lastBatteryWatts,connected,!watts&&lastBatteryWatts.has_value());
        if(watts&&battery->batteryPercent>=0&&
           ((reading.flow==BatteryFlow::Charging&&*watts>BatteryRuntime::minimumDischargeWatts)||
            (reading.flow==BatteryFlow::Discharging&&*watts< -BatteryRuntime::minimumDischargeWatts)))
            batteryEstimateDeadline.start(BatteryTelemetryDebounce::maxAgeMs);
        else if(reading.flow==BatteryFlow::Outlet)batteryEstimateDeadline.stop();
        const bool outlet=reading.flow==BatteryFlow::Outlet;
        battery->setChargerActive(reading.flow==BatteryFlow::Charging);
        const QString runtime=batteryRuntimeLabel(reading);
        if(battery->externalPowerOnly!=outlet||battery->batteryRuntimeText!=runtime){
            battery->externalPowerOnly=outlet;
            battery->batteryRuntimeText=runtime;
            battery->update();
        }
        const auto &shownState=state.isEmpty()?batteryState:state;
        const bool shownFull=full||(!watts&&shownState["complete"].toBool()&&outlet);
        const bool terminationUnconfirmed=shownState["hardware_terminated"].toBool()&&!shownFull;
        const QString status=outlet&&!terminationUnconfirmed
            ?(shownFull?QString("已充满"):QString("外部供电")):settingsBattery->text();
        QString description=battery->title+" 电池 · "+status;
        if(batteryState["soc_voltage_estimated"].toBool())description+=" · 电量估算";
        if(!runtime.isEmpty())description+=" · "+runtime;
        battery->setAccessibleDescription(description);
    }
    void batterySampleFailed(){
        if(batteryTelemetry.unavailable())batteryUnavailable();
        else displayBatteryReadings({},battery->plugged);
    }
    void refreshSettingsSoc(){
        const int level=battery->batteryPercent;
        settingsSoc->setText(level<0?QString("—"):QString::number(level)+"%");
        settingsSocBar->setValue(qMax(0,level));
        settingsSocBar->setAccessibleDescription(level<0?QString("电量不可用"):settingsSoc->text());
    }
    void batteryUnavailable(){
        // A missing charger IC/helper is not an unplug or a 0% battery.
        // Do not reuse the previous good "charging"/plug state as a live result.
        batteryState={}; batteryRuntime.reset();
        batteryFreshnessDeadline.stop();batteryEstimateDeadline.stop();
        protectBattery(-1,0);
        battery->batteryPercent=-1; battery->title="—"; battery->detail="电池状态未知";
        battery->plugged=false; battery->setChargerActive(false); battery->externalPowerOnly=false;
        battery->batteryRuntimeText.clear();
        lastBatteryWatts.reset();lastBatteryVolts=-1.;
        batteryGauge->setReading("—",-1.,false);
        chargeGauge->setPowerReading(std::nullopt,false,false);
        refreshSettingsSoc(); settingsVoltage->setText("电池组电压  —"); settingsBattery->setText("无法读取电池状态");
        settingsProtocol->setText("—"); quickCharge->setText("无法读取电池状态");quickProtocol->setText("—");
        battery->setAccessibleDescription("电池状态未知 · 无法读取充电芯片");battery->update();
    }
    QWidget *storageDials;
    CapsuleSegments *modes,*soundModes;
    QCheckBox *soundMaster;
    void readPower(QString action){
        if(powerProc.state()!=QProcess::NotRunning)return;
        powerAction=action;
        powerProc.start("python3",{qEnvironmentVariable("PHASEONE_PORT_POWER_HELPER",QCoreApplication::applicationDirPath()+"/../share/tools/port_power.py"),action});
    }
    void powerResult(){
        const auto v=QJsonDocument::fromJson(powerProc.readAllStandardOutput()).object();
        const bool success=v["configured"].toBool();
        const bool writing=powerAction=="on"||powerAction=="off";
        turning=false;
        const bool wasAvailable=powerAvailable;
        powerAvailable=success;
        if(success){
            const bool enabled=v["enabled"].toBool();
            const bool changed=!wasAvailable||enabled!=powerOn;
            if(c.blockCameraPower&&(!wasAvailable||writing||enabled!=powerOn))c.blockCameraPower(!enabled||awaitingOff);
            powerOn=enabled;
            if(!enabled)mode=PowerOff;
            else{
                if(mode==PowerOff)mode=Single;
                if(powerAction=="on"&&startContinuous)startAfter.setRemainingTime(1200);
            }
            if(changed&&c.cameraPowerChanged)c.cameraPowerChanged(enabled);
            if(writing)powerError.clear();
            if(powerAction=="on")sleepPowerCut=false;
            if(powerAction=="on"&&!startContinuous)QTimer::singleShot(1200,this,[this]{if(powerOn&&c.refresh->isEnabled())c.refresh->click();});
        }else{
            if(writing){
                if(powerAction=="on"&&startContinuous)armRejection=v["error"].toString("无法打开后背供电");
                startContinuous=false;
                mode=powerOn?Single:PowerOff;
                if(powerOn&&c.blockCameraPower)c.blockCameraPower(false);
            }
            if(writing&&powerAction=="on")sleepPowerCut=false;
            if(writing||!wasAvailable)powerError=v["error"].toString("供电状态暂不可用");
        }
        const int queuedMode=deferredMode;
        deferredMode=-1;
        if(queuedMode>=0&&success)chooseMode(queuedMode);
        else poll();
    }
    void chooseMode(int selected){
        const auto next=static_cast<ShootMode>(selected);
        if(shutdownPending||turning||awaitingOff||state()["frame_receiving"].toBool())return;
        sleepPowerCut=false;
        deferredMode=-1;
        powerError.clear();
        armRejection.clear();
        armFailureAnimation.invalidate();
        if(next==PowerOff){
            if(!powerAvailable){powerError="暂时无法切换后背电源";poll();return;}
            startContinuous=false;
            awaitingOff=true;
            drainTime.start();
            if(c.blockCameraPower)c.blockCameraPower(true);
        }else{
            if(!powerOn&&powerAvailable&&powerProc.state()!=QProcess::NotRunning){
                deferredMode=selected;
                powerError="核对供电状态后开启后背";
                poll();
                return;
            }
            mode=next;
            startContinuous=next==Continuous;
            startAfter=QDeadlineTimer();
            if(next==Single&&state()["listening"].toBool()&&c.cancel->isEnabled())c.cancel->click();
            if(powerAvailable&&!powerOn){turning=true;readPower("on");}
        }
        poll();
    }
    bool canArmSingle()const{
        const auto current=state();
        return mode==Single&&!shutdownPending&&!awaitingOff&&!turning&&!exporting&&!exportPending&&
               !current["listening"].toBool()&&!current["busy"].toBool();
    }
    bool requestArm(bool single){
        if(softwareUpdating())return false;
        armFailureAnimation.invalidate();
        armRejection=selectedStorageFailure();
        if(!armRejection.isEmpty())return false;
        if(c.startCapture&&c.startCapture(single))return true;
        if(!state()["arm_failed"].toBool())armRejection="暂时无法启动接收，请检查后背及保存位置后重试。";
        return false;
    }
    bool armSingle(){
        if(!canArmSingle())return false;
        const bool started=requestArm(true);
        poll();
        return started;
    }
    QJsonObject webCommand(const QJsonObject &request){
        const auto action=request["action"].toString();
        auto *whiteBalance=qobject_cast<QComboBox*>(c.whiteBalance.value(0));
        auto *temperature=findChild<QSpinBox*>("wbTemperature");
        auto *tint=findChild<QSpinBox*>("wbTint");
        auto current=state();
        const bool blocked=softwareUpdating()||startupBatteryPending||shutdownPending||exporting||exportPending||turning||awaitingOff||
            bool(diagnostic)||current["frame_receiving"].toBool();
        const auto failure=[](const QString &reason){return QJsonObject{{"error",reason}};};
        if(action!="state"){
            if(blocked)return failure("机身正在执行其他操作");
            const auto value=request["value"];
            if(action=="mode"||action=="single"){
                const auto requested=action=="single"?QString("single"):value.toString();
                if(requested=="off"&&!powerAvailable)return failure("后背供电控制暂不可用");
                if(requested=="single"){
                    if(mode!=Single||(powerAvailable&&!powerOn))chooseMode(Single);
                }
                else if(requested=="continuous")chooseMode(Continuous);
                else if(requested=="off")chooseMode(PowerOff);
                else return failure("未知拍摄模式");
            }else if(action=="arm"){
                if((powerAvailable&&!powerOn)||!canArmSingle())return failure("请先选择单张，并等待后背空闲");
                if(!armSingle()){
                    const auto reason=armRejection.isEmpty()?state()["failure_detail"].toString():armRejection;
                    return failure(reason.isEmpty()?QString("目前无法单次预位"):reason);
                }
            }else if(action=="iso"){
                const int selection=c.iso->findData(value.toInt(-1));
                if(!c.setIso->isEnabled()||selection<0)return failure("当前后背无法使用该 ISO");
                c.iso->setCurrentIndex(selection);
                c.setIso->click();
            }else if(action=="wb"){
                const auto preset=value.toString();
                const int index=whiteBalance?whiteBalance->findData(preset):-1;
                if(index<0||preset=="locked")return failure("该白平衡需要在机身上设定");
                if(preset=="custom-temperature"){
                    if(!temperature||!tint)return failure("自定白平衡暂不可用");
                    const int t=request["temperature"].toInt(-1), g=request["tint"].toInt(-1000);
                    if(t<temperature->minimum()||t>temperature->maximum()||g<tint->minimum()||g>tint->maximum())
                        return failure("自定色温或色调超出范围");
                    temperature->setValue(t);
                    tint->setValue(g);
                }
                whiteBalance->setCurrentIndex(index);
            }else return failure("不支持此控制操作");
            current=state();
        }
        QJsonArray isos, balances;
        for(int i=0;i<c.iso->count();++i)isos.append(c.iso->itemData(i).toInt());
        if(whiteBalance)for(int i=0;i<whiteBalance->count();++i){
            const auto id=whiteBalance->itemData(i).toString();
            if(id!="locked"||whiteBalance->currentIndex()==i)
                balances.append(QJsonObject{{"id",id},{"label",whiteBalance->itemText(i)}});
        }
        const auto descriptor=c.devices->currentData().toJsonObject();
         const auto selectedMode=awaitingOff||(turning&&powerAction=="off")?PowerOff:mode;
         const QString backModel=powerAvailable&&!powerOn?QString():descriptor["model"].toString();
         auto capture=current["capture"];
         if(capture.isObject()&&(shutdownPending||selectedMode==PowerOff)){
             auto snapshot=capture.toObject();
             snapshot["active"]=QJsonValue::Null;
             snapshot["result"]=QJsonValue::Null;
             capture=snapshot;
         }
        return {{"model",backModel},{"work",work->title},{"battery",battery->batteryPercent},
                {"storage",storage->title+" · "+storage->detail},
                {"home",QJsonObject{{"light",prefs.value("lightTheme",false).toBool()},
                    {"back_title",back->title},{"back_detail",back->detail},
                    {"work_detail",work->detail},
                    {"work_busy",work->working},{"work_ring",work->workRingColor.name()},
                    {"assist",assist->detail},{"charging",battery->working},
                    {"storage_title",storage->title},{"storage_detail",storage->detail},
                    {"storage_fault",storage->storageUnavailable},{"screen",screen->detail}}},
                {"medium",prefs.value("medium","internal").toString()},
                 {"photo_revision",current["photo_revision"]},
                 {"capture",capture},
                {"mode",selectedMode==Continuous?"continuous":selectedMode==Single?"single":"off"},
                {"mode_allowed",!blocked},{"off_allowed",!blocked&&powerAvailable},
                {"arm_allowed",!blocked&&(!powerAvailable||powerOn)&&canArmSingle()},
                 {"arm_status",(!armRejection.isEmpty()||current["arm_failed"].toBool())?"failed":
                    (current["ready"].toBool()||current["frame_receiving"].toBool())?"ready":
                    current["listening"].toBool()?"pending":current["single_armed_once"].toBool()?"finished":"idle"},
                {"iso_allowed",!blocked&&c.setIso->isEnabled()},{"wb_allowed",!blocked&&whiteBalance},
                {"iso",c.iso->currentData().toInt()},{"isos",isos},{"white_balances",balances},
                {"wb_id",whiteBalance?whiteBalance->currentData().toString():QString()},
                {"temperature",temperature?temperature->value():5500},{"tint",tint?tint->value():0},
                {"failure",armRejection.isEmpty()?current["failure_detail"].toString():armRejection}};
    }
    int workQuickHeight(bool failed)const{return qMin((failed?620:490)+((cpuTemperature>=0||qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1)?78:0),height()-44);}
    void workQuick(){showQuick("工作状态",{modes,modeDescription,workCpuTemperature,workError,soundModes},work);poll();}

    QPoint gridOrigin,gridLast;
    bool gridMoved=false, gridTracking=false, gridAtTop=false, gridReturning=false;
    bool gridLongPressed=false, gallerySelecting=false;
    QTimer gridHold;
    QElapsedTimer gridInputClock;
    QElapsedTimer galleryTouchStamp;
    QMap<QString,QJsonObject> gallerySelection;
    QString galleryMedium="internal";
    CapsuleSegments *gallerySource;
    QGridLayout *galleryHeader;
    QPushButton *gallerySelect,*galleryShare,*galleryDelete;
    QStackedWidget *galleryFooter=nullptr;
    AlbumShare *albumSharing;
    Capsule *quickAnchor=nullptr;
    QPersistentModelIndex gridPressed;
    qreal homeSpan=0;
    QPointF homeCenter;
    QPointer<QObject> homePinchTarget;
    QPointer<QObject> zoomTapTarget;
    QPoint zoomTapStart,zoomTapLast;
    bool zoomTapMoved=false;
    void adjacentPhoto(int direction){
        const int from=galleryModel->itemForId(albumPhoto->targetId());
        const int next=galleryModel->neighbor(from,direction);
        if(next>=0)showAlbumPhoto(galleryModel->index(next),direction);
    }
    void showAlbumPhoto(const QModelIndex &index,int direction=0){
        const auto *entry=galleryModel->photo(index.row());
        if(!entry)return;
        if(!direction){
            gallery->setCurrentIndex(index);
            gallery->scrollTo(index,QAbstractItemView::EnsureVisible);
        }
        QScroller::scroller(gallery->viewport())->stop();
        photoPanel->setGeometry(galleryPage->rect());
        photoPanel->show();photoPanel->raise();
        photoPanel->layout()->activate();
        galleryThumbnails.stop();
        if(thumbnailCancel)thumbnailCancel->store(true);
        albumPhoto->open(*entry,galleryImages.object(entry->key()),direction);
        albumPhoto->setFocus();
    }
    void returnToGrid(){
        const int displayed=galleryModel->itemForId(albumPhoto->displayedId());
        if(displayed>=0){
            const auto index=galleryModel->index(displayed);
            gallery->setCurrentIndex(index);
            gallery->scrollTo(index,QAbstractItemView::EnsureVisible);
        }
        photoPanel->hide();albumPhoto->clear();gallery->setFocus();
        scheduleAlbumThumbnails();
    }
    void refreshGallerySelection(){
        invalidatePagePixels(galleryPage,"gallery selection changed");
        gallerySelect->setChecked(gallerySelecting);
        gallerySelect->setText(gallerySelecting?"完成":"选择");
        galleryShare->setText(QString("共享 · %1").arg(gallerySelection.size()));
        const bool hasSelection=gallerySelecting&&!gallerySelection.isEmpty();
        galleryFooter->setCurrentIndex(hasSelection?1:0);
        gallery->invalidateTiles();
    }
    QJsonArray selectedGalleryPhotos()const{
        QJsonArray chosen;
        for(const auto &selection:gallerySelection)chosen.append(selection);
        return chosen;
    }
    void galleryFilesChanged(){
        clearGallerySelection();
        loadGallery(false);
    }
    void clearGallerySelection(){
        gallerySelecting=false;
        gallerySelection.clear();
        refreshGallerySelection();
    }
    void activateGalleryItem(const QModelIndex &index,bool select=false){
        const auto *entry=galleryModel->photo(index.row());
        if(!entry||shownAlbumKey.isEmpty()||((select||gallerySelecting)&&!gallerySelect->isEnabled()))return;
        gallery->setCurrentIndex(index);
        if(!gallerySelecting&&!select){showAlbumPhoto(index);return;}
        gallerySelecting=true;
        const auto key=entry->id();
        if(!select&&gallerySelection.contains(key))gallerySelection.remove(key);
        else gallerySelection.insert(key,index.data(Qt::UserRole+1).toJsonObject());
        refreshGallerySelection();
    }
    void galleryPointer(QEvent::Type type,const QPoint &global){
        auto *viewport=gallery->viewport();
        auto *scroller=QScroller::scroller(viewport);
        const auto pos=viewport->mapFromGlobal(global);
        gridLast=global;
        if(type==QEvent::TouchBegin){
            // Qt's default timestamp is zero: supply elapsed input time so
            // QScroller can compute release velocity on Qt 5 as well.
            if(!gridInputClock.isValid())gridInputClock.start();
            gridLongPressed=gridReturning=false;
            gridTracking=true;
            gridMoved=scroller->state()==QScroller::Scrolling||scroller->state()==QScroller::Dragging;
            gridAtTop=!gridMoved&&gallery->verticalScrollBar()->value()==gallery->verticalScrollBar()->minimum();
            gridOrigin=global;
            gridPressed=gallery->indexAt(pos);
            scroller->handleInput(QScroller::InputPress,pos,gridInputClock.elapsed());
            if(gridPressed.isValid()&&!gridMoved)gridHold.start();
            // Prime at the top edge before GalleryPointer forwards its
            // delayed synthetic TouchBegin on a downward close gesture.
            // Leave ordinary thumbnail taps/scrolls below this band alone.
            if(gridAtTop&&activePage==galleryPage&&!settlingPage&&
               pos.y()>=0&&pos.y()<qMin(72,viewport->height()/8))
                queuePagePixels(galleryPage);
            return;
        }
        if(!gridTracking)return;
        const auto delta=global-gridOrigin;
        const int drift=qMax(22,2*QApplication::startDragDistance());
        const bool cancelled=type==QEvent::TouchCancel;
        gridMoved|=cancelled||delta.manhattanLength()>drift;
        if(gridMoved||type!=QEvent::TouchUpdate)gridHold.stop();
        if(gridAtTop&&gridMoved&&!gridReturning&&!gridLongPressed&&!cancelled){
            if(delta.y()<-10)gridAtTop=false;
            else if(delta.y()>drift&&delta.y()>qAbs(delta.x())*1.3){
                scroller->stop();
                gridReturning=true;
                pageTouch(QEvent::TouchBegin,gridOrigin);
            }
        }
        if(gridReturning)pageTouch(type,global);
        else if(!gridLongPressed&&type==QEvent::TouchUpdate&&gridMoved)
            scroller->handleInput(QScroller::InputMove,pos,gridInputClock.elapsed());
        else if(!gridLongPressed&&type==QEvent::TouchEnd&&gridMoved)
            scroller->handleInput(QScroller::InputRelease,pos,gridInputClock.elapsed());
        else if(type!=QEvent::TouchUpdate)scroller->stop();
        if(!gridReturning&&preparedPage==galleryPage&&!settlingPage&&
           (type!=QEvent::TouchUpdate||gridLongPressed||!gridAtTop||
            (gridMoved&&qAbs(delta.x())>=qAbs(delta.y()))))
            clearPagePixels();
        if(type!=QEvent::TouchUpdate){
            gridReturning=gridTracking=false;
            if(!cancelled&&!gridLongPressed&&!gridMoved&&gridPressed.isValid()&&
               gallery->indexAt(pos)==gridPressed)
                activateGalleryItem(gridPressed);
        }
    }
    void changeGalleryMedium(int index){
        const QString key=index?"sd":"internal";
        if(galleryMedium==key)return;
        returnToGrid();
        rememberAlbumAnchor();
        galleryMedium=key;
        gallerySource->reflect(index);
        clearGallerySelection();
        loadGallery();
    }
    void positionGallerySource(bool narrow){
        gallerySelect->setMinimumSize(narrow?100:154,narrow?110:128);
        galleryShare->setMinimumSize(narrow?120:264,narrow?110:128);
        galleryDelete->setMinimumSize(narrow?120:264,narrow?110:128);
        int row,column,rows,columns;
        galleryHeader->getItemPosition(galleryHeader->indexOf(gallerySource),&row,&column,&rows,&columns);
        if(bool(row)==narrow)return;
        galleryHeader->removeWidget(gallerySource);
        galleryHeader->addWidget(gallerySource,narrow?1:0,narrow?0:1,1,narrow?3:1);
    }
QWidget *home,*canvas,*galleryPage,*settingsPage,*quick,*quickBody,*vault;
    EmptyPhoto *empty;WorkCapsule *work;BatteryCapsule *battery;Capsule *back,*assist,*storage,*screen;QList<Capsule*> capsules;
    AlbumGridView *gallery;
    AlbumGridModel *galleryModel;
    AlbumTimeline *galleryTimeline;
    QLabel *galleryMonth,*galleryDateBubble;
    QLabel *galleryTitle,*quickTitle,*storageText,*storageHint,*screenText;
    QVBoxLayout *quickItems;
    int visibleGalleryMonth=-1;
    QTimer galleryThumbnails,galleryLayout,galleryRefresh;
    QCache<QString,AlbumCatalog::Image> galleryImages{28*1024*1024};
    QCache<QString,QDeadlineTimer> galleryThumbnailFailures{512};
    struct KnownAlbum {
        QString key;
        AlbumCatalog::Snapshot snapshot;
        AlbumGridModel::Anchor anchor;
    };
    // Two in-process snapshots, one per source. A new process starts cold;
    // no indexes or thumbnails are written to either volume.
    QHash<QString,KnownAlbum> knownAlbums;
    QString shownAlbumKey;
    bool albumScanning=false;
    QThread *thumbnailWorker=nullptr;
    std::shared_ptr<std::atomic<bool>> thumbnailCancel;
    QSlider *brightness;QCheckBox *zebra,*peak;QPushButton *internalButton,*sdButton;
    TouchSettings::StatusMark *galleryMark,*rotationMark;
    QSettings prefs=touchPreferences();QWidget *activePage=nullptr;
    QProcess frequencyPolicy;
    bool frequencyPolicyRequest=false;
    QPropertyAnimation quickSlide,quickExit;
    GpuCompositionLayer *composition=nullptr,*quickLayer=nullptr;
    QVariantAnimation pageComposition,quickComposition;
    QTimer preparePage,prepareQuick,checkSettings;
    TouchSettings::SettingsMotionSnapshot settingsSnapshot;
    QStackedWidget *settingsModules=nullptr;
    const int nativeSettingsMode=qEnvironmentVariableIntValue("PHASEONE_SETTINGS_FAST_NATIVE_COLD");
    const bool fastNativeCold=nativeSettingsMode==1||nativeSettingsMode==2;
    bool settingsPrewarmPending=nativeSettingsMode==2&&qEnvironmentVariableIntValue("PHASEONE_SETTINGS_NATIVE_PREWARM")==1;
    OpaqueSettingsPage *opaqueSettingsPage=nullptr;
    bool settingsLayoutDirty=true,settingsPreparationQueued=false,settingsPreparationDeferredForGesture=false;
    enum : int { PrepareSettingsEvent=QEvent::User+24, TraceSettingsEvent=QEvent::User+25 };
    const bool requestNativeSettingsReveal=nativeSettingsMode==2&&qEnvironmentVariableIntValue("PHASEONE_SETTINGS_REVEAL_STRIP_NATIVE")==1;
    const bool enableNativeSettingsReveal=requestNativeSettingsReveal&&TouchSettings::SettingsRevealXcb::supportedPlatform();
    const bool enableSettingsReveal=requestNativeSettingsReveal||
        (nativeSettingsMode==2&&qEnvironmentVariableIntValue("PHASEONE_SETTINGS_REVEAL_STRIP")==1);
    SettingsRevealStrip *settingsReveal=nullptr;
    TouchSettings::SettingsRevealXcb nativeSettingsReveal;
    QTimer revealWatchdog;
    TouchSettings::SettingsMotionSnapshot revealState;
    QSize revealRegion;
    QPoint revealDestination;
    enum class RevealPhase { Idle, Widget, NativeStrip, NativePainting, NativeRetire };
    RevealPhase revealPhase=RevealPhase::Idle;
    static constexpr int SettingsRevealEvent=QEvent::User+26;
    QElapsedTimer settingsMotionClock;
    struct SettingsMotionSample {
        const char *stage,*result;
        qint64 start,end;
        int y;
    };
    SettingsMotionSample settingsMotionSamples[32];
    int settingsMotionSampleCount=0;
    qint64 settingsMotionMark()const{
        return settingsMotionClock.isValid()?settingsMotionClock.nsecsElapsed()/1000:-1;
    }
    void recordSettingsMotion(const char *stage,qint64 start,const char *result,int y=0){
        if(start<0||settingsMotionSampleCount==32)return;
        settingsMotionSamples[settingsMotionSampleCount++]={stage,result,start,settingsMotionMark(),y};
        if(settingsMotionSampleCount==1)
            QCoreApplication::postEvent(this,new QEvent(QEvent::Type(TraceSettingsEvent)),Qt::LowEventPriority);
    }
    // The initial photo-preview pane has stable controls. Other modules
    // can contain live status and asynchronous views and use native motion.
    const char *settingsSnapshotRejection()const{
        if(settingsModules->currentIndex()!=0)return "other-module";
        using Snapshot=TouchSettings::SettingsMotionSnapshot;
        const auto mismatch=settingsSnapshot.mismatch(settingsPage);
        if(mismatch!=Snapshot::Mismatch::None)return Snapshot::name(mismatch);
        if(!settingsSwitchesStill())return "switch-in-motion";
        return nullptr;
    }
    bool settingsSwitchesStill()const{
        for(auto *widget:settingsModules->currentWidget()->findChildren<QCheckBox *>())
            if(auto *toggle=dynamic_cast<TouchSettings::Switch *>(widget))
                if(toggle->motionInProgress())return false;
        return true;
    }
    void queueSettingsPixels(){
        if(settingsPreparationQueued)return;
        settingsPreparationQueued=true;
        // Coalesce lifecycle changes behind normal-priority events. QWidget
        // rasterization stays on the GUI thread, outside the input handlers.
        QCoreApplication::postEvent(this,new QEvent(QEvent::Type(PrepareSettingsEvent)),Qt::LowEventPriority);
    }
    const char *settingsIdleRejection()const{
        if(!isVisible())return "shell-hidden";
        if(!displayAwake)return "display-asleep";
        if(tracking||dragging||settlingPage)return "page-motion";
        if(activePage)return "active-page";
        if(quick->isVisible())return "quick-visible";
        if(!settingsPage->isHidden())return "settings-visible";
        if(QApplication::activeModalWidget())return "modal";
        if(work->working||(enableNativeSettingsReveal&&settingsPrewarmPending&&state()["busy"].toBool()))
            return "capture-busy";
        const auto *handle=window()->windowHandle();
        if(!handle||!handle->isExposed())return "not-exposed";
        return nullptr;
    }
    const char *settingsCompositionRejection()const{
        if(!composition)return "no-gpu-layer";
        if(!composition->usable())return "gpu-unusable";
        if(TouchMotion::reduced())return "reduced-motion";
        // Do not build a snapshot for a compositor that Settings may not start.
        if(nativeSettingsMode==2)return "native-comparison";
        if(fastNativeCold&&!composition->isValid())return "cold-context";
        return nullptr;
    }
    const char *settingsRasterRejection()const{
        if(const char *rejection=settingsCompositionRejection())return rejection;
        if(settingsModules->currentIndex()!=0)return "other-module";
        if(!settingsSwitchesStill())return "switch-in-motion";
        if(hasLiveLayer(settingsPage))return "live-gl";
        if(!TouchSettings::SettingsMotionSnapshot::fits(settingsPage->size()*settingsPage->devicePixelRatioF()))
            return "pixel-budget";
        return nullptr;
    }
    void prepareSettingsReveal(){
        if(!enableSettingsReveal||TouchMotion::reduced())return;
        const int count=qMin(TouchSettings::SettingsRevealXcb::maxRows,settingsPage->height());
        const QSize region(settingsPage->width(),count);
        const qreal ratio=settingsPage->devicePixelRatioF();
        // The QWidget strip also requires exact row alignment.
        if(count<8||ratio!=qFloor(ratio))return;
        const QSize physical=region*ratio;
        if(physical.isEmpty()||qint64(physical.width())*physical.height()>TouchSettings::SettingsRevealXcb::maxBytes/4)return;
        QImage image(physical,QImage::Format_ARGB32_Premultiplied);
        if(image.isNull())return;
        image.setDevicePixelRatio(ratio);
        image.fill(Qt::transparent);
        const auto mark=settingsMotionMark();
        const QRect bottom(0,settingsPage->height()-count,region.width(),count);
        settingsPage->render(&image,QPoint(),QRegion(bottom),QWidget::DrawChildren);
        if(settingsPage->size()!=size())return;
        for(int y=0;y<image.height();++y){
            const auto *line=reinterpret_cast<const QRgb *>(image.constScanLine(y));
            for(int x=0;x<image.width();++x)
                if(qAlpha(line[x])!=255)return;
        }
        if(revealState.store(settingsPage,std::move(image))!=TouchSettings::SettingsMotionSnapshot::Mismatch::None)return;
        revealRegion=region;
        // The X child uses its parent's top edge as the clip. This includes
        // the appliance's full-window central widget.
        const bool preparedNative=enableNativeSettingsReveal&&ratio==1&&
            nativeSettingsReveal.prepare(nativeRevealTarget(),revealState.pixels());
        if(!preparedNative&&!settingsReveal)settingsReveal=new SettingsRevealStrip(this);
        recordSettingsMotion("reveal.prepare",mark,preparedNative?"xcb-strip":"actual-strip",count);
    }
    bool settingsRevealFillsWindow()const{
        return size()==window()->size()&&mapTo(window(),QPoint())==QPoint();
    }
    QWindow *nativeRevealTarget()const{
        auto *handle=window()->windowHandle();
        if(!handle||!handle->isExposed()||handle->devicePixelRatio()!=1||
           settingsPage->devicePixelRatioF()!=1||!settingsRevealFillsWindow())return nullptr;
        return handle;
    }
    bool revealActive()const{return revealPhase!=RevealPhase::Idle;}
    void postSettingsReveal(){
        QCoreApplication::postEvent(this,new QEvent(QEvent::Type(SettingsRevealEvent)),Qt::LowEventPriority);
    }
    void clearSettingsReveal(){
        if(revealActive())QCoreApplication::removePostedEvents(this,SettingsRevealEvent);
        revealWatchdog.stop();
        nativeSettingsReveal.reset();
        if(opaqueSettingsPage)opaqueSettingsPage->afterBackingPaint={};
        revealState.clear();
        revealRegion={};
        revealPhase=RevealPhase::Idle;
        if(settingsReveal){
            settingsReveal->firstPaint={};
            settingsReveal->hide();
            settingsReveal->source={};
        }
    }
    void finishSettingsReveal(bool showLive){
        if(!revealActive())return;
        const auto destination=revealDestination;
        clearSettingsReveal();
        if(showLive&&(settingsPage->isHidden()||settingsPage->pos()!=destination))showSettingsAt(destination);
    }
    void cancelSettingsReveal(){
        const bool opening=revealActive();
        clearSettingsReveal();
        if(!opening||activePage==settingsPage)return;
        pageComposition.stop();
        settlingPage=nullptr;
        tracking=dragging=trackingSettle=false;
        directTouchTarget.clear();
        settingsPage->hide();
        settingsPage->move(0,-height());
    }
    void beginNativeRevealHandoff(){
        if(revealPhase!=RevealPhase::NativeStrip)return;
        revealPhase=RevealPhase::NativePainting;
        opaqueSettingsPage->afterBackingPaint=[this]{nativeRevealPainted();};
        showSettingsAt(revealDestination);
    }
    void nativeRevealPainted(){
        if(revealPhase!=RevealPhase::NativePainting)return;
        revealPhase=RevealPhase::NativeRetire;
        recordSettingsMotion("reveal.paint",settingsMotionMark(),"live-settings",revealDestination.y());
        // The remaining widgets paint and Qt flushes the backing store before
        // this event runs. Keep the X child aligned until then.
        postSettingsReveal();
    }
    bool startSettingsReveal(const QPoint &position){
        const int visible=height()+position.y();
        if(revealRegion.isEmpty()||!dragging||dragPage!=settingsPage||dragReturnOpen||
           !displayAwake||work->working||QApplication::activeModalWidget()||TouchMotion::reduced()||
           settingsLayoutDirty||visible<=0||visible>revealRegion.height())return false;
        if(revealState.mismatch(settingsPage,revealRegion)!=TouchSettings::SettingsMotionSnapshot::Mismatch::None){
            clearSettingsReveal();
            return false;
        }
        const auto mark=settingsMotionMark();
        revealDestination=position;
        if(nativeSettingsReveal.ready()){
            if(state()["busy"].toBool()||!nativeRevealTarget()||
               !nativeSettingsReveal.move(visible-revealRegion.height())){
                clearSettingsReveal();
                return false;
            }
            revealPhase=RevealPhase::NativeStrip;
            // Bound the overlay lifetime if low-priority dispatch or the
            // live backing-store paint is suppressed. Moves never rearm it.
            revealWatchdog.start();
            postSettingsReveal();
            recordSettingsMotion("reveal.begin",mark,"xcb-strip",position.y());
            return true;
        }
        revealPhase=RevealPhase::Widget;
        settingsReveal->source=revealState.pixels();
        settingsReveal->rows=revealRegion.height();
        settingsReveal->setGeometry(0,0,width(),visible);
        settingsReveal->firstPaint=[this]{
            recordSettingsMotion("reveal.paint",settingsMotionMark(),"actual-strip",revealDestination.y());
            // QWidget backing-store flush completes before this posted event is serviced.
            postSettingsReveal();
        };
        settingsReveal->raise();
        settingsReveal->show();
        recordSettingsMotion("reveal.begin",mark,"actual-strip",position.y());
        return true;
    }
    void prewarmNativeSettings(){
        if(!settingsPrewarmPending)return;
        settingsPrewarmPending=false;
        auto mark=settingsMotionMark();
        const char *rejection=nullptr;
        if(settingsModules->currentIndex()!=0)rejection="other-module";
        else if(settingsPage->isWindow()||settingsPage->testAttribute(Qt::WA_NativeWindow))rejection="native-or-gl";
        else{
            for(auto *child:settingsPage->findChildren<QWidget *>()){
                if(child->isVisibleTo(settingsPage)&&
                   (child->isWindow()||child->testAttribute(Qt::WA_NativeWindow)||qobject_cast<QOpenGLWidget *>(child))){
                    rejection="native-or-gl";
                    break;
                }
            }
        }
        recordSettingsMotion("prewarm.guard",mark,rejection?rejection:"ready");
        if(rejection)return;

        // Hidden layout alone leaves pending resize events and first-show
        // work in the scroll areas. Show only the startup pane, outside the
        // parent's clip; placing it to the right also allows for layout growth.
        // Do not dispatch the event loop with the page temporarily visible.
        mark=settingsMotionMark();
        const auto parked=settingsPage->pos();
        const bool mouseTransparent=settingsPage->testAttribute(Qt::WA_TransparentForMouseEvents);
        settingsPage->move(width(),0);
        settingsPage->setAttribute(Qt::WA_TransparentForMouseEvents);
        recordSettingsMotion("prewarm.clip",mark,"outside-shell",settingsPage->y());
        mark=settingsMotionMark();
        settingsPage->show();
        recordSettingsMotion("prewarm.show",mark,"done",settingsPage->y());
        mark=settingsMotionMark();
        settingsPage->hide();
        settingsPage->setAttribute(Qt::WA_TransparentForMouseEvents,mouseTransparent);
        settingsPage->move(parked);
        recordSettingsMotion("prewarm.hide",mark,"parked",settingsPage->y());
        prepareSettingsReveal();
    }
    void captureSettingsPixels(){
        auto mark=settingsMotionMark();
        const char *idleRejection=settingsIdleRejection();
        recordSettingsMotion("idle.guard",mark,idleRejection?idleRejection:"ready");
        settingsPreparationDeferredForGesture=tracking&&!settlingPage;
        if(idleRejection)return;
        if(settingsLayoutDirty){
            mark=settingsMotionMark();
            settingsLayoutDirty=false;
            settingsPage->setGeometry(0,-height(),width(),height());
            settingsPage->ensurePolished();
            if(settingsPage->layout())settingsPage->layout()->activate();
            for(auto *child:settingsPage->findChildren<QWidget *>()){
                if(!child->isVisibleTo(settingsPage))continue;
                child->ensurePolished();
                if(child->layout())child->layout()->activate();
            }
            recordSettingsMotion("idle.layout",mark,"ready");
        }
        prewarmNativeSettings();
        mark=settingsMotionMark();
        if(const char *rejection=settingsRasterRejection()){
            recordSettingsMotion("idle.image",mark,rejection);
            return;
        }
        const char *mismatch=settingsSnapshotRejection();
        recordSettingsMotion("idle.image",mark,mismatch?mismatch:"match");
        if(mismatch){
            mark=settingsMotionMark();
            settingsSnapshot.clear();
            using Snapshot=TouchSettings::SettingsMotionSnapshot;
            const auto result=settingsSnapshot.store(settingsPage,motionPixels(settingsPage));
            const bool captured=result==Snapshot::Mismatch::None;
            recordSettingsMotion("idle.capture",mark,captured?"stored":Snapshot::name(result));
            if(mark>=0&&captured){
                composition->setProperty("settingsSnapshotCaptureMs",(settingsMotionMark()-mark)/1000);
                composition->setProperty("settingsSnapshotCaptures",++settingsCaptures);
            }
        }
        if(settingsSnapshot.pixels().isNull()||!composition->isHidden())return;
        mark=settingsMotionMark();
        const bool uploaded=composition->prepareHiddenTexture(settingsSnapshot.pixels());
        recordSettingsMotion("idle.texture",mark,uploaded?"ready":composition->isValid()?"unavailable":"no-context");
    }
    bool beginSettingsComposition(const QPoint &position){
        auto mark=settingsMotionMark();
        const char *rejection=settingsCompositionRejection();
        if(!rejection)rejection=settingsLayoutDirty?"layout-dirty":settingsSnapshotRejection();
        recordSettingsMotion("entrance.image",mark,rejection?rejection:"accepted",position.y());
        if(rejection)return false;
        preparePage.stop();
        preparedPage=settingsPage;
        preparedPixels=settingsSnapshot.pixels();
        composedPosition=position;
        mark=settingsMotionMark();
        const bool presented=composition->presentTransparent(rect(),preparedPixels,QRect(position,settingsPage->size()));
        const bool ready=presented&&preparedPage==settingsPage&&!preparedPixels.isNull();
        recordSettingsMotion("entrance.gl",mark,ready?"initial-frame":presented?"invalidated":"failed",position.y());
        if(!ready){
            if(presented)composition->finish();
            clearPagePixels();
            return false;
        }
        compositedPage=settingsPage;
        composition->setProperty("pageFallbackReason",QVariant());
        if(mark>=0)composition->setProperty("settingsSnapshotHits",++settingsHits);
        return true;
    }
    quint64 settingsCaptures=0,settingsHits=0;
    QWidget *preparedPage=nullptr,*compositedPage=nullptr,*settlingPage=nullptr;
    QImage preparedPixels;
    QPoint composedPosition,quickPosition;
    bool capturingPage=false,settleOpen=false;
    QProcess storageProc,boardProc,brightnessProc;QTimer brightnessCadence;QElapsedTimer brightnessInput;
    QProcess keyWatcher, shutdownProcess;
    QByteArray keyEvents;
    PowerMenu *powerMenu=nullptr;
    QPointer<BoardSelfTest> diagnostic;
    bool diagnosticCaptureBlock=false,diagnosticResume=false,diagnosticBackPower=false,shutdownPending=false;
    bool startupBatteryCheck=true,startupBatteryPending=true;
    QTimer startupBatteryDeadline;
    int consecutiveEmptyBatterySamples=0;
    int cpuTemperature=-1;
    CapsuleAlert cpuAlert=CapsuleAlert::None;
    bool thermalShutdown=false;
    QElapsedTimer shutdownWait;
    CriticalBatteryScreen *criticalBatteryScreen=nullptr;
    QPointer<TouchSettings::OperationDialog> usbDialog;
    QPointer<TouchSettings::OperationDialog> hdmiDialog;
    QProcess hdmiConsent;
    QString hdmiPromptToken;
    bool hdmiSubmitted=false;
    QPointer<TouchSettings::OperationDialog> usbAccessDialog;
    QElapsedTimer usbDisconnectDelay,internalRetry;
    int queuedBrightness=-1;
    QJsonObject store;QString storageCommand,lastStorageError,lastFailedStorageCommand;bool exporting=false,exportPending=false,endExportPending=false,usbSeen=false,storageBusy=false;
    bool dragging=false,tracking=false,touch=false,trackingSettle=false;
    QPointer<QObject> directTouchTarget;
    QPoint startPos,lastPos;QWidget *dragPage=nullptr;int direction=0,dragOrigin=0;
    bool dragReturnOpen=false;
    QElapsedTimer dragClock;quint64 galleryGeneration=0;int brightnessPercent=70;bool brightnessWriteFailed=false;QString backlightDevice;QTimer animationClock;bool initialGallery=false;QString pendingMedium;QList<QWidget*> ephemeral;std::shared_ptr<std::atomic<bool>> galleryCancel;
    QString rootPhotos()const{return qEnvironmentVariable("PHASEONE_PHOTO_DIR",QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).filePath("PhaseOne"));}
    QJsonObject state()const{return c.state?c.state():QJsonObject{{"has_image",false},{"idle",true}};}
    static bool hasLiveLayer(QWidget *surface){
        for(auto *layer:surface->findChildren<QOpenGLWidget *>())
            if(layer->isVisibleTo(surface))return true;
        return false;
    }
    static QImage motionPixels(QWidget *widget){
        const auto dpr=widget->devicePixelRatioF();
        QImage pixels(widget->size()*dpr,QImage::Format_ARGB32_Premultiplied);
        if(pixels.isNull())return {};
        pixels.setDevicePixelRatio(dpr);
        pixels.fill(Qt::transparent);
        // The styled background and visible children paint into transparent
        // pixels. Omitting DrawWindowBackground prevents a palette fill;
        // keeping the mask clips the RoundedCard's actual silhouette.
        widget->render(&pixels,QPoint(),QRegion(),QWidget::DrawChildren);
        return pixels.convertToFormat(QImage::Format_RGBA8888);
    }
    void finishPageScroll(QWidget *page){
        if(page==galleryPage){
            gallery->finishGpuScroll();
            galleryTimeline->finishGpuScroll();
        }
        for(auto *area:page->findChildren<QScrollArea *>())
            if(auto *scroll=dynamic_cast<SettingsScroll *>(area))scroll->finishGpuScroll();
    }
    void beginPageComposition(QWidget *page){
        if(page!=galleryPage||!composition||compositedPage)return;
        if(!preparedPixels.isNull()&&preparedPage==page&&composition->usable()&&
           !TouchMotion::reduced()&&preparedPixels.size()==page->size()*page->devicePixelRatioF()&&
           preparedPixels.devicePixelRatio()==page->devicePixelRatioF()&&!hasLiveLayer(page)){
            composedPosition=page->pos();
            if(!composition->presentTransparent(rect(),preparedPixels,QRect(composedPosition,page->size())))return;
            if(preparedPixels.isNull()){
                composition->finish();
                return;
            }
            if(tracePageMotion())qInfo("page-motion initial GPU frame gallery");
            compositedPage=page;
            page->move(0,page==galleryPage?height():-height());
        }
    }
    static bool tracePageMotion(){
        static const bool enabled=qEnvironmentVariableIntValue("PHASEONE_TRACE_PAGE_MOTION")!=0;
        return enabled;
    }
    void queuePagePixels(QWidget *page){
        // Settings has an idle-only raster path. A miss stays native through
        // the gesture and settle instead of queueing a full QWidget render.
        if(page!=galleryPage||!composition||!composition->usable()||TouchMotion::reduced()||preparedPage==page)return;
        preparedPage=page;
        preparedPixels={};
        if(tracePageMotion())qInfo("page-motion prepare gallery");
        preparePage.start();
    }
    void capturePagePixels(){
        auto *page=preparedPage;
        if(page!=galleryPage||page->size()!=size()||!isVisible()||TouchMotion::reduced())return;
        if(hasLiveLayer(page)){
            composition->setProperty("pageFallbackReason","moving page contains a live GL surface");
            return;
        }
        composition->setProperty("pageFallbackReason",QVariant());
        {
            const QScopedValueRollback<bool> capturing(capturingPage,true);
            QElapsedTimer elapsed;
            if(tracePageMotion())elapsed.start();
            preparedPixels=motionPixels(page);
            if(tracePageMotion())qInfo("page-motion capture gallery ms=%lld ready=%d",
                (long long)elapsed.elapsed(),int(!preparedPixels.isNull()));
        }
        if(page==settlingPage||(dragging&&page==dragPage))beginPageComposition(page);
    }
    void showSettingsAt(const QPoint &position){
        if(!revealActive()&&!revealState.pixels().isNull())clearSettingsReveal();
        // Input may beat the startup idle pass. Once used, the live page can
        // carry focus and an active module, so it is no longer a prewarm target.
        if(settingsPrewarmPending){
            settingsPrewarmPending=false;
            recordSettingsMotion("prewarm.guard",settingsMotionMark(),"real-entrance-first");
        }
        auto mark=settingsMotionMark();
        settingsPage->move(position);
        recordSettingsMotion("native.move",mark,"done",position.y());
        mark=settingsMotionMark();
        if(quick->isVisible())settingsPage->stackUnder(quick);
        else settingsPage->raise();
        recordSettingsMotion("native.raise",mark,"done",position.y());
        mark=settingsMotionMark();
        settingsPage->show();
        recordSettingsMotion("native.show",mark,"done",position.y());
    }
    void startSettingsEntrance(const QPoint &position,bool useComposition=true){
        auto mark=settingsMotionMark();
        finishPageScroll(settingsPage);
        recordSettingsMotion("entrance.finish-scroll",mark,"done",position.y());
        if(useComposition&&startSettingsReveal(position))return;
        if(useComposition&&beginSettingsComposition(position))return;
        // A native window change during lazy GL initialization can cancel a drag.
        if(activePage==settingsPage||(dragging&&dragPage==settingsPage))showSettingsAt(position);
    }
    void restoreCompositedPage(const char *reason=nullptr,bool showSettings=true){
        auto *page=compositedPage;
        if(!page)return;
        const auto mark=page==settingsPage?settingsMotionMark():-1;
        compositedPage=nullptr;
        if(reason)composition->setProperty("pageFallbackReason",QString::fromLatin1(reason));
        if(page!=settingsPage)page->move(composedPosition);
        else if(showSettings)showSettingsAt(composedPosition);
        composition->finish();
        if(mark>=0)recordSettingsMotion("page.handoff",mark,reason?reason:showSettings?"live":"discarded",
                                        composedPosition.y());
    }
    void invalidatePagePixels(QWidget *page,const char *reason=nullptr){
        if(page==compositedPage)restoreCompositedPage(reason);
        if(page!=preparedPage)return;
        preparedPixels={};
        // Keep the attempted page until this gesture ends. If its content is
        // changing, finish on live widgets instead of repeatedly capturing.
    }
    void settingsForegroundChanged(QWidget *widget){
        if(widget&&settingsPage->isAncestorOf(widget)&&widget->isVisibleTo(settingsPage)){
            finishSettingsReveal(true);
            clearSettingsReveal();
            const bool hadImage=!settingsSnapshot.pixels().isNull();
            settingsSnapshot.clear();
            if(preparedPage==settingsPage)invalidatePagePixels(settingsPage,"settings content changed");
            else if(hadImage)queueSettingsPixels();
        }
    }
    void validateCompositedSettings(){
        if(compositedPage!=settingsPage)return;
        const auto mark=settingsMotionMark();
        const char *rejection=settingsSnapshotRejection();
        if(!rejection)return;
        recordSettingsMotion("handoff.image",mark,rejection,composedPosition.y());
        settingsSnapshot.clear();
        invalidatePagePixels(settingsPage,"settings changed during page motion");
    }
    void clearPagePixels(){
        checkSettings.stop();
        preparePage.stop();
        preparedPage=nullptr;
        preparedPixels={};
    }
    void watchPagePixels(QObject *object,QEvent *event){
        const auto type=event->type();
        const bool screenChanged=type==QEvent::ScreenChangeInternal
#if QT_VERSION >= QT_VERSION_CHECK(6,6,0)
                              ||type==QEvent::DevicePixelRatioChange
#endif
                              ;
        if(screenChanged&&(object==this||object==window()->windowHandle())){
            if(nativeSettingsReveal.ready())cancelSettingsReveal();
            settingsLayoutDirty=true;
            settingsSnapshot.clear();
            queueSettingsPixels();
        }
        if(!preparedPage||preparedPixels.isNull()||capturingPage)return;
        if(preparedPage==settingsPage){
            // Layout requests are delivered normally. Validate after layout
            // has run, before a pending top-level backing-store flush.
            switch(type){
            case QEvent::UpdateRequest:
                if(object==window()&&checkSettings.isActive()){
                    checkSettings.stop();
                    validateCompositedSettings();
                }
                break;
            case QEvent::ScreenChangeInternal:
                if(object==this||object==windowHandle())invalidatePagePixels(settingsPage,"screen changed during page motion");
                break;
            case QEvent::LayoutRequest:
            case QEvent::Move:
            case QEvent::Resize:
            case QEvent::Show:
            case QEvent::Hide:
            case QEvent::StyleChange:
            case QEvent::PaletteChange:
            case QEvent::FontChange:
            case QEvent::EnabledChange:
            case QEvent::FocusIn:
            case QEvent::FocusOut:
            case QEvent::Enter:
            case QEvent::Leave:
            case QEvent::ZOrderChange:
            case QEvent::ChildAdded:
            case QEvent::ChildRemoved:
            case QEvent::DynamicPropertyChange:
                if(auto *widget=qobject_cast<QWidget *>(object)){
                    if(widget==settingsPage&&(type==QEvent::Move||type==QEvent::ZOrderChange))break;
                    if(widget!=settingsPage&&(!settingsPage->isAncestorOf(widget)||
                       (!widget->isVisibleTo(settingsPage)&&type!=QEvent::Hide)))break;
                    if(!checkSettings.isActive())checkSettings.start();
                }
                break;
            default:break;
            }
            return;
        }
        switch(type){
        case QEvent::Paint:
            if(compositedPage)return;
            break;
        case QEvent::LayoutRequest:
        case QEvent::Resize:
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::StyleChange:
        case QEvent::PaletteChange:
        case QEvent::EnabledChange:
        case QEvent::FocusIn:
        case QEvent::FocusOut:
        case QEvent::ZOrderChange:
        case QEvent::Timer:
            break;
        case QEvent::DynamicPropertyChange:
            if(static_cast<QDynamicPropertyChangeEvent *>(event)->propertyName()!="settingsLivePaint")return;
            break;
        case QEvent::ScreenChangeInternal:
            if(object==this||object==windowHandle())
                invalidatePagePixels(preparedPage,"screen changed during page motion");
            return;
        default:return;
        }
        auto *widget=qobject_cast<QWidget *>(object);
        if(!widget&&type==QEvent::Timer)widget=qobject_cast<QWidget *>(object->parent());
        if(!widget||(widget!=preparedPage&&!preparedPage->isAncestorOf(widget)))return;
        // Ignore the shell's own page restacking and timers in hidden panes.
        if(type==QEvent::ZOrderChange&&widget==preparedPage)return;
        if((type==QEvent::Timer||type==QEvent::LayoutRequest||type==QEvent::DynamicPropertyChange)&&
           !widget->isVisibleTo(preparedPage))return;
        // A generic timer callback is not a paint. Explicit foreground/model
        // changes invalidate snapshots; live-painted widgets invalidate here.
        if(type==QEvent::Timer&&!widget->property("settingsLivePaint").toBool())return;
        if(tracePageMotion())qInfo("page-motion invalidate event=%d class=%s name=%s",
            int(type),widget->metaObject()->className(),qPrintable(widget->objectName()));
        invalidatePagePixels(preparedPage,"moving page content changed");
    }
    void movePage(QWidget *page,const QPoint &position){
        if(revealActive()&&page==settingsPage){
            if(position==revealDestination)return;
            revealDestination=position;
            const int visible=height()+position.y();
            if(nativeSettingsReveal.ready()){
                if(visible<=0||!nativeRevealTarget()||!nativeSettingsReveal.move(visible-revealRegion.height())){
                    finishSettingsReveal(true);
                }else if(visible>revealRegion.height()&&revealPhase==RevealPhase::NativeStrip){
                    // The strip cannot represent the newly exposed rows.
                    // Keep its bottom rows aligned while the live page paints.
                    QCoreApplication::removePostedEvents(this,SettingsRevealEvent);
                    beginNativeRevealHandoff();
                }else if(revealPhase!=RevealPhase::NativeStrip){
                    if(revealPhase==RevealPhase::NativeRetire){
                        QCoreApplication::removePostedEvents(this,SettingsRevealEvent);
                        revealPhase=RevealPhase::NativePainting;
                    }
                    page->move(position);
                    // QWidget can optimize a move to a backing-store scroll.
                    // Require a fresh paint at the new alignment before retirement.
                    page->update(QRect(QPoint(0,page->height()-revealRegion.height()),revealRegion));
                }
            }else if(visible>0&&visible<=revealRegion.height()){
                settingsReveal->resize(width(),visible);
                settingsReveal->update();
            }else finishSettingsReveal(true);
            return;
        }
        if(compositedPage==page){
            composedPosition=position;
            composition->drawAt(QRect(position,page->size()));
        }else page->move(position);
    }
    void finishPage(QWidget *page,bool open){
        const auto mark=page==settingsPage?settingsMotionMark():-1;
        if(compositedPage==page)restoreCompositedPage(nullptr,open);
        clearPagePixels();
        const auto name=page==galleryPage?"gallery":"settings";
        const bool wasOpen=property("currentPage").toString()==name;
        if(!open){
            if(page==settingsPage)clearSettingsReveal();
            page->hide();if(activePage==page)activePage=nullptr;
        }
        else{
            if(page==settingsPage&&page->isHidden())showSettingsAt(QPoint());
            activePage=page;
        }
        setProperty("currentPage",open?name:"home");
        if(page==galleryPage){
            if(open&&!wasOpen){clearGallerySelection();loadGallery();gallery->setFocus();}
            else if(!open&&wasOpen)stopAlbumWork();
        }
        if(!open)queueSettingsPixels();
        if(mark>=0)recordSettingsMotion("page.finish",mark,open?"open":"closed",page->y());
    }
    void stopAnimation(bool showSettings=true){
        finishSettingsReveal(false);
        pageComposition.stop();
        settlingPage=nullptr;
        restoreCompositedPage(nullptr,showSettings);
        clearPagePixels();
    }
    void settle(QWidget *page,bool open,bool useComposition=true){
        if(!open||page!=settingsPage)releaseRotatedHomeMask();
        pageComposition.stop();
        settlingPage=nullptr;
        if(page==settingsPage&&!open)advanced->discardWifiSelection();
        if(!useComposition||TouchMotion::reduced())stopAnimation();
        const int sign=page==galleryPage?1:-1;
        const QPoint end=open?QPoint(0,0):QPoint(0,sign*height());
        const bool nativeHandoff=page==settingsPage&&revealActive()&&nativeSettingsReveal.ready();
        if(!nativeHandoff&&(compositedPage!=page||page!=settingsPage)){
            if(page==settingsPage&&page->isHidden())
                startSettingsEntrance(page->pos(),useComposition&&open&&page->pos()!=end&&!TouchMotion::reduced());
            else{page->raise();page->show();}
        }
        const QPoint start=nativeHandoff?revealDestination:compositedPage==page?composedPosition:page->pos();
        if(start==end){
            page->move(end);finishPage(page,open);return;
        }
        if(useComposition&&!TouchMotion::reduced()&&compositedPage!=page){
            beginPageComposition(page);
            queuePagePixels(page);
        }
        pageComposition.setDuration(TouchMotion::duration(190,88));
        pageComposition.setStartValue(start);
        pageComposition.setEndValue(end);
        settlingPage=page;
        settleOpen=open;
        pageComposition.start();
    }
    void openPage(QWidget *page){
        releaseRotatedHomeMask();
        auto *previous=settlingPage?settlingPage:dragging?dragPage:activePage;
        stopAnimation(false);
        closeQuick();
        if(previous&&previous!=page){
            if(previous==galleryPage)stopAlbumWork();
            previous->hide();
        }
        tracking=dragging=trackingSettle=false;
        directTouchTarget.clear();
        activePage=page;
        page->setGeometry(0,page==galleryPage?height():-height(),width(),height());
        settle(page,true);
    }
    void closePage(){
        if(revealActive()){
            if(dragging){dragEnd(true);return;}
            finishSettingsReveal(true);
        }
        if(auto *page=settlingPage?settlingPage:activePage)settle(page,false);
    }
    void completeQuickEntrance(){
        if(prepareQuick.isActive()){
            prepareQuick.stop();
            quick->move(quickSlide.endValue().toPoint());
        }
        if(quickLayer&&(quickComposition.state()!=QAbstractAnimation::Stopped||!quickLayer->isHidden())){
            quickComposition.stop();
            quick->move(quickComposition.endValue().toPoint());
            quickLayer->finish();
        }
    }
    void startQuickEntrance(){
        if(!quick->isVisible())return;
        const auto start=quick->pos();
        const auto destination=quickSlide.endValue().toPoint();
        if(start==destination){
            quick->move(destination);
            return;
        }
        const QRect from(start,quick->size()),to(destination,quick->size());
        const auto bounds=from.united(to).intersected(rect());
        if(!TouchMotion::reduced()&&quickLayer&&quickLayer->usable()&&!hasLiveLayer(quick)&&
           quickLayer->presentTransparent(bounds,motionPixels(quick),from.translated(-bounds.topLeft()))){
            quickPosition=start;
            quickComposition.setStartValue(start);
            quickComposition.setEndValue(destination);
            // The real card stays laid out and receives model changes, but
            // doesn't cover any part of the live underlay during the blit.
            quick->move(-quick->width(),quick->y());
            quickComposition.start();
            return;
        }
        quickSlide.setDuration(TouchMotion::duration(120,65));
        quickSlide.setStartValue(start);
        quickSlide.start();
    }
    void dismissQuick(){
        if(quick->isHidden()||quickExit.state()==QAbstractAnimation::Running)return;
        completeQuickEntrance();
        quickSlide.stop();
        const auto start=quick->pos();
        const int side=quickAnchor&&quickAnchor->x()<width()/2?-1:1;
        quickExit.setStartValue(start);
        quickExit.setEndValue(start+QPoint(side*16,0));
        quickExit.setDuration(TouchMotion::duration(100,65));
        quickExit.start();
    }
    void closeQuick(){
        quickExit.stop();
        if(quick->isHidden())return;
        prepareQuick.stop();
        quickComposition.stop();
        if(quickLayer)quickLayer->finish();
        quickSlide.stop();
        quick->hide();
        if(!quick->styleSheet().isEmpty())quick->setStyleSheet({});
        quickAnchor=nullptr;
        for(auto *w:quickBody->findChildren<QWidget*>(QString(),Qt::FindDirectChildrenOnly)){
            w->setParent(vault);
            w->hide();
        }
        while(auto *i=quickItems->takeAt(0))delete i;
        for(auto *w:ephemeral)w->deleteLater();
        ephemeral.clear();
        for(auto *cap:capsules)cap->setChecked(false);
        queueSettingsPixels();
    }
    bool dismissQuickOnOutsidePress(QObject *obj,QEvent *event){
        if(!quick->isVisible())return false;
        const auto *widget=qobject_cast<QWidget*>(obj);
        if(!widget||(widget!=this&&!isAncestorOf(widget)))return false;
        QPoint global;
        if(event->type()==QEvent::MouseButtonPress||event->type()==QEvent::MouseButtonDblClick){
            global=static_cast<QMouseEvent*>(event)->globalPos();
        }else if(event->type()==QEvent::TouchBegin){
            const auto points=static_cast<QTouchEvent*>(event)->touchPoints();
            if(points.isEmpty())return false;
            global=points.first().screenPos().toPoint();
        }else return false;

        const bool inGpuEntrance=quickComposition.state()==QAbstractAnimation::Running;
        const auto local=inGpuEntrance?mapFromGlobal(global)-quickPosition:quick->mapFromGlobal(global);
        if(quick->mask().contains(local)){
            if(!inGpuEntrance)return false;
            // This press was delivered to the underlay, not to a card
            // control. End the entrance and don't activate that underlay.
            completeQuickEntrance();
            event->accept();
            return true;
        }
        if(quickAnchor){
            const QPoint at=home->mapFromGlobal(global);
            for(auto *capsule:capsules)
                if(capsule->geometry().contains(at))return false;
        }
        dismissQuick();
        event->accept();
        return true;
    }
    QWidget *pickerRow(const QString &label,QComboBox *model) {
        auto *wheel=new OptionWheel(label,model,model==c.iso?c.setIso:nullptr,74);
        wheel->setObjectName("settingsOptionWheel");
        return TouchSettings::pickerStack(label,wheel);
    }
    void showQuick(QString title,QList<QWidget*> widgets,Capsule *anchor=nullptr){
        if(nativeSettingsReveal.ready())cancelSettingsReveal();
        closeQuick();
        quickAnchor=activePage?nullptr:anchor;
        quickTitle->setText(title);
        if(anchor==storage)applyQuickStorageStyle();
        const QMap<QString,QString> names{{"wbMode","白平衡模式"},{"wbAutoMethod","自动白平衡算法"},
            {"wbStrength","自动校正强度"},{"wbBias","自动冷暖偏移"},{"wbTemperature","色温"},
            {"wbTint","绿 / 洋红色调"},{"colorPipeline","显影管线"},{"cameraProfile","相机色彩"}};
        const bool whiteBalance=title=="白平衡";
        auto *wbMode=whiteBalance?qobject_cast<QComboBox*>(widgets.value(0)):nullptr;
        QLabel *whiteBalanceNote=nullptr;
        if(whiteBalance){
            whiteBalanceNote=new QLabel("白平衡从下一张拍摄生效。");
            whiteBalanceNote->setObjectName("panelNote");
            ephemeral<<whiteBalanceNote;
            quickItems->addWidget(whiteBalanceNote);
        }
        const auto showForMode=[wbMode](QWidget *control,const QString &mode){
            if(!wbMode)return;
            const auto refresh=[wbMode,control,mode]{control->setVisible(wbMode->currentData().toString()==mode);};
            QObject::connect(wbMode,QOverload<int>::of(&QComboBox::currentIndexChanged),control,refresh);
            refresh();
        };
        for(auto *w:widgets){
            if(auto *combo=qobject_cast<QComboBox*>(w)){
                const auto label=combo==c.devices?QString("数码后背"):combo==c.iso?QString("ISO"):
                    names.value(combo->objectName(),title);
                auto *selector=pickerRow(label,combo);
                selector->setParent(quickBody);
                ephemeral<<selector;
                quickItems->addWidget(selector);
                if(combo->objectName()=="wbAutoMethod")showForMode(selector,"auto");
                continue;
            }
            if(auto *value=qobject_cast<QSpinBox*>(w);whiteBalance&&value){
                auto *model=new QComboBox;
                model->hide();
                const auto addValue=[model,value](int n){model->addItem(value->prefix()+QString::number(n)+value->suffix(),n);};
                for(int n=value->minimum();n<=value->maximum();n+=value->singleStep())addValue(n);
                if(model->findData(value->value())<0){
                    int index=0;
                    while(index<model->count()&&model->itemData(index).toInt()<value->value())++index;
                    model->insertItem(index,value->prefix()+QString::number(value->value())+value->suffix(),value->value());
                }
                model->setCurrentIndex(model->findData(value->value()));
                auto *selector=pickerRow(names.value(value->objectName()),model);
                model->setParent(selector);
                connect(model,QOverload<int>::of(&QComboBox::currentIndexChanged),value,
                        [value,model]{value->setValue(model->currentData().toInt());});
                ephemeral<<selector;
                quickItems->addWidget(selector);
                const auto name=value->objectName();
                showForMode(selector,name=="wbTemperature"||name=="wbTint"?"custom-temperature":"auto");
                continue;
            }
            if(!w->parent()||w->property("ephemeral").toBool())ephemeral<<w;
            if(names.contains(w->objectName())){
                auto *label=new QLabel(names.value(w->objectName()),quickBody);
                ephemeral<<label;
                quickItems->addWidget(label);
            }
            w->setParent(quickBody);
            if(w!=storageHint&&w!=storageText)
                w->setMinimumHeight(qMax(w->minimumHeight(),qobject_cast<QPlainTextEdit*>(w)?160:60));
            if(activePage==settingsPage)
                if(auto *button=qobject_cast<QPushButton*>(w))TouchSettings::sizeAction(button);
            w->setMaximumWidth(QWIDGETSIZE_MAX);
            quickItems->addWidget(w);
            if(w!=storageError||!storageFailure().isEmpty())w->show();
            if(w->objectName()=="lockWhiteBalance"&&wbMode){
                connect(wbMode,QOverload<int>::of(&QComboBox::currentIndexChanged),whiteBalanceNote,[wbMode,w]{
                    if(w->parentWidget()&&w->parentWidget()->isVisible())
                        w->setVisible(wbMode->currentData().toString()=="locked");
                });
                w->setVisible(wbMode->currentData().toString()=="locked");
            }
        }
        quickItems->addStretch();
        if(auto *area=quick->findChild<QScrollArea*>(QString(),Qt::FindDirectChildrenOnly))
            static_cast<SettingsScroll*>(area)->resetPosition();
        const int w=qMin(anchor?960:740,width()-70);
        const int desired=anchor==screen?680:anchor==storage?(!storageFailure().isEmpty()?645:505):anchor==battery?422:anchor==work?workQuickHeight(state()["capture_failed"].toBool()):
                          anchor==assist?405:anchor==back?405:185+widgets.size()*78;
        const int h=qMin(desired,height()-44);
        const bool onLeft=anchor&&anchor->x()<width()/2;
        int x=anchor?(onLeft?anchor->geometry().right()+20:anchor->geometry().left()-w-20):(width()-w)/2;
        x=qBound(24,x,width()-w-24);
        const int y=qBound(20,anchor?anchor->geometry().center().y()-h/2:(height()-h)/2,height()-h-20);
        const QPoint destination(x,y);
        const QPoint start=destination+QPoint(quickAnchor?(onLeft?-12:12):0,0);
        quick->setGeometry(QRect(start,QSize(w,h)));
        quick->layout()->activate();
        if(quickAnchor)quickAnchor->setChecked(true);
        quick->raise();
        quick->show();
        if(start!=destination){
            quickSlide.setEndValue(destination);
            // Work and storage update their card contents immediately after
            // showQuick(). Let those changes land before taking its pixels.
            if(!TouchMotion::reduced()&&quickLayer&&quickLayer->usable())prepareQuick.start();
            else startQuickEntrance();
        }
    }
    QWidget *text(QString s){auto *l=new QLabel(s);l->setWordWrap(true);l->setProperty("ephemeral",true);return l;}
    void cameraQuick(){auto *wheels=new QWidget;auto *layout=new QHBoxLayout(wheels);
        for(auto pair:{qMakePair(QString("ISO"),c.iso),qMakePair(QString("白平衡"),qobject_cast<QComboBox*>(c.whiteBalance.value(0)))}){
            if(!pair.second)continue;
            auto *column=new QVBoxLayout;auto *name=new QLabel(pair.first);name->setAlignment(Qt::AlignCenter);column->addWidget(name);
            auto *wheel=new OptionWheel(pair.first,pair.second,pair.second==c.iso?c.setIso:nullptr);
            if(pair.second==c.iso)wheel->setObjectName("isoWheel");
            column->addWidget(wheel);layout->addLayout(column,1);
        }
        showQuick("拍摄",{wheels},back);}
    void assistQuick(){
        auto *zebraRow=TouchSettings::row("过曝斑马线",new TouchSettings::Switch(zebra));
        auto *peakRow=TouchSettings::row("峰值对焦",new TouchSettings::Switch(peak));
        for(auto *row:{zebraRow,peakRow}){row->setProperty("quickTile",true);row->setMinimumHeight(110);}
        showQuick("图像辅助",{zebraRow,peakRow},assist);
    }
    void screenQuick(){showQuick("屏幕",{screenControls,flipButton,sleepWheel},screen);}
    bool savingPower()const{return prefs.value("powerSaver",false).toBool();}
    bool sleepCutsPower()const{return prefs.value("sleepCutsFirewire",false).toBool();}
    bool touchWakesScreen()const{return prefs.value("screenTouchWake",true).toBool();}
    int screenOffSeconds()const{
        const int seconds=prefs.value("sleep",0).toInt();
        return savingPower()?qMin(seconds,60):seconds;
    }
    void applyPowerProfile(){
        const bool saving=savingPower();
        TouchMotion::setReduced(saving);
        if(saving){
            if(settlingPage)settle(settlingPage,settleOpen);
            else if(preparedPage)invalidatePagePixels(preparedPage);
            if(prepareQuick.isActive()||quickSlide.state()==QAbstractAnimation::Running){
                quickSlide.stop();
                quick->move(quickSlide.endValue().toPoint());
            }
            completeQuickEntrance();
        }
        animationClock.setInterval(saving?66:33);
        if(!qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")||
           frequencyPolicy.state()!=QProcess::NotRunning)return;
        frequencyPolicyRequest=saving;
        const auto helper=QCoreApplication::applicationDirPath()+"/../share/tools/power-policy.py";
        frequencyPolicy.start("python3",{helper,saving?"saving":"normal"});
    }
    void applySleep(){
        if(diagnostic)return;
        const int seconds=screenOffSeconds();
        const auto timeout=QByteArray::number(seconds);
        if(!touchWakesScreen()){
            if(powerKeyReady){
                keyWatcher.write("screen-guard "+timeout+'\n');
                screenGuardRequested=true;
            }else{
                // Until the independent wake key is ready, leave the screen
                // on instead of letting X11 blank it without the touch guard.
                QProcess::startDetached("xset",{"+dpms","dpms","0","0","0"});
                watchPowerKey();
            }
        }else if(screenGuardRequested&&powerKeyReady){
            keyWatcher.write("screen-normal "+timeout+'\n');
            screenGuardRequested=false;
        }else{
            QProcess::startDetached("xset",seconds?QStringList{"+dpms","dpms","0","0",QString::number(seconds)}:QStringList{"-dpms"});
        }
        if(touchWakeNote){
            touchWakeNote->setText(powerKeyReady?"关闭后，按电源键点亮屏幕。":"等待电源键就绪，暂不熄屏。");
            touchWakeNote->setVisible(!touchWakesScreen());
        }
        if(batteryTimer)batteryTimer->setInterval(savingPower()?5000:2000);
        if(hardwareTimer)hardwareTimer->setInterval(savingPower()?6500:3000);
    }
    void observeDisplayPower(bool awake){
        const bool waking=awake&&displayWasOff;
        displayAwake=awake;
        displayWasOff=!awake;
        if(!awake)cancelSettingsReveal();
        if(waking)queueSettingsPixels();
        if(waking&&!shutdownPending&&!diagnostic&&c.sound&&SoundFeedback::enabled(prefs,SoundFeedback::Wake))
            c.sound(SoundFeedback::Wake);
    }
    void setDisplayPower(bool awake,const QStringList &arguments){
        if(displayCommand.state()!=QProcess::NotRunning)return;
        if(!awake&&nativeSettingsReveal.ready())cancelSettingsReveal();
        if(displayPoll.state()!=QProcess::NotRunning)ignoreDisplayPoll=true;
        displayCommandOn=awake;
        displayCommand.start("xset",arguments);
    }
    bool updateRequested=false;
    bool softwareUpdating()const{return updateRequested||QFileInfo::exists("/run/phaseone-software-update");}
    void onPowerKey(bool screenOn){
        if(softwareUpdating())return;
        const bool willPlayWakeSound=!screenOn&&!shutdownPending&&!diagnostic&&SoundFeedback::enabled(prefs,SoundFeedback::Wake);
        if(!willPlayWakeSound&&!shutdownPending&&c.sound&&SoundFeedback::enabled(prefs,SoundFeedback::Tap))
            c.sound(SoundFeedback::Tap);
        if(!screenOn){
            displayWasOff=true;
            setDisplayPower(true,{"dpms","force","on"});
            return;
        }
        if(diagnostic){diagnostic->powerKey();return;}
        if(shutdownPending||!isVisible()||QApplication::activeModalWidget())return;
        if(powerMenu->isVisible())powerMenu->dismiss();
        else{
            if(nativeSettingsReveal.ready())cancelSettingsReveal();
            closeQuick();
            powerMenu->present();
        }
    }
    void readPowerKeys(){
        keyEvents+=keyWatcher.readAllStandardOutput();
        int end;
        while((end=keyEvents.indexOf('\n'))>=0){
            const auto row=QJsonDocument::fromJson(keyEvents.left(end)).object();
            keyEvents.remove(0,end+1);
            if(row["event"]=="power-ready"){
                powerKeyReady=true;
                if(!touchWakesScreen())applySleep();
            }else if(row["event"]=="power-key"&&row["screen_on"].isBool())onPowerKey(row["screen_on"].toBool());
            else if(row["event"]=="display-state"&&row["screen_on"].isBool())observeDisplayPower(row["screen_on"].toBool());
            else if(row["event"]=="screen-guard-error"){
                if(!touchWakesScreen()&&touchWakeNote)
                    touchWakeNote->setText("触摸唤醒设置暂不可用，已暂停熄屏。\n"+row["detail"].toString());
                qWarning().noquote()<<row["detail"].toString();
            }
            else if(row["event"]=="error")qWarning().noquote()<<row["detail"].toString();
        }
    }
    void watchPowerKey(){
        if(keyWatcher.state()!=QProcess::NotRunning)return;
        powerKeyReady=false;
        keyEvents.clear();
        const auto helper=qEnvironmentVariable("PHASEONE_DIAGNOSTICS_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/board-diagnostics.py");
        keyWatcher.start("python3",{helper,"power-events"});
    }
    void updateCaptureBlock(){
        if(!c.blockCapture)return;
        const auto medium=prefs.value("medium","internal").toString();
        c.blockCapture(softwareUpdating()||startupBatteryPending||diagnosticCaptureBlock||shutdownPending||exporting||exportPending||
                       usbAccessDialog||!initialGallery||!mediaReady(medium));
    }
    void beginDiagnostic(){
        if(diagnostic||exporting||exportPending||shutdownPending)return;
        closeQuick();
        auto *dialog=new BoardSelfTest(this,c.cli->text(),[this](bool hold){
            if(hold){
                diagnosticResume=mode==Continuous&&(startContinuous||state()["listening"].toBool());
                startContinuous=false;
            }
            diagnosticCaptureBlock=hold;
            updateCaptureBlock();
            if(!hold&&diagnosticResume&&mode==Continuous&&!exporting&&!exportPending){
                startAfter.setRemainingTime(500);
                startContinuous=true;
            }
            if(!hold)diagnosticResume=false;
        },c.workersIdle,[this]{
            if(powerAvailable&&!powerOn&&!turning){
                diagnosticBackPower=true;chooseMode(Single);
            }
        });
        diagnostic=dialog;
        connect(dialog,&QDialog::finished,this,[this]{
            diagnostic.clear();applySleep();
            if(diagnosticBackPower){
                diagnosticBackPower=false;
                if(powerOn)chooseMode(PowerOff);
            }
        });
        QProcess::startDetached("xset",{"dpms","0","0","0"});
        dialog->open();
    }
    void shutdownFailed(const QString &message){
        if(thermalShutdown||criticalBatteryScreen){
            if(criticalBatteryScreen)criticalBatteryScreen->setStatus("正在重试自动关机…");
            if(shutdownFeedback)shutdownFeedback->loading("正在重试自动关机…");
            QTimer::singleShot(2000,this,[this]{shutdownWait.start();advanceShutdown();});
            return;
        }
        shutdownPending=false;updateCaptureBlock();
        if(shutdownFeedback)shutdownFeedback->finish(false,message);
    }
    void advanceShutdown(){
        if(!shutdownPending||shutdownProcess.state()!=QProcess::NotRunning||!shutdownWait.isValid())return;
        const auto elapsed=shutdownWait.elapsed();
        if(!thermalShutdown&&criticalBatteryScreen&&elapsed<2500)return;
        if(thermalShutdown||!c.workersIdle||c.workersIdle()||(criticalBatteryScreen&&elapsed>=8000)){
            shutdownWait.invalidate();
            shutdownProcess.start(qEnvironmentVariable("PHASEONE_POWEROFF_TOOL","systemctl"),{"poweroff"});
        }else if(elapsed>30000){
            shutdownWait.invalidate();
            shutdownFailed("接收或保存仍在进行，请完成后再关机");
        }
    }
    void protectBattery(int remaining,int voltage){
        if(remaining<0||remaining>100){consecutiveEmptyBatterySamples=0;return;}
        const bool startup=startupBatteryCheck;
        startupBatteryCheck=false;
        consecutiveEmptyBatterySamples=remaining==0?consecutiveEmptyBatterySamples+1:0;
        if(criticalBatteryScreen||(shutdownPending&&!shutdownWait.isValid()))return;
        if(!(startup&&remaining<2)&&consecutiveEmptyBatterySamples<2)return;

        qWarning().noquote()<<"critical_battery_poweroff"<<(startup?"startup":"running")<<remaining<<voltage;
        shutdownPending=true;shutdownWait.start();startContinuous=false;deferredMode=-1;
        updateCaptureBlock();
        QProcess::startDetached("xset",{"dpms","force","on"});
        criticalBatteryScreen=new CriticalBatteryScreen(this,voltage);
        if(auto *display=window()->screen())criticalBatteryScreen->setGeometry(display->geometry());
        if(startup)finishBatteryStartup();
        criticalBatteryScreen->showFullScreen();
        criticalBatteryScreen->raise();
    }
    void finishBatteryStartup(){
        if(!startupBatteryPending)return;
        startupBatteryPending=false;
        startupBatteryDeadline.stop();
        if(!shutdownPending){readPower("initialize");updateCaptureBlock();}
        if(c.startupBatteryReady)c.startupBatteryReady(criticalBatteryScreen);
    }
    void checkCpuTemperature(){
        cpuTemperature=cpuTemperatureMilliC();
        if(cpuTemperature<0)return;
        if(cpuTemperature>=cpuHotMilliC||(cpuAlert==CapsuleAlert::Critical&&cpuTemperature>cpuHotClearMilliC))
            cpuAlert=CapsuleAlert::Critical;
        else if(cpuTemperature>=cpuWarmMilliC||(cpuAlert!=CapsuleAlert::None&&cpuTemperature>cpuWarmClearMilliC))
            cpuAlert=CapsuleAlert::Warning;
        else cpuAlert=CapsuleAlert::None;
        if(cpuTemperature<cpuPoweroffMilliC||thermalShutdown)return;
        thermalShutdown=true;
        qWarning()<<"cpu_thermal_poweroff"<<cpuTemperature;
        if(shutdownPending&&!shutdownWait.isValid())return;
        shutdownPending=true;shutdownWait.start();startContinuous=false;deferredMode=-1;
        updateCaptureBlock();
        QProcess::startDetached("xset",{"dpms","force","on"});
        poll();
    }
    void flushBrightness(){
        if(queuedBrightness<0||backlightDevice.isEmpty()||brightnessProc.state()!=QProcess::NotRunning)return;
        const int percent=queuedBrightness;
        queuedBrightness=-1;
        brightnessInput.start();
        brightnessProc.start(c.cli->text(),{"board-backlight","--device",backlightDevice,"--percent",QString::number(percent)});
    }
    void writeBrightness(int percent){
        queuedBrightness=percent;
        if(!brightnessCadence.isActive()){
            flushBrightness();
            brightnessCadence.start();
        }
    }
    QString resetReadiness(){
        if(exporting||exportPending||(storageBusy&&storageCommand!="status")||turning||awaitingOff||
           state()["listening"].toBool()||(c.workersIdle&&!c.workersIdle()))
            return "请先结束拍摄和 USB 导出，再恢复设置。";
        if(!c.resetViewerPreferences||!c.restartViewer)return "此环境不支持重新启动应用。";
        return {};
    }
    QString resetPreferences(){
        const auto blocked=resetReadiness();if(!blocked.isEmpty())return blocked;
        if(!c.resetViewerPreferences())return "无法写入拍摄偏好。";
        prefs.clear();
        prefs.setValue("applyFactoryBrightness",true);
        prefs.sync();
        if(prefs.status()!=QSettings::NoError)return "无法写入设备偏好。";
        if(c.blockCapture)c.blockCapture(true);
        return {};
    }
    void updateSleepPower(const QJsonObject &s){
        if(shutdownPending)return;
        if(displayAwake||!sleepCutsPower()){
            cutRetried=false;
            if(!sleepPowerCut||turning)return;
            if(awaitingOff){
                awaitingOff=false;sleepPowerCut=false;
                if(c.blockCameraPower)c.blockCameraPower(false);
                mode=static_cast<ShootMode>(resumeMode);
                startContinuous=mode==Continuous;
            }else if(powerAvailable&&!powerOn&&powerProc.state()==QProcess::NotRunning){
                mode=static_cast<ShootMode>(resumeMode);
                startContinuous=mode==Continuous;
                turning=true;readPower("on");
            }else if(powerOn)sleepPowerCut=false;
            return;
        }
        if(cutRetried||!powerAvailable||!powerOn||turning||awaitingOff||
           s["frame_receiving"].toBool()||s["frame_publishing"].toBool())return;
        cutRetried=true;
        sleepPowerCut=true;
        resumeMode=mode;
        startContinuous=false;
        awaitingOff=true;
        drainTime.start();
        if(c.blockCameraPower)c.blockCameraPower(true);
    }
    QWidget *preferenceSwitch(const QString &title,const QString &key,std::function<void(bool)> changed={},bool defaultValue=false){
        auto *source=new QCheckBox(title,vault);
        source->setChecked(prefs.value(key,defaultValue).toBool());
        connect(source,&QCheckBox::toggled,this,[this,key,changed](bool value){
            prefs.setValue(key,value);
            if(changed)changed(value);
        });
        return new TouchSettings::Switch(source);
    }
    void releaseRotatedHomeMask(){
        if(!homeMaskedForRotation)return;
        homeMaskedForRotation=false;
        home->show();
        home->lower();
    }
    bool homeMaskedForRotation=false;
    void repaintAfterRotation(){
        // RandR can change scanout without resizing the Qt shell. Reassert the
        // *current* settled page; delayed repair must never reopen old settings.
        if(activePage==settingsPage&&!settlingPage&&!dragging&&
           property("currentPage").toString()=="settings"&&settingsPage->isVisible()){
            clearSettingsReveal();
            settingsSnapshot.clear();
            settingsLayoutDirty=true;
            homeMaskedForRotation=true;
            home->hide();
            settingsPage->setGeometry(rect());
            // Never raise the page above an open quick panel or critical overlay.
            settingsPage->update();
        }
        // A 180-degree RandR change preserves the dimensions, so Qt may
        // receive no resize and leave the previous backing store on scanout.
        auto *host=window();
        if(host->layout()){
            host->layout()->invalidate();
            host->layout()->activate();
        }
        host->update(host->rect());
        for(auto *child:host->findChildren<QWidget*>())
            if(child->isVisible()&&!child->isWindow())child->update(child->rect());
        if(auto *native=host->windowHandle())native->requestUpdate();
    }
    void rotateScreen(){
        if(rotating)return;
        rotating=true;
        rotationMark->setState(TouchSettings::StatusMark::Loading);
        flipButton->setEnabled(false);
        orientationValues->setEnabled(false);
        const bool reversed=!prefs.value("reverse",false).toBool();
        auto *process=new QProcess(this);
        const auto finish=[this,process,reversed](bool ok){
            flipButton->setEnabled(true);
            if(ok){
                prefs.setValue("reverse",reversed);
                QTimer::singleShot(0,this,[this]{repaintAfterRotation();});
                QTimer::singleShot(100,this,[this]{repaintAfterRotation();});
            }
            const bool current=prefs.value("reverse",false).toBool();
            orientationValues->setCurrentIndex(current?1:0);
            orientationValues->setEnabled(true);
            rotating=false;
            rotationMark->setState(ok?TouchSettings::StatusMark::Success:TouchSettings::StatusMark::Failure);
            flipButton->setText(current?"翻转屏幕   ·   当前 180°":"翻转屏幕   ·   当前 0°");
            screenText->setText(ok?"方向已切换，触摸映射已同步":"方向切换失败");
            process->deleteLater();
        };
        connect(process,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [finish](int code,QProcess::ExitStatus exit){finish(code==0&&exit==QProcess::NormalExit);});
        connect(process,&QProcess::errorOccurred,this,[finish](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)finish(false);
        });
        process->start("python3",{qEnvironmentVariable("PHASEONE_DISPLAY_HELPER","/usr/local/lib/phaseone/display-control.py"),reversed?"reverse":"normal"});
    }
    QString storageVolumeError(const QString &key) const {
        const auto volume=store[key].toObject();
        if(key=="sd"&&!volume["present"].toBool())return {};
        auto error=key=="sd"?sdMountError:QString();
        if(error.isEmpty())error=volume["error"].toString();
        if(error.isEmpty()&&key=="internal"&&!mediaReady(key)&&lastFailedStorageCommand=="mount")
            error=lastStorageError;
        if(error.isEmpty()&&!store.isEmpty()&&!mediaReady(key)&&
           (key=="internal"||!volume["filesystem"].toString().isEmpty()))
            error=key=="internal"?"照片卷未以可写模式挂载。":"SD 卡未以可写模式挂载。";
        return error.isEmpty()?QString():mediumLabel(key)+"："+error;
    }
    QString storageFailure() const {
        if(exporting)return {};
        QStringList errors;
        const auto statusError=lastFailedStorageCommand=="status"?lastStorageError:QString();
        for(const auto &error:{storageVolumeError("internal"),storageVolumeError("sd"),statusError})
            if(!error.isEmpty())errors<<error;
        return errors.join('\n');
    }
    QString selectedStorageFailure() const {
        if(store.isEmpty())return lastFailedStorageCommand=="status"?lastStorageError:QString();
        const auto key=prefs.value("medium","internal").toString();
        if(mediaReady(key))return {};
        QStringList errors;
        const auto volumes=key=="both"?QStringList{"internal","sd"}:QStringList{key};
        for(const auto &volume:volumes){
            if(mediaReady(volume))continue;
            auto detail=storageVolumeError(volume);
            if(detail.isEmpty()&&volume=="sd")
                detail=store["sd"].toObject()["present"].toBool()?"SD 卡尚未就绪。":"未检测到 SD 卡。";
            if(!detail.isEmpty())errors<<detail;
        }
        return errors.join('\n');
    }
    void updateStorageError(){
        const auto failure=storageFailure();
        storageError->setError(failure);
        storageError->setVisible(storageError->parentWidget()==quickBody&&!failure.isEmpty());
    }
    void applyQuickStorageStyle(){
        const bool light=prefs.value("lightTheme",false).toBool();
        quick->setStyleSheet(QString(
            "QWidget#quickPanel{background:%1;border:1px solid %2;border-radius:34px;}"
            "QLabel#cardHeading{color:%3;font-size:37px;}"
            "QLabel#quickStorageDestination{color:%4;font-size:28px;font-weight:600;}"
            "QLabel#quickStorageHint{color:%5;font-size:24px;}"
        ).arg(light?"#ffffff":"#222931",light?"#c9d6e6":"#485668",
              light?"#17202b":"#f2f4f6",light?"#075cba":"#a6cfff",light?"#526173":"#b9c7d7"));
    }
    void storageQuick(){
        showQuick("存储",{storageDials,storageText,storageHint,storageError},storage);
        updateStorageError();
    }
    bool storageRun(QString command,QString medium={}){
        if(storageBusy||storageProc.state()!=QProcess::NotRunning)return false;
        storageCommand=command;storageBusy=true;
        QStringList args{qEnvironmentVariable("PHASEONE_STORAGE_HELPER","/usr/local/lib/phaseone/photo_storage.py"),command};
        if(!medium.isEmpty())args<<medium;
        storageProc.start("python3",args);
        return true;
    }
    bool storageIdle()const{return !exporting&&!exportPending&&!storageBusy&&!state()["listening"].toBool()&&(!c.workersIdle||c.workersIdle());}
    bool updateScanQueued=false;
    bool canScanUpdates()const{
        return !softwareUpdating()&&!exporting&&!exportPending&&!updateScanQueued&&
            (!storageBusy||storageCommand=="status");
    }
    bool settingsStorage(QString command,QString medium){
        if(command=="update-packages"){
            if(!canScanUpdates())return false;
            if(storageBusy){updateScanQueued=true;return true;}
            return storageRun(command);
        }
        if(!storageIdle())return false;
        if(command=="format-medium"&&c.blockCapture)c.blockCapture(true);
        storageRun(command,medium);
        return true;
    }
    void requestExport(){if(exporting||exportPending)return;if(c.blockCapture)c.blockCapture(true);exportPending=true;closeQuick();work->title="准备导出";work->update();}
    void requestEndExport(){
        if(endExportPending||(storageBusy&&storageCommand=="end-export"))return;
        endExportPending=true;
        if(usbAccessDialog)usbAccessDialog->loading("正在断开电脑并重新挂载机内照片…");
    }
    void showUsbAccess(){
        if(!isVisible()||shutdownPending||usbAccessDialog||usbDialog)return;
        closeQuick();
        usbAccessDialog=new TouchSettings::OperationDialog(this,"电脑可以读取照片",
            "机内照片正在以只读方式共享。断开电脑后可继续操作相机。",
            "断开电脑",[this](TouchSettings::OperationDialog *){requestEndExport();},false);
        usbAccessDialog->setWindowModality(Qt::ApplicationModal);
        usbAccessDialog->setWindowFlag(Qt::WindowStaysOnTopHint);
        usbAccessDialog->hold();
        usbAccessDialog->open();
    }
    void promptUsb(){
        usbDialog=new TouchSettings::OperationDialog(this,"电脑已连接",
            "机内照片与已导出的日志",
            "允许读取",[this](TouchSettings::OperationDialog *dialog){
                if(auto *summary=dialog->findChild<QFrame*>("transferSummary"))summary->hide();
                if(auto *feedback=dialog->findChild<QWidget*>("operationMark"))feedback->show();
                dialog->loading("正在准备只读照片卷…");
                requestExport();
            },false,false,1340,true,"只读访问");
        usbDialog->setObjectName("usbReadOnlyConsent");
        for(const auto *id:{"cardHeading","transferDestination","transferSelection","transferStatus"})
            if(auto *label=usbDialog->findChild<QLabel*>(id))label->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);
        if(auto *feedback=usbDialog->findChild<QWidget*>("operationMark"))feedback->hide();
        usbDialog->findChild<QLabel*>("transferStatus")->setText("允许读取后会暂停拍摄。");
        for(auto *b:usbDialog->findChildren<QPushButton*>())
            if(b->property("dialogCancel").toBool())b->setText("继续拍摄");
        usbDialog->open();
    }
    QString pendingHdmi() const {
        QFile stateFile(qEnvironmentVariable("PHASEONE_HDMI_STATE","/run/phaseone-hdmi.json"));
        if(!stateFile.open(QIODevice::ReadOnly))return {};
        return QJsonDocument::fromJson(stateFile.read(4096)).object()["pending"].toString();
    }
    void answerHdmi(const QString &token,bool allow){
        hdmiConsent.start("python3",{
            qEnvironmentVariable("PHASEONE_DISPLAY_HELPER","/usr/local/lib/phaseone/display-control.py"),
            "hdmi-consent",token,allow?"allow":"deny"});
    }
    void checkHdmiConsent(){
        const auto token=pendingHdmi();
        if(hdmiDialog){
            if(!hdmiSubmitted&&token!=hdmiPromptToken)hdmiDialog->reject();
            return;
        }
        if(token.isEmpty()||token==hdmiPromptToken||!isVisible()||!displayAwake||
           QApplication::activeModalWidget()||hdmiConsent.state()!=QProcess::NotRunning)return;
        hdmiPromptToken=token;
        hdmiSubmitted=false;
        hdmiDialog=new TouchSettings::OperationDialog(this,"HDMI 显示器已连接",
            "启用后，外接屏幕将镜像内屏画面。",
            "启用镜像",[this,token](TouchSettings::OperationDialog *dialog){
                hdmiSubmitted=true;
                dialog->loading("正在启用 HDMI 镜像…");
                answerHdmi(token,true);
            },false);
        hdmiDialog->setObjectName("hdmiConsentDialog");
        connect(hdmiDialog,&QDialog::rejected,this,[this,token]{
            if(!hdmiSubmitted&&pendingHdmi()==token)answerHdmi(token,false);
        });
        hdmiDialog->open();
    }
    void handleStorage(){
        const auto out=storageProc.readAllStandardOutput();storageBusy=false;
        auto parsed=QJsonDocument::fromJson(out).object();
        if(parsed.isEmpty())parsed["error"]="存储服务暂不可用";
        if(updateScanQueued)QTimer::singleShot(0,this,[this]{
            if(!updateScanQueued)return;
            updateScanQueued=false;
            if(!canScanUpdates()||!storageRun("update-packages"))
                advanced->storageResult("update-packages",{{"error","存储正忙，请重试"}});
        });
        if(storageCommand=="status"&&parsed["busy"].toBool())return;
        if(storageCommand=="export"&&usbDialog){
            if(parsed.contains("error"))usbDialog->finish(false,parsed["error"].toString());
            else{
                auto *consent=usbDialog.data();
                usbDialog.clear();
                consent->accept();
            }
        }
        if(storageCommand=="export")exportPending=false;
        if(advanced)advanced->storageResult(storageCommand,parsed);
        if(storageCommand=="format-medium"){
            if(!parsed.contains("error")){
                if(c.clearAfterFormat)c.clearAfterFormat(parsed["formatted_medium"].toString());
                 const auto formatted=parsed["formatted_medium"].toString();
                 invalidateAlbumVolume(formatted);
                 if(activePage==galleryPage)loadGallery(false);
            }
            if(parsed.contains("error")){
                QTimer::singleShot(0,this,[this]{storageRun("status");});
            }
        }
        if(parsed.contains("error")){
            pendingMedium.clear();
            const auto error=parsed["error"].toString();
            if(storageCommand=="mount-sd")sdMountError=error;
            else{lastStorageError=error;lastFailedStorageCommand=storageCommand;}
            storageText->setText(storageCommand=="mount-sd"?"SD 卡挂载失败":"存储操作失败");
            if(storageCommand=="export"||storageCommand=="end-export"){
                exportPending=false;
                if(usbAccessDialog)usbAccessDialog->retry(error);
                QTimer::singleShot(100,this,[this]{storageRun("status");});
            }
            updateStorageError();
            return;
        }
        if(storageCommand==lastFailedStorageCommand){lastStorageError.clear();lastFailedStorageCommand.clear();}
        const auto previousStore=store;
        store=parsed;exporting=store["exported"].toBool();const auto in=store["internal"].toObject(),sd=store["sd"].toObject();
        bool albumVolumeChanged=false;
        for(const auto &medium:{QString("internal"),QString("sd")}){
            const auto previous=previousStore[medium].toObject(),current=store[medium].toObject();
            if(current["ready"]==previous["ready"]&&current["device_id"]==previous["device_id"]&&
               current["photo_path"]==previous["photo_path"])continue;
            invalidateAlbumVolume(medium);
            albumVolumeChanged|=galleryMedium==medium;
        }
        if(activePage==galleryPage&&albumVolumeChanged){
            returnToGrid();
            clearGallerySelection();
            loadGallery(false);
        }
        if(in["ready"].toBool()&&lastFailedStorageCommand=="mount"){
            lastFailedStorageCommand.clear();lastStorageError.clear();
        }
        if(exporting)showUsbAccess();
        else if(usbAccessDialog&&(in["ready"].toBool()||lastFailedStorageCommand!="end-export")){
            auto *dialog=usbAccessDialog.data();usbAccessDialog.clear();dialog->accept();
        }
        internalGauge->setVolume(in,"—");
        sdGauge->setVolume(sd,sd.contains("present")&&!sd["present"].toBool()?"无SD":"—");
        if(storageCommand=="mount-sd"&&!pendingMedium.isEmpty()){
            const auto destination=pendingMedium;pendingMedium.clear();selectMedium(destination);
        }
        const QString medium=prefs.value("medium","internal").toString();
        const auto nextSdIdentity=sd["device_id"].toString();
        if(nextSdIdentity!=lastSdIdentity){
            lastSdIdentity=nextSdIdentity;
            startupSdAttempted=false;
            sdMountError.clear();
        }
        if(!sd["present"].toBool()){startupSdAttempted=false;sdMountError.clear();}
        if(sd["ready"].toBool())sdMountError.clear();
        if(!sd["ready"].toBool()&&sd["present"].toBool()&&
           !startupSdAttempted&&!exporting&&!exportPending&&storageCommand!="mount-sd"){
            startupSdAttempted=true;
            QTimer::singleShot(0,this,[this]{storageRun("mount-sd");});
        }
        if(storageCommand=="status"&&in["present"].toBool()&&!in["ready"].toBool()&&
           !exporting&&!exportPending&&(!c.workersIdle||c.workersIdle())&&
           QApplication::activeModalWidget()==nullptr&&
           (!internalRetry.isValid()||internalRetry.elapsed()>30000)){
            QTimer::singleShot(0,this,[this]{if(storageRun("mount"))internalRetry.start();});
        }
        if(!initialGallery&&mediaReady(medium))applyMedium(medium);
        const auto captureState=state();
        if(!exporting&&!exportPending&&captureState["listening"].toBool()&&!captureState["frame_receiving"].toBool()){
            const auto failure=selectedStorageFailure();
            if(!failure.isEmpty())armRejection=failure;
        }
        updateCaptureBlock();
        QString storageMessage=exporting?"电脑正在只读访问机内照片":
            QString("保存位置：")+mediumLabel(medium)+(mediaReady(medium)?"":" · 存储未就绪");
        storageText->setText(storageMessage);
        updateStorageError();
        updateStorageControls();
        if(storageCommand=="end-export"){exportPending=false;}
        const bool connected=store["host_connected"].toBool();
        if(connected&&isVisible()&&!shutdownPending&&!usbSeen&&!softwareUpdating()&&!exporting&&!usbDialog&&
           !albumSharing->busy()&&!QApplication::activeModalWidget()){
            promptUsb();
            usbSeen=true;
        }
        // Gadget changes temporarily interrupt USB enumeration with the cable still attached.
        if(connected)usbDisconnectDelay.invalidate();
        else{
            if(!usbDisconnectDelay.isValid()||storageCommand=="export"||storageCommand=="end-export")
                usbDisconnectDelay.start();
            if(usbDisconnectDelay.elapsed()>=2500){
                if(exporting&&storageCommand=="status"&&lastFailedStorageCommand!="end-export")requestEndExport();
                if(!exporting)usbSeen=false;
            }
        }
        if(exporting)usbSeen=true;
    }
    bool startupSdAttempted=false;
    QString sdMountError,lastSdIdentity;
    bool mediaReady(const QString &key)const{
        const bool internal=store["internal"].toObject()["ready"].toBool();
        const bool sd=store["sd"].toObject()["ready"].toBool();
        return key=="both"?internal&&sd:key=="sd"?sd:internal;
    }
    QString mediumLabel(const QString &key)const{
        return key=="both"?"同时保存":key=="sd"?"SD 卡":"机内存储";
    }
    bool storageSelectionAllowed()const{
        return !exporting&&!exportPending&&(!storageBusy||storageCommand=="status")&&
               (!c.workersIdle||c.workersIdle())&&!state()["listening"].toBool();
    }
    void updateStorageControls(){
        const QString key=prefs.value("medium","internal").toString();
        const bool canSelect=storageSelectionAllowed();
        internalButton->setChecked(key!="sd");
        sdButton->setChecked(key!="internal");
        internalButton->setEnabled(canSelect&&(mediaReady("internal")||
            (!storageBusy&&store["internal"].toObject()["present"].toBool())));
        sdButton->setEnabled(canSelect&&(mediaReady("sd")||
            (!storageBusy&&store["sd"].toObject()["present"].toBool())));
    }
    void applyMedium(const QString &key){
        const auto primary=store[key=="sd"?"sd":"internal"].toObject()["photo_path"].toString();
        const auto duplicate=key=="both"?store["sd"].toObject()["photo_path"].toString():QString();
        if(c.selectStorage&&!c.selectStorage(primary,duplicate)){
            storageText->setText("请暂停拍摄，等待写入结束后切换");
            return;
        }
        initialGallery=true;
        prefs.setValue("medium",key);
        storageText->setText(QString("保存位置：")+mediumLabel(key));
        updateCaptureBlock();
    }
    void selectMedium(const QString &key){
        if(!storageSelectionAllowed())return;
        if(!mediaReady(key)){
            if(!storageBusy&&key!="internal"&&store["sd"].toObject()["present"].toBool()&&
               (key=="sd"||mediaReady("internal"))){
                pendingMedium=key;
                storageRun("mount-sd");
            }else storageText->setText("选择的存储暂不可用");
        }else applyMedium(key);
        updateStorageControls();
    }
    void toggleMedium(const QString &tile){
        // Both gauges can be selected, but the final destination cannot be cleared.
        const auto active=prefs.value("medium","internal").toString();
        if(tile=="internal"&&!mediaReady("internal")){
            if(storageIdle()&&storageRun("mount"))internalRetry.start();
        }else if(!mediaReady(active))selectMedium(tile);
        else if(active=="both")selectMedium(tile=="internal"?"sd":"internal");
        else if(active!=tile)selectMedium("both");
        updateStorageControls();
    }
    void poll(){
        const bool retrySettingsOnIdle=settingsPrewarmPending&&work->working;
        advanceShutdown();
        auto s=state();const auto d=c.devices->currentData().toJsonObject();
        updateSleepPower(s);
        const bool boardPowerOff=powerAvailable&&!powerOn;
        const bool appliance=qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1;
        if(appliance&&displayAwake&&(!bridgeAge.isValid()||bridgeAge.hasExpired(6500))){
            bridgeState=FirewireBridge::inspect();bridgeAge.start();
        }
        const bool bridgeFault=appliance&&FirewireBridge::definitelyUnavailable(bridgeState);
        const bool captureAvailable=s["capture_available"].toBool(d["supported"].toBool());
        const bool unsupported=!d.isEmpty()&&!captureAvailable&&d["capability_error"].toString().isEmpty();
        const bool known=!bridgeFault&&!boardPowerOff&&(d["recognized"].toBool()||captureAvailable);
        back->title=boardPowerOff?"供电已关":bridgeFault?"火线桥异常":unsupported?"后背未适配":known?d["model"].toString():"未连接";
        back->dot=(bridgeFault||unsupported)&&!boardPowerOff?QColor("#e99a46"):known?QColor("#22ea38"):QColor("#777b80");
        const QString wb=s["wb"].toString("自动白平衡");
        back->detail=boardPowerOff?"板载 12 V":bridgeFault?"见设置 · 关于本机":unsupported?"不支持 RAW 接收":wb+"\nISO "+(known&&c.iso->currentData().toInt()>0?c.iso->currentText():"—");
        back->setAccessibleDescription(back->title+"\n"+back->detail);
        const QString status=c.status->text();work->working=s["busy"].toBool();work->title=s["work"].toString("待拍摄");work->detail=s["detail"].toString(status.left(24));
        if(exportPending||exporting){work->title=exportPending?"准备导出":"USB读取";work->detail="拍摄已暂停";}
        if(awaitingOff&&powerProc.state()==QProcess::NotRunning){
            if(!c.workersIdle||c.workersIdle()){awaitingOff=false;turning=true;readPower("off");}
            else if(drainTime.elapsed()>20000){
                awaitingOff=false;mode=Single;
                if(c.blockCameraPower)c.blockCameraPower(false);
                powerError="任务尚未结束，本次关电已取消";
            }
        }
        if(startContinuous&&!turning&&!awaitingOff&&!exporting&&!exportPending&&startAfter.hasExpired()){
            if(s["listening"].toBool())startContinuous=false;
            else if(!s["busy"].toBool()||!selectedStorageFailure().isEmpty()){
                startContinuous=false;
                requestArm(false);
                s=state();
                work->working=s["busy"].toBool();
                work->title=s["work"].toString("待拍摄");
                work->detail=s["detail"].toString(status.left(24));
            }
        }
        if(awaitingOff||turning){work->title=awaitingOff?"正在收尾":powerAction=="on"?"正在供电":"正在关电";work->detail="板载 12 V";}
        else if(boardPowerOff){work->title="供电已关";work->detail="板载 12 V\n接收已关闭";work->working=false;}
        else if(!exporting&&!exportPending&&!s["busy"].toBool()&&!s["ready"].toBool()&&!s["listening"].toBool()&&!s["capture_failed"].toBool()){
            work->title=mode==Single?"单次拍摄":"连续拍摄";
            work->detail=mode==Single?"长按预位":"等待接收";
        }
        const bool controlsOverridden=exportPending||exporting||awaitingOff||turning||boardPowerOff;
        const bool armFailed=!controlsOverridden&&(!armRejection.isEmpty()||s["arm_failed"].toBool());
        if(!armFailed)armFailureAnimation.invalidate();
        else if(!armFailureAnimation.isValid())armFailureAnimation.start();
        const bool showingArmAttempt=armFailed&&!armFailureAnimation.hasExpired(480);
        const bool failed=!controlsOverridden&&!showingArmAttempt&&(armFailed||s["capture_failed"].toBool());
        const bool ready=!controlsOverridden&&s["ready"].toBool()&&!work->working;
        if(armFailed)work->title=showingArmAttempt?"正在预位":"预位失败";
        if(showingArmAttempt){work->working=true;work->detail="等待后背就绪";}
        if(failed){work->working=false;work->detail="点按查看详情";}
        if(exporting)work->working=false;
        if(exportPending||awaitingOff||turning)work->working=true;
        if(nativeSettingsReveal.ready()&&(s["busy"].toBool()||work->working)){
            finishSettingsReveal(true);
            clearSettingsReveal();
        }
        if(retrySettingsOnIdle&&!work->working)queueSettingsPixels();
        work->setWorkRingColor(failed?QColor("#ff5c58"):ready&&!showingArmAttempt?QColor("#43df8d"):QColor("#d9dde0"));
        work->thermalAlert=thermalShutdown?CapsuleAlert::Critical:cpuAlert;
        const bool warm=work->thermalAlert!=CapsuleAlert::None;
        const bool hot=work->thermalAlert==CapsuleAlert::Critical;
        const bool noThermal=cpuTemperature<0&&qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")==1;
        work->thermalFooter=thermalShutdown?"CPU 温度过高\n正在关机":noThermal&&warm?"温度读数中断\n上次温度过高":hot?"CPU 温度过高\n即将自动关机":warm?"CPU 温度过高":"";
        work->setAccessibleDescription(work->title+" "+work->detail+
                                       (warm?"\n"+work->thermalFooter:QString()));
        const bool workMenuOpen=workError->parentWidget()==quickBody;
        workCpuTemperature->setVisible(workMenuOpen&&(cpuTemperature>=0||noThermal));
        if(workMenuOpen&&noThermal)workCpuTemperature->setText("CPU 温度不可读取 · 请检查散热");
        if(workMenuOpen&&cpuTemperature>=0){
            QString temperature=QString("CPU 温度 %1 °C").arg(cpuTemperature/1000.,0,'f',1);
            if(warm)temperature+=QString("\n性能受限%1").arg(hot?" · 达到 95 °C 自动关机":"");
            workCpuTemperature->setText(temperature);
        }
        const bool showError=failed&&workMenuOpen;
        if(workMenuOpen&&quick->height()!=workQuickHeight(showError)){
            const int h=workQuickHeight(showError);
            const int y=qBound(20,work->geometry().center().y()-h/2,height()-h-20);
            const int x=prepareQuick.isActive()||quickSlide.state()==QAbstractAnimation::Running?
                quickSlide.endValue().toPoint().x():quick->x();
            const bool inGpuEntrance=quickComposition.state()==QAbstractAnimation::Running;
            completeQuickEntrance();
            quickSlide.stop();
            quick->setGeometry(inGpuEntrance?quick->x():x,y,quick->width(),h);
        }
        if(showError){
            const auto error=armRejection.isEmpty()?s["failure_detail"].toString(status):armRejection;
            workError->setError(error);
        }
        workError->setVisible(showError);
        modes->reflect(awaitingOff||powerAction=="off"&&turning?PowerOff:mode);
        modes->setReselectEnabled(mode==Continuous&&failed);
        modes->setEnabled(!shutdownPending&&!awaitingOff&&!turning&&!s["frame_receiving"].toBool());
        const auto explanation=mode==Continuous?"保存处理结果后再预位下一张":mode==Single?"长按工作胶囊预位一张，轻点打开菜单":"完成当前写入后，关闭后背的板载 12 V";
        modeDescription->setText(awaitingOff||powerAction=="off"&&turning
                                 ?"正在结束接收并保存照片…":!powerError.isEmpty()?powerError:
                                 failed&&mode==Continuous?"轻点连续拍摄重新预位":explanation);
        assist->detail=QString("峰值 %1\n斑马 %2").arg(peak->isChecked()?"开":"关",zebra->isChecked()?"开":"关");
        screen->detail=backlightDevice.isEmpty()?QString("亮度 —"):QString::number(brightnessPercent)+"%";
        if(settingsBrightness){
            const auto reading=backlightDevice.isEmpty()?QString("亮度暂不可用"):
                QString("当前亮度 %1%").arg(brightnessPercent);
            settingsBrightness->setText(brightnessWriteFailed?QString("亮度设置失败，可重新调节。"):
                savingPower()?reading+" · 省电上限 45%":reading);
        }
        if(sleepLimit){
            const int preference=sleepValues->currentData().toInt();
            sleepLimit->setVisible(savingPower()&&preference>60);
        }
        const QString key=prefs.value("medium","internal").toString();
        const auto freeBytes=[this](const QString &key){return store[key].toObject()["free_bytes"].toDouble();};
        const double free=key=="both"?qMin(freeBytes("internal"),freeBytes("sd")):freeBytes(key);
        const bool neitherReady=!mediaReady("internal")&&!mediaReady("sd");
        const bool storageFault=!storageFailure().isEmpty();
        const bool storageFailed=storageFault&&!mediaReady(key);
        const auto sdStatus=store["sd"].toObject();
        const bool sdMissing=key!="internal"&&sdStatus.contains("present")&&!sdStatus["present"].toBool();
        if(storage->storageUnavailable!=storageFault){
            storage->storageUnavailable=storageFault;
            storage->update();
        }
        storage->title=storageFailed?(neitherReady?"存储不可用":"所选存储不可用"):mediaReady(key)?QString::number(free/1e9,'f',1)+"G":"—";
        if(!storageFailed&&sdMissing)storage->title="无SD";
        const auto remaining=key=="both"?"同时保存剩余":key=="sd"?"SD卡剩余":"机内剩余";
        storage->detail=storageFailed?"点按查看详情":exporting?"电脑读取中":remaining;
        storage->setAccessibleDescription(storage->title+" "+storage->detail);
        updateStorageControls();
        if(advanced){
            advanced->storageStatus(store,storageIdle(),canScanUpdates());
            advanced->backStatus(d,known);
            advanced->observe(batteryState,powerAvailable?(powerOn?"12 V ON":"12 V OFF"):"—",displayAwake);
        }
        empty->setVisible(!s["has_image"].toBool());const QString message=boardPowerOff?"板载 12 V 已关闭，开启后会重新识别后背":bridgeFault?FirewireBridge::text(bridgeState):unsupported?QString("已检测到后背，当前版本不支持该型号的 RAW 接收"):!known?"请连接后背，准备好后开始接收":s["ready"].toBool()?back->title+" 已连接，拍摄后自动显示":back->title+" 已连接 · "+work->title;if(message!=empty->message){empty->message=message;empty->update();}for(auto *cap:capsules){QString value=cap->title+"|"+cap->detail+"|"+cap->dot.name()+QString::number(cap->working)+cap->workRingColor.name()+cap->thermalFooter;if(cap->property("lastPaintState").toString()!=value){cap->setProperty("lastPaintState",value);cap->update();}}
        const bool animateWork=displayAwake&&activePage==nullptr&&work->working;
        if(animateWork&&!animationClock.isActive())animationClock.start();
        if(!animateWork&&animationClock.isActive())animationClock.stop();
        if(endExportPending){
            if(storageRun("end-export"))endExportPending=false;
        }else if(exportPending&&(!c.workersIdle||c.workersIdle())&&!storageBusy)storageRun("export");
    }
    QWidget *page(QString title,QWidget **body,QWidget *surface=nullptr){auto *w=surface?surface:new QWidget(this);w->setObjectName("fullPage");w->setAttribute(Qt::WA_AcceptTouchEvents);auto *v=new QVBoxLayout(w);v->setContentsMargins(40,26,40,30);v->setSpacing(24);auto *head=new QHBoxLayout;auto *h=new QLabel(title);h->setObjectName("pageHeading");head->addWidget(h);head->addStretch();v->addLayout(head);*body=new QWidget(w);v->addWidget(*body,1);w->hide();return w;}
    void buildSettings(QWidget *body){
        using namespace TouchSettings;
        auto *layout=new QHBoxLayout(body);layout->setSpacing(42);layout->setContentsMargins(12,10,12,15);
        auto *sidebar=new QFrame;sidebar->setObjectName("settingsNav");
        auto *sideScroll=new SettingsScroll;
        sideScroll->setFixedWidth(292);
        sideScroll->enableScrollPosition(true);
        auto *nav=new QVBoxLayout(sidebar);nav->setContentsMargins(12,12,12,12);nav->setSpacing(3);
        sideScroll->setWidget(sidebar);
        auto *group=new QButtonGroup(sidebar);auto *pages=new QStackedWidget;settingsModules=pages;
        layout->addWidget(sideScroll);layout->addWidget(pages,1);
        auto addModule=[=](QString title,QString icon,QString color,QList<QWidget*> sections){
            auto *entry=new SettingsModuleButton;entry->setObjectName("moduleEntry");entry->setCheckable(true);
            entry->tapFeedback=[this]{if(c.sound)c.sound(SoundFeedback::Tap);};
            auto *bar=sideScroll->verticalScrollBar();
            entry->sidebarScrollable=[bar]{return bar->maximum()>0;};
            entry->stopSidebarCoast=[sideScroll]{return sideScroll->stopCoast();};
            entry->returnPage=[this,sideScroll,bar,start=QPoint(),initial=0,returning=false,
                               lastMove=qint64(0),speed=qreal(0)](QEvent::Type type,const QPoint &p,qint64 now)mutable{
                if(type==QEvent::TouchBegin){
                    start=p;
                    initial=bar->value();
                    returning=false;
                    lastMove=0;
                    speed=0;
                    return;
                }
                if(type==QEvent::TouchUpdate&&!returning&&p.y()<start.y()&&initial==bar->maximum()){
                    returning=true;
                    pageTouch(QEvent::TouchBegin,start);
                }
                if(returning){
                    pageTouch(type,p);
                    return;
                }
                if(type==QEvent::TouchCancel)return;
                const int before=bar->value();
                bar->setValue(initial+start.y()-p.y());
                const int delta=bar->value()-before;
                if(type==QEvent::TouchUpdate&&delta){
                    speed=delta/qreal(qMax<qint64>(1,now-lastMove));
                    lastMove=now;
                }else if(type==QEvent::TouchEnd&&delta*speed>=0){
                    sideScroll->startCoastAfterExternalGesture(speed,now-lastMove);
                }
            };
            entry->setAccessibleName(title);entry->setMinimumHeight(92);
            auto *line=new QHBoxLayout(entry);line->setContentsMargins(14,4,14,4);line->setSpacing(14);
            line->addWidget(new SettingsModuleIcon(icon,QColor(color),entry));
            auto *name=new QLabel(title,entry);
            name->setObjectName("moduleLabel");
            name->setAttribute(Qt::WA_TransparentForMouseEvents);
            line->addWidget(name,1);
            connect(entry,&QPushButton::toggled,name,[name](bool selected){
                name->setProperty("moduleSelected",selected);
                name->style()->unpolish(name);
                name->style()->polish(name);
            });
            group->addButton(entry);nav->addWidget(entry,1);
            auto *scroll=new SettingsScroll;
            scroll->enableScrollPosition(true);
            scroll->returnPage=[this](QEvent::Type type,const QPoint &position){pageTouch(type,position);};
            auto *content=new QWidget;auto *v=new QVBoxLayout(content);v->setContentsMargins(10,3,20,15);v->setSpacing(22);
            auto *heading=new QLabel(title);heading->setObjectName("moduleTitle");v->addWidget(heading);
            for(auto *w:sections)v->addWidget(w);v->addStretch();
            // The update hub already has a heading and return control. Reclaim
            // this one row at compact heights instead of burying rollback.
            if(title=="系统")if(auto *hub=content->findChild<QWidget*>("updateHubContents")){
                auto *page=hub->parentWidget();
                if(auto *stack=qobject_cast<QStackedWidget*>(page->parentWidget())){
                    connect(stack,&QStackedWidget::currentChanged,heading,[heading,stack,page]{
                        heading->setVisible(stack->currentWidget()!=page);
                    });
                }
            }
            scroll->setWidget(content);content->setAutoFillBackground(false);pages->addWidget(scroll);
            connect(entry,&QPushButton::clicked,pages,[this,title,pages,scroll,firstWireless=(title=="无线")]() mutable {
                advanced->selected(title);
                TouchSettings::switchPage(pages,scroll,firstWireless);
                firstWireless=false;
            });
            if(pages->count()==1)entry->setChecked(true);
        };
        auto action=[this](const QString &name,std::function<void()> fn){
            auto *b=button(name,fn);b->setObjectName("settingsAction");sizeAction(b);
            auto *chevron=new QLabel("›",b);chevron->setAttribute(Qt::WA_TransparentForMouseEvents);auto *line=new QHBoxLayout(b);line->setContentsMargins(0,0,25,0);line->addStretch();line->addWidget(chevron);
            chevron->setStyleSheet("color:#8e8e93;font-size:32px;");return b;
        };
        auto *peakSwitch=new Switch(peak);
        auto *zebraSwitch=new Switch(zebra);
        for(auto *toggle:{peakSwitch,zebraSwitch})
            connect(toggle,&QCheckBox::toggled,this,[this,toggle]{settingsForegroundChanged(toggle);});
        addModule("照片预览","assist","#5856d6",{section("图像辅助",{
            row("峰值对焦",peakSwitch),row("过曝斑马线",zebraSwitch)}),
            section("显影",{action("白平衡",[this]{showQuick("白平衡",c.whiteBalance);}),action("显影与色彩",[this]{showQuick("显影与色彩",c.color);}),action("照片工具",[this]{QList<QWidget*> items;for(auto *w:c.imageActions)items<<w;showQuick("照片工具",items);})})});
        auto *format=new QComboBox(vault);
        format->addItem("全分辨率 JPEG",false);
        format->addItem("内嵌预览",true);
        format->setCurrentIndex(prefs.value("embeddedPreviewOnly",false).toBool()?1:0);
        connect(format,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this,format]{
            prefs.setValue("embeddedPreviewOnly",format->currentData());
        });
        auto *folders=new QComboBox(vault);
        folders->addItem("年月 · YYYYMM","month-flat");
        folders->addItem("按年 · YYYY","year");
        folders->addItem("按年 / 月","month");
        folders->addItem("按年 / 月 / 日","day");
        folders->addItem("全部放在 photo","flat");
        folders->setCurrentIndex(qMax(0,folders->findData(prefs.value("photoFolderLayout","month-flat"))));
        connect(folders,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this,folders]{
            prefs.setValue("photoFolderLayout",folders->currentData());
        });
        auto *naming=new QLabel("型号-序列号-累计拍摄张数");
        addModule("相机","back","#007aff",{section("照片输出",{pickerRow("RAW 接收后",format),pickerRow("照片目录",folders),row("照片命名",naming)})});
        auto *light=new QSlider(Qt::Horizontal);light->setRange(brightness->minimum(),brightness->maximum());light->setValue(brightness->value());
        light->setMinimumHeight(108);light->setObjectName("brightnessSlider");
        connect(light,&QSlider::valueChanged,brightness,&QSlider::setValue);
        connect(brightness,&QSlider::valueChanged,light,&QSlider::setValue);
        connect(light,&QSlider::sliderPressed,brightness,[this]{brightness->setSliderDown(true);});
        connect(light,&QSlider::sliderReleased,brightness,[this]{brightness->setSliderDown(false);});
        light->setEnabled(brightness->isEnabled());
        connect(&boardProc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),light,[this,light]{QTimer::singleShot(0,light,[this,light]{light->setEnabled(brightness->isEnabled());});});
        settingsBrightness=new QLabel("亮度 —");
        settingsBrightness->setObjectName("aboutValue");
        auto *brightnessRow=pickerStack("亮度",light);
        brightnessRow->layout()->addWidget(settingsBrightness);
        sleepLimit=new QLabel("省电模式下，最长 1 分钟熄屏。");
        sleepLimit->hide();sleepLimit->setObjectName("panelNote");sleepLimit->setWordWrap(true);
        touchWakeNote=new QLabel;
        touchWakeNote->setObjectName("panelNote");touchWakeNote->setWordWrap(true);
        addModule("显示与亮度","sun","#ff9500",{
            section("显示",{brightnessRow,pickerRow("显示方向",orientationValues)}),
            section("外观",{row("浅色界面",preferenceSwitch("浅色界面","lightTheme",[this](bool){applyTheme();}))}),
            section("锁定",{pickerRow("自动熄屏",sleepValues),sleepLimit,
                row("熄屏后触摸唤醒",preferenceSwitch("熄屏后触摸唤醒","screenTouchWake",[this](bool){
                    prefs.sync();applySleep();
                },true)),touchWakeNote}),new HdmiSettings});
        settingsBattery=new QLabel("暂未获取状态");settingsProtocol=new QLabel("—");
        settingsVoltage=new QLabel("电池组电压  —");settingsVoltage->setObjectName("powerSubtext");
        settingsBattery->setObjectName("powerStatus");settingsBattery->setWordWrap(true);
        auto unheaded=[](QList<QWidget*> entries,bool spotlight=false){
            auto *panel=section(QString(),entries);panel->layout()->itemAt(0)->widget()->hide();
            if(spotlight)panel->findChild<QFrame*>("settingsGroup")->setObjectName("powerSpotlight");
            return panel;
        };
        auto *overview=new QFrame;overview->setObjectName("powerSpotlight");
        auto *power=new QVBoxLayout(overview);power->setContentsMargins(24,18,24,20);power->setSpacing(9);
        auto *label=new QLabel("电池");label->setObjectName("powerSubtext");power->addWidget(label);
        auto *readings=new QHBoxLayout;readings->setSpacing(28);
        settingsSoc=new QLabel("—");settingsSoc->setObjectName("powerSoc");settingsSoc->setAccessibleName("电池电量");
        readings->addWidget(settingsSoc);auto *detail=new QVBoxLayout;detail->setSpacing(3);
        detail->addWidget(settingsBattery);detail->addWidget(settingsVoltage);readings->addLayout(detail,1);
        power->addLayout(readings);
        settingsSocBar=new QProgressBar;settingsSocBar->setObjectName("powerBar");settingsSocBar->setRange(0,100);
        settingsSocBar->setValue(0);settingsSocBar->setAccessibleDescription("电量不可用");
        settingsSocBar->setTextVisible(false);settingsSocBar->setFixedHeight(14);power->addWidget(settingsSocBar);
        auto *powerSavingNote=new QLabel("降低 CPU 和 GPU 的频率上限，减少界面动画。进入时关闭 Wi-Fi 和个人热点，可在无线设置中手动开启。");
        powerSavingNote->setObjectName("panelNote");powerSavingNote->setWordWrap(true);
        addModule("电源与电池","battery","#178d4d",{
            overview,unheaded({row("握手协议",settingsProtocol)}),unheaded({
                row("省电模式",preferenceSwitch("省电模式","powerSaver",[this](bool active){
                    if(active){
                        if(sleepValues->currentData().toInt()==0)
                            sleepValues->setCurrentIndex(sleepValues->findData(60));
                        prefs.setValue("brightnessBeforeSaving",brightnessPercent);
                        if(brightnessPercent>45)writeBrightness(45);
                    }else if(prefs.contains("brightnessBeforeSaving")){
                        restoreBrightness=prefs.value("brightnessBeforeSaving").toInt();
                        if(!backlightDevice.isEmpty()){writeBrightness(restoreBrightness);restoreBrightness=-1;}
                        prefs.remove("brightnessBeforeSaving");
                    }
                    if(active)advanced->defaultWirelessOff();
                    applyPowerProfile();
                    applySleep();
                })),
                row("熄屏时关闭后背 12 V",preferenceSwitch("熄屏时关闭后背 12 V","sleepCutsFirewire",[this](bool){applySleep();}))}),powerSavingNote});
        addModule("无线","radio","#007aff",advanced->wirelessSections());
        auto volumes=advanced->storageSections([this]{albumSharing->remoteStorage();});
        addModule("存储","storage","#4c70a3",volumes);
        auto *soundPanel=new QWidget;auto *soundColumns=new QHBoxLayout(soundPanel);
        soundColumns->setContentsMargins(0,0,0,0);soundColumns->setSpacing(18);
        auto *captureSounds=section("拍摄反馈",{
                row("收到 RAW 时",preferenceSwitch("收到 RAW 时",SoundFeedback::Raw,{},true)),
                row("解码完成时",preferenceSwitch("解码完成时",SoundFeedback::Render)),
                row("后背预位时",preferenceSwitch("后背预位时",SoundFeedback::Ready)),
                row("拍摄失败时",preferenceSwitch("拍摄失败时",SoundFeedback::Error))});
        auto *systemSounds=section("系统提示",{
                row("按键点击时",preferenceSwitch("按键点击时",SoundFeedback::Tap)),
                row("开机时",preferenceSwitch("开机时",SoundFeedback::Boot,[this](bool){prefs.sync();},true)),
                row("待机唤醒时",preferenceSwitch("待机唤醒时",SoundFeedback::Wake,[this](bool){prefs.sync();},true))});
        soundColumns->addWidget(captureSounds,1,Qt::AlignTop);soundColumns->addWidget(systemSounds,1,Qt::AlignTop);
        addModule("声音","sound","#a65976",{unheaded({row("开启声音",new Switch(soundMaster))},true),soundPanel});
        addModule("系统","screen","#596476",advanced->systemSections());
        addModule("开发者","assist","#586b57",{section("实时系统信息",{
             row("系统监控浮窗",advanced->developerToggle())}),section("硬件诊断",{action("硬件自检",[this]{beginDiagnostic();}),
                  action("诊断记录",[this]{(new DiagnosticHistory(this))->open();})}),
             advanced->voltageCalibrationSection()});

    }
    bool albumGridActive()const{return activePage==galleryPage&&!photoPanel->isVisible();}
    void invalidateAlbumVolume(const QString &medium){
        auto known=knownAlbums.find(medium);
        if(known==knownAlbums.end())return;
        for(const auto &entry:known->snapshot.photos){
            const auto key=entry.key();
            galleryImages.remove(key);
            galleryThumbnailFailures.remove(key);
        }
        known->snapshot={};
    }
    void cancelAlbumWork(){
        galleryThumbnails.stop();
        galleryDateBubble->hide();
        if(thumbnailCancel)thumbnailCancel->store(true);
        if(galleryCancel)galleryCancel->store(true);
        albumScanning=false;
        ++galleryGeneration;
    }
    AlbumGridModel::Anchor albumAnchor()const{
        return galleryModel->anchor(gallery->verticalScrollBar()->value());
    }
    void rememberAlbumAnchor(){
        if(shownAlbumKey.isEmpty())return;
        // A medium switch can happen before the replacement snapshot arrives.
        for(auto &known:knownAlbums){
            if(known.key!=shownAlbumKey)continue;
            const auto anchor=albumAnchor();
            if(anchor.valid)known.anchor=anchor;
            break;
        }
    }
    void stopAlbumWork(){
        rememberAlbumAnchor();
        cancelAlbumWork();
        if(!photoPanel->isHidden()){photoPanel->hide();albumPhoto->clear();}
        applyAlbum({}, {}, {});
    }
    static QString albumMonthText(const QDate &month){
        return month.isValid()?month.toString("yyyy年M月"):QString("日期未知");
    }
    void updateAlbumMonth(){
        const auto &months=galleryModel->months();
        const auto &rows=galleryModel->rows();
        const int line=galleryModel->lineAt(gallery->verticalScrollBar()->value());
        const int index=rows.isEmpty()?-1:galleryModel->monthIndex(rows[line].first);
        if(visibleGalleryMonth!=index){
            visibleGalleryMonth=index;
            galleryMonth->setText(index>=0?albumMonthText(months.at(index).date):QString());
        }
        galleryTimeline->reflect(index);
    }
    void resizeAlbumGrid(){
        const auto viewport=gallery->viewport()->size();
        if(viewport.isEmpty())return;
        if(viewport!=galleryModel->layoutViewport())
            invalidatePagePixels(galleryPage,"gallery layout changed");
        const auto anchor=albumAnchor();
        galleryModel->resize(viewport);
        gallery->restore(anchor);
        updateAlbumMonth();
        scheduleAlbumThumbnails();
    }
    void scheduleAlbumThumbnails(){
        // A stream of scroll events must not keep moving the deadline.
        if(albumGridActive()&&!thumbnailWorker&&!galleryThumbnails.isActive()&&galleryModel->photoCount()>0)
            galleryThumbnails.start();
    }
    void decodeAlbumThumbnails(int after=-1,int previousFirst=-1,int previousLast=-1,QSize previousLayout={}){
        if(!albumGridActive()||thumbnailWorker||!galleryCancel||galleryCancel->load())return;
        const auto &rows=galleryModel->rows();
        const auto top=gallery->verticalScrollBar()->value();
        const int first=galleryModel->lineAt(top),last=galleryModel->lineAt(top+gallery->viewport()->height()-1);
        const auto layout=galleryModel->layoutViewport();
        if(first!=previousFirst||last!=previousLast||layout!=previousLayout)after=-1;
        const AlbumCatalog::Photo *requested=nullptr;
        int requestedItem=-1;
        QSize limit;
        const auto find=[&](int begin,int end){
            for(int line=qMax(0,begin);line<=qMin(end,int(rows.size())-1)&&!requested;++line){
                const auto &row=rows[line];
                for(int item=row.first;item<=row.last;++item){
                    if(after>=0){
                        if(item==after)after=-1;
                        continue;
                    }
                    const auto *photo=galleryModel->photo(item);
                    if(!photo)continue;
                    const auto key=photo->key();
                    if(galleryImages.object(key))continue;
                    const auto *failure=galleryThumbnailFailures.object(key);
                    if(failure&&!failure->hasExpired())continue;
                    requested=photo;
                    requestedItem=item;
                    const auto frame=galleryModel->frame(item).size().toSize();
                    limit=frame.expandedTo(QSize(128,128)).boundedTo(QSize(512,512));
                    break;
                }
            }
        };
        find(first,last);
        find(first-1,first-1);
        find(last+1,last+1);
        if(!requested)return;
        const auto canceled=thumbnailCancel=std::make_shared<std::atomic<bool>>(false);
        const auto generation=galleryGeneration;
        auto decoded=std::make_shared<AlbumCatalog::Image>();
        auto *worker=QThread::create([entry=*requested,canceled,decoded,limit]{
            if(!canceled->load())*decoded=AlbumCatalog::decode(entry,limit);
        });
        thumbnailWorker=worker;
        const QPersistentModelIndex index=galleryModel->index(requestedItem);
        connect(worker,&QThread::finished,this,[=,id=requested->id(),key=requested->key()]{
            thumbnailWorker=nullptr;
            thumbnailCancel.reset();
            const auto *entry=galleryModel->photo(galleryModel->itemForId(id));
            if(!canceled->load()&&generation==galleryGeneration&&entry&&entry->key()==key){
                if(decoded->pixels.isNull())galleryThumbnailFailures.insert(key,new QDeadlineTimer(2000));
                else{
                    invalidatePagePixels(galleryPage,"gallery thumbnail updated");
                    galleryThumbnailFailures.remove(key);
                    galleryImages.insert(key,new AlbumCatalog::Image(*decoded),qMax(qint64(512),qint64(decoded->pixels.sizeInBytes())));
                    if(index.isValid())gallery->invalidateTiles(galleryModel->hitRect(index.row()));
                }
                // Continue past this item even if its backoff expires or its
                // cache entry is evicted during a slow pass.
                decodeAlbumThumbnails(index.row(),first,last,layout);
            }else{
                scheduleAlbumThumbnails();
            }
        });
        connect(worker,&QThread::finished,worker,&QObject::deleteLater);
        worker->start(QThread::LowPriority);
    }
    void applyAlbum(const QString &key,const AlbumCatalog::Snapshot &snapshot,const AlbumGridModel::Anchor &anchor,bool verified=true){
        invalidatePagePixels(galleryPage,"gallery catalog changed during page motion");
        const auto *focused=galleryModel->photo(gallery->currentIndex().row());
        const auto previousFocus=key==shownAlbumKey&&focused?focused->id():QString();
        QScroller::scroller(gallery->viewport())->stop();
        gridHold.stop();
        gridTracking=false;
        shownAlbumKey=key;
        galleryModel->setPhotos(snapshot.photos,gallery->viewport()->size());
        galleryTimeline->setMonths(galleryModel->months());
        galleryPage->layout()->activate();
        galleryModel->resize(gallery->viewport()->size());
        const auto item=galleryModel->itemForId(previousFocus);
        if(item>=0)gallery->setCurrentIndex(galleryModel->index(item));
        gallery->restore(anchor);
        gallerySelect->setEnabled(verified&&galleryModel->photoCount()>0);
        visibleGalleryMonth=-1;
        galleryMonth->clear();
        updateAlbumMonth();
        for(auto selected=gallerySelection.begin();selected!=gallerySelection.end();){
            const auto *photo=galleryModel->photo(galleryModel->itemForId(selected.key()));
            if(!photo||photo->selection()!=selected.value())selected=gallerySelection.erase(selected);
            else ++selected;
        }
        refreshGallerySelection();
        scheduleAlbumThumbnails();
    }
    void loadGallery(bool fast=true,bool retryThumbnails=true){
        invalidatePagePixels(galleryPage,"gallery reload requested");
        if(photoPanel->isVisible())returnToGrid();
        rememberAlbumAnchor();
        cancelAlbumWork();
        const auto medium=galleryMedium;
        const auto volume=store[medium].toObject();
        auto path=volume["photo_path"].toString();
        if(!qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")&&medium=="internal"&&
           !QFileInfo(path).isDir())path=rootPhotos();
        if(path.isEmpty()||(qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")&&!volume["ready"].toBool())){
            applyAlbum({}, {}, {});
            galleryTitle->setText(medium=="sd"?"SD 卡未就绪":"机内存储未就绪");
            galleryMark->setState(TouchSettings::StatusMark::Idle);
            return;
        }
        const auto key=medium+QChar::Null+volume["device_id"].toVariant().toString()+QChar::Null+QDir::cleanPath(path);
        auto &known=knownAlbums[medium];
        if(known.key!=key)known={key,{},{}};
        if(retryThumbnails)
            for(const auto &entry:known.snapshot.photos)galleryThumbnailFailures.remove(entry.key());
        if(shownAlbumKey!=key||known.snapshot.stamp.isEmpty())applyAlbum({}, {}, {});
        if(shownAlbumKey.isEmpty()){
            galleryTitle->setText("正在读取照片…");
            galleryMark->setState(TouchSettings::StatusMark::Loading);
        }
        albumScanning=true;
        const auto canceled=galleryCancel=std::make_shared<std::atomic<bool>>(false);
        const auto generation=galleryGeneration;
        const auto previous=known.snapshot;
        auto stamp=std::make_shared<QString>();
        auto *probe=QThread::create([path,stamp]{*stamp=AlbumCatalog::volumeStamp(path);});
        connect(probe,&QThread::finished,this,[=]{
            if(canceled->load()||generation!=galleryGeneration)return;
            const auto cached=*stamp==previous.stamp?previous:AlbumCatalog::Snapshot{};
            if(cached.stamp.isEmpty()){
                if(!photoPanel->isHidden())returnToGrid();
                if(!shownAlbumKey.isEmpty())applyAlbum({}, {}, {});
            }else if(fast&&shownAlbumKey!=key){
                applyAlbum(key,cached,knownAlbums[medium].anchor,false);
                updateAlbumTitle(cached);
            }
            if(stamp->isEmpty()){
                finishAlbumScan(medium,key,{},cached,retryThumbnails);
                return;
            }
            auto snapshot=std::make_shared<AlbumCatalog::Snapshot>();
            auto *worker=QThread::create([=]{*snapshot=AlbumCatalog::scan(path,*canceled,cached,key,*stamp);});
            connect(worker,&QThread::finished,this,[=]{
                if(!canceled->load()&&generation==galleryGeneration)finishAlbumScan(medium,key,*snapshot,cached,retryThumbnails);
            });
            connect(worker,&QThread::finished,worker,&QObject::deleteLater);
            worker->start(QThread::LowPriority);
        });
        connect(probe,&QThread::finished,probe,&QObject::deleteLater);
        probe->start();
    }
    void updateAlbumTitle(const AlbumCatalog::Snapshot &snapshot){
        invalidatePagePixels(galleryPage,"gallery status changed");
        galleryTitle->setText(snapshot.stamp.isEmpty()?"无法读取照片目录":
            snapshot.truncated?QString("最近 %1 张照片").arg(snapshot.photos.size()):
            snapshot.photos.isEmpty()?QString("尚无照片"):QString("%1 张照片").arg(snapshot.photos.size()));
        galleryMark->setState(snapshot.stamp.isEmpty()?TouchSettings::StatusMark::Failure:TouchSettings::StatusMark::Idle);
    }
    void finishAlbumScan(const QString &medium,const QString &key,const AlbumCatalog::Snapshot &snapshot,
                          const AlbumCatalog::Snapshot &previous,bool retryThumbnails){
        albumScanning=false;
        auto &known=knownAlbums[medium];
        rememberAlbumAnchor();
        QSet<QString> keys;
        bool changed=snapshot.stamp!=previous.stamp||snapshot.photos.size()!=previous.photos.size();
        for(int i=0;i<snapshot.photos.size();++i){
            const auto version=snapshot.photos.at(i).key();
            keys.insert(version);
            if(!changed&&version!=previous.photos.at(i).key())changed=true;
        }
        for(const auto &entry:known.snapshot.photos)
            if(!keys.contains(entry.key())){
                galleryImages.remove(entry.key());
                galleryThumbnailFailures.remove(entry.key());
                gallerySelection.remove(entry.id());
            }
        known.snapshot=snapshot;
        // A scan can finish after opening a photo. Do not replace a live
        // viewer unless either the presented frame or its pending target changed.
        if(photoPanel->isVisible()&&(!keys.contains(albumPhoto->targetKey())||
           (!albumPhoto->displayedKey().isEmpty()&&!keys.contains(albumPhoto->displayedKey()))))returnToGrid();
        if(changed||shownAlbumKey!=key)
            applyAlbum(snapshot.stamp.isEmpty()?QString():key,snapshot,known.anchor);
        else gallerySelect->setEnabled(galleryModel->photoCount()>0);
        updateAlbumTitle(snapshot);
        if(retryThumbnails)scheduleAlbumThumbnails();
    }
    bool canSwipe(QObject *obj){auto *w=qobject_cast<QWidget*>(obj);if(!w)return false;if(quick->isVisible())return false;if(activePage){
            if(photoPanel->isVisible()||!((w==activePage)||activePage->isAncestorOf(w)))return false;
            if(activePage==galleryPage&&gallery->isAncestorOf(w))return false;
            for(auto *p=w;p&&p!=activePage;p=p->parentWidget()){
                if(p==galleryTimeline||p->property("settingsTouchScroll").toBool()||qobject_cast<QAbstractButton*>(p)||qobject_cast<QAbstractSlider*>(p)||
                   qobject_cast<QAbstractItemView*>(p)||qobject_cast<QComboBox*>(p)||
                   qobject_cast<QAbstractSpinBox*>(p)||qobject_cast<QLineEdit*>(p)||
                   qobject_cast<QTextEdit*>(p)||qobject_cast<QPlainTextEdit*>(p))return false;
                if(auto *area=qobject_cast<QScrollArea*>(p))if(area->verticalScrollBar()->value()<area->verticalScrollBar()->maximum())return false;
            }return true;}return (w==canvas||w==empty||w==c.preview->viewport()||w==c.preview->widget())&&!c.preview->property("zoomed").toBool()&&!c.preview->property("picking").toBool();}
    void dragMove(QPoint position){
        lastPos=position;
        const int dy=position.y()-startPos.y();
        if(!dragging){
            auto *interrupted=settlingPage;
            if(!interrupted&&((activePage==galleryPage&&dy<0)||(activePage==settingsPage&&dy>0)))return;
            if(qAbs(dy)<=qAbs(position.x()-startPos.x())*1.3||qAbs(dy)<8)return;
            releaseRotatedHomeMask();
            dragging=true;
            if(interrupted){
                dragPage=interrupted;
                dragReturnOpen=settleOpen;
                dragOrigin=(revealActive()&&dragPage==settingsPage?revealDestination:
                            compositedPage==dragPage?composedPosition:dragPage->pos()).y();
                pageComposition.stop();
                settlingPage=nullptr;
            }else{
                dragPage=activePage?activePage:(dy<0?galleryPage:settingsPage);
                dragReturnOpen=activePage!=nullptr;
                dragOrigin=dragReturnOpen?0:(dragPage==galleryPage?height():-height());
                if(!dragReturnOpen&&dragPage==settingsPage&&settingsPage->isHidden()){
                    const auto mark=settingsMotionMark();
                    direction=-1;
                    const QPoint destination(0,qBound(-height(),dragOrigin+dy,0));
                    settingsPage->resize(size());
                    startSettingsEntrance(destination);
                    recordSettingsMotion("entrance.threshold",mark,
                        compositedPage==settingsPage?"gpu":"native",destination.y());
                    return;
                }
                dragPage->resize(size());
                dragPage->move(0,dragOrigin);
                dragPage->show();
                dragPage->raise();
                finishPageScroll(dragPage);
            }
            direction=dragPage==galleryPage?1:-1;
        }
        const int y=qBound(qMin(0,direction*height()),dragOrigin+dy,qMax(0,direction*height()));
        movePage(dragPage,QPoint(0,y));
        if(compositedPage!=dragPage){
            beginPageComposition(dragPage);
            queuePagePixels(dragPage);
        }
    }
    void dragEnd(bool cancelled=false){
        if(dragging){
            const int dy=(lastPos.y()-startPos.y())*direction*(dragReturnOpen?1:-1);
            const bool committed=!cancelled&&(dy>=qBound(64,height()/12,100)||
                (dy>=36&&dragClock.elapsed()<350));
            if(!nativeSettingsReveal.ready()||cancelled||dragReturnOpen==committed)
                finishSettingsReveal(true);
            settle(dragPage,dragReturnOpen!=committed);
        }else if(!settlingPage)clearPagePixels();
        tracking=dragging=trackingSettle=false;
        directTouchTarget.clear();
        if(settingsPreparationDeferredForGesture){
            settingsPreparationDeferredForGesture=false;
            if(!settlingPage&&!activePage)queueSettingsPixels();
        }
    }
    void startPageTracking(const QPoint &position,bool isTouch){
        tracking=true;
        touch=isTouch;
        trackingSettle=settlingPage!=nullptr;
        startPos=lastPos=position;
        dragClock.start();
        if(activePage&&!trackingSettle)queuePagePixels(activePage);
    }
    void pageTouch(QEvent::Type type,const QPoint &position){
        if(type==QEvent::TouchBegin)startPageTracking(position,true);
        else if(tracking&&touch){
            if(type!=QEvent::TouchCancel)dragMove(position);
            if(type!=QEvent::TouchUpdate)dragEnd(type==QEvent::TouchCancel);
        }
    }
protected:
    void customEvent(QEvent *event)override{
        if(event->type()==QEvent::Type(PrepareSettingsEvent)){
            settingsPreparationQueued=false;
            captureSettingsPixels();
        }else if(event->type()==QEvent::Type(SettingsRevealEvent)){
            if(revealPhase==RevealPhase::Widget){
                finishSettingsReveal(dragging&&dragPage==settingsPage&&displayAwake&&!QApplication::activeModalWidget());
            }else if(revealPhase==RevealPhase::NativeStrip||revealPhase==RevealPhase::NativeRetire){
                if(!displayAwake||QApplication::activeModalWidget())cancelSettingsReveal();
                else if(revealPhase==RevealPhase::NativeRetire){
                    recordSettingsMotion("reveal.retire",settingsMotionMark(),"xcb-strip",revealDestination.y());
                    clearSettingsReveal();
                }else if(!nativeRevealTarget()||work->working||state()["busy"].toBool())finishSettingsReveal(true);
                else beginNativeRevealHandoff();
            }
        }else if(event->type()==QEvent::Type(TraceSettingsEvent)){
            const int count=settingsMotionSampleCount;
            settingsMotionSampleCount=0;
            const auto fallback=composition?composition->property("fallbackReason").toByteArray():QByteArray();
            for(int i=0;i<count;++i){
                const auto &sample=settingsMotionSamples[i];
                qInfo("page-motion settings %s t_us=%lld duration_us=%lld result=%s y=%d%s%s",
                    sample.stage,(long long)sample.start,(long long)(sample.end-sample.start),sample.result,
                    sample.y,fallback.isEmpty()?"":" gl_fallback=",fallback.constData());
            }
        }else QWidget::customEvent(event);
    }
    void showEvent(QShowEvent *event)override{
        QWidget::showEvent(event);
        queueSettingsPixels();
    }
    void resizeEvent(QResizeEvent*)override{
        clearSettingsReveal();
        settingsLayoutDirty=true;
        settingsSnapshot.clear();
        queueSettingsPixels();
        auto *moving=settlingPage?settlingPage:dragging?dragPage:nullptr;
        const bool open=settlingPage?settleOpen:dragReturnOpen;
        if(moving){
            stopAnimation(false);
            tracking=dragging=trackingSettle=false;
            directTouchTarget.clear();
        }else clearPagePixels();
        if(quickLayer&&(!quickLayer->isHidden()||prepareQuick.isActive())){
            completeQuickEntrance();
        }
        home->setGeometry(rect());
        const int margin=qMax(12,width()/120),cw=qBound(110,width()/10,196),gap=16;
        const int ch=(height()-2*margin-2*gap)/3;
        for(int i=0;i<3;++i){
            capsules[i]->setGeometry(margin,margin+i*(ch+gap),cw,ch);
            capsules[i+3]->setGeometry(width()-margin-cw,margin+i*(ch+gap),cw,ch);
        }
        canvas->setGeometry(cw+margin*2,0,width()-2*(cw+margin*2),height());
        c.preview->setGeometry(canvas->rect());
        empty->setGeometry(canvas->rect());
        for(auto *page:{galleryPage,settingsPage}){
            page->resize(size());
            if(page==activePage&&page!=moving)page->move(0,0);
        }
        if(photoPanel)photoPanel->setGeometry(galleryPage->rect());
        if(moving){
            moving->move(0,open?0:(moving==galleryPage?height():-height()));
            finishPage(moving,open);
        }
    }
    bool eventFilter(QObject *obj,QEvent *ev)override{
        if(ev->type()==QEvent::Expose&&obj==window()->windowHandle()){
            if(nativeSettingsReveal.ready()&&!static_cast<QWindow *>(obj)->isExposed())
                cancelSettingsReveal();
            if(settingsPrewarmPending||settingsLayoutDirty||(composition&&settingsSnapshot.pixels().isNull()))
                queueSettingsPixels();
        }
        if(nativeSettingsReveal.ready()){
            const auto type=ev->type();
            if(type==QEvent::PlatformSurface||type==QEvent::Hide||type==QEvent::Close||
               type==QEvent::WinIdChange||type==QEvent::WindowBlocked||type==QEvent::Move){
                if(obj==this||obj==window()||obj==window()->windowHandle()){
                    if(type==QEvent::PlatformSurface){
                        if(static_cast<QPlatformSurfaceEvent *>(ev)->surfaceEventType()==QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
                            cancelSettingsReveal();
                    }else if(type!=QEvent::Move||(obj==this&&!settingsRevealFillsWindow()))cancelSettingsReveal();
                }
            }
        }
        watchPagePixels(obj,ev);
        if(powerMenu&&powerMenu->isVisible()){
            if(ev->type()==QEvent::KeyPress&&static_cast<QKeyEvent*>(ev)->key()==Qt::Key_Escape){
                powerMenu->dismiss();return true;
            }
            if(ev->type()==QEvent::Shortcut||ev->type()==QEvent::ShortcutOverride)return true;
        }
        if(usbAccessDialog){
            const auto type=ev->type();
            const auto *nativeDialog=usbAccessDialog->windowHandle();
            bool inside=false;
            for(auto *target=obj;target;target=target->parent())
                if(target==usbAccessDialog||target==nativeDialog){inside=true;break;}
            if(!inside&&(type==QEvent::Shortcut||type==QEvent::ShortcutOverride||type==QEvent::KeyPress||
                         type==QEvent::MouseButtonPress||type==QEvent::MouseButtonRelease||
                         type==QEvent::TouchBegin||type==QEvent::TouchUpdate||type==QEvent::TouchEnd||type==QEvent::Wheel)){
                ev->accept();
                return true;
            }
        }
        if(obj==galleryPage&&ev->type()==QEvent::Resize)
            positionGallerySource(static_cast<QResizeEvent *>(ev)->size().width()<540);
        if(QApplication::activeModalWidget())return QWidget::eventFilter(obj,ev);
        // A native window event precedes QWidgetWindow hit testing. End
        // the GPU entrance before dispatch only if the same real widget is
        // under this point in both the displayed and final card positions.
        if(quickLayer&&quickComposition.state()==QAbstractAnimation::Running&&
           obj==window()->windowHandle()&&!QApplication::activeModalWidget()){
            QPoint global;
            bool freshPress=false;
            if(ev->type()==QEvent::MouseButtonPress){
                const auto *mouse=static_cast<QMouseEvent*>(ev);
                freshPress=mouse->button()==Qt::LeftButton&&
                    mouse->source()==Qt::MouseEventNotSynthesized;
                global=mouse->globalPos();
            }else if(ev->type()==QEvent::TouchBegin){
                const auto points=static_cast<QTouchEvent*>(ev)->touchPoints();
                freshPress=points.size()==1;
                if(freshPress)global=points.first().screenPos().toPoint();
            }
            if(freshPress){
                const auto point=mapFromGlobal(global);
                const auto shown=point-quickPosition;
                const auto final=point-quickComposition.endValue().toPoint();
                if(quick->mask().contains(shown)&&quick->mask().contains(final)&&
                   quick->childAt(shown)==quick->childAt(final)){
                    completeQuickEntrance();
                    return false;
                }
            }
        }
        if(dismissQuickOnOutsidePress(obj,ev))return true;
        const auto type=ev->type();
        // During the opening animation the displayed sidebar can be snapshot
        // pixels instead of live widgets. Before QWidgetWindow hit testing,
        // hand off only if the pointer is on the same row in both geometries.
        // This preserves drag/gutter handling and cannot select a different row.
        if(settlingPage==settingsPage&&settleOpen&&!tracking&&displayAwake&&
           obj==window()->windowHandle()&&
           (type==QEvent::TouchBegin||type==QEvent::MouseButtonPress)){
            QPoint global;
            bool first=false;
            if(type==QEvent::TouchBegin){
                const auto points=static_cast<QTouchEvent*>(ev)->touchPoints();
                first=points.size()==1;
                if(first)global=points.first().screenPos().toPoint();
            }else{
                const auto *mouse=static_cast<QMouseEvent*>(ev);
                first=mouse->button()==Qt::LeftButton&&mouse->source()==Qt::MouseEventNotSynthesized;
                global=mouse->globalPos();
            }
            const auto offset=revealActive()?revealDestination:
                compositedPage==settingsPage?composedPosition:settingsPage->pos();
            const auto finalPoint=mapFromGlobal(global);
            const auto oldPoint=finalPoint-offset;
            if(first&&settingsPage->rect().contains(finalPoint)&&settingsPage->rect().contains(oldPoint)){
                auto *nav=settingsPage->findChild<QWidget*>("settingsNav");
                auto *viewport=nav?nav->parentWidget():nullptr;
                const auto visible=viewport?QRect(viewport->mapTo(settingsPage,QPoint()),viewport->size()):QRect();
                if(nav&&visible.contains(finalPoint)&&visible.contains(oldPoint)){
                    const auto rows=nav->findChildren<QPushButton*>("moduleEntry",Qt::FindDirectChildrenOnly);
                    for(auto *row:rows){
                        if(!row->isEnabled()||row->isHidden())continue;
                        const auto area=QRect(row->mapTo(settingsPage,QPoint()),row->size());
                        if(area.contains(finalPoint)&&area.contains(oldPoint)){
                            pageComposition.stop();
                            settlingPage=nullptr;
                            if(revealActive())finishSettingsReveal(false);
                            if(compositedPage==settingsPage)composedPosition=QPoint();
                            settingsPage->move(0,0);
                            finishPage(settingsPage,true);
                            break;
                        }
                    }
                }
            }
        }
        auto *settingsEntry=settlingPage==settingsPage&&settleOpen?qobject_cast<QPushButton *>(obj):nullptr;
        const bool openingSidebarTap=settlingPage==settingsPage&&settleOpen&&settingsEntry&&
            settingsEntry->objectName()==QStringLiteral("moduleEntry");
        if(settlingPage&&!openingSidebarTap&&!tracking&&(type==QEvent::TouchBegin||type==QEvent::MouseButtonPress||
                                    type==QEvent::MouseButtonDblClick)){
            auto *target=qobject_cast<QWidget *>(obj);
            if(target&&(target==this||isAncestorOf(target))){
                if(type==QEvent::TouchBegin){
                    const auto points=static_cast<QTouchEvent *>(ev)->touchPoints();
                    if(points.size()==1){
                        directTouchTarget=obj;
                        pageTouch(type,points.first().screenPos().toPoint());
                    }
                }else{
                    const auto *mouse=static_cast<QMouseEvent *>(ev);
                    if(mouse->button()==Qt::LeftButton)startPageTracking(mouse->globalPos(),false);
                }
                ev->accept();
                return true;
            }
        }
        if(obj==gallery->viewport()&&!trackingSettle){
            const auto type=ev->type();
            if(type==QEvent::Resize)galleryLayout.start();
            if(type==QEvent::TouchBegin||type==QEvent::TouchUpdate||
               type==QEvent::TouchEnd||type==QEvent::TouchCancel){
                const auto points=static_cast<QTouchEvent*>(ev)->touchPoints();
                galleryTouchStamp.start();
                if(type==QEvent::TouchBegin&&points.size()==1)
                    galleryPointer(type,points.first().screenPos().toPoint());
                else if(type!=QEvent::TouchBegin)
                    galleryPointer(points.size()>1?QEvent::TouchCancel:type,
                                   points.isEmpty()?gridLast:points.first().screenPos().toPoint());
                ev->accept();
                return true;
            }
            if(type==QEvent::MouseButtonPress||type==QEvent::MouseButtonRelease||type==QEvent::MouseMove){
                const auto *mouse=static_cast<QMouseEvent*>(ev);
                if(mouse->source()!=Qt::MouseEventNotSynthesized&&galleryTouchStamp.isValid()&&
                   galleryTouchStamp.elapsed()<800){
                    ev->accept();
                    return true;
                }
                if(type==QEvent::MouseMove?gridTracking:mouse->button()==Qt::LeftButton){
                    galleryPointer(type==QEvent::MouseButtonPress?QEvent::TouchBegin:
                                   type==QEvent::MouseButtonRelease?QEvent::TouchEnd:QEvent::TouchUpdate,mouse->globalPos());
                    ev->accept();
                    return true;
                }
            }
        }
        const bool overHome=!activePage&&!trackingSettle&&!quick->isVisible()&&(obj==c.preview->viewport()||obj==c.preview->widget()||obj==canvas);
        if(overHome&&type==QEvent::TouchBegin&&c.preview->property("zoomed").toBool()&&
           !c.preview->property("picking").toBool()){
            const auto points=static_cast<QTouchEvent*>(ev)->touchPoints();
            if(points.size()==1){
                zoomTapTarget=obj;
                zoomTapStart=zoomTapLast=points.first().screenPos().toPoint();
                zoomTapMoved=false;
                ev->accept();return true;
            }
        }
        if(zoomTapTarget==obj&&(type==QEvent::TouchUpdate||type==QEvent::TouchEnd||type==QEvent::TouchCancel)){
            const auto points=static_cast<QTouchEvent*>(ev)->touchPoints();
            if(points.size()>1)zoomTapTarget.clear();
            else{
                if(!points.isEmpty()){
                    const auto position=points.first().screenPos().toPoint();
                    zoomTapMoved|=(position-zoomTapStart).manhattanLength()>QApplication::startDragDistance();
                    if(type==QEvent::TouchUpdate&&zoomTapMoved){
                        if(zoomTapLast==zoomTapStart&&c.previewTouchMotion)c.previewTouchMotion(true);
                        if(c.panPhoto)c.panPhoto(position-zoomTapLast);
                        zoomTapLast=position;
                    }
                }
                if(type!=QEvent::TouchUpdate){
                    zoomTapTarget.clear();
                    if(zoomTapMoved&&c.previewTouchMotion)c.previewTouchMotion(false);
                    if(type==QEvent::TouchEnd&&!zoomTapMoved&&c.resetPhotoZoom)c.resetPhotoZoom();
                }
                ev->accept();return true;
            }
        }
        if(overHome&&(ev->type()==QEvent::TouchBegin||ev->type()==QEvent::TouchUpdate)){
            auto points=static_cast<QTouchEvent*>(ev)->touchPoints();
            if(points.size()==2){
                if(homeSpan<=0&&c.previewTouchMotion)c.previewTouchMotion(true);
                if(dragging)settle(dragPage,false,false);
                tracking=dragging=trackingSettle=false;
                if(!settlingPage)clearPagePixels();
                directTouchTarget.clear();
                auto a=points.first().screenPos(), b=points.last().screenPos();
                auto mid=(a+b)/2;auto span=QLineF(a,b).length();
                if(homeSpan>0&&span>0&&c.zoomPhoto)c.zoomPhoto(span/homeSpan,homeCenter.toPoint(),mid.toPoint());
                homePinchTarget=obj;
                homeSpan=span;homeCenter=mid;ev->accept();return true;
            }
            if(homeSpan>0){ev->accept();return true;}
        }
        // Let QWidgetWindow route terminal events to the widget that owns the pinch.
        if(homePinchTarget==obj&&(type==QEvent::TouchEnd||type==QEvent::TouchCancel)){
            homePinchTarget.clear();
            homeSpan=0;
            if(c.previewTouchMotion)c.previewTouchMotion(false);
            ev->accept();return true;
        }
        if(photoPanel&&photoPanel->isVisible()&&ev->type()==QEvent::KeyPress&&static_cast<QKeyEvent*>(ev)->key()==Qt::Key_Escape){albumPhoto->escape();return true;}
        if(ev->type()==QEvent::KeyPress&&static_cast<QKeyEvent*>(ev)->key()==Qt::Key_Escape&&
           !QApplication::activeModalWidget()){if(quick->isVisible())dismissQuick();else closePage();return true;}
        if(auto *button=qobject_cast<QAbstractButton*>(obj);c.sound&&button&&button->isEnabled()&&button->isDown()){
            if(ev->type()==QEvent::MouseButtonRelease&&button->rect().contains(static_cast<QMouseEvent*>(ev)->pos()))
                c.sound(SoundFeedback::Tap);
            if(ev->type()==QEvent::KeyRelease&&static_cast<QKeyEvent*>(ev)->key()==Qt::Key_Space)
                c.sound(SoundFeedback::Tap);
        }
        if(ev->type()==QEvent::TouchBegin&&canSwipe(obj)){auto *t=static_cast<QTouchEvent*>(ev);if(t->touchPoints().size()!=1)return false;directTouchTarget=obj;pageTouch(ev->type(),t->touchPoints().first().screenPos().toPoint());ev->accept();return true;}
        if((ev->type()==QEvent::TouchUpdate||ev->type()==QEvent::TouchEnd||ev->type()==QEvent::TouchCancel)&&directTouchTarget==obj&&tracking&&touch){
            const auto points=static_cast<QTouchEvent*>(ev)->touchPoints();
            if(ev->type()==QEvent::TouchCancel||points.size()>1){dragEnd(true);return true;}
            pageTouch(ev->type(),points.isEmpty()?lastPos:points.first().screenPos().toPoint());
            return true;
        }
        if(ev->type()==QEvent::MouseButtonPress&&canSwipe(obj)&&static_cast<QMouseEvent*>(ev)->button()==Qt::LeftButton){startPageTracking(static_cast<QMouseEvent*>(ev)->globalPos(),false);return false;}
        if(ev->type()==QEvent::MouseMove&&tracking&&!touch){dragMove(static_cast<QMouseEvent*>(ev)->globalPos());return dragging||trackingSettle;}
        if(ev->type()==QEvent::MouseButtonRelease&&tracking&&!touch&&static_cast<QMouseEvent*>(ev)->button()==Qt::LeftButton){
            dragMove(static_cast<QMouseEvent*>(ev)->globalPos());
            const bool consumed=dragging||trackingSettle;
            dragEnd();
            return consumed;
        }
        return QWidget::eventFilter(obj,ev);
    }
    void applyTheme(){
        finishSettingsReveal(true);
        clearSettingsReveal();
        settingsSnapshot.clear();
        if(preparedPage)invalidatePagePixels(preparedPage,"theme changed during page motion");
        completeQuickEntrance();
        const bool light=prefs.value("lightTheme",false).toBool();
        setProperty("lightTheme",light);
        QPalette colors=palette();
        colors.setColor(QPalette::Window,light?QColor("#eef1f5"):QColor("#06080a"));
        colors.setColor(QPalette::Base,light?QColor("#ffffff"):QColor("#1b1e20"));
        colors.setColor(QPalette::WindowText,light?QColor("#17202b"):QColor("#f2f4f6"));
        colors.setColor(QPalette::Text,colors.color(QPalette::WindowText));
        setPalette(colors);
        const QColor fullPageBackground(light?"#edf0f5":"#06080a");
        QString style=
            QString("QWidget{color:#f2f4f6;font-size:24px;}QWidget#touchShell,QWidget#fullPage{background:%1;}")
                .arg(fullPageBackground.name())+
            "QFrame#settingsNav{background:#141416;border-radius:24px;}QFrame#settingsGroup{background:#222224;border-radius:22px;}QPushButton#moduleEntry{background:transparent;border:0;border-radius:14px;}QPushButton#moduleEntry:checked{background:#005aba;}QLabel#moduleTitle{font-size:43px;font-weight:600;padding:0 0 8px 12px;}QPushButton#settingsAction{text-align:left;}QPushButton#wirelessLink{background:transparent;border:0;border-radius:14px;text-align:left;padding-left:26px;font-size:29px;}QPushButton#wirelessLink:pressed{background:rgba(119,153,195,47);}QLabel#activeWifiName{font-size:30px;font-weight:600;}QPushButton#wirelessScan{font-size:29px;text-align:center;}QListWidget#wirelessNetworks{background:transparent;border:0;font-size:27px;}"
            "QWidget#quickPanel,QFrame#settingsCard{background:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 #272d35,stop:1 #1b2027);border:1px solid #4a5058;border-radius:34px;}QFrame#settingsCard QPushButton,QWidget#quickPanel QPushButton{background:transparent;border:0;border-bottom:1px solid #39393d;border-radius:0;padding:15px 6px;}QFrame#settingsCard QPushButton:pressed,QWidget#quickPanel QPushButton:pressed{background:#343439;color:#5ab0ff;}QLabel#cardHeading{padding:6px 0 12px;}QWidget[quickTile=\"true\"]{background:#30353d;border:1px solid #454c56;border-radius:24px;}QWidget#quickPanel QPushButton#gaugeTile,QWidget#quickPanel QPushButton#screenFlip{background:#30353d;border:2px solid #454c56;border-radius:24px;padding:14px 22px;}QWidget#quickPanel QPushButton#gaugeTile:checked{background:#203a58;border-color:#358df1;}QWidget#quickPanel QPushButton#gaugeTile:pressed,QWidget#quickPanel QPushButton#screenFlip:pressed{background:#176bc4;}QLabel#panelNote{color:#aeb7c3;font-size:28px;}"
            "QWidget#segments{background:#343438;border-radius:16px;}QPushButton#segment{background:transparent;border:0;border-radius:13px;text-align:center;padding:5px;}QPushButton#segment:checked{background:#007aff;color:white;}QLabel{background:transparent;border:0;}QLabel#pageHeading{font-size:48px;font-weight:600;}QLabel#cardHeading{font-size:32px;font-weight:600;}"
            "QPushButton{background:#252a2f;border:1px solid #41484e;border-radius:20px;padding:12px 20px;text-align:left;}QPushButton:pressed{background:#006fd0;}QPushButton:focus{border-color:#0089ff;}QPushButton:disabled{color:#666b70;}"
            "QComboBox,QSpinBox,QLineEdit{background:#282d32;border:1px solid #444c54;border-radius:12px;padding:10px;min-height:40px;}QComboBox QAbstractItemView{background:#252a30;selection-background-color:#0089ff;}"
            "QScrollArea,QListWidget,QListView#galleryGrid{border:0;background:transparent;}QListWidget::item{border:2px solid transparent;border-radius:16px;padding:8px;}QListWidget::item:selected{border:2px solid #0089ff;background:#152431;}"
            "QSlider::groove:horizontal{height:22px;background:#494d51;border-radius:11px;}QSlider::sub-page:horizontal{background:#0089ff;border-radius:11px;}QSlider::handle:horizontal{width:52px;margin:-15px 0;background:#fafafa;border-radius:26px;}"
            "QCheckBox{spacing:22px;padding:18px;}QCheckBox::indicator{width:64px;height:34px;border-radius:17px;background:#555b60;}QCheckBox::indicator:checked{background:#0089ff;border:2px solid #a9d7ff;}QPlainTextEdit{background:#111518;border:0;}"
        
            "QLabel#settingsDetails{padding:10px 0;}QLabel#aboutValue{color:#b8c5d4;font-size:28px;}QLabel#settingsSection{color:#a9b1bb;font-size:28px;padding:5px 15px;}"
            "QFrame#settingsDivider{background:#38383a;margin:0 20px;}QPushButton[destructive=true]{color:#ff7773;}"
            "QLabel#developerOsd{color:#8ef7ad;background:rgba(10,18,15,218);border:1px solid #3d9b5d;border-radius:14px;padding:15px;font-family:monospace;font-size:19px;}"
            "QWidget#dialogCard{background:#222224;border:1px solid #4a5058;border-radius:32px;}"
            "QTextEdit[failureDetail=true]{background:#272024;color:#f6d9d9;border:1px solid #513538;border-radius:14px;padding:10px;}"
            "QPushButton[dialogPrimary=true]{background:#0567cc;color:white;border:0;text-align:center;}"
            "QPushButton[dialogDanger=true]{background:#a4233a;color:white;border:0;text-align:center;}"
            "QLabel#moduleLabel{font-size:27px;font-weight:500;}QLabel#moduleLabel[moduleSelected=true]{color:#ffffff;}";
        if(light){
            const QList<QPair<QString,QString>> substitutions={
                {"#f2f4f6","#18212b"},{"#141416","#e0e5ed"},
                {"#222224","#ffffff"},{"#363639","#d6dfeb"},{"#272d35","#fcfdff"},
                {"#1b2027","#eff3fa"},{"#4a5058","#c3ccda"},{"#39393d","#d4dce7"},
                {"#343439","#dae5f2"},{"#30353d","#e8eef6"},{"#454c56","#becbdb"},
                {"#203a58","#dbeafe"},{"#176bc4","#cee1fb"},{"#358df1","#1876cf"},
                {"#aeb7c3","#526173"},{"#b8c5d4","#4f6074"},{"#a9b1bb","#536072"},{"#38383a","#dce2eb"},
                {"#343438","#d5deeb"},{"#252a2f","#f9fbfe"},{"#41484e","#c7d0dc"},
                {"#282d32","#f7f9fd"},{"#444c54","#bfcbd9"},{"#252a30","#f6f9fe"},
                {"#152431","#dbeafe"},{"#111518","#f8fbff"},{"#ff7773","#b72535"},
                {"#272024","#fff4f4"},{"#f6d9d9","#642029"},{"#513538","#ebc6c8"}};
            for(const auto &pair:substitutions)style.replace(pair.first,pair.second);
            style+="QSlider#brightnessSlider::handle:horizontal{background:#ffffff;border:3px solid #365675;}";
        }
        style+=QString(
            "QLabel#pickerLabel{font-size:30px;font-weight:600;}"
            "QPushButton[touchSettingsAction=true],QWidget#quickPanel QPushButton[touchSettingsAction=true]{background:%1;color:%2;border:1px solid %3;border-radius:18px;padding:10px 18px;font-size:27px;font-weight:600;}"
            "QPushButton[touchSettingsAction=true]:pressed,QWidget#quickPanel QPushButton[touchSettingsAction=true]:pressed{background:%4;color:%2;}"
            "QPushButton[touchSettingsAction=true]:focus{border:2px solid #4f9ce7;}"
            "QPushButton[touchSettingsAction=true]:disabled,QWidget#quickPanel QPushButton[touchSettingsAction=true]:disabled{background:%5;color:%6;}"
            "QPushButton[touchSettingsAction=true][destructive=true]{color:%7;}"
            "QPushButton[touchSettingsAction=true][dialogCancel=true]{text-align:center;}"
            "QPushButton[touchSettingsAction=true][dialogPrimary=true]{background:#075cba;color:#ffffff;text-align:center;}"
            "QPushButton[touchSettingsAction=true][dialogPrimary=true]:pressed{background:#074989;color:#ffffff;}"
            "QPushButton[touchSettingsAction=true][dialogPrimary=true]:disabled{background:%5;color:%6;}"
            "QPushButton[touchSettingsAction=true][dialogDanger=true]{background:#a4233a;color:#ffffff;text-align:center;}"
            "QPushButton[touchSettingsAction=true][dialogDanger=true]:pressed{background:#81172a;color:#ffffff;}"
            "QPushButton[touchSettingsAction=true][dialogDanger=true]:disabled{background:%5;color:%6;}"
        ).arg(light?"#e9eff7":"#313b48",light?"#183a61":"#e8f2ff",light?"#bdcce0":"#536379",
              light?"#d2e1f4":"#1f507b",light?"#edf0f4":"#272b31",light?"#6e7b8e":"#8e99a8",
              light?"#a61f34":"#ff8090");
        style+=QString(
            "QFrame#powerSpotlight{background:%1;border:1px solid %2;border-radius:24px;}"
            "QLabel#powerSoc{font-size:76px;font-weight:650;}"
            "QLabel#powerStatus{font-size:34px;font-weight:650;}"
            "QLabel#powerSubtext{font-size:28px;color:%3;}"
            "QProgressBar#powerBar{background:%4;border:0;border-radius:7px;}"
            "QProgressBar#powerBar::chunk{background:#0868cf;border-radius:7px;}"
        ).arg(light?"#e7f1ff":"#203954",light?"#c9d6e6":"#435161",light?"#526173":"#bfd0e3",light?"#d3e2f1":"#303a47");
        const AlbumTheme album{light};
        for(const auto *id:{"gallerySelect","galleryShare","galleryDelete"})
            style+=album.actionStyle(QString("QPushButton#")+id);
        style+=QString(
            "QLabel#galleryMonth{color:%1;font-size:32px;font-weight:650;padding-left:4px;}"
            "QLabel#galleryStatus{color:%1;}"
            "QLabel#galleryDateBubble{background:%2;color:%3;border:1px solid %4;"
            "border-radius:16px;padding:10px 19px;font-size:25px;font-weight:600;}"
            "QPushButton#galleryDelete,QPushButton#galleryShare,QPushButton#gallerySelect{font-size:30px;}"
            "QPushButton#galleryShare:enabled{background:%5;color:%6;border-color:%6;}"
            "QPushButton#galleryShare:pressed{background:%7;}"
            "QPushButton#galleryDelete:enabled{color:%8;border-color:%8;}"
            "QPushButton#galleryDelete:pressed{background:%9;}"
            "QPushButton#galleryShare:focus,QPushButton#galleryDelete:focus{border:3px solid %3;}"
        ).arg(album.muted().name(),album.panel().name(),album.ink().name(),album.border().name(),
              album.selected().name(),album.accent().name(),album.selectedPressed().name(),
              album.danger().name(),album.dangerSurface().name());
        setStyleSheet(style+album.dialogStyle()+UpdateUI::style(light));
        if(quickAnchor==storage)applyQuickStorageStyle();
        if(opaqueSettingsPage)opaqueSettingsPage->setBackground(fullPageBackground);
        albumPhoto->applyTheme();
        gallerySource->update();
        galleryTimeline->invalidateGpu();
        gallery->invalidateTiles();
        galleryMark->update();
        if(screenSun)screenSun->setPixmap(glyph("sun",light).pixmap(50,50));
        if(home){home->update();canvas->update();empty->setProperty("light",light);empty->update();for(auto *cap:capsules){cap->setProperty("light",light);cap->update();}}
        settingsLayoutDirty=true;
        queueSettingsPixels();
    }
public:
    explicit Shell(const TouchShellControls &controls):c(controls){
        if(tracePageMotion())settingsMotionClock.start();
        setObjectName("touchShell");setCursor(Qt::BlankCursor);
        setAttribute(Qt::WA_AcceptTouchEvents);
        auto *hdmiTimer=new QTimer(this);
        hdmiTimer->setInterval(400);
        connect(hdmiTimer,&QTimer::timeout,this,[this]{checkHdmiConsent();});
        if(qEnvironmentVariableIsSet("PHASEONE_APPLIANCE_MANAGED"))hdmiTimer->start();
        connect(&hdmiConsent,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int code,QProcess::ExitStatus status){
            const auto reply=QJsonDocument::fromJson(hdmiConsent.readAllStandardOutput()).object();
            if(hdmiDialog&&hdmiSubmitted){
                const bool ok=code==0&&status==QProcess::NormalExit&&reply["connected"].toBool();
                hdmiDialog->finish(ok,ok?QString("镜像已启用"):reply["error"].toString("无法启用 HDMI 镜像"));
            }
        });
        connect(&hdmiConsent,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart&&hdmiDialog&&hdmiSubmitted)
                hdmiDialog->finish(false,hdmiConsent.errorString());
        });
        home=new QWidget(this);canvas=new QWidget(home);canvas->setAttribute(Qt::WA_AcceptTouchEvents);c.preview->setParent(canvas);c.preview->setFrameShape(QFrame::NoFrame);c.preview->viewport()->setAttribute(Qt::WA_AcceptTouchEvents);if(c.preview->widget())c.preview->widget()->setAttribute(Qt::WA_AcceptTouchEvents);empty=new EmptyPhoto(canvas);
        if(GpuCompositionLayer::availablePlatform()){
            composition=new GpuCompositionLayer(this,GpuCompositionLayer::Mode::PreparedTransparent);
            composition->setObjectName("homeGpuComposition");
            composition->onFallback=[this]{
                settingsSnapshot.clear();
                restoreCompositedPage();
            };
            quickLayer=new GpuCompositionLayer(this,GpuCompositionLayer::Mode::PreparedTransparent);
            quickLayer->setObjectName("quickGpuComposition");
            quickLayer->onFallback=[this]{completeQuickEntrance();};
            quickComposition.setDuration(140);
            quickComposition.setEasingCurve(QEasingCurve::OutCubic);
            connect(&quickComposition,&QVariantAnimation::valueChanged,this,[this](const QVariant &position){
                if(quickComposition.state()!=QAbstractAnimation::Running)return;
                quickPosition=position.toPoint();
                quickLayer->drawAt(QRect(quickPosition-quickLayer->pos(),quick->size()));
            });
            connect(&quickComposition,&QVariantAnimation::finished,this,&Shell::completeQuickEntrance);
        }
        pageComposition.setDuration(190);
        pageComposition.setEasingCurve(QEasingCurve::OutCubic);
        connect(&pageComposition,&QVariantAnimation::valueChanged,this,[this](const QVariant &position){
            if(settlingPage)movePage(settlingPage,position.toPoint());
        });
        connect(&pageComposition,&QVariantAnimation::finished,this,[this]{
            auto *page=settlingPage;
            settlingPage=nullptr;
            if(page)finishPage(page,settleOpen);
        });
        preparePage.setSingleShot(true);
        connect(&preparePage,&QTimer::timeout,this,&Shell::capturePagePixels);
        checkSettings.setSingleShot(true);
        connect(&checkSettings,&QTimer::timeout,this,&Shell::validateCompositedSettings);
        prepareQuick.setSingleShot(true);
        connect(&prepareQuick,&QTimer::timeout,this,&Shell::startQuickEntrance);
        back=new Capsule("back","后背",home);work=new WorkCapsule(home);work->canArmSingle=[this]{return canArmSingle();};work->armSingle=[this]{return armSingle();};assist=new Capsule("assist","辅助",home);battery=new BatteryCapsule(home);battery->detail="电池";storage=new Capsule("storage","—",home);screen=new Capsule("screen","屏幕",home);capsules={back,work,assist,battery,storage,screen};for(auto *cap:capsules)cap->setCheckable(true);
        hideScrollIndicators(c.preview);hideScrollIndicators(c.log);
        for(auto *w:QList<QWidget*>{c.devices,c.iso}+c.whiteBalance+c.color)
            if(auto *combo=qobject_cast<QComboBox*>(w))hideScrollIndicators(combo->view());
        vault=new QWidget(this);vault->hide();for(auto *w:QList<QWidget*>{c.devices,c.iso,c.refresh,c.setIso,c.capture,c.cancel,c.load,c.features,c.status,c.summary,c.log,c.cli}){w->setParent(vault);w->hide();}for(auto *w:c.whiteBalance+c.color){w->setParent(vault);w->hide();}for(auto *w:c.imageActions){w->setParent(vault);w->hide();}
        quick=new TouchSettings::RoundedCard(this);quick->setObjectName("quickPanel");auto *ql=new QVBoxLayout(quick);ql->setContentsMargins(34,27,34,27);auto *qh=new QHBoxLayout;quickTitle=new QLabel;quickTitle->setObjectName("cardHeading");qh->addWidget(quickTitle,1);ql->addLayout(qh);auto *qs=new SettingsScroll;quickBody=new QWidget;quickItems=new QVBoxLayout(quickBody);quickItems->setContentsMargins(0,6,2,6);quickItems->setSpacing(16);qs->setWidget(quickBody);quickBody->setAutoFillBackground(false);ql->addWidget(qs,1);quick->hide();
        quick->setAttribute(Qt::WA_StyledBackground);
        quickExit.setTargetObject(quick);
        quickExit.setPropertyName("pos");
        quickExit.setEasingCurve(QEasingCurve::InQuad);
        connect(&quickExit,&QPropertyAnimation::finished,this,&Shell::closeQuick);
        quickSlide.setTargetObject(quick);
        quickSlide.setPropertyName("pos");
        quickSlide.setDuration(120);
        quickSlide.setEasingCurve(QEasingCurve::OutCubic);
        peak=new QCheckBox("峰值对焦",vault);zebra=new QCheckBox("过曝斑马线",vault);peak->setChecked(prefs.value("peaking",false).toBool());zebra->setChecked(prefs.value("zebra",false).toBool());const auto updateAssist=[this]{prefs.setValue("peaking",peak->isChecked());prefs.setValue("zebra",zebra->isChecked());if(c.setAssist)c.setAssist(peak->isChecked(),zebra->isChecked());poll();};connect(peak,&QCheckBox::toggled,this,updateAssist);connect(zebra,&QCheckBox::toggled,this,updateAssist);
        brightness=new QSlider(Qt::Horizontal,vault);brightness->setRange(5,100);brightness->setValue(70);brightness->setEnabled(false);
        brightness->setObjectName("brightnessSlider");brightness->setMinimumHeight(82);
        screenText=new QLabel("正在读取背光状态",vault);screenText->setWordWrap(true);screenText->setMinimumWidth(132);
        brightnessCadence.setInterval(48);brightnessCadence.setSingleShot(true);
        connect(&brightnessCadence,&QTimer::timeout,this,[this]{flushBrightness();});
        const auto brightnessDone=[this](bool ok){
            brightnessWriteFailed=!ok;
            if(!ok)screenText->setText("亮度设置失败，可重新调节。");
            if(queuedBrightness>=0&&!brightnessCadence.isActive())brightnessCadence.start();
        };
        connect(&brightnessProc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
            [brightnessDone](int code,QProcess::ExitStatus status){brightnessDone(code==0&&status==QProcess::NormalExit);});
        connect(&brightnessProc,&QProcess::errorOccurred,this,[brightnessDone](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)brightnessDone(false);
        });
        connect(brightness,&QSlider::valueChanged,this,[this](int value){
            const int requested=savingPower()?qMin(45,value):value;
            screenText->setText(requested==value?QString("正在调节至 %1%").arg(requested):QString("省电模式限制为 45%"));
            writeBrightness(requested);
        });
        modeDescription=new QLabel(vault);modeDescription->setAlignment(Qt::AlignCenter);modeDescription->setWordWrap(true);
        workCpuTemperature=new QLabel(vault);workCpuTemperature->setAlignment(Qt::AlignCenter);workCpuTemperature->setWordWrap(true);
        workCpuTemperature->setObjectName("workCpuTemperature");workCpuTemperature->hide();
        workError=new TouchSettings::ErrorDetails(vault,116);workError->setObjectName("workErrorDetail");
        modes=new CapsuleSegments(false,Single,[this](int selection){chooseMode(selection);},vault);
        soundMaster=new QCheckBox("开启声音",vault);
        soundMaster->setChecked(prefs.value(SoundFeedback::Master,true).toBool());
        soundModes=new CapsuleSegments(true,soundMaster->isChecked()?1:0,[this](int selection){
            soundMaster->setChecked(selection==1);
        },vault);
        connect(soundMaster,&QCheckBox::toggled,this,[this](bool enabled){
            prefs.setValue(SoundFeedback::Master,enabled);
            prefs.sync();
            soundModes->reflect(enabled?1:0);
        });
        soundModes->setObjectName("captureSoundModes");
        modes->setObjectName("receiveModes");
        flipButton=button(prefs.value("reverse",false).toBool()?"翻转屏幕   ·   当前 180°":"翻转屏幕   ·   当前 0°",[this]{rotateScreen();},vault);
        flipButton->setObjectName("screenFlip");flipButton->setMinimumHeight(88);
        screenControls=new QWidget(vault);screenControls->setProperty("quickTile",true);
        auto *screenRow=new QHBoxLayout(screenControls);screenRow->setContentsMargins(22,15,22,15);
        screenRow->setSpacing(26);
        screenSun=new QLabel;screenSun->setPixmap(glyph("sun").pixmap(50,50));screenRow->addWidget(screenSun);
        screenRow->addWidget(brightness,1);screenRow->addWidget(screenText);
        rotationMark=new TouchSettings::StatusMark(screenControls,42);
        screenRow->addWidget(rotationMark);
        screenControls->setMinimumHeight(96);
        orientationValues=new QComboBox(vault);
        orientationValues->addItems({"横向 0°","横向 180°"});
        orientationValues->setCurrentIndex(prefs.value("reverse",false).toBool()?1:0);
        connect(orientationValues,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int index){
            if(bool(index)!=prefs.value("reverse",false).toBool())rotateScreen();
        });

        sleepValues=new QComboBox(vault);
        sleepValues->setObjectName("screenSleepChoices");
        sleepValues->addItem("30 秒",30);sleepValues->addItem("1 分钟",60);sleepValues->addItem("5 分钟",300);sleepValues->addItem("从不",0);
        sleepValues->setCurrentIndex(qMax(0,sleepValues->findData(prefs.value("sleep",0))));
        connect(sleepValues,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{prefs.setValue("sleep",sleepValues->currentData());applySleep();});
        sleepWheel=new QWidget(vault);sleepWheel->setProperty("quickTile",true);
        auto *wheelLayout=new QVBoxLayout(sleepWheel);wheelLayout->setContentsMargins(22,16,22,16);
        wheelLayout->addWidget(new QLabel("自动熄屏"));auto *sleepPicker=new OptionWheel("自动熄屏",sleepValues);
        sleepPicker->setObjectName("sleepWheel");wheelLayout->addWidget(sleepPicker);

        storageDials=new QWidget(vault);auto *dials=new QHBoxLayout(storageDials);
        dials->setContentsMargins(0,0,0,0);dials->setSpacing(16);
        const auto tile=[this,dials](const QString &key,const QString &label){
            auto *choice=new QuickStorageCard(label,storageDials);
            connect(choice,&QPushButton::clicked,this,[this,key]{toggleMedium(key);});
            dials->addWidget(choice,1);
            return choice;
        };
        internalButton=internalGauge=tile("internal","机内存储");
        sdButton=sdGauge=tile("sd","SD 卡");
        storageText=new QLabel("正在读取存储",vault);storageText->setObjectName("quickStorageDestination");
        storageText->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);storageText->setWordWrap(true);
        storageText->setFixedHeight(44);
        storageHint=new QLabel("同时选中两处时，照片保存两份。",vault);
        storageHint->setObjectName("quickStorageHint");storageHint->setWordWrap(true);storageHint->setFixedHeight(36);
        storageError=new TouchSettings::ErrorDetails(vault,150);storageError->setObjectName("storageErrorDetail");

        batteryDetails=new QWidget(vault);
        auto *batteryLayout=new QHBoxLayout(batteryDetails);batteryLayout->setContentsMargins(0,0,0,0);batteryLayout->setSpacing(18);
        batteryDetails->setFixedHeight(batteryGaugeStackHeight);
        batteryGauge=new StatusGauge("电池组电压","#35cf70",batteryDetails,StatusGauge::Style::Half);
        batteryGauge->setObjectName("batteryVoltageGauge");
        batteryGauge->setFixedHeight(batteryGaugeStackHeight/2);
        auto *gauges=new QVBoxLayout;
        gauges->setSpacing(0);gauges->addWidget(batteryGauge);
        chargeGauge=new StatusGauge("放电功率",{},batteryDetails,StatusGauge::Style::BatteryPower);
        chargeGauge->setObjectName("chargePowerGauge");
        chargeGauge->setAccessibleName("放电功率");
        chargeGauge->setFixedHeight(batteryGaugeStackHeight/2);
        gauges->addWidget(chargeGauge);
        batteryLayout->addLayout(gauges,1);
        auto *batteryRows=new QVBoxLayout;
        quickCharge=new QLabel("—");quickProtocol=new QLabel("—");
        for(auto *row:{TouchSettings::row("充电状态",quickCharge),TouchSettings::row("握手协议",quickProtocol)}){
            row->setProperty("quickTile",true);row->setMinimumHeight(86);batteryRows->addWidget(row);
        }
        batteryLayout->addLayout(batteryRows,1);
        connect(back,&QPushButton::clicked,this,[this]{if(quickAnchor==back){dismissQuick();return;}cameraQuick();});connect(work,&QPushButton::clicked,this,[this]{if(quickAnchor==work){dismissQuick();return;}workQuick();});connect(assist,&QPushButton::clicked,this,[this]{if(quickAnchor==assist){dismissQuick();return;}assistQuick();});connect(battery,&QPushButton::clicked,this,[this]{if(quickAnchor==battery){dismissQuick();return;}showQuick("电池",{batteryDetails},battery);});connect(storage,&QPushButton::clicked,this,[this]{if(quickAnchor==storage){dismissQuick();return;}storageQuick();});connect(screen,&QPushButton::clicked,this,[this]{if(quickAnchor==screen){dismissQuick();return;}screenQuick();});
        galleryPage=new QWidget(this);
        galleryPage->setObjectName("fullPage");
        galleryPage->setAttribute(Qt::WA_StyledBackground);
        galleryPage->setProperty("role","gallery");
        galleryPage->setAttribute(Qt::WA_AcceptTouchEvents);
        galleryPage->hide();
        auto *gl=new QVBoxLayout(galleryPage);
        gl->setContentsMargins(22,20,22,20);
        gl->setSpacing(14);
        galleryHeader=new QGridLayout;
        galleryHeader->setColumnStretch(0,1);
        galleryHeader->setColumnStretch(2,1);
        galleryHeader->setColumnStretch(1,3);
        auto *galleryHeading=new QLabel("相册");
        galleryHeading->setObjectName("pageHeading");
        galleryHeader->addWidget(galleryHeading,0,0,Qt::AlignLeft|Qt::AlignVCenter);
        gallerySource=new CapsuleSegments(QStringList{"机内存储","SD 卡"},0,
            [this](int index){changeGalleryMedium(index);},galleryPage);
        gallerySource->setObjectName("gallerySource");
        gallerySource->setMinimumSize(146,qRound(146/devicePixelRatioF()));
        gallerySource->setMaximumWidth(460);
        galleryHeader->addWidget(gallerySource,0,1);
        gallerySelect=albumButton("选择",[this]{
            if(gallerySelecting)clearGallerySelection();
            else{gallerySelecting=true;refreshGallerySelection();}
        });
        gallerySelect->setObjectName("gallerySelect");
        gallerySelect->setCheckable(true);
        gallerySelect->setMinimumSize(154,128);
        galleryShare=albumButton("共享",[this]{
            albumSharing->choose(selectedGalleryPhotos(),galleryMedium,[this]{galleryFilesChanged();});
        });
        galleryShare->setObjectName("galleryShare");
        galleryShare->setMinimumSize(264,128);
        galleryDelete=albumButton("删除",[this]{
            albumSharing->removePhotos(selectedGalleryPhotos(),galleryMedium,[this]{galleryFilesChanged();});
        });
        galleryDelete->setObjectName("galleryDelete");
        galleryDelete->setMinimumSize(264,128);
        galleryHeader->addWidget(gallerySelect,0,2,Qt::AlignRight|Qt::AlignVCenter);
        gl->addLayout(galleryHeader);
        galleryMonth=new QLabel(galleryPage);
        galleryMonth->setObjectName("galleryMonth");
        galleryMonth->setFixedHeight(46);
        gl->addWidget(galleryMonth);
        galleryModel=new AlbumGridModel(galleryPage);
        gallery=new AlbumGridView(galleryModel,galleryPage);
        hideScrollIndicators(gallery);
        gallery->setObjectName("galleryGrid");
        gallery->thumbnail=[this](const QString &key){return galleryImages.object(key);};
        gallery->selection=[this](const QString &id){return std::make_pair(gallerySelecting,gallerySelection.contains(id));};
        gallery->viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
        connect(gallery,&QListView::clicked,this,[this](const QModelIndex &index){activateGalleryItem(index);});
        galleryThumbnails.setSingleShot(true);galleryThumbnails.setInterval(36);
        connect(&galleryThumbnails,&QTimer::timeout,this,[this]{decodeAlbumThumbnails();});
        galleryLayout.setSingleShot(true);galleryLayout.setInterval(0);
        connect(&galleryLayout,&QTimer::timeout,this,&Shell::resizeAlbumGrid);
        galleryRefresh.setInterval(12000);
        connect(&galleryRefresh,&QTimer::timeout,this,[this]{
            if(albumGridActive()&&!albumScanning&&!thumbnailWorker&&!galleryThumbnails.isActive()&&
               !gridTracking&&!galleryTimeline->isDragging()&&
               !QApplication::activeModalWidget()&&
               QScroller::scroller(gallery->viewport())->state()==QScroller::Inactive)loadGallery(true,false);
        });
        galleryRefresh.start();

        galleryTimeline=new AlbumTimeline(galleryPage);
        connect(gallery->verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{
            updateAlbumMonth();scheduleAlbumThumbnails();
        });
        galleryDateBubble=new QLabel(galleryPage);
        galleryDateBubble->setObjectName("galleryDateBubble");
        galleryDateBubble->setAlignment(Qt::AlignCenter);
        galleryDateBubble->setAttribute(Qt::WA_TransparentForMouseEvents);
        galleryDateBubble->hide();
        galleryTimeline->preview=[this](int month,int y){
            if(month<0){galleryDateBubble->hide();return;}
            const auto caption=albumMonthText(galleryModel->months().at(month).date);
            if(caption!=galleryDateBubble->text()){
                galleryDateBubble->setText(caption);
                galleryDateBubble->adjustSize();
            }
            const auto anchor=galleryTimeline->mapTo(galleryPage,QPoint(5,y));
            galleryDateBubble->move(anchor-QPoint(galleryDateBubble->width(),galleryDateBubble->height()/2));
            galleryDateBubble->raise();galleryDateBubble->show();
        };
        galleryTimeline->jumped=[this](int month){
            QScroller::scroller(gallery->viewport())->stop();
            gallery->scrollTo(galleryModel->index(galleryModel->months().at(month).row),QAbstractItemView::PositionAtTop);
            updateAlbumMonth();scheduleAlbumThumbnails();
        };
        gridHold.setSingleShot(true);
        gridHold.setInterval(470);
        connect(&gridHold,&QTimer::timeout,this,[this]{
            if(activePage!=galleryPage||photoPanel->isVisible()||QApplication::activeModalWidget()||
               !gridTracking||gridMoved||gridReturning||!gridPressed.isValid())return;
            QScroller::scroller(gallery->viewport())->stop();
            gridLongPressed=true;
            activateGalleryItem(gridPressed,true);
        });
        auto *galleryBody=new QHBoxLayout;
        galleryBody->setSpacing(4);
        galleryBody->addWidget(gallery,1);
        galleryBody->addWidget(galleryTimeline);
        gl->addLayout(galleryBody,1);
        galleryTitle=new QLabel("正在读取照片…");
        galleryTitle->setObjectName("galleryStatus");
        galleryMark=new TouchSettings::StatusMark(galleryPage,40);
        galleryFooter=new QStackedWidget;
        auto *statusPage=new QWidget;
        auto *statusLine=new QHBoxLayout(statusPage);
        statusLine->setContentsMargins(0,0,0,0);
        statusLine->addStretch();statusLine->addWidget(galleryTitle);statusLine->addWidget(galleryMark);statusLine->addStretch();
        auto *selectionPage=new QWidget;
        auto *selectionLine=new QHBoxLayout(selectionPage);
        selectionLine->setContentsMargins(0,0,0,0);selectionLine->setSpacing(18);
        selectionLine->addStretch();selectionLine->addWidget(galleryDelete);selectionLine->addWidget(galleryShare);selectionLine->addStretch();
        galleryFooter->addWidget(statusPage);
        galleryFooter->addWidget(selectionPage);
        gl->addWidget(galleryFooter);
        photoPanel=new QWidget(galleryPage);
        photoPanel->setObjectName("fullPage");
        photoPanel->hide();
        auto *photoLayout=new QVBoxLayout(photoPanel);
        photoLayout->setContentsMargins(0,0,0,0);
        photoLayout->setSpacing(0);
        albumPhoto=new AlbumPhoto(photoPanel);
        albumPhoto->setObjectName("albumPhoto");
        photoLayout->addWidget(albumPhoto,1);
        albumPhoto->back=[this]{returnToGrid();};
        albumPhoto->adjacent=[this](int direction){adjacentPhoto(direction);};
        albumSharing=new AlbumShare(this);
        if(fastNativeCold)opaqueSettingsPage=new OpaqueSettingsPage(this);
        if(enableNativeSettingsReveal){
            revealWatchdog.setSingleShot(true);
            revealWatchdog.setTimerType(Qt::PreciseTimer);
            revealWatchdog.setInterval(160);
            connect(&revealWatchdog,&QTimer::timeout,this,[this]{
                recordSettingsMotion("reveal.retire",settingsMotionMark(),"watchdog",revealDestination.y());
                if(!displayAwake||QApplication::activeModalWidget())cancelSettingsReveal();
                else finishSettingsReveal(true);
            });
        }
        QWidget *sb;settingsPage=page("设置",&sb,opaqueSettingsPage);settingsPage->setProperty("role","settings");
        if(!opaqueSettingsPage)settingsPage->setAttribute(Qt::WA_StyledBackground);
        advanced=new ApplianceSettings(this,canvas,prefs);
        if(!c.rollbackHostEntry.isEmpty())advanced->rollbackHostEntry=c.rollbackHostEntry;
        advanced->updateVerifyHelper=c.updateVerifyHelper;
        if(!c.updateSystemdRunner.isEmpty())advanced->updateSystemdRunner=c.updateSystemdRunner;
        advanced->foregroundChanged=[this](QWidget *widget){settingsForegroundChanged(widget);};
        advanced->storageAction=[this](QString command,QString medium){return settingsStorage(command,medium);};
        advanced->acquireUpdate=[this]{
            if(softwareUpdating()||shutdownPending||diagnostic||turning||awaitingOff||!storageIdle())return false;
            updateRequested=true;updateCaptureBlock();return true;
        };
        advanced->releaseUpdate=[this]{updateRequested=false;updateCaptureBlock();};
        advanced->resetReadiness=[this]{return resetReadiness();};
        advanced->resetPreferences=[this]{return resetPreferences();};
        advanced->restartApplication=c.restartViewer;
        buildSettings(sb);
        for(auto *bar:settingsPage->findChildren<QScrollBar *>())
            connect(bar,&QScrollBar::valueChanged,this,[this,bar]{settingsForegroundChanged(bar->parentWidget());});
        if(qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")){
            auto *web=new WebControl(this,[this](const QJsonObject &request){return webCommand(request);});
            advanced->setWebPairCode(web->pairingCode());
            if(savingPower())advanced->defaultWirelessOff();
        }
        powerMenu=new PowerMenu(this);
        powerMenu->displayOff=[this]{
            if(!touchWakesScreen()){
                if(powerKeyReady)keyWatcher.write("screen-off\n");
                return;
            }
            const int off=screenOffSeconds();
            setDisplayPower(false,{"+dpms","dpms","0","0",QString::number(off),"dpms","force","off"});
        };
        powerMenu->shutdown=[this]{
            if(softwareUpdating())return;
            shutdownPending=true;shutdownWait.start();startContinuous=false;
            shutdownFeedback=new TouchSettings::OperationDialog(this,"关机",{}, {},{},false);
            shutdownFeedback->loading("正在结束接收并保存照片…");
            shutdownFeedback->open();
            updateCaptureBlock();advanceShutdown();
        };
        connect(&shutdownProcess,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int code,QProcess::ExitStatus result){
            if(code||result!=QProcess::NormalExit)shutdownFailed("系统未接受关机请求");
            else if(criticalBatteryScreen)criticalBatteryScreen->setStatus("系统正在关机…");
            else if(shutdownFeedback)shutdownFeedback->loading("系统正在关机…");
        });
        connect(&shutdownProcess,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)shutdownFailed("无法启动系统关机指令");
        });
        connect(&keyWatcher,&QProcess::readyReadStandardOutput,this,[this]{readPowerKeys();});
        connect(&keyWatcher,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int,QProcess::ExitStatus){
            powerKeyReady=false;screenGuardRequested=false;
            if(!touchWakesScreen()&&touchWakeNote)
                touchWakeNote->setText("等待电源键就绪，暂不熄屏。");
            QTimer::singleShot(3000,this,[this]{watchPowerKey();});
        });
        connect(&keyWatcher,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)QTimer::singleShot(3000,this,[this]{watchPowerKey();});
        });
        if(qEnvironmentVariableIntValue("PHASEONE_APPLIANCE_MANAGED")||qEnvironmentVariableIsSet("PHASEONE_DIAGNOSTIC_TEST_KEYS"))
            QTimer::singleShot(0,this,[this]{watchPowerKey();});
        for(auto *area:findChildren<QScrollArea*>())
            if(area->property("settingsTouchScroll").toBool())static_cast<SettingsScroll*>(area)->tapFeedback=[this]{
                if(c.sound)c.sound(SoundFeedback::Tap);
            };
        auto *isoShortcut=new QShortcut(QKeySequence("Ctrl+I"),this);connect(isoShortcut,&QShortcut::activated,this,[this]{cameraQuick();if(auto *w=quick->findChild<QWidget*>("isoWheel"))w->setFocus();});auto *wbShortcut=new QShortcut(QKeySequence("Ctrl+B"),this);connect(wbShortcut,&QShortcut::activated,this,[this]{showQuick("白平衡",c.whiteBalance,back);});
        for(auto *action:c.imageActions)connect(action,&QPushButton::clicked,this,[this]{closeQuick();});
        auto *captureShortcut=new QShortcut(QKeySequence("Ctrl+Space"),this);
        connect(captureShortcut,&QShortcut::activated,this,[this]{
            if(state()["frame_receiving"].toBool())return;
            if(state()["listening"].toBool()){startContinuous=false;if(c.cancel->isEnabled())c.cancel->click();}
            else if(mode==Single)armSingle();
            else if(mode==Continuous)chooseMode(Continuous);
        });
        auto *albumShortcut=new QShortcut(QKeySequence("Ctrl+Up"),this);connect(albumShortcut,&QShortcut::activated,this,[this]{openPage(galleryPage);});auto *settingsShortcut=new QShortcut(QKeySequence("Ctrl+Down"),this);connect(settingsShortcut,&QShortcut::activated,this,[this]{openPage(settingsPage);});
        connect(&storageProc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{handleStorage();});
        connect(&storageProc,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){if(error==QProcess::FailedToStart)handleStorage();});
        connect(&boardProc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{const auto o=QJsonDocument::fromJson(boardProc.readAllStandardOutput()).object();auto lights=o["backlights"].toArray();if(lights.size()==1&&!brightness->isSliderDown()&&queuedBrightness<0&&(!brightnessInput.isValid()||brightnessInput.elapsed()>450)){auto l=lights[0].toObject();backlightDevice=l["device"].toString();int max=l["maximum"].toVariant().toInt();if(max>0){brightness->setEnabled(true);brightnessPercent=qRound(l["brightness"].toVariant().toDouble()*100/max);
            {const QSignalBlocker blocked(brightness);brightness->setValue(qMax(5,brightnessPercent));}
            for(auto *slider:settingsPage->findChildren<QSlider*>("brightnessSlider")){
                const QSignalBlocker blocked(slider);slider->setValue(brightness->value());
            }
            if(!brightnessWriteFailed)screenText->setText(QString("亮度 %1%").arg(brightnessPercent));
            if(prefs.value("applyFactoryBrightness",false).toBool()){prefs.remove("applyFactoryBrightness");writeBrightness(70);}
            if(restoreBrightness>=0){writeBrightness(restoreBrightness);restoreBrightness=-1;}
            else if(savingPower()&&brightnessPercent>45)writeBrightness(45);}}
            else if(lights.isEmpty()&&!brightness->isSliderDown()&&brightnessProc.state()==QProcess::NotRunning){
                backlightDevice.clear();brightness->setEnabled(false);
                if(!brightnessWriteFailed)screenText->setText("亮度暂不可用");
            }
        });
        for(auto *deadline:{&batteryFreshnessDeadline,&batteryEstimateDeadline}){
            deadline->setSingleShot(true);
            deadline->setTimerType(Qt::PreciseTimer);
        }
        connect(&batteryFreshnessDeadline,&QTimer::timeout,this,[this]{batteryUnavailable();});
        connect(&batteryEstimateDeadline,&QTimer::timeout,this,[this]{
            if(!batteryState.isEmpty())displayBatteryReadings({},battery->plugged,false,false);
        });
        connect(&batteryAdc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this](int code,QProcess::ExitStatus status){
            const auto stdoutPayload=batteryAdc.readAllStandardOutput();
            const auto v=(code==0&&status==QProcess::NormalExit)?QJsonDocument::fromJson(stdoutPayload).object():QJsonObject{};
            const int estimate=v["estimate"].toInt(-1);
            const bool valid=v["connected"].isBool()&&estimate>=0&&estimate<=100&&
                v["millivolts"].isDouble()&&v["millivolts"].toInt()>0;
            protectBattery(valid?estimate:-1,v["millivolts"].toInt());
            if(!valid){
                batterySampleFailed();
                if(!c.startupBatteryReady)finishBatteryStartup();
                return;
            }
            batteryTelemetry.success();
            lastBatterySample.start();
            batteryFreshnessDeadline.start(BatteryTelemetryDebounce::maxAgeMs);
            batteryState=v;
            // The helper only sets complete after validating the charge and voltage.
            // Do not manufacture 100% when the independent SoC reading is absent.
            const bool full=v["connected"].toBool()&&v["complete"].toBool();
            const int tracked=v["soc_estimate"].toInt(-1);
            battery->batteryPercent=v["soc_unreliable"].toBool()?-1:
                tracked>=0&&tracked<=100?tracked:qMin(estimate,99);
            battery->title=battery->batteryPercent>=0?QString::number(battery->batteryPercent)+"%":"—";
            const QString state=v["status"].toString("暂未获取状态");
            battery->detail=v["soc_voltage_estimated"].toBool()?"电量估算":"电池";
            settingsBattery->setText(state);
            settingsProtocol->setText(v["protocol"].toString("—"));
            quickCharge->setText(state);quickProtocol->setText(settingsProtocol->text());
            const bool connected=v["connected"].toBool();
            displayBatteryReadings(v,connected,full);
            battery->plugged=connected;
            battery->update();
            if(valid||!c.startupBatteryReady)finishBatteryStartup();
        });
        connect(&batteryAdc,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart){protectBattery(-1,0);batterySampleFailed();if(!c.startupBatteryReady)finishBatteryStartup();}
        });
        connect(&powerProc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{powerResult();});
        connect(&powerProc,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){if(error==QProcess::FailedToStart)powerResult();});
        auto *batteryDeadline=new QTimer(this); batteryDeadline->setSingleShot(true);
        connect(&batteryAdc,&QProcess::started,this,[batteryDeadline]{batteryDeadline->start(25000);});
        connect(&batteryAdc,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),
            this,[batteryDeadline](int,QProcess::ExitStatus){batteryDeadline->stop();});
        connect(batteryDeadline,&QTimer::timeout,this,[this]{
            if(batteryAdc.state()!=QProcess::NotRunning){batteryAdc.kill();}
        });
        auto readBattery=[this]{
            if(!batteryState.isEmpty()&&lastBatterySample.isValid()&&lastBatterySample.elapsed()>=BatteryTelemetryDebounce::maxAgeMs)
                batteryUnavailable();
            else if(!batteryState.isEmpty()&&batteryRuntimeClock.isValid()&&
                    batteryRuntime.expired(batteryRuntimeClock.elapsed()))
                displayBatteryReadings({},battery->plugged,false,false);
            if(batteryAdc.state()!=QProcess::NotRunning||criticalBatteryScreen)return;
            QStringList args{qEnvironmentVariable("PHASEONE_BATTERY_HELPER",QCoreApplication::applicationDirPath()+"/../share/tools/battery_adc.py")};
            if(startupBatteryCheck)args<<"--startup";
            batteryAdc.start("python3",args);
        };
        if(c.startupBatteryReady){
            startupBatteryDeadline.setSingleShot(true);
            connect(&startupBatteryDeadline,&QTimer::timeout,this,[this]{
                qWarning("startup_battery_sample_unavailable");
                finishBatteryStartup();
            });
            startupBatteryDeadline.start(6000);
        }
        batteryTimer=new QTimer(this);connect(batteryTimer,&QTimer::timeout,this,readBattery);batteryTimer->start(2000);QTimer::singleShot(0,this,readBattery);
        auto *temperatureTimer=new QTimer(this);temperatureTimer->setInterval(1000);
        connect(temperatureTimer,&QTimer::timeout,this,[this]{checkCpuTemperature();});
        temperatureTimer->start();QTimer::singleShot(0,this,[this]{checkCpuTemperature();});
        auto *timer=new QTimer(this);timer->setInterval(250);connect(timer,&QTimer::timeout,this,[this]{poll();});timer->start();hardwareTimer=new QTimer(this);hardwareTimer->setInterval(3000);connect(hardwareTimer,&QTimer::timeout,this,[this]{
            if(displayAwake&&!turning&&!awaitingOff&&!startupBatteryPending&&!shutdownPending)readPower("status");
            if(!storageBusy&&!updateScanQueued&&!endExportPending&&!advanced->formatDialogVisible())storageRun("status");
            if(boardProc.state()==QProcess::NotRunning)boardProc.start(c.cli->text(),{"board-status"});
        });hardwareTimer->start();QTimer::singleShot(50,this,[this]{storageRun("status");boardProc.start(c.cli->text(),{"board-status"});});
        connect(&displayCommand,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int code,QProcess::ExitStatus status){
            if(code==0&&status==QProcess::NormalExit)observeDisplayPower(displayCommandOn);
        });
        connect(&displayPoll,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,[this]{
            const auto output=displayPoll.readAllStandardOutput();
            if(ignoreDisplayPoll){ignoreDisplayPoll=false;return;}
            if(screenGuardRequested)return;
            if(output.contains("Monitor is Off")||output.contains("Monitor is On"))
                observeDisplayPower(!output.contains("Monitor is Off"));
        });
        auto *displayTimer=new QTimer(this);
        connect(displayTimer,&QTimer::timeout,this,[this]{
            const bool wakeOnIdle=prefs.value("sleep",0).toInt()>0&&SoundFeedback::enabled(prefs,SoundFeedback::Wake);
            if(!screenGuardRequested&&displayPoll.state()==QProcess::NotRunning&&displayCommand.state()==QProcess::NotRunning&&
               (displayWasOff||sleepCutsPower()||savingPower()||wakeOnIdle))
                displayPoll.start("xset",{"q"});
        });
        displayTimer->start(1600);
        connect(&frequencyPolicy,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int code,QProcess::ExitStatus status){
            const auto output=frequencyPolicy.readAllStandardOutput().trimmed();
            if(code||status!=QProcess::NormalExit)qWarning()<<"power_profile_failed"<<output<<frequencyPolicy.readAllStandardError().trimmed();
            else qInfo()<<"power_profile_applied"<<output;
            if(frequencyPolicyRequest!=savingPower())applyPowerProfile();
        });
        connect(&frequencyPolicy,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)qWarning()<<"power_profile_failed"<<frequencyPolicy.errorString();
        });
        connect(&animationClock,&QTimer::timeout,this,[this]{
            if(displayAwake&&work->working&&home->isVisible()){
                work->angle=(work->angle+(TouchMotion::reduced()?24:12))%360;
                work->update();
            }
        });
        c.log->setContextMenuPolicy(Qt::NoContextMenu);
        c.cli->setContextMenuPolicy(Qt::NoContextMenu);
        qApp->installEventFilter(this);updateCaptureBlock();updateAssist();applyTheme();applyPowerProfile();applySleep();
        QTimer::singleShot(0,this,[this]{
            galleryPage->ensurePolished();
            galleryPage->layout()->activate();
        });
    }
    ~Shell()override{
        clearSettingsReveal();
        if(diagnostic){diagnostic->disconnect(this);delete diagnostic.data();}
        brightnessCadence.stop();
        if(thumbnailCancel)thumbnailCancel->store(true);
        if(galleryCancel)galleryCancel->store(true);
        qApp->removeEventFilter(this);
        ++galleryGeneration;
        for(auto *timer:findChildren<QTimer*>(QString(),Qt::FindDirectChildrenOnly))timer->stop();
        auto processes=findChildren<QProcess*>(QString(),Qt::FindDirectChildrenOnly);
        processes<<&storageProc<<&boardProc<<&brightnessProc<<&batteryAdc<<&powerProc<<&displayPoll<<&displayCommand<<&keyWatcher<<&shutdownProcess<<&frequencyPolicy;
        for(auto *process:processes){
            // QProcess teardown can deliver signals synchronously in Qt 5.
            // Release callbacks while all their shell state still exists.
            QObject::disconnect(process,nullptr,nullptr,nullptr);
            if(process->state()!=QProcess::NotRunning){
                if(process==&keyWatcher){
                    process->closeWriteChannel();
                    if(process->waitForFinished(500))continue;
                }
                process->kill();
                process->waitForFinished(500);
            }
        }
    }
};
}
QWidget *createTouchShell(const TouchShellControls &c){return new Shell(c);}
