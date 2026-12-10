#pragma once

#include "gpu_composition_layer.h"
#include "settings_pixels.h"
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
    bool passiveTrailingEdge=false;
    bool edgeGesture=false;
    QWidget *scrollIndicator=nullptr;
    QTimer indicatorTimeout;
    QMetaObject::Connection indicatorWatch;
    QPointer<GpuCompositionLayer> gpu;
    QCache<int,QImage> tiles;
    QTimer gpuIdle;
    QImage background,indicatorTile;
    QElapsedTimer liveChange;
    QVector<QMetaObject::Connection> contentWatches;
    const bool managedInput;
    bool scrollingGpu=false,capturing=false;

    bool drawGpuScroll(){
        if(!widget()||!viewport()->isVisible()||!GpuCompositionLayer::availablePlatform()||
           (liveChange.isValid()&&liveChange.elapsed()<160))return false;
        if(!gpu){
            gpu=new GpuCompositionLayer(viewport(),GpuCompositionLayer::Mode::PreparedOpaque);
            gpu->setObjectName("settingsScrollGpu");
            gpu->onFallback=[this]{finishGpuScroll();};
        }
        if(!gpu->usable())return false;
        const QScopedValueRollback<bool> building(capturing,true);
        const auto bounds=viewport()->rect();
        const auto dpr=viewport()->devicePixelRatioF();
        if(scrollingGpu&&background.devicePixelRatio()!=dpr)finishGpuScroll();
        if(!scrollingGpu){
            for(auto *layer:widget()->findChildren<QOpenGLWidget *>()){
                if(!layer->isVisible())continue;
                gpu->setProperty("scrollFallbackReason","visible nested GL surface");
                return false;
            }
            for(auto *child:widget()->findChildren<QWidget *>()){
                if(!child->isVisibleTo(widget())||!child->property("settingsLivePaint").toBool())continue;
                gpu->setProperty("scrollFallbackReason","animated settings content");
                return false;
            }
            gpu->setProperty("scrollFallbackReason",QVariant());
            // Resolve the stationary background (including a quick-card gradient)
            // separately from the tiles that move with the scroll value.
            background=SettingsPixels::background(viewport(),bounds);
        }
        if(background.isNull()||bounds.isEmpty())return false;
        // QScrollArea has already applied clamping, alignment and layout to
        // the live widget. Use that same mapping for the cached content.
        const auto position=widget()->pos();
        const auto visible=bounds.translated(-position).intersected(widget()->rect());
        if(visible.isEmpty())return false;
        const int first=visible.top()/SettingsPixels::tileHeight;
        const int last=visible.bottom()/SettingsPixels::tileHeight;
        tiles.setMaxCost(last-first+4);
        QVector<GpuCompositionLayer::Quad> quads{{background,bounds}};
        for(int i=first;i<=last;++i){
            const auto source=SettingsPixels::tileRect(visible,widget()->rect(),i);
            auto *tile=tiles.object(i);
            if(!tile){
                auto pixels=SettingsPixels::tile(widget(),source,dpr);
                if(pixels.isNull())return false;
                tile=new QImage(std::move(pixels));
                tiles.insert(i,tile);
            }
            quads.append({*tile,source.translated(position)});
        }
        const auto indicator=indicatorGeometry();
        if(scrollIndicator&&!indicator.isEmpty()){
            const auto pixels=indicator.size()*dpr;
            if(indicatorTile.size()!=pixels||indicatorTile.devicePixelRatio()!=dpr){
                indicatorTile=QImage(pixels,QImage::Format_ARGB32_Premultiplied);
                indicatorTile.setDevicePixelRatio(dpr);
                indicatorTile.fill(Qt::transparent);
                QPainter painter(&indicatorTile);
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(100,135,175,190));
                painter.drawRoundedRect(QRect(QPoint(),indicator.size()),2,2);
            }
            quads.append({indicatorTile,indicator});
        }
        if(!gpu->presentOpaque(bounds,viewport()->palette().color(QPalette::Window),std::move(quads)))return false;
        if(!scrollingGpu){
            scrollingGpu=true;
            qApp->installEventFilter(this);
            watchContent();
        }
        gpuIdle.start(140);
        return true;
    }

    void contentChanged(){
        if(!scrollingGpu)return;
        liveChange.start();
        gpu->setProperty("scrollFallbackReason","live control or viewport change");
        finishGpuScroll();
    }
    void watchContent(){
        for(auto *button:widget()->findChildren<QAbstractButton *>())
            contentWatches.append(connect(button,&QAbstractButton::toggled,this,&SettingsScroll::contentChanged));
        for(auto *slider:widget()->findChildren<QAbstractSlider *>())
            contentWatches.append(connect(slider,&QAbstractSlider::valueChanged,this,&SettingsScroll::contentChanged));
        for(auto *box:widget()->findChildren<QComboBox *>())
            contentWatches.append(connect(box,QOverload<int>::of(&QComboBox::currentIndexChanged),this,&SettingsScroll::contentChanged));
        for(auto *edit:widget()->findChildren<QLineEdit *>())
            contentWatches.append(connect(edit,&QLineEdit::textChanged,this,&SettingsScroll::contentChanged));
        for(auto *edit:widget()->findChildren<QTextEdit *>())
            contentWatches.append(connect(edit,&QTextEdit::textChanged,this,&SettingsScroll::contentChanged));
        for(auto *view:widget()->findChildren<QAbstractItemView *>()){
            if(auto *model=view->model()){
                contentWatches.append(connect(model,&QAbstractItemModel::dataChanged,this,&SettingsScroll::contentChanged));
                contentWatches.append(connect(model,&QAbstractItemModel::modelReset,this,&SettingsScroll::contentChanged));
                contentWatches.append(connect(model,&QAbstractItemModel::layoutChanged,this,&SettingsScroll::contentChanged));
                contentWatches.append(connect(model,&QAbstractItemModel::rowsInserted,this,&SettingsScroll::contentChanged));
                contentWatches.append(connect(model,&QAbstractItemModel::rowsRemoved,this,&SettingsScroll::contentChanged));
            }
        }
    }

    QRect indicatorGeometry()const{
        auto *bar=verticalScrollBar();
        if(!bar->maximum()||!viewport()->isVisible())return {};
        const int track=qMax(20,viewport()->height()-20);
        const int length=qMax(30,qRound(track*qreal(bar->pageStep())/(bar->pageStep()+bar->maximum())));
        const int top=10+qRound(qMax(0,track-length)*qreal(bar->value())/bar->maximum());
        return QRect(viewport()->width()-8,top,5,length);
    }
    void showScrollPosition(){
        if(!scrollIndicator)return;
        const auto position=indicatorGeometry();
        scrollIndicator->setGeometry(position);
        scrollIndicator->setVisible(!position.isEmpty()&&!scrollingGpu);
        if(position.isEmpty())return;
        scrollIndicator->raise();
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

    void startCoast(qreal speed){
        if(qAbs(speed)<=.15)return;
        auto *bar=verticalScrollBar();
        const int start=bar->value();
        const int coast=qBound(-height()/2,qRound(speed*125),height()/2);
        const int end=qBound(bar->minimum(),start+coast,bar->maximum());
        if(end==start)return;
        {
            // Changing endpoints can emit valueChanged at the old animation time.
            const QSignalBlocker configuring(&glide);
            glide.setDuration(TouchMotion::duration(240,90));
            glide.setStartValue(start);
            glide.setEndValue(end);
        }
        glide.start();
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
            if(cancelled){
                stopCoast();
                finishGpuScroll();
            }else if(elapsed.elapsed()-previousMove<90)startCoast(speed);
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
    void scrollContentsBy(int dx,int dy)override{
        // Keep real child positions current, including the touch-owning
        // sidebar buttons, before mapping content pixels into the viewport.
        QScrollArea::scrollContentsBy(dx,dy);
        if(!capturing&&(dx||!dy||!drawGpuScroll()))finishGpuScroll();
    }
    bool eventFilter(QObject *object,QEvent *event)override{
        if(scrollingGpu&&!capturing){
            auto *target=qobject_cast<QWidget *>(object);
            if(target&&(target==widget()||target==viewport()||viewport()->isAncestorOf(target))&&
               target!=gpu&&target!=scrollIndicator){
                switch(event->type()){
                case QEvent::TouchBegin:
                case QEvent::MouseButtonPress:
                    finishGpuScroll();
                    break;
                case QEvent::FocusIn:
                case QEvent::FocusOut:
                case QEvent::StyleChange:
                case QEvent::PaletteChange:
                case QEvent::EnabledChange:
                case QEvent::DynamicPropertyChange:
                case QEvent::ChildAdded:
                case QEvent::ChildRemoved:
                case QEvent::Show:
                case QEvent::Hide:
                case QEvent::Resize:
                    gpu->setProperty("scrollFallbackEvent",int(event->type()));
                    contentChanged();
                    break;
                case QEvent::LayoutRequest:
                    // Showing the overlay itself posts LayoutRequest to its
                    // parent viewport; only content layouts invalidate tiles.
                    if(target!=viewport()){
                        gpu->setProperty("scrollFallbackEvent",int(event->type()));
                        contentChanged();
                    }
                    break;
                default:break;
                }
            }
        }
        return QScrollArea::eventFilter(object,event);
    }
    bool viewportEvent(QEvent *event) override {
        const auto type=event->type();
        if(type==QEvent::Hide)stopCoast();
        if(type==QEvent::Resize||type==QEvent::Hide||type==QEvent::TouchBegin)finishGpuScroll();
        if(!managedInput||(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&
           type!=QEvent::TouchEnd&&type!=QEvent::TouchCancel))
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
        if(type==QEvent::TouchBegin)interruptedScroll=stopCoast();
        if(type==QEvent::TouchBegin&&points.size()==1){
            gesture=Gesture::Pending;
            start=last;
            startGlobal=lastGlobal;
            scrollStart=verticalScrollBar()->value();
            startedAtBottom=!interruptedScroll&&scrollStart==verticalScrollBar()->maximum();
            previousY=start.y();
            previousMove=0;
            speed=0;
            elapsed.start();
            // The indicator is visual only, including when composited as a GPU
            // quad. An edge touch starts a normal drag, never a row/slider tap.
            edgeGesture=passiveTrailingEdge&&verticalScrollBar()->maximum()>0&&
                start.x()>=viewport()->width()-12;
            control=edgeGesture?nullptr:controlAt(start);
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
                }else if(!edgeGesture&&returnPage&&startedAtBottom&&-delta.y()>qAbs(delta.x())*1.3){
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
    enum class Input { Managed, Native };
    std::function<void()> tapFeedback;
    std::function<void(QEvent::Type,const QPoint &)> returnPage;
    explicit SettingsScroll(QWidget *parent=nullptr,Input input=Input::Managed)
        :QScrollArea(parent),managedInput(input==Input::Managed){
        setProperty("settingsTouchScroll",true);
        viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setFrameShape(QFrame::NoFrame);
        setWidgetResizable(true);
        glide.setDuration(240);
        glide.setEasingCurve(QEasingCurve::OutCubic);
        gpuIdle.setSingleShot(true);
        connect(&gpuIdle,&QTimer::timeout,this,&SettingsScroll::finishGpuScroll);
        connect(&glide,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            verticalScrollBar()->setValue(value.toInt());
        });
    }
    ~SettingsScroll() override{
        stopCoast();
        if(scrollingGpu){
            scrollingGpu=false;
            if(qApp)qApp->removeEventFilter(this);
        }
        for(const auto &watch:contentWatches)disconnect(watch);
        disconnect(indicatorWatch);
        gpuIdle.stop();
        indicatorTimeout.stop();
        if(gpu)gpu->onFallback={};
    }

    bool stopCoast(){
        const bool running=glide.state()==QAbstractAnimation::Running;
        glide.stop();
        return running;
    }
    void startCoastAfterExternalGesture(qreal speed,qint64 sinceMove){
        if(sinceMove<90&&!TouchMotion::reduced()&&viewport()->isVisible())startCoast(speed);
    }
    void finishGpuScroll(){
        gpuIdle.stop();
        tiles.clear();
        background={};
        if(!scrollingGpu)return;
        scrollingGpu=false;
        qApp->removeEventFilter(this);
        for(const auto &watch:contentWatches)disconnect(watch);
        contentWatches.clear();
        if(gpu)gpu->finish();
        if(scrollIndicator&&indicatorTimeout.isActive()&&!indicatorGeometry().isEmpty()){
            scrollIndicator->setGeometry(indicatorGeometry());
            scrollIndicator->raise();
            scrollIndicator->show();
        }
        viewport()->update();
    }
    static void notifyContentChange(QWidget *widget){
        for(auto *ancestor=widget->parentWidget();ancestor;ancestor=ancestor->parentWidget())
            if(auto *scroll=dynamic_cast<SettingsScroll *>(ancestor))scroll->contentChanged();
    }
    void resetPosition(){
        finish(true);
        stopCoast();
        verticalScrollBar()->setValue(0);
    }
    void enableScrollPosition(bool passiveEdge=false){
        passiveTrailingEdge=passiveEdge;
        if(scrollIndicator)return;
        scrollIndicator=new QWidget(viewport());
        scrollIndicator->setAttribute(Qt::WA_TransparentForMouseEvents);
        scrollIndicator->setStyleSheet("background:rgba(100,135,175,190);border-radius:2px;");
        scrollIndicator->hide();
        indicatorTimeout.setSingleShot(true);
        connect(&indicatorTimeout,&QTimer::timeout,scrollIndicator,&QWidget::hide);
        indicatorWatch=connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{showScrollPosition();});
    }
};
