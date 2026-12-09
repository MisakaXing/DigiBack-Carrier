#pragma once
#include "touch_motion.h"
#include "boot_spinner.h"
#include <QEvent>
#include <QFile>
#include <QGraphicsOpacityEffect>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPropertyAnimation>
#include <QTimer>
#include <QWidget>

class BootSplash final : public QWidget {
public:
    static void attach(QWidget *home){
        const auto image=qEnvironmentVariable("PHASEONE_BOOT_SPLASH_IMAGE");
        if(image.isEmpty()||!QFile::exists(runtime("x11-ready"))||QFile::exists(runtime("home-ready")))return;
        const QPixmap frame(image);
        if(!frame.isNull())new BootSplash(home,frame);
    }
    static void releaseForBatteryWarning(QWidget *warning){
        if(waitingForHandoff())warning->installEventFilter(new WarningHandoff(warning));
    }
protected:
    bool eventFilter(QObject *object,QEvent *event)override{
        if(object==parentWidget()&&event->type()==QEvent::Resize)setGeometry(parentWidget()->rect());
        return QWidget::eventFilter(object,event);
    }
    void paintEvent(QPaintEvent *)override{
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF logical(0,0,BOOT_SPLASH_WIDTH,BOOT_SPLASH_HEIGHT);
        const QRectF source(frame.rect());
        painter.scale(width()/logical.width(),height()/logical.height());
        painter.drawPixmap(logical,frame,source);
        const QPointF center(BOOT_SPINNER_X,BOOT_SPINNER_Y);
        QPainterPath clip;
        clip.addEllipse(center,BOOT_SPINNER_RADIUS,BOOT_SPINNER_RADIUS);
        painter.setClipPath(clip,Qt::IntersectClip);
        painter.translate(center);
        painter.rotate(360.*boot_spinner_turn());
        painter.translate(-center);
        painter.drawPixmap(logical,frame,source);
        if(firstFrame){
            firstFrame=false;
            // The backing store is flushed after paint. Keep the X11 splash
            // covering it until Qt has had time to present this identical frame.
            QTimer::singleShot(80,this,[this]{handoff();});
        }
    }
private:
    class WarningHandoff final : public QObject {
    public:
        explicit WarningHandoff(QWidget *warning):QObject(warning){}
    protected:
        bool eventFilter(QObject *warning,QEvent *event)override{
            if(event->type()==QEvent::Paint){
                warning->removeEventFilter(this);
                // Let Qt flush the warning's first frame before the X11 splash leaves.
                QTimer::singleShot(80,this,[this]{
                    markReady();
                    qInfo("boot_splash_battery_warning_frame_ready");
                    deleteLater();
                });
            }
            return false;
        }
    };
    static QString runtime(const QString &name){return QString("/run/phaseone-boot-splash/")+name;}
    static bool waitingForHandoff(){return QFile::exists(runtime("x11-ready"))&&!QFile::exists(runtime("home-ready"));}
    static void markReady(){
        QFile ready(runtime("home-ready"));
        if(ready.open(QIODevice::WriteOnly))ready.close();
    }
    BootSplash(QWidget *home,QPixmap image):QWidget(home),frame(std::move(image)){
        setObjectName("bootSplash");
        setGeometry(home->rect());
        setAttribute(Qt::WA_OpaquePaintEvent);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        home->installEventFilter(this);
        auto *spin=new QTimer(this);
        spin->setInterval(TouchMotion::duration(BOOT_SPINNER_FRAME_MS,64));
        connect(spin,&QTimer::timeout,this,[this]{
            const qreal x=qreal(width())/BOOT_SPLASH_WIDTH,y=qreal(height())/BOOT_SPLASH_HEIGHT;
            update(QRectF((BOOT_SPINNER_X-BOOT_SPINNER_RADIUS)*x,(BOOT_SPINNER_Y-BOOT_SPINNER_RADIUS)*y,
                          BOOT_SPINNER_SIZE*x,BOOT_SPINNER_SIZE*y).toAlignedRect());
        });
        spin->start();
        show();
        raise();
    }
    void handoff(){
        markReady();
        qInfo("boot_splash_home_frame_ready");
        QTimer::singleShot(110,this,[this]{
            auto *opacity=new QGraphicsOpacityEffect(this);
            opacity->setOpacity(1);
            setGraphicsEffect(opacity);
            auto *fade=new QPropertyAnimation(opacity,"opacity",this);
            fade->setDuration(TouchMotion::duration(360,80));
            fade->setEasingCurve(QEasingCurve::InOutCubic);
            fade->setStartValue(1.);
            fade->setEndValue(0.);
            connect(fade,&QPropertyAnimation::finished,this,[this]{
                qInfo("boot_splash_fade_finished");
                deleteLater();
            });
            fade->start();
        });
    }
    const QPixmap frame;
    bool firstFrame=true;
};
