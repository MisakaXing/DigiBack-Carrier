#pragma once

#include "gpu_composition_layer.h"
#include <QAbstractTextDocumentLayout>
#include <QtWidgets>

// Read-only diagnostics keep the native editor/browser for selection, links
// and scroll input. The existing document layout supplies the scroll tiles.
template<class Base>
class SettingsDocument : public Base {
public:
    explicit SettingsDocument(QWidget *parent=nullptr):Base(parent){
        idle.setSingleShot(true);
        this->connect(&idle,&QTimer::timeout,this,[this]{finishGpuScroll();});
        const auto reset=[this]{finishGpuScroll();};
        textWatches={
            this->connect(this,&QTextEdit::textChanged,this,reset),
            this->connect(this,&QTextEdit::selectionChanged,this,reset),
            this->connect(this,&QTextEdit::cursorPositionChanged,this,reset)
        };
    }
    ~SettingsDocument() override{
        for(const auto &watch:textWatches)this->disconnect(watch);
        idle.stop();
        if(gpu)gpu->onFallback={};
    }
protected:
    void scrollContentsBy(int dx,int dy)override{
        Base::scrollContentsBy(dx,dy);
        if(!dx&&dy&&drawGpuScroll())idle.start(140);
        else finishGpuScroll();
    }
    void paintEvent(QPaintEvent *event)override{
        if(!gpu||!gpu->isVisible()||!gpu->usable())Base::paintEvent(event);
    }
    bool viewportEvent(QEvent *event)override{
        switch(event->type()){
        case QEvent::Resize:
        case QEvent::Hide:
        case QEvent::TouchBegin:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
            finishGpuScroll();
            break;
        default:break;
        }
        return Base::viewportEvent(event);
    }
    void changeEvent(QEvent *event)override{
        finishGpuScroll();
        Base::changeEvent(event);
    }
    void focusInEvent(QFocusEvent *event)override{finishGpuScroll();Base::focusInEvent(event);}
    void focusOutEvent(QFocusEvent *event)override{finishGpuScroll();Base::focusOutEvent(event);}
private:
    QPointer<GpuCompositionLayer> gpu;
    QTimer idle;
    QVector<QMetaObject::Connection> textWatches;
    QImage background;
    QCache<int,QImage> tiles;

    void finishGpuScroll(){
        idle.stop();
        background={};
        tiles.clear();
        if(gpu&&!gpu->isHidden()){
            gpu->finish();
            this->viewport()->update();
        }
    }
    bool drawGpuScroll(){
        auto *viewport=this->viewport();
        if(!GpuCompositionLayer::availablePlatform()||!viewport->isVisible()||this->document()->isEmpty())return false;
        if(!gpu){
            gpu=new GpuCompositionLayer(viewport);
            gpu->setObjectName("settingsDocumentGpu");
            gpu->onFallback=[this]{finishGpuScroll();};
        }
        if(!gpu->usable())return false;
        if(!this->isReadOnly()||this->textCursor().hasSelection()||!this->extraSelections().isEmpty()||
           this->horizontalScrollBar()->maximum()||this->isRightToLeft()){
            gpu->setProperty("scrollFallbackReason","native text selection, editor or horizontal layout");
            return false;
        }
        const auto bounds=viewport->rect();
        const auto dpr=viewport->devicePixelRatioF();
        if(background.isNull())background=GpuCompositionLayer::stationaryBackground(viewport);
        QVector<GpuCompositionLayer::Quad> quads{{background,bounds}};
        constexpr int stripHeight=192;
        const int scroll=this->verticalScrollBar()->value();
        const int first=scroll/stripHeight,last=(scroll+bounds.bottom())/stripHeight;
        tiles.setMaxCost(last-first+4);
        for(int i=first;i<=last;++i){
            const QRect strip(0,i*stripHeight,bounds.width(),stripHeight);
            auto *tile=tiles.object(i);
            if(!tile){
                auto pixels=std::make_unique<QImage>(strip.size()*dpr,QImage::Format_ARGB32_Premultiplied);
                pixels->setDevicePixelRatio(dpr);
                pixels->fill(Qt::transparent);
                QPainter painter(pixels.get());
                painter.translate(0,-strip.y());
                QAbstractTextDocumentLayout::PaintContext context;
                context.palette=this->palette();
                context.clip=strip;
                this->document()->documentLayout()->draw(&painter,context);
                painter.end();
                tile=pixels.release();
                tiles.insert(i,tile);
            }
            quads.append({*tile,strip.translated(0,-scroll)});
        }
        gpu->setProperty("scrollFallbackReason",QVariant());
        return gpu->present(bounds,viewport->palette().color(QPalette::Window),std::move(quads));
    }
};
