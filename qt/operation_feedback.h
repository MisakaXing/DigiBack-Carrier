#pragma once
#include "settings_scroll.h"
#include "display_paths.h"
#include "touch_motion.h"
#include <QtWidgets>
#include <functional>
#include "touch_action.h"

namespace TouchSettings {
inline QRegion roundedRegion(const QRectF &area,qreal radius){
    QPainterPath outline;
    outline.addRoundedRect(area,radius,radius);
    return QRegion(outline.toFillPolygon().toPolygon());
}

inline void drawOutcome(QPainter &painter,QPointF center,qreal scale,bool success){
    painter.save();
    painter.translate(center);
    painter.scale(scale,scale);
    if(success)painter.drawPolyline(QPolygonF({QPointF(-11,0),QPointF(-3,8),QPointF(12,-8)}));
    else{painter.drawLine(-8,-8,8,8);painter.drawLine(-8,8,8,-8);}
    painter.restore();
}

inline bool lightTheme(const QWidget *widget) {
    for(auto *parent=widget;parent;parent=parent->parentWidget()){
        const auto theme=parent->property("lightTheme");
        if(theme.isValid())return theme.toBool();
    }
    return false;
}

class RoundedCard : public QWidget {
public:
    using QWidget::QWidget;
protected:
    void resizeEvent(QResizeEvent *event)override{
        QWidget::resizeEvent(event);
        setMask(roundedRegion(rect(),32));
    }
};

class ErrorDetails final : public QTextEdit {
public:
    explicit ErrorDetails(QWidget *parent=nullptr,int height=120):QTextEdit(parent){
        setObjectName("errorDetails");
        setProperty("failureDetail",true);
        setAccessibleName("故障详情");
        setReadOnly(true);
        setContextMenuPolicy(Qt::NoContextMenu);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setFixedHeight(height);
        QScroller::grabGesture(viewport(),QScroller::TouchGesture);
        hide();
    }
    void setError(const QString &text){
        const auto shown=DisplayPaths::text(text);
        if(toPlainText()!=shown)setPlainText(shown);
    }
};

class FailureDisclosure final : public QWidget {
public:
    explicit FailureDisclosure(QWidget *parent=nullptr):QWidget(parent){
        auto *layout=new QVBoxLayout(this);
        layout->setContentsMargins(0,0,0,0);
        toggle=new QPushButton("查看详情",this);
        toggle->setMinimumHeight(100);
        toggle->setProperty("touchSettingsAction",true);
        detail=new ErrorDetails(this);
        layout->addWidget(toggle);
        layout->addWidget(detail);
        connect(toggle,&QPushButton::clicked,this,[this]{
            const bool open=detail->isHidden();
            detail->setVisible(open);
            toggle->setText(open?"收起详情":"查看详情");
        });
        hide();
    }
    void setError(const QString &text){
        detail->setError(text);
        detail->hide();
        toggle->setText("查看详情");
        setVisible(!text.isEmpty());
    }
private:
    QPushButton *toggle;
    ErrorDetails *detail;
};

class StatusMark final : public QWidget {
public:
    enum State { Idle, Loading, Success, Failure };
    explicit StatusMark(QWidget *parent=nullptr,int size=48):QWidget(parent){
        setFixedSize(size,size);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        clock.setInterval(32);
        connect(&clock,&QTimer::timeout,this,[this]{angle=(angle+(TouchMotion::reduced()?22:11))%360;update();});
        transition.setDuration(270);
        transition.setEasingCurve(QEasingCurve::OutCubic);
        connect(&transition,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){reveal=v.toReal();update();});
        hide();
    }
    void setState(State next){
        if(state==next)return;
        state=next;
        setProperty("operationState",int(next));
        clock.setInterval(TouchMotion::duration(32,64));
        setVisible(next!=Idle);
        settle();
        if(next==Success||next==Failure){
            transition.setDuration(TouchMotion::duration(270));
            transition.setStartValue(0.);transition.setEndValue(1.);transition.start();
        }
        update();
    }
protected:
    void showEvent(QShowEvent *e)override{QWidget::showEvent(e);settle();}
    void hideEvent(QHideEvent *e)override{clock.stop();QWidget::hideEvent(e);}
    void paintEvent(QPaintEvent*)override{
        if(state==Idle)return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(width()/64.,height()/64.);
        const QRectF circle(6,6,52,52);
        const bool light=lightTheme(this);
        const auto color=state==Success?QColor(light?"#127b40":"#48df90"):state==Failure?
            QColor(light?"#c42e45":"#ff707c"):QColor(light?"#0065d1":"#5cafff");
        p.setPen(QPen(QColor(light?"#d0dce9":"#424c5c"),4));
        p.drawEllipse(circle);
        p.setPen(QPen(color,4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        if(state==Loading){p.drawArc(circle,-angle*16,112*16);return;}
        p.drawArc(circle,90*16,-qRound(reveal*360*16));
        p.setOpacity(reveal);
        drawOutcome(p,QPointF(32,32),1.,state==Success);
    }
private:
    State state=Idle;
    int angle=0;
    qreal reveal=1;
    QTimer clock;
    QVariantAnimation transition;
    void settle(){
        if(state==Loading&&isVisible())clock.start();
        else clock.stop();
    }
};

class CardDialog : public QDialog {
    QWidget *card;
    int widthHint;
public:
    QVBoxLayout *body;
    CardDialog(QWidget *parent,const QString &title,int width,bool scrollCard=true)
        :QDialog(parent,Qt::Dialog|Qt::FramelessWindowHint),widthHint(width){
        setObjectName("themedDialog");
        setWindowTitle(title);
        setModal(true);
        auto *outer=new QVBoxLayout(this);
        outer->setContentsMargins(0,0,0,0);
        card=new QWidget(this);
        card->setObjectName("dialogCard");
        card->setAttribute(Qt::WA_StyledBackground);
        body=new QVBoxLayout(card);
        body->setContentsMargins(30,26,30,28);
        body->setSpacing(16);
        if(scrollCard){
            auto *scroll=new SettingsScroll;
            scroll->enableScrollPosition();
            card->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            scroll->setWidget(card);
            outer->addWidget(scroll);
        }else outer->addWidget(card);
        auto *heading=new QLabel(title,card);
        heading->setObjectName("cardHeading");
        body->addWidget(heading);
    }
    QSize sizeHint() const override {
        const auto available=parentWidget()?parentWidget()->size():QSize(1920,1080);
        return {qMin(widthHint,qMax(280,available.width()-40)),
                qMin(card->sizeHint().height(),qMax(280,available.height()-44))};
    }
protected:
    void showEvent(QShowEvent *event) override {
        if(parentWidget())setMaximumSize(qMax(280,parentWidget()->width()-40),
                                         qMax(280,parentWidget()->height()-44));
        resize(sizeHint());
        QDialog::showEvent(event);
    }
    void resizeEvent(QResizeEvent *event)override{
        QDialog::resizeEvent(event);
        // The native window itself must be shaped on X11 without a compositor.
        setMask(roundedRegion(rect(),32));
    }
};

class HoldAction final : public TouchAction {
    QVariantAnimation fill;
    bool holdEnabled=true, touchHolding=false;
    qreal progress=0;
    void start(){
        if(holdEnabled&&isEnabled()&&fill.state()!=QAbstractAnimation::Running)fill.start();
    }
    void reset(){fill.stop();progress=0;update();}
public:
    std::function<void()> confirmed;
    explicit HoldAction(const QString &text):TouchAction(text){
        setAccessibleDescription("按住两秒确认");
        fill.setDuration(2000);
        fill.setStartValue(0.);
        fill.setEndValue(1.);
        connect(&fill,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            progress=value.toReal();update();
        });
        connect(&fill,&QVariantAnimation::finished,this,[this]{
            if(holdEnabled&&isEnabled()&&isVisible()&&isDown()&&confirmed)confirmed();
        });
        connect(this,&QPushButton::pressed,this,[this]{start();});
        connect(this,&QPushButton::released,this,[this]{reset();});
    }
    void finishHold(){
        holdEnabled=false;
        touchHolding=false;
        setDown(false);
        setAccessibleDescription({});
        reset();
    }
protected:
    bool event(QEvent *event)override{
        const auto type=event->type();
        if(holdEnabled&&(type==QEvent::TouchBegin||type==QEvent::TouchUpdate||
                         type==QEvent::TouchEnd||type==QEvent::TouchCancel)){
            const auto points=static_cast<QTouchEvent*>(event)->touchPoints();
            const bool inside=points.size()==1&&rect().adjusted(-10,-10,10,10)
                .contains(points.first().pos().toPoint());
            event->accept();
            if(type==QEvent::TouchBegin&&inside&&isEnabled()){
                touchHolding=true;setDown(true);start();
            }else if(touchHolding&&(type!=QEvent::TouchUpdate||!inside)){
                touchHolding=false;setDown(false);reset();
            }
            return true;
        }
        if(type==QEvent::Hide||type==QEvent::WindowDeactivate||type==QEvent::EnabledChange){
            touchHolding=false;setDown(false);reset();
        }
        return TouchAction::event(event);
    }
    void paintEvent(QPaintEvent *event)override{
        if(!holdEnabled){QPushButton::paintEvent(event);return;}
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF bounds=QRectF(rect()).adjusted(2,2,-2,-2);
        const QColor red=lightTheme(this)?QColor("#c82137"):QColor("#ff5364");
        QPainterPath outline;
        outline.addRoundedRect(bounds,17,17);
        const QRectF filled(bounds.left(),bounds.top(),bounds.width()*progress,bounds.height());
        painter.save();
        painter.setClipPath(outline);
        painter.fillRect(filled,QColor("#c82137"));
        painter.restore();
        painter.setPen(QPen(red,hasFocus()?3:2));
        painter.drawPath(outline);
        painter.setPen(red);
        painter.drawText(bounds,Qt::AlignCenter,text());
        if(progress>0){
            painter.setClipRect(filled);
            painter.setPen(Qt::white);
            painter.drawText(bounds,Qt::AlignCenter,text());
        }
    }
};

class OperationDialog final : public CardDialog {
public:
    OperationDialog(QWidget *parent,const QString &title,const QString &description,const QString &action,
                    std::function<void(OperationDialog*)> submitted,bool destructive=true,bool holdToConfirm=false,
                    int width=760):CardDialog(parent,title,width){
        mark=new StatusMark(this,81);
        mark->setObjectName("operationMark");
        body->addWidget(mark,0,Qt::AlignHCenter);
        message=new QLabel(DisplayPaths::text(description),this);
        message->setWordWrap(true);
        message->setTextFormat(Qt::PlainText);
        message->setAlignment(Qt::AlignCenter);
        message->setMinimumHeight(66);
        body->addWidget(message);
        detail=new ErrorDetails(this);
        body->addWidget(detail);
        auto *buttons=new QHBoxLayout;
        cancel=new TouchAction("取消");
        holdConfirm=holdToConfirm?new HoldAction(action):nullptr;
        confirm=holdConfirm?static_cast<QPushButton*>(holdConfirm):new TouchAction(action);
        toggleDetail=new TouchAction("查看详情");
        toggleDetail->setMinimumHeight(100);
        toggleDetail->setProperty("touchSettingsAction",true);
        toggleDetail->hide();
        buttons->addWidget(toggleDetail,1);
        connect(toggleDetail,&QPushButton::clicked,this,[this]{
            const bool expand=detail->isHidden();
            detail->setVisible(expand);
            toggleDetail->setText(expand?"收起详情":"查看详情");
            adjustSize();
        });
        confirm->setProperty(destructive?"dialogDanger":"dialogPrimary",true);
        cancel->setProperty("dialogCancel",true);
        cancel->setAutoDefault(false);
        confirm->setAutoDefault(false);
        for(auto *b:{cancel,confirm}){
            b->setMinimumHeight(108);
            b->setProperty("touchSettingsAction",true);
            auto policy=b->sizePolicy();policy.setRetainSizeWhenHidden(true);b->setSizePolicy(policy);
            buttons->addWidget(b,1);
        }
        body->addLayout(buttons);
        connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
        if(holdConfirm)holdConfirm->confirmed=[this,submitted]{if(!busy&&!complete)submitted(this);};
        connect(confirm,&QPushButton::clicked,this,[this,submitted]{
            if(complete){accept();return;}
            if(!holdConfirm)submitted(this);
        });
        setAttribute(Qt::WA_DeleteOnClose);
    }
    void setConfirmEnabled(bool enabled){confirm->setEnabled(enabled);}
    void hold(){held=true;cancel->hide();mark->setState(StatusMark::Success);}
    void retry(const QString &error){
        busy=false;
        message->setText("断开失败，请重试");
        detail->setError(error);
        detail->hide();
        toggleDetail->setText("查看详情");
        toggleDetail->setVisible(!error.isEmpty());
        mark->setState(StatusMark::Failure);
        confirm->show();
    }
    void loading(const QString &text){
        busy=true;
        loadingClock.start();
        message->setText(DisplayPaths::text(text));
        cancel->hide();confirm->hide();detail->hide();toggleDetail->hide();
        mark->setState(StatusMark::Loading);
    }
    void finish(bool ok,const QString &text){
        if(busy&&loadingClock.elapsed()<220){
            QTimer::singleShot(220-int(loadingClock.elapsed()),this,[this,ok,text]{finish(ok,text);});
            return;
        }
        busy=false;complete=true;
        if(holdConfirm)holdConfirm->finishHold();
        message->setText(ok?DisplayPaths::text(text):windowTitle()+"未完成");
        detail->setError(ok?QString():text);
        detail->hide();
        toggleDetail->setVisible(!ok&&!text.isEmpty());
        mark->setState(ok?StatusMark::Success:StatusMark::Failure);
        cancel->hide();confirm->setText("完成");
        confirm->setProperty("dialogDanger",false);
        confirm->setProperty("dialogPrimary",true);
        confirm->style()->unpolish(confirm);confirm->style()->polish(confirm);
        confirm->show();
        adjustSize();
    }
    void reject()override{if(!busy&&!held)QDialog::reject();}
protected:
    void closeEvent(QCloseEvent *event)override{
        if(busy||held)event->ignore();
        else CardDialog::closeEvent(event);
    }
private:
    QLabel *message;
    QPushButton *cancel,*confirm,*toggleDetail;
    HoldAction *holdConfirm;
    ErrorDetails *detail;
    StatusMark *mark;
    QElapsedTimer loadingClock;
    bool busy=false,complete=false,held=false;
};
}
