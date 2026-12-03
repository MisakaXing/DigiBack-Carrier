#pragma once
#include "touch_motion.h"
#include <QtWidgets>
#include <functional>
#include "operation_feedback.h"

class StatusGauge final : public QWidget {
    QString reading, caption;
    QColor accent;
    double fraction=-1;
    bool half,previousValue=false;
public:
    StatusGauge(QString label,QColor color,QWidget *parent=nullptr,bool semicircle=false)
        :QWidget(parent),caption(label),accent(color),half(semicircle){
        setMinimumHeight(half?245:200);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void setReading(QString value,double fill,bool previous=false){
        if(reading==value&&fraction==fill&&previousValue==previous)return;
        reading=value;
        fraction=fill;
        previousValue=previous;
        setAccessibleDescription(previousValue?"上次 "+reading:reading);
        update();
    }
    void setStyle(QString label,QColor color){
        caption=label;
        accent=color;
        setAccessibleName(label);
        update();
    }
protected:
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto *button=qobject_cast<const QAbstractButton*>(parentWidget());
        if(button&&button->isChecked()){
            const QPointF at(width()-24,22);
            p.setPen(Qt::NoPen);p.setBrush(QColor("#218aff"));p.drawEllipse(at,15,15);
            p.setPen(QPen(Qt::white,2.6,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            p.drawPolyline(QPolygonF({at+QPointF(-6,0),at+QPointF(-2,4),at+QPointF(6,-5)}));
        }
        const qreal d=qMax(0.,qMin(half?280.:140.,qMin(width()-30.,half?2.*(height()-72):height()-62.)));
        if(d<=0)return;
        const bool compact=half&&height()<190;
        const qreal top=half?qMax(8.,(height()-d/2-61)/2):18.;
        const QRectF ring((width()-d)/2,top,d,d);
        const int start=half?180:90, span=half?180:360;
        const bool light=TouchSettings::lightTheme(this);
        p.setPen(QPen(QColor(light?"#b5c2d2":"#515862"),12,Qt::SolidLine,Qt::RoundCap));
        p.drawArc(ring,start*16,-span*16);
        if(fraction>0){
            QLinearGradient gradient(ring.topLeft(),ring.topRight());
            gradient.setColorAt(0,accent.lighter(125));
            gradient.setColorAt(1,accent);
            p.setPen(QPen(QBrush(gradient),12,Qt::SolidLine,Qt::RoundCap));
            p.drawArc(ring,start*16,-qRound(span*16*qBound(0.,fraction,1.)));
        }
        const auto draw=[&](QRectF area,const QString &label,int size,bool bold,QColor color){
            auto font=p.font();font.setPixelSize(size);font.setBold(bold);p.setFont(font);p.setPen(color);
            p.drawText(area,Qt::AlignCenter,label);
        };
        draw(QRectF(6,half?top+d/2-22:18,width()-12,half?54:d),
             reading.isEmpty()?QString("—"):reading,half?(compact?32:43):30,true,QColor(light?"#1a2a3d":"#edf3fb"));
        draw(QRectF(6,half?top+d/2+27:d+23,width()-12,28),previousValue?caption+" · 上次":caption,
             compact?19:23,false,QColor(light?"#546779":"#b9c7d7"));
    }
};

class CapsuleSegments final : public QAbstractButton {
    QStringList labels;
    bool sound;
    bool compact=false;
    std::function<void(int)> choose;
    QVariantAnimation motion;
    int selected;
    qreal thumb;
    qreal startX=0;
    bool dragging=false;
    bool moved=false;
    bool allowReselect=false;
    void settle(){
        motion.stop();motion.setDuration(TouchMotion::duration(150,50));
        motion.setStartValue(thumb);motion.setEndValue(qreal(selected));motion.start();
    }
    void start(qreal x){motion.stop();startX=x;dragging=true;moved=false;}
    void moveFinger(qreal x){
        if(!dragging)return;
        moved|=qAbs(x-startX)>QApplication::startDragDistance();
        if(moved){thumb=qBound(0.,labels.size()*x/width()-.5,qreal(labels.size()-1));update();}
    }
    void finish(qreal x){
        if(!dragging)return;
        dragging=false;
        if(x>=0&&x<width()){
            const int index=qMin(int(labels.size())-1,int(labels.size()*x/width()));
            if(index!=selected||allowReselect)choose(index);
        }
        settle();
    }
public:
    explicit CapsuleSegments(bool soundControl,int initial,std::function<void(int)> fn,QWidget *parent)
        :CapsuleSegments(soundControl?QStringList{"关闭声音","开启声音"}:QStringList{"连续拍摄","单次拍摄","关闭后背"},
                         initial,std::move(fn),parent,false,soundControl){}
    explicit CapsuleSegments(QStringList names,int initial,std::function<void(int)> fn,QWidget *parent,
                             bool compactControl=true,bool soundControl=false)
        :QAbstractButton(parent),
         labels(std::move(names)),sound(soundControl),compact(compactControl),choose(std::move(fn)),selected(initial),thumb(initial){
        setMinimumHeight(compact?64:sound?110:142);
        setAccessibleName(compact?"相册存储":sound?"拍摄提示音":"拍摄模式");
        setAccessibleDescription(labels[initial]);
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_AcceptTouchEvents);
        motion.setDuration(150);
        motion.setEasingCurve(QEasingCurve::OutCubic);
        connect(&motion,&QVariantAnimation::valueChanged,this,[this](QVariant value){thumb=value.toReal();update();});
    }
    void setReselectEnabled(bool allowed){allowReselect=allowed;}
    void reflect(int index){
        if(index==selected)return;
        selected=index;
        setAccessibleDescription(labels[index]);
        if(!dragging)settle();
    }
protected:
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const bool light=TouchSettings::lightTheme(this);
        p.setPen(hasFocus()?QPen(QColor("#728ba9"),2):QPen(QColor(light?"#bfccdc":"#494e55")));
        p.setBrush(QColor(light?"#dce5ef":"#30353d"));p.drawRoundedRect(rect().adjusted(1,1,-1,-1),32,32);
        const qreal w=(width()-16.)/labels.size();
        QRectF slider(8+thumb*w,8,w,height()-16);
        QLinearGradient gradient(slider.topLeft(),slider.bottomLeft());
        gradient.setColorAt(0,isEnabled()?QColor("#238eff"):QColor("#535b64"));
        gradient.setColorAt(1,isEnabled()?QColor("#0758bc"):QColor("#424951"));
        p.setPen(Qt::NoPen);p.setBrush(gradient);p.drawRoundedRect(slider,26,26);
        auto font=p.font();font.setPixelSize(compact?24:29);font.setBold(true);p.setFont(font);
        for(int i=0;i<labels.size();++i){
            const qreal x=8+i*w;
            const auto ink=QColor(light&&qAbs(thumb-i)>=.5?"#26394e":"#edf3fb");
            if(compact){
                p.setPen(ink);
                p.drawText(QRectF(x,0,w,height()),Qt::AlignCenter,labels[i]);
                continue;
            }
            p.save();
            p.translate(x+w/2,sound?33:48);
            p.setPen(QPen(ink,2.8,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            if(sound){
                const QPolygonF speaker({QPointF(-15,-5),QPointF(-8,-5),QPointF(0,-12),QPointF(0,12),QPointF(-8,5),QPointF(-15,5),QPointF(-15,-5)});
                p.drawPolyline(speaker);
                if(i==0){p.drawLine(7,-5,16,5);p.drawLine(16,-5,7,5);}
                else{p.drawArc(QRectF(-3,-9,18,18),-55*16,110*16);p.drawArc(QRectF(-6,-15,30,30),-55*16,110*16);}
            }else if(i==0){
                p.drawRoundedRect(QRectF(-15,-8,28,20),4,4);
                p.drawLine(-10,-14,17,-14);p.drawLine(17,-14,17,8);
            }else if(i==1){
                p.drawEllipse(QPointF(0,0),15,15);p.drawEllipse(QPointF(0,0),7,7);
            }else{
                p.drawArc(QRectF(-15,-14,30,30),125*16,290*16);p.drawLine(0,-18,0,-1);
            }
            p.restore();
            p.setPen(ink);
            p.drawText(QRectF(x,sound?48:70,w,50),Qt::AlignCenter,labels[i]);
        }
    }
    bool event(QEvent *e)override{
        if(e->type()==QEvent::TouchCancel){dragging=false;settle();return true;}
        if(e->type()==QEvent::TouchBegin||e->type()==QEvent::TouchUpdate||e->type()==QEvent::TouchEnd){
            const auto points=static_cast<QTouchEvent*>(e)->touchPoints();
            if(points.size()!=1){dragging=false;settle();}
            else if(e->type()==QEvent::TouchBegin)start(points.first().pos().x());
            else if(e->type()==QEvent::TouchEnd)finish(points.first().pos().x());
            else moveFinger(points.first().pos().x());
            e->accept();
            return true;
        }
        return QAbstractButton::event(e);
    }
    void mousePressEvent(QMouseEvent *e)override{if(e->button()==Qt::LeftButton)start(e->pos().x());}
    void mouseMoveEvent(QMouseEvent *e)override{moveFinger(e->pos().x());}
    void mouseReleaseEvent(QMouseEvent *e)override{if(e->button()==Qt::LeftButton)finish(e->pos().x());}
    void keyPressEvent(QKeyEvent *e)override{
        if(e->key()==Qt::Key_Left||e->key()==Qt::Key_Right){
            const int next=qBound(0,selected+(e->key()==Qt::Key_Right?1:-1),int(labels.size())-1);
            if(next!=selected&&!e->isAutoRepeat())choose(next);
            e->accept();
        }else QWidget::keyPressEvent(e);
    }
};
