#pragma once

#include "settings_scroll.h"
#include <algorithm>

namespace TouchSettings {
class SettingsPageTransition final : public QWidget {
public:
    explicit SettingsPageTransition(QStackedWidget *stack):QWidget(stack),stack(stack){
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_OpaquePaintEvent);
        hide();
        stack->installEventFilter(this);
        connect(stack,&QStackedWidget::currentChanged,this,[this]{
            if(!switching)finish();
        });
        motion.setDuration(160);
        motion.setEasingCurve(QEasingCurve::OutCubic);
        motion.setStartValue(0.);
        motion.setEndValue(1.);
        connect(&motion,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            if(TouchMotion::reduced()){finish();return;}
            progress=value.toReal();
            if(gpuActive){
                if(gpu->presentOpaque(geometry(),palette().color(QPalette::Window),quads()))return;
                gpu->finish();
                gpuActive=false;
                raise();
                show();
            }
            update();
        });
        connect(&motion,&QVariantAnimation::finished,this,&SettingsPageTransition::finish);
    }

    void switchTo(QWidget *page,bool immediate=false){
        if(switching||stack->indexOf(page)<0||page==stack->currentWidget())return;
        const QScopedValueRollback<bool> changing(switching,true);
        if(immediate){finish();stack->setCurrentWidget(page);return;}
        auto *previous=stack->currentWidget();
        if(TouchMotion::reduced()||!previous||!previous->isVisible()){
            stack->setCurrentWidget(page);
            finish();
            return;
        }

        const auto bounds=previous->geometry();
        const int nextDirection=stack->indexOf(page)>stack->currentIndex()?-1:1;
        QImage from;
        if(!incoming.isNull()&&geometry()==bounds&&incoming.devicePixelRatio()==devicePixelRatioF()){
            // A second tap starts from the scene already displayed rather
            // than jumping to the previous animation's destination.
            from=SettingsPixels::image(bounds.size(),devicePixelRatioF(),Qt::transparent);
            if(!from.isNull()){
                QPainter painter(&from);
                drawScene(painter);
            }
        }else{
            from=snapshot(previous);
        }
        finish();
        if(!from.isNull()){
            outgoing=std::move(from);
            setGeometry(bounds);
            setObjectName("settingsTransition");
            raise();
            show();
        }
        // Keep the old pane covered in pixels while Qt shows and lays out the
        // new live page. There is no need to hide or reparent live controls.
        const QPointer<QWidget> destination(page);
        if(!outgoing.isNull())page->installEventFilter(this);
        stack->setCurrentWidget(page);
        if(destination)destination->removeEventFilter(this);
        if(outgoing.isNull())return;
        raise();
        if(!destination||stack->currentWidget()!=page||!page->isVisible()||page->geometry()!=bounds){
            finish();
            return;
        }
        incoming=snapshot(page);
        if(incoming.isNull()||page->geometry()!=bounds){
            finish();
            return;
        }
        direction=nextDirection;
        progress=0;
        // Diagnostic A/B: leave every other GPU motion path unchanged.
        static const bool rasterOnly=qgetenv("PHASEONE_SETTINGS_TRANSITION_RASTER")=="1";
        if(!gpu&&!rasterOnly&&GpuCompositionLayer::availablePlatform()){
            gpu=new GpuCompositionLayer(stack,GpuCompositionLayer::Mode::PreparedOpaque);
            gpu->setObjectName("settingsTransitionGpu");
            const QPointer<SettingsPageTransition> cover(this);
            gpu->onFallback=[cover]{
                if(!cover||!cover->gpuActive)return;
                cover->gpuActive=false;
                cover->raise();
                cover->show();
            };
        }
        gpuActive=gpu&&gpu->presentOpaque(bounds,palette().color(QPalette::Window),quads());
        if(gpuActive)hide();
        qApp->installEventFilter(this);
        motion.start();
    }

protected:
    void paintEvent(QPaintEvent *)override{
        QPainter painter(this);
        drawScene(painter);
    }
    bool eventFilter(QObject *target,QEvent *event)override{
        if(outgoing.isNull())return false;
        if(switching){
            // QStackedLayout raises the new page in setCurrentWidget().
            if(event->type()==QEvent::ZOrderChange&&target==stack->currentWidget())raise();
            return false;
        }
        switch(event->type()){
        case QEvent::Hide:
        case QEvent::Resize:
        case QEvent::StyleChange:
        case QEvent::PaletteChange:
        case QEvent::ScreenChangeInternal:
            if(target==stack)finish();
            break;
        case QEvent::TouchBegin:
        case QEvent::MouseButtonPress:
        case QEvent::Wheel:
            if(auto *widget=qobject_cast<QWidget *>(target))
                if(stack->isAncestorOf(widget))finish();
            break;
        default:break;
        }
        return false;
    }

private:
    QImage snapshot(QWidget *page)const{
        if(auto *scroll=dynamic_cast<SettingsScroll *>(page))scroll->finishGpuScroll();
        for(auto *area:page->findChildren<QScrollArea *>())
            if(auto *scroll=dynamic_cast<SettingsScroll *>(area))scroll->finishGpuScroll();
        const auto layers=page->findChildren<QOpenGLWidget *>();
        if(std::any_of(layers.cbegin(),layers.cend(),[](auto *layer){return layer->isVisible();}))
            return {};
        auto pixels=SettingsPixels::background(stack,page->geometry());
        if(!pixels.isNull())page->render(&pixels,QPoint(),QRegion(page->rect()),QWidget::DrawChildren);
        return pixels;
    }
    QVector<GpuCompositionLayer::Quad> quads()const{
        return {{incoming,rect()},
                {outgoing,rect().translated(qRound(direction*10*progress),0),1-progress}};
    }
    void drawScene(QPainter &painter)const{
        if(incoming.isNull()){
            painter.drawImage(rect(),outgoing);
            return;
        }
        for(const auto &quad:quads()){
            painter.setOpacity(quad.opacity);
            painter.drawImage(quad.target,quad.image);
        }
    }
    void finish(){
        motion.stop();
        if(qApp)qApp->removeEventFilter(this);
        if(gpuActive)gpu->finish();
        gpuActive=false;
        hide();
        setObjectName({});
        outgoing={};
        incoming={};
    }

    QStackedWidget *const stack;
    QPointer<GpuCompositionLayer> gpu;
    QVariantAnimation motion;
    QImage outgoing,incoming;
    int direction=0;
    qreal progress=0;
    bool switching=false,gpuActive=false;
};

inline void switchPage(QStackedWidget *stack,QWidget *page,bool immediate=false){
    if(stack->currentWidget()==page)return;
    for(auto *child:stack->children()){
        if(auto *transition=dynamic_cast<SettingsPageTransition *>(child)){
            transition->switchTo(page,immediate);
            return;
        }
    }
    if(immediate||TouchMotion::reduced())stack->setCurrentWidget(page);
    else (new SettingsPageTransition(stack))->switchTo(page);
}
}
