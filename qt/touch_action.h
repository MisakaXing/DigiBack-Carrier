#pragma once

#include <QApplication>
#include <QPushButton>
#include <QTouchEvent>

class TouchAction : public QPushButton {
    QPoint start;
    bool pressed=false, moved=false;
public:
    explicit TouchAction(const QString &text,QWidget *parent=nullptr):QPushButton(text,parent){
        setAttribute(Qt::WA_AcceptTouchEvents);
    }
protected:
    bool event(QEvent *event)override{
        switch(event->type()){
        case QEvent::TouchBegin:
        case QEvent::TouchUpdate:
        case QEvent::TouchEnd:
        case QEvent::TouchCancel:
            break;
        default:
            return QPushButton::event(event);
        }
        const auto type=event->type();
        const auto points=static_cast<QTouchEvent*>(event)->touchPoints();
        const auto where=points.isEmpty()?start:points.first().pos().toPoint();
        event->accept();
        if(type==QEvent::TouchBegin){
            start=where;
            pressed=isEnabled()&&points.size()==1&&rect().contains(where);
            moved=false;
            setDown(pressed);
        }else if(pressed){
            moved|=points.size()>1||(where-start).manhattanLength()>QApplication::startDragDistance()*2;
            if(type==QEvent::TouchEnd||type==QEvent::TouchCancel){
                pressed=false;
                setDown(false);
                if(type==QEvent::TouchEnd&&!moved&&rect().contains(where))click();
            }else setDown(!moved&&rect().contains(where));
        }
        return true;
    }
};
