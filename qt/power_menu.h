#pragma once

#include "operation_feedback.h"

class PowerOffSlider final : public QWidget {
    const int cornerRadius;
    qreal fraction=0;
    bool tracking=false;
    QVariantAnimation snap;
    static constexpr int KnobInset=8;
    int travel()const{return qMax(1,width()-height());}
    void moveKnob(qreal x){fraction=qBound(0.,(x-height()/2.)/travel(),1.);update();}
    void begin(qreal x){if(x<=height()){snap.stop();tracking=true;}}
    void end(bool cancelled){
        if(!tracking)return;
        tracking=false;
        if(!cancelled&&fraction>=.92&&committed)committed();
        else{
            snap.setDuration(TouchMotion::duration(180));
            snap.setStartValue(fraction);snap.setEndValue(0.);snap.start();
        }
    }
public:
    std::function<void()> committed;
    PowerOffSlider(int controlHeight,int radius):cornerRadius(radius){
        setObjectName("shutdownSlider");
        setAttribute(Qt::WA_AcceptTouchEvents);
        setFixedHeight(controlHeight);
        setAccessibleName("滑动关机");
        snap.setDuration(180);
        snap.setEasingCurve(QEasingCurve::OutCubic);
        connect(&snap,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){fraction=v.toReal();update();});
    }
    void reset(){tracking=false;snap.stop();fraction=0;update();}
protected:
    void paintEvent(QPaintEvent*)override{
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool light=TouchSettings::lightTheme(this);
        painter.setPen(QPen(light?QColor("#cbd0da"):QColor("#4a5058")));
        painter.setBrush(light?QColor("#e9eaf0"):QColor("#38383c"));
        const QRectF track=QRectF(rect()).adjusted(.5,.5,-.5,-.5);
        painter.drawRoundedRect(track,cornerRadius,cornerRadius);
        painter.setOpacity(1.-fraction*.85);
        painter.setPen(light?QColor("#202531"):Qt::white);
        auto f=painter.font();f.setBold(true);f.setPixelSize(28);painter.setFont(f);
        painter.drawText(track.adjusted(height(),0,-height(),0),Qt::AlignCenter,"滑动关机");
        painter.setOpacity(1);
        const qreal side=height()-2*KnobInset;
        const QRectF knob(KnobInset+travel()*fraction,KnobInset,side,side);
        const auto center=knob.center();
        painter.setPen(Qt::NoPen);painter.setBrush(QColor("#fa414b"));
        painter.drawRoundedRect(knob,cornerRadius-KnobInset,cornerRadius-KnobInset);
        painter.setBrush(Qt::NoBrush);painter.setPen(QPen(Qt::white,3,Qt::SolidLine,Qt::RoundCap));
        painter.drawArc(QRectF(center.x()-17,center.y()-16,34,34),135*16,270*16);
        painter.drawLine(center+QPointF(0,-21),center+QPointF(0,1));
    }
    bool event(QEvent *event)override{
        const auto type=event->type();
        if(type==QEvent::TouchCancel){end(true);return true;}
        if(type==QEvent::TouchBegin||type==QEvent::TouchUpdate||type==QEvent::TouchEnd){
            const auto points=static_cast<QTouchEvent*>(event)->touchPoints();
            const int x=points.isEmpty()?0:mapFromGlobal(points.first().screenPos().toPoint()).x();
            if(points.size()>1)end(true);
            else if(type==QEvent::TouchBegin&&!points.isEmpty())begin(x);
            else if(tracking){
                if(!points.isEmpty())moveKnob(x);
                if(type==QEvent::TouchEnd)end(false);
            }
            event->accept();return true;
        }
        return QWidget::event(event);
    }
    void mousePressEvent(QMouseEvent *event)override{if(event->button()==Qt::LeftButton)begin(event->pos().x());}
    void mouseMoveEvent(QMouseEvent *event)override{if(tracking)moveKnob(event->pos().x());}
    void mouseReleaseEvent(QMouseEvent *event)override{if(tracking){moveKnob(event->pos().x());end(false);}}
};

class PowerMenu final : public QWidget {
    static constexpr int CardWidth=920;
    static constexpr int ActionHeight=124;
    static constexpr int ActionRadius=24;
    TouchSettings::RoundedCard *card;
    PowerOffSlider *slider;
    QGraphicsOpacityEffect *cardOpacity;
    QVariantAnimation fade;
    qreal opacity=0;
    std::function<void()> afterFade;
    void animate(qreal target){
        fade.stop();fade.setDuration(TouchMotion::duration(185,70));
        fade.setStartValue(opacity);fade.setEndValue(target);fade.start();
    }
public:
    std::function<void()> displayOff, shutdown;
    explicit PowerMenu(QWidget *parent):QWidget(parent){
        setObjectName("systemPowerMenu");
        setAttribute(Qt::WA_AcceptTouchEvents);
        setFocusPolicy(Qt::StrongFocus);
        auto *outer=new QHBoxLayout(this);
        outer->setAlignment(Qt::AlignCenter);
        card=new TouchSettings::RoundedCard(this);
        card->setObjectName("dialogCard");
        card->setAttribute(Qt::WA_StyledBackground);
        card->setFixedWidth(CardWidth);
        auto *layout=new QVBoxLayout(card);
        layout->setContentsMargins(46,38,46,42);
        layout->setSpacing(26);
        auto *heading=new QLabel("电源");
        heading->setObjectName("cardHeading");
        layout->addWidget(heading);
        auto *blank=new TouchAction("熄灭屏幕");
        blank->setObjectName("displaySleepAction");
        blank->setProperty("dialogPrimary",true);
        blank->setFixedHeight(ActionHeight);
        blank->setProperty("touchSettingsAction",true);
        blank->setStyleSheet(QString("QPushButton{border-radius:%1px;}").arg(ActionRadius));
        layout->addWidget(blank);
        slider=new PowerOffSlider(ActionHeight,ActionRadius);
        layout->addWidget(slider);
        outer->addWidget(card);
        cardOpacity=new QGraphicsOpacityEffect(card);
        cardOpacity->setOpacity(0);
        card->setGraphicsEffect(cardOpacity);
        fade.setDuration(185);
        fade.setEasingCurve(QEasingCurve::InOutCubic);
        connect(&fade,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            opacity=value.toReal();cardOpacity->setOpacity(opacity);update();
        });
        connect(&fade,&QVariantAnimation::finished,this,[this]{
            if(opacity>.01)return;
            hide();auto callback=std::move(afterFade);afterFade={};if(callback)callback();
        });
        connect(blank,&QPushButton::clicked,this,[this]{dismiss(displayOff);});
        slider->committed=[this]{dismiss(shutdown);};
        hide();
    }
    void present(){
        if(afterFade)return;
        setGeometry(parentWidget()->rect());slider->reset();raise();show();setFocus();
        animate(1);
    }
    void dismiss(std::function<void()> callback={}){
        if(!isVisible()||afterFade)return;
        afterFade=std::move(callback);animate(0);
    }
protected:
    void resizeEvent(QResizeEvent*)override{card->setFixedWidth(qBound(340,width()-48,CardWidth));}
    void paintEvent(QPaintEvent*)override{QPainter painter(this);painter.fillRect(rect(),QColor(0,0,0,qRound(155*opacity)));}
    bool event(QEvent *event)override{
        if(event->type()==QEvent::TouchBegin){
            const auto points=static_cast<QTouchEvent*>(event)->touchPoints();
            if(!points.isEmpty()&&!card->geometry().contains(points.first().pos().toPoint()))dismiss();
            event->accept();return true;
        }
        return QWidget::event(event);
    }
    void mousePressEvent(QMouseEvent *event)override{if(!card->geometry().contains(event->pos()))dismiss();}
    void keyPressEvent(QKeyEvent *event)override{if(event->key()==Qt::Key_Escape)dismiss();else QWidget::keyPressEvent(event);}
};
