#pragma once
#include <QtWidgets>
#include "photo_output.h"
#include "operation_feedback.h"
#include "gpu_composition_layer.h"
#include <cmath>
#include <memory>

// Paint directly into the viewport. A pinch only changes the transform.
class AlbumPhoto final : public QWidget {
    QImage photo;
    QPointF center, previous, pressPoint;
    qreal zoom=1, span=0;
    bool mouseDown=false;
    bool tap=false;
    bool loading=false;
    bool decoding=false;
    bool fillWidth=false;
    GpuCompositionLayer *gpu=nullptr;
    bool gpuActive=false;
    quint64 request=0;
    QString pending,pendingRaw;
    void decode(){
        if(decoding||pending.isEmpty())return;
        const auto path=pending;
        const auto fallback=pendingRaw;
        pending.clear();
        pendingRaw.clear();
        const auto sequence=request;
        decoding=true;
        auto image=std::make_shared<QImage>();
        auto embedded=std::make_shared<bool>(QFileInfo(path).suffix().compare("iiq",Qt::CaseInsensitive)==0);
        auto *thread=QThread::create([image,embedded,path,fallback]{
            *image=*embedded?PhotoOutput::embedded(path,true):PhotoOutput::read(path,{});
            if(image->isNull()&&!fallback.isEmpty()&&fallback!=path){
                *image=PhotoOutput::embedded(fallback,true);
                *embedded=true;
            }
        });
        connect(thread,&QThread::finished,this,[this,image,embedded,sequence]{
            decoding=false;
            if(request==sequence){
                photo=std::move(*image);
                loading=false;
                if(!photo.isNull()&&isVisible()&&GpuCompositionLayer::availablePlatform())
                    beginComposition();
                if(feedback)feedback(photo.isNull()?TouchSettings::StatusMark::Failure:TouchSettings::StatusMark::Success);
                if(sourceChanged&&!photo.isNull())sourceChanged(*embedded,photo.size());
                update();
            }
            decode();
        });
        connect(thread,&QThread::finished,thread,&QObject::deleteLater);
        thread->start();
    }
    void transformAt(QPointF from,QPointF to,qreal factor) {
        qreal next=qBound(1.,zoom*factor,12.);
        center=to-(from-center)*(next/zoom);
        zoom=next;
        auto size=baseSize();
        const qreal x=qMax(0.,(size.width()*zoom-width())/2);
        const qreal y=qMax(0.,(size.height()*zoom-height())/2);
        center.setX(qBound(width()/2.-x,center.x(),width()/2.+x));
        center.setY(qBound(height()/2.-y,center.y(),height()/2.+y));
        redraw();
    }
    QSizeF baseSize()const{
        QSizeF image=photo.size();
        if(fillWidth&&!photo.isNull())image*=width()/image.width();
        else image.scale(size(),Qt::KeepAspectRatio);
        return image;
    }
    QRectF photoRect()const{
        QRectF target(QPointF(),baseSize()*zoom);target.moveCenter(center);return target;
    }
    void redraw(){if(gpuActive)gpu->drawAt(photoRect().toAlignedRect());else update();}
    void beginComposition(){
        if(!gpu){
            gpu=new GpuCompositionLayer(this);
            gpu->setObjectName("albumGpuComposition");
        }
        gpuActive=gpu->begin(rect(),QColor("#060608"),{},QPixmap::fromImage(photo),photoRect().toAlignedRect());
    }
    void endComposition(){
        if(gpuActive){gpuActive=false;gpu->finish();}
    }
    void fitPhoto(){zoom=1;center=QRectF(rect()).center();redraw();}
public:
    std::function<void(TouchSettings::StatusMark::State)> feedback;
    std::function<void(bool,QSize)> sourceChanged;
    explicit AlbumPhoto(QWidget *parent,bool edgeToEdge=false):QWidget(parent),fillWidth(edgeToEdge){setAttribute(Qt::WA_AcceptTouchEvents);setAttribute(Qt::WA_OpaquePaintEvent);}
    void setFillWidth(bool fill){if(fillWidth!=fill){fillWidth=fill;fitPhoto();}}
    void open(QString path,QString fallback={}){
        endComposition();
        ++request;pending=path;pendingRaw=fallback;photo={};span=0;tap=mouseDown=false;loading=true;
        if(feedback)feedback(TouchSettings::StatusMark::Loading);
        fitPhoto();
        decode();
    }
    void clear(){
        endComposition();
        ++request;pending.clear();pendingRaw.clear();photo={};loading=false;
        if(feedback)feedback(TouchSettings::StatusMark::Idle);
    }
protected:
    void resizeEvent(QResizeEvent*)override{if(gpuActive)gpu->setGeometry(rect());fitPhoto();}
    void paintEvent(QPaintEvent*)override{QPainter p(this);p.fillRect(rect(),QColor("#060608"));if(gpuActive)return;if(photo.isNull()){if(!loading){p.setPen(Qt::white);p.drawText(rect(),Qt::AlignCenter,"照片无法读取");}return;}p.setRenderHint(QPainter::SmoothPixmapTransform,span==0&&!mouseDown);p.drawImage(photoRect(),photo);}
    bool event(QEvent *e)override{
        const auto type=e->type();
        if(type==QEvent::TouchCancel){tap=false;span=0;update();e->accept();return true;}
        if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&type!=QEvent::TouchEnd)return QWidget::event(e);
        auto points=static_cast<QTouchEvent*>(e)->touchPoints();
        if(type==QEvent::TouchEnd){
            const auto end=points.isEmpty()?previous:points.first().pos();
            if(tap&&QLineF(pressPoint,end).length()<=QApplication::startDragDistance())fitPhoto();
            tap=false;span=0;update();e->accept();return true;
        }
        if(points.isEmpty())return true;
        QPointF pos=points.first().pos();qreal distance=0;
        if(points.size()==2){distance=QLineF(pos,points.last().pos()).length();pos=(pos+points.last().pos())/2;}
        if(type==QEvent::TouchBegin){pressPoint=pos;tap=points.size()==1;}
        else{
            tap=tap&&points.size()==1&&QLineF(pressPoint,pos).length()<=QApplication::startDragDistance();
            if(!tap&&points.size()<=2&&((distance>0)==(span>0)))transformAt(previous,pos,span>0?distance/span:1.);
        }
        previous=pos;span=distance;e->accept();return true;
    }
    void mousePressEvent(QMouseEvent *e)override{
        if(e->button()!=Qt::LeftButton)return;
        pressPoint=previous=e->pos();mouseDown=tap=true;
    }
    void mouseMoveEvent(QMouseEvent *e)override{
        if(!mouseDown)return;
        tap=tap&&QLineF(pressPoint,e->pos()).length()<=QApplication::startDragDistance();
        if(!tap){transformAt(previous,e->pos(),1);previous=e->pos();}
    }
    void mouseReleaseEvent(QMouseEvent *e)override{
        if(e->button()!=Qt::LeftButton||!mouseDown)return;
        if(tap&&QLineF(pressPoint,e->pos()).length()<=QApplication::startDragDistance())fitPhoto();
        mouseDown=tap=false;update();
    }
    void wheelEvent(QWheelEvent *e)override{transformAt(e->position(),e->position(),std::pow(1.2,e->angleDelta().y()/120.));}
};
