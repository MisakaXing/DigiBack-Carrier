#pragma once
#include "album_theme.h"
#include "settings_scroll.h"
#include "settings_document.h"
#include "display_paths.h"
#include "touch_motion.h"
#include <QtWidgets>
#include <functional>
#include <cmath>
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

class ErrorDetails final : public SettingsDocument<QTextEdit> {
public:
    explicit ErrorDetails(QWidget *parent=nullptr,int height=120):SettingsDocument<QTextEdit>(parent){
        setObjectName("errorDetails");
        setProperty("failureDetail",true);
        setAccessibleName("故障详情");
        setReadOnly(true);
        setContextMenuPolicy(Qt::NoContextMenu);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setFixedHeight(height);
        viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
        auto *scroller=QScroller::scroller(viewport());
        auto properties=scroller->scrollerProperties();
        properties.setScrollMetric(QScrollerProperties::HorizontalOvershootPolicy,QScrollerProperties::OvershootAlwaysOff);
        properties.setScrollMetric(QScrollerProperties::VerticalOvershootPolicy,QScrollerProperties::OvershootAlwaysOff);
        scroller->setScrollerProperties(properties);
        coast.setEasingCurve(QEasingCurve::OutCubic);
        connect(&coast,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            if(TouchMotion::reduced())coast.stop();
            else if(coast.state()==QAbstractAnimation::Running)verticalScrollBar()->setValue(value.toInt());
        });
        const auto invalidate=[this]{stopMotion();};
        motionWatches={
            connect(this,&QTextEdit::textChanged,this,invalidate),
            connect(this,&QTextEdit::selectionChanged,this,invalidate),
            connect(this,&QTextEdit::cursorPositionChanged,this,invalidate),
            connect(verticalScrollBar(),&QScrollBar::rangeChanged,this,invalidate)
        };
        hide();
    }
    ~ErrorDetails()override{
        // Scrollbar/document callbacks cannot access already-destroyed coast state.
        for(const auto &watch:motionWatches)disconnect(watch);
        stopMotion();
    }
    void setError(const QString &text){
        const auto shown=DisplayPaths::text(text);
        if(toPlainText()!=shown)setPlainText(shown);
    }
protected:
    bool event(QEvent *event)override{
        const auto type=event->type();
        if(type==QEvent::WindowDeactivate||type==QEvent::FocusOut||type==QEvent::KeyPress)stopMotion();
        return SettingsDocument<QTextEdit>::event(event);
    }
    void changeEvent(QEvent *event)override{
        stopMotion();
        SettingsDocument<QTextEdit>::changeEvent(event);
    }
    bool viewportEvent(QEvent *event)override{
        const auto type=event->type();
        if(type==QEvent::Resize||type==QEvent::Hide||type==QEvent::Wheel||
           type==QEvent::MouseButtonPress||type==QEvent::MouseButtonDblClick)stopMotion();
        if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&
           type!=QEvent::TouchEnd&&type!=QEvent::TouchCancel)
            return SettingsDocument<QTextEdit>::viewportEvent(event);
        event->accept();
        const auto *touch=static_cast<QTouchEvent *>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        const auto points=touch->points();
#else
        const auto points=touch->touchPoints();
#endif
        if(type==QEvent::TouchBegin||type==QEvent::TouchCancel||points.size()!=1)stopMotion();
        if(type==QEvent::TouchCancel||points.size()!=1)return true;

        const auto &point=points.first();
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        const QPointF position=point.globalPosition()-viewport()->mapToGlobal(QPoint());
#else
        const QPointF position=point.screenPos()-viewport()->mapToGlobal(QPoint());
#endif
        auto *scroller=QScroller::scroller(viewport());
        if(type==QEvent::TouchBegin){
            // Claim the sequence here so an enclosing settings scroll does
            // not steal the exception document's touch before QScroller starts.
            touchClock.start();
            finger=point.id();
            dragStart=verticalScrollBar()->value();
            samples.append({0,position.y()});
            scroller->handleInput(QScroller::InputPress,position,0);
        }else if(touchClock.isValid()&&finger==point.id()){
            const auto now=touchClock.elapsed();
            if(type==QEvent::TouchUpdate){
                rememberMove(now,position.y());
                scroller->handleInput(QScroller::InputMove,position,now);
            }else{
                const bool dragged=scroller->state()==QScroller::Dragging&&verticalScrollBar()->value()!=dragStart;
                const qreal velocity=dragged?releaseVelocity(now):0;
                // Only this animation owns release. QTextEdit's QScroller
                // can drag on Qt 5 without advancing the document after lift.
                stopMotion();
                startCoast(velocity);
            }
        }else{
            stopMotion();
        }
        return true;
    }
private:
    struct Sample { qint64 time; qreal y; };
    static constexpr int velocityWindow=100; // milliseconds
    QElapsedTimer touchClock;
    QVector<Sample> samples;
    QVariantAnimation coast;
    QVector<QMetaObject::Connection> motionWatches;
    int finger=-1,dragStart=0;

    void stopMotion(){
        coast.stop();
        samples.clear();
        touchClock.invalidate();
        if(QScroller::hasScroller(viewport()))QScroller::scroller(viewport())->stop();
    }
    void rememberMove(qint64 now,qreal y){
        while(!samples.isEmpty()&&now-samples.first().time>velocityWindow)samples.removeFirst();
        if(!samples.isEmpty()&&y==samples.last().y)return;
        // A reversal begins a new velocity estimate at the turning point.
        if(samples.size()>1&&(y-samples.last().y)*(samples.last().y-samples.first().y)<0)
            samples.erase(samples.begin(),samples.end()-1);
        samples.append({now,y});
    }
    qreal releaseVelocity(qint64 now)const{
        if(samples.size()<2||now-samples.last().time>55)return 0;
        // Include time spent stationary before lift and ignore stale movement.
        for(const auto &sample:samples){
            const auto elapsed=now-sample.time;
            if(elapsed<=velocityWindow&&elapsed>=12)return (sample.y-samples.last().y)/elapsed;
        }
        return 0;
    }
    void startCoast(qreal velocity){
        if(TouchMotion::reduced()||qAbs(velocity)<.15)return;
        // OutCubic starts at 3 * distance / duration. Shorten the coast at
        // an edge to keep that release speed without going past the range.
        constexpr int duration=300;
        velocity=qBound(-2.,velocity,2.);
        auto *bar=verticalScrollBar();
        const int start=bar->value();
        const int distance=qBound(bar->minimum()-start,qRound(velocity*duration/3),bar->maximum()-start);
        if(!distance)return;
        coast.setDuration(qBound(1,qRound(3*distance/velocity),duration));
        coast.setStartValue(qreal(start));
        coast.setEndValue(qreal(start+distance));
        coast.start();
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
    enum State { Idle, Loading, Success, Failure, Transfer };
    explicit StatusMark(QWidget *parent=nullptr,int size=48):QWidget(parent){
        setFixedSize(size,size);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        clock.setInterval(32);
        connect(&clock,&QTimer::timeout,this,[this]{angle=(angle+(TouchMotion::reduced()?22:11))%360;update();});
        transition.setDuration(270);
        transition.setEasingCurve(QEasingCurve::OutCubic);
        connect(&transition,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){reveal=v.toReal();update();});
        connect(&transition,&QVariantAnimation::finished,this,[this]{
            setProperty("settingsLivePaint",state==Loading);
        });
        arcMotion.setEasingCurve(QEasingCurve::OutCubic);
        connect(&arcMotion,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){
            fraction=v.toReal();update();
        });
        hide();
    }
    void setTransfer(qreal value){
        value=qBound(0.,value,1.);
        if(state!=Transfer){
            entryAngle=angle;fraction=0;setState(Transfer);
            transition.setDuration(TouchMotion::duration(170));
            transition.setStartValue(0.);transition.setEndValue(1.);transition.start();
        }
        if(qFuzzyCompare(value+1,target+1))return;
        target=value;arcMotion.stop();arcMotion.setDuration(TouchMotion::duration(140));
        arcMotion.setStartValue(fraction);arcMotion.setEndValue(value);arcMotion.start();
    }
    void setState(State next){
        if(state==next)return;
        fromTransfer=state==Transfer;
        if(next!=Transfer){arcMotion.stop();target=-1;}
        transition.stop();reveal=0;
        state=next;
        setProperty("settingsLivePaint",next!=Idle);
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
        if(state==Transfer){
            // Same start and end points as the rotating arc, traversed clockwise.
            const qreal start=112.-entryAngle;
            const qreal shortest=std::remainder(90.-start,360.);
            p.drawArc(circle,qRound((start+shortest*reveal)*16),
                      -qRound((112.*(1.-reveal)+fraction*360.*reveal)*16));
            return;
        }
        p.drawArc(circle,90*16,-qRound((fromTransfer?(fraction+(1.-fraction)*reveal):reveal)*360*16));
        p.setOpacity(reveal);
        drawOutcome(p,QPointF(32,32),1.,state==Success);
    }
private:
    QVariantAnimation arcMotion;
    qreal fraction=0,target=-1;
    bool fromTransfer=false;
    int entryAngle=0;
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
    QWidget *footer=nullptr;
    QVariantAnimation sheetMotion;
    QPoint restPosition;
    int offset=0, resultPending=Rejected;
    bool leaving=false;
protected:
    // Moving the opaque native surface keeps labels, hit rectangles and backing
    // store together. No screenshots, alpha blending or XShape updates per tick.
    void beginMotion(int from,int to,int duration,QEasingCurve shape){
        { QSignalBlocker silent(&sheetMotion);sheetMotion.stop();
          sheetMotion.setDuration(duration);sheetMotion.setEasingCurve(shape);
          sheetMotion.setStartValue(qreal(from));sheetMotion.setEndValue(qreal(to));sheetMotion.setCurrentTime(0); }
        sheetMotion.start();
    }
    QPoint sheetOffset() const { return QPoint(0,offset); }
    void settleSheetFrom(int dy,int duration){
        if(leaving||!isVisible())return;
        restPosition=pos()-sheetOffset();offset=dy;move(restPosition+sheetOffset());
        beginMotion(offset,0,qBound(48,duration,150),QEasingCurve::OutCubic);
    }
    bool eventFilter(QObject *target,QEvent *e)override{
        if(leaving&&(dynamic_cast<QInputEvent*>(e)||e->type()==QEvent::Shortcut)){
            auto *w=qobject_cast<QWidget*>(target);
            if(w&&w->window()==this)return true;
        }
        return QDialog::eventFilter(target,e);
    }
    void enterSheet(){
        restPosition=pos()-sheetOffset();
        leaving=false; sheetMotion.stop();
        offset=18;move(restPosition+sheetOffset());
        beginMotion(offset,0,100,QEasingCurve::OutCubic);
    }
public:
    void done(int result) override {
        if(!isVisible()){QDialog::done(result);return;}
        if(leaving)return;
        restPosition=pos()-sheetOffset();
        resultPending=result;leaving=true;setProperty("sheetLeaving",true);qApp->installEventFilter(this);sheetMotion.stop();
        beginMotion(offset,22,84,QEasingCurve::InQuad);
    }

    // Keep confirm/cancel reachable even when the keyboard and form must scroll.
    void pinActions(QHBoxLayout *actions) {
        Q_ASSERT(!footer);
        footer=new QWidget(this);
        footer->setObjectName("dialogCard");
        footer->setAttribute(Qt::WA_StyledBackground);
        actions->setContentsMargins(24,6,24,12);
        footer->setLayout(actions);
        static_cast<QVBoxLayout*>(layout())->addWidget(footer);
    }
    QVBoxLayout *body;
    CardDialog(QWidget *parent,const QString &title,int width,bool scrollCard=true)
        :QDialog(parent,Qt::Dialog|Qt::FramelessWindowHint),widthHint(width){
        connect(&sheetMotion,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){
            offset=qRound(v.toReal());move(restPosition+sheetOffset());
        });
        connect(&sheetMotion,&QVariantAnimation::finished,this,[this]{
            if(!leaving)return;
            qApp->removeEventFilter(this);
            const int r=resultPending;
            QPointer<CardDialog> guard(this);QDialog::done(r);
            if(guard){offset=0;leaving=false;setProperty("sheetLeaving",false);move(restPosition);}
        });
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
                qMin(card->sizeHint().height()+(footer?footer->sizeHint().height()+layout()->spacing():0),qMax(280,available.height()-44))};
    }
protected:
    void showEvent(QShowEvent *event) override {
        if(parentWidget())setMaximumSize(qMax(280,parentWidget()->width()-40),
                                         qMax(280,parentWidget()->height()-44));
        resize(sizeHint());
        QDialog::showEvent(event);enterSheet();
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
        const bool album=window()->property("albumDialog").toBool();
        const AlbumTheme theme{lightTheme(this)};
        const QColor red=album?theme.danger():QColor(theme.light?"#c82137":"#ff5364");
        QPainterPath outline;
        outline.addRoundedRect(bounds,17,17);
        if(album)painter.fillPath(outline,!isEnabled()?theme.disabledSurface():isDown()?theme.dangerSurface():theme.track());
        const QRectF filled(bounds.left(),bounds.top(),bounds.width()*progress,bounds.height());
        painter.save();
        painter.setClipPath(outline);
        painter.fillRect(filled,QColor(album?"#a61f34":"#c82137"));
        painter.restore();
        painter.setPen(QPen(album&&hasFocus()?theme.accent():red,hasFocus()?3:2));
        painter.drawPath(outline);
        painter.setPen(album&&!isEnabled()?theme.disabled():red);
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
                    int width=760,bool pinButtons=false,const QString &transferSelection={})
        :CardDialog(parent,title,width,!pinButtons),inlineTransfer(pinButtons){
        const bool compact=parent&&parent->width()<=1400;
        auto *surface=body->parentWidget();
        const bool light=lightTheme(this);
        auto setPixels=[](QLabel *label,int size,bool bold=false){
            auto font=label->font();font.setPixelSize(size);font.setBold(bold);label->setFont(font);
        };
        if(inlineTransfer){
            surface->setStyleSheet(QString("QWidget#dialogCard{background:%1;border:1px solid %2;border-radius:32px;} QLabel{color:%3;}")
                .arg(light?"#f9fbfe":"#22272f",light?"#c9d6e6":"#435161",light?"#18212b":"#f2f4f6"));
            body->setContentsMargins(compact?32:44,compact?26:36,compact?32:44,compact?30:40);
            body->setSpacing(compact?16:22);
            auto *heading=qobject_cast<QLabel*>(body->itemAt(0)->widget());
            if(heading){heading->setAlignment(Qt::AlignHCenter);setPixels(heading,compact?38:46,true);}
            auto *summary=new QFrame(surface);
            summary->setObjectName("transferSummary");
            summary->setStyleSheet(QString("QFrame#transferSummary{background:%1;border:1px solid %2;border-radius:22px;}")
                .arg(light?"#e7f1ff":"#203954",light?"#c8dcf2":"#436282"));
            auto *line=new QVBoxLayout(summary);
            line->setContentsMargins(20,12,20,12);line->setSpacing(5);
            auto *destination=new QLabel(DisplayPaths::text(description),summary);
            transferDestination=destination;
            destination->setObjectName("transferDestination");
            destination->setStyleSheet(lightTheme(this)?"color:#113557;":"color:#eaf3ff;");
            destination->setTextFormat(Qt::PlainText);destination->setWordWrap(true);
            destination->setAlignment(Qt::AlignCenter);
            setPixels(destination,compact?25:30,true);
            line->addWidget(destination);
            auto *selection=new QLabel(transferSelection,summary);
            selection->setTextFormat(Qt::PlainText);
            selection->setObjectName("transferSelection");
            selection->setStyleSheet(lightTheme(this)?"color:#345878;":"color:#c0d3e8;");selection->setAlignment(Qt::AlignCenter);
            setPixels(selection,compact?22:26);
            line->addWidget(selection);
            body->addWidget(summary);
        }
        mark=new StatusMark(surface,inlineTransfer?(compact?70:94):81);
        mark->setObjectName("operationMark");
        body->addWidget(mark,0,Qt::AlignHCenter);
        message=new QLabel(inlineTransfer?QString("等待发送"):DisplayPaths::text(description),surface);
        if(inlineTransfer){message->setObjectName("transferStatus");setPixels(message,compact?27:33,true);}
        message->setWordWrap(true);
        message->setTextFormat(Qt::PlainText);
        message->setAlignment(Qt::AlignCenter);
        message->setMinimumHeight(inlineTransfer?(compact?76:88):66);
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
            b->setMinimumHeight(inlineTransfer&&compact?92:108);
            b->setProperty("touchSettingsAction",true);
            if(inlineTransfer){
                const bool primary=b==confirm;
                b->setStyleSheet(QString(
                    "QPushButton{font-size:%1px;font-weight:650;border-radius:24px;background:%2;color:%3;border:2px solid %4;}"
                    "QPushButton:pressed{background:%5;}"
                    "QPushButton:focus{border-color:%6;}"
                    "QPushButton:disabled{background:%7;color:%8;}")
                    .arg(compact?31:34)
                    .arg(primary?(light?"#0865c4":"#0868cf"):(light?"#edf2f7":"#303a47"),
                         primary?"#ffffff":(light?"#18212b":"#f2f4f6"),primary?"transparent":(light?"#c9d6e6":"#435161"),
                         primary?"#0556ad":(light?"#dce7f2":"#3a4859"),light?"#074f9e":"#82c2ff",
                         light?"#e4eaf1":"#2c3642",light?"#617086":"#95a5b7"));
            }
            auto policy=b->sizePolicy();policy.setRetainSizeWhenHidden(!inlineTransfer);b->setSizePolicy(policy);
            buttons->addWidget(b,1);
        }
        if(inlineTransfer){buttons->setSpacing(compact?14:20);body->addSpacing(5);}
        body->addLayout(buttons);
        connect(cancel,&QPushButton::clicked,this,[this]{
            if(busy&&stopTransfer){cancel->setEnabled(false);stopTransfer();}
            else reject();
        });
        if(holdConfirm)holdConfirm->confirmed=[this,submitted]{if(!busy&&!complete)submitted(this);};
        connect(confirm,&QPushButton::clicked,this,[this,submitted]{
            if(complete){accept();return;}
            if(!holdConfirm)submitted(this);
        });
        setAttribute(Qt::WA_DeleteOnClose);
    }
    QSize sizeHint() const override {
        QSize hint=CardDialog::sizeHint();
        if(!inlineTransfer)return hint;
        const int cap=parentWidget()?qMax(280,parentWidget()->height()-44):1036;
        const int height=body->heightForWidth(hint.width());
        if(height>0)hint.setHeight(qMin(height,cap));
        return hint;
    }
    void setTransferDestination(const QString &path){
        if(transferDestination)transferDestination->setText("目的地："+DisplayPaths::text(path));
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
        if(inlineTransfer)resize(sizeHint());
    }
    void allowTransferCancel(std::function<void()> stop){
        stopTransfer=std::move(stop);cancel->setText("取消发送");cancel->show();
        if(inlineTransfer)resize(sizeHint());
    }
    void transfer(qint64 sent,qint64 total,qint64 rate){
        if(!busy||complete||sent<0||total<sent||rate<0)return;
        auto fmt=[](qint64 n){
            static const char *units[]={"B","KiB","MiB","GiB","TiB"};int i=0;double d=n;
            while(d>=1024.&&i<4){d/=1024.;++i;}
            return QString::number(d,'f',i?1:0)+" "+units[i];
        };
        mark->setTransfer(total?double(sent)/double(total):0.);
        message->setText(QString("%1  %2%\n%3 / %4    %5/s").arg(total&&sent==total?"正在确认传输":"正在发送")
                         .arg(total?int(100.*double(sent)/double(total)):0).arg(fmt(sent),fmt(total),fmt(rate)));
    }
    void finish(bool ok,const QString &text){
        if(busy&&loadingClock.elapsed()<220){
            QTimer::singleShot(220-int(loadingClock.elapsed()),this,[this,ok,text]{finish(ok,text);});
            return;
        }
        busy=false;complete=true;
        if(holdConfirm)holdConfirm->finishHold();
        message->setText(ok?DisplayPaths::text(text):windowTitle()+"未完成");
        const bool asTransfer=inlineTransfer&&objectName()!="usbReadOnlyConsent";
        if(asTransfer)message->setText(ok?DisplayPaths::text(text):
            QString("发送未完成\n")+DisplayPaths::text(text));
        detail->setError(ok||asTransfer?QString():text);
        detail->hide();
        toggleDetail->setVisible(!asTransfer&&!ok&&!text.isEmpty());
        mark->setState(ok?StatusMark::Success:StatusMark::Failure);
        cancel->hide();confirm->setText("完成");
        confirm->setProperty("dialogDanger",false);
        confirm->setProperty("dialogPrimary",true);
        confirm->style()->unpolish(confirm);confirm->style()->polish(confirm);
        confirm->show();
        if(inlineTransfer)resize(sizeHint());else adjustSize();
    }
    void reject()override{if(!busy&&!held)QDialog::reject();}
protected:
    void closeEvent(QCloseEvent *event)override{
        if(busy||held)event->ignore();
        else CardDialog::closeEvent(event);
    }
private:
    std::function<void()> stopTransfer;
    QLabel *message;
    QPushButton *cancel,*confirm,*toggleDetail;
    HoldAction *holdConfirm;
    ErrorDetails *detail;
    StatusMark *mark;
    QElapsedTimer loadingClock;
    bool busy=false,complete=false,held=false;
    const bool inlineTransfer;
    QLabel *transferDestination=nullptr;
};
}
