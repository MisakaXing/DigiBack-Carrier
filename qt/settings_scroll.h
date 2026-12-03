#pragma once

#include "touch_motion.h"
#include <QtWidgets>
#include <functional>

// Settings controls and page scrolling share a finger, so commit a tap only
// after release. Keep native touch owners such as wheels and lists independent.
class SettingsScroll final : public QScrollArea {
    enum class Gesture { Idle, Pending, Scroll, Slider, ReturnPage };
    Gesture gesture=Gesture::Idle;
    QPointer<QWidget> control;
    QPoint start,last,startGlobal,lastGlobal;
    int scrollStart=0;
    int previousY=0;
    qint64 previousMove=0;
    qreal speed=0;
    QElapsedTimer elapsed;
    QVariantAnimation glide;
    bool interruptedScroll=false;
    bool startedAtBottom=false;
    QWidget *scrollIndicator=nullptr;
    QTimer indicatorTimeout;

    void showScrollPosition(){
        if(!scrollIndicator)return;
        auto *bar=verticalScrollBar();
        if(!bar->maximum()||!viewport()->isVisible()){scrollIndicator->hide();return;}
        const int track=qMax(20,viewport()->height()-20);
        const int length=qMax(30,qRound(track*qreal(bar->pageStep())/(bar->pageStep()+bar->maximum())));
        const int top=10+qRound(qMax(0,track-length)*qreal(bar->value())/bar->maximum());
        scrollIndicator->setGeometry(viewport()->width()-8,top,5,length);
        scrollIndicator->raise();
        scrollIndicator->show();
        indicatorTimeout.start(800);
    }

    QWidget *controlAt(QPoint pos) const {
        for(auto *w=viewport()->childAt(pos);w&&w!=viewport();w=w->parentWidget()){
            if(w->testAttribute(Qt::WA_AcceptTouchEvents))return nullptr;
            if(qobject_cast<QAbstractButton*>(w)||qobject_cast<QSlider*>(w)||
               qobject_cast<QAbstractSpinBox*>(w)||qobject_cast<QLineEdit*>(w))return w;
            if(w->objectName()=="settingsRow")
                if(auto *toggle=w->findChild<QCheckBox*>(QString(),Qt::FindDirectChildrenOnly))return toggle;
        }
        return nullptr;
    }

    void adjust(QSlider *slider,QPoint pos) {
        QStyleOptionSlider style;
        style.initFrom(slider);
        style.orientation=slider->orientation();
        style.minimum=slider->minimum();
        style.maximum=slider->maximum();
        style.sliderPosition=slider->sliderPosition();
        const bool horizontal=slider->orientation()==Qt::Horizontal;
        style.upsideDown=slider->invertedAppearance()!=(horizontal?slider->layoutDirection()==Qt::RightToLeft:true);
        const auto handle=slider->style()->subControlRect(QStyle::CC_Slider,&style,QStyle::SC_SliderHandle,slider);
        const auto local=slider->mapFromGlobal(viewport()->mapToGlobal(pos));
        const int half=horizontal?handle.width()/2:handle.height()/2;
        const int span=qMax(1,(horizontal?slider->width():slider->height())-2*half);
        const int distance=qBound(0,(horizontal?local.x():local.y())-half,span);
        slider->setSliderPosition(QStyle::sliderValueFromPosition(style.minimum,style.maximum,
                                                                  distance,span,style.upsideDown));
    }

    void finish(bool cancelled) {
        const auto action=gesture;
        const QPointer<QWidget> target=control;
        gesture=Gesture::Idle;
        control.clear();
        if(auto *button=qobject_cast<QAbstractButton*>(target.data()))button->setDown(false);
        if(action==Gesture::ReturnPage&&returnPage){
            returnPage(cancelled?QEvent::TouchCancel:QEvent::TouchEnd,lastGlobal);
        }else if(action==Gesture::Scroll){
            auto *bar=verticalScrollBar();
            if(!cancelled&&elapsed.elapsed()-previousMove<90&&qAbs(speed)>.15){
                const int coast=qBound(-height()/2,qRound(speed*125),height()/2);
                const int end=qBound(bar->minimum(),bar->value()+coast,bar->maximum());
                if(end!=bar->value()){
                    glide.setDuration(TouchMotion::duration(240,90));
                    glide.setStartValue(bar->value());
                    glide.setEndValue(end);
                    glide.start();
                }
            }
        }else if(action==Gesture::Slider){
            if(auto *slider=qobject_cast<QSlider*>(target.data()))slider->setSliderDown(false);
        }else if(action==Gesture::Pending&&!cancelled&&!interruptedScroll&&target&&
                 target->isEnabled()&&controlAt(last)==target){
            if(auto *button=qobject_cast<QAbstractButton*>(target.data())){
                if(button->focusPolicy()!=Qt::NoFocus)button->setFocus(Qt::MouseFocusReason);
                if(tapFeedback)tapFeedback();
                button->click();
            }else if(auto *slider=qobject_cast<QSlider*>(target.data())){
                slider->setSliderDown(true);
                adjust(slider,last);
                slider->setSliderDown(false);
            }else{
                if(target->focusPolicy() & Qt::ClickFocus)target->setFocus(Qt::MouseFocusReason);
                const auto global=viewport()->mapToGlobal(last);
                const auto local=target->mapFromGlobal(global);
                QMouseEvent press(QEvent::MouseButtonPress,local,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                QMouseEvent release(QEvent::MouseButtonRelease,local,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
                QApplication::sendEvent(target,&press);
                if(target)QApplication::sendEvent(target,&release);
            }
        }
    }

protected:
    bool viewportEvent(QEvent *event) override {
        const auto type=event->type();
        if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&
           type!=QEvent::TouchEnd&&type!=QEvent::TouchCancel)
            return QScrollArea::viewportEvent(event);

        const auto *touch=static_cast<QTouchEvent*>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        const auto points=touch->points();
        if(!points.isEmpty())lastGlobal=points.first().globalPosition().toPoint();
#else
        const auto points=touch->touchPoints();
        if(!points.isEmpty())lastGlobal=points.first().screenPos().toPoint();
#endif
        last=viewport()->mapFromGlobal(lastGlobal);
        if(type==QEvent::TouchBegin&&points.size()==1){
            gesture=Gesture::Pending;
            start=last;
            startGlobal=lastGlobal;
            interruptedScroll=glide.state()==QAbstractAnimation::Running;
            if(interruptedScroll)glide.stop();
            scrollStart=verticalScrollBar()->value();
            startedAtBottom=!interruptedScroll&&scrollStart==verticalScrollBar()->maximum();
            previousY=start.y();
            previousMove=0;
            speed=0;
            elapsed.start();
            control=controlAt(start);
            if(auto *button=qobject_cast<QAbstractButton*>(control.data()))
                if(button->isEnabled()&&!interruptedScroll)button->setDown(true);
        }else if(type==QEvent::TouchCancel||points.size()>1){
            finish(true);
        }else if(gesture!=Gesture::Idle){
            const auto delta=last-start;
            auto *slider=qobject_cast<QSlider*>(control.data());
            if(gesture==Gesture::Pending&&delta.manhattanLength()>QApplication::startDragDistance()){
                if(auto *button=qobject_cast<QAbstractButton*>(control.data()))button->setDown(false);
                if(slider&&slider->isEnabled()&&qAbs(delta.x())>qAbs(delta.y())){
                    gesture=Gesture::Slider;
                    slider->setSliderDown(true);
                }else if(returnPage&&startedAtBottom&&-delta.y()>qAbs(delta.x())*1.3){
                    gesture=Gesture::ReturnPage;
                    returnPage(QEvent::TouchBegin,startGlobal);
                }else{
                    gesture=Gesture::Scroll;
                }
            }
            if(gesture==Gesture::ReturnPage&&type==QEvent::TouchUpdate)
                returnPage(QEvent::TouchUpdate,lastGlobal);
            if(gesture==Gesture::Slider&&slider)adjust(slider,last);
            if(gesture==Gesture::Scroll){
                verticalScrollBar()->setValue(scrollStart-delta.y());
                if(type==QEvent::TouchUpdate){
                    const qint64 now=elapsed.elapsed();
                    if(now>previousMove)speed=(previousY-last.y())/qreal(now-previousMove);
                    previousY=last.y();
                    previousMove=now;
                }
            }
            if(type==QEvent::TouchEnd)finish(false);
        }
        event->accept();
        return true;
    }

public:
    std::function<void()> tapFeedback;
    std::function<void(QEvent::Type,const QPoint &)> returnPage;
    SettingsScroll(){
        setProperty("settingsTouchScroll",true);
        viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setFrameShape(QFrame::NoFrame);
        setWidgetResizable(true);
        glide.setDuration(240);
        glide.setEasingCurve(QEasingCurve::OutCubic);
        connect(&glide,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            verticalScrollBar()->setValue(value.toInt());
        });
    }

    void resetPosition(){
        finish(true);
        glide.stop();
        verticalScrollBar()->setValue(0);
    }
    void enableScrollPosition(){
        if(scrollIndicator)return;
        scrollIndicator=new QWidget(viewport());
        scrollIndicator->setAttribute(Qt::WA_TransparentForMouseEvents);
        scrollIndicator->setStyleSheet("background:rgba(100,135,175,190);border-radius:2px;");
        scrollIndicator->hide();
        indicatorTimeout.setSingleShot(true);
        connect(&indicatorTimeout,&QTimer::timeout,scrollIndicator,&QWidget::hide);
        connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{showScrollPosition();});
    }
};
