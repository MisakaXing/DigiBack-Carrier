#pragma once

#include <QtWidgets>
#include <QScreen>
#include <QWindow>
#include "touch_action.h"

inline void presentDiagnosticFullscreen(QDialog *dialog){
    const auto *owner=dialog->parentWidget()->windowHandle();
    auto *screen=owner?owner->screen():QGuiApplication::primaryScreen();
    if(screen){
        // The kiosk runs X11 without a window manager.
        dialog->setGeometry(screen->geometry());
        QObject::connect(screen,&QScreen::geometryChanged,dialog,[dialog](const QRect &geometry){
            dialog->setGeometry(geometry);
        });
    }
    dialog->showFullScreen();
    dialog->raise();
    dialog->activateWindow();
}

class DiagnosticTouchTest final : public QDialog {
    QLabel *instruction;
    QPushButton *leave;
    QTimer finishDelay;
    QVector<QPoint> targets;
    QSet<int> remaining;
    int columns=0,rows=0;
    struct Trace { QPointF point; qint64 time; bool fromMove=false; };
    QHash<int,Trace> touches;
    QSet<int> direct,inferred;
    QElapsedTimer clock;
    bool mouseActive=false;
    Trace mouseTrace;
    static constexpr qint64 bridgeWindowMs=90;

    bool inside(QPointF p)const{return columns>0&&rows>0&&p.x()>=0&&p.y()>=0&&p.x()<width()&&p.y()<height();}
    QPoint grid(QPointF p)const{return {int(p.x()*columns/width()),int(p.y()*rows/height())};}
    bool mark(QPointF p,bool observed){
        if(!inside(p)||leave->geometry().contains(p.toPoint()))return false;
        const int cell=indexOf(grid(p));
        if(observed&&inferred.remove(cell)){direct.insert(cell);return true;}
        if(!remaining.remove(cell))return false;
        (observed?direct:inferred).insert(cell);
        return true;
    }
    bool sample(Trace &trace,QPointF p,qint64 now,bool end){
        const bool valid=inside(trace.point)&&inside(p)
            &&!leave->geometry().contains(trace.point.toPoint())&&!leave->geometry().contains(p.toPoint());
        bool changed=false;
        if(valid){
            const auto delta=p-trace.point;
            const qreal span=qMax(qAbs(delta.x())*columns/width(),qAbs(delta.y())*rows/height());
            // Fill at most one missed sampling cell using a local uninterrupted
            // movement. Never interpolate a stationary tap or a long jump.
            if(span>0.15&&span<=2.35&&now-trace.time<=bridgeWindowMs&&(!end||trace.fromMove)){
                int candidate=-1;
                QPointF middle;
                bool ambiguous=false;
                const int slices=qMax(2,int(qCeil(span*8)));
                for(int i=1;i<slices;++i){
                    const auto probe=trace.point+delta*(qreal(i)/slices);
                    if(leave->geometry().contains(probe.toPoint())){ambiguous=true;break;}
                    const auto cell=indexOf(grid(probe));
                    if(cell==indexOf(grid(p))||cell==indexOf(grid(trace.point))||!remaining.contains(cell))continue;
                    if(candidate>=0&&candidate!=cell){ambiguous=true;break;}
                    candidate=cell;middle=probe;
                }
                if(!ambiguous&&candidate>=0&&inferred.size()<qMax(1,int(targets.size())/8))changed|=mark(middle,false);
            }
            // A released contact without motion evidence may confirm the same
            // cell or a nearby one, but cannot count a remote endpoint jump.
            if(!end||span<=(trace.fromMove?2.35:1.0))changed|=mark(p,true);
        }else if(!end)changed|=mark(p,true);
        if(!end)trace={p,now,trace.fromMove||trace.point!=p};
        return changed;
    }

    int indexOf(QPoint cell)const{return cell.y()*columns+cell.x();}
    QRectF tile(QPoint cell)const{
        const qreal dx=qreal(width())/columns,dy=qreal(height())/rows;
        const qreal gap=5.;
        return {dx*cell.x()+gap/2,dy*cell.y()+gap/2,dx-gap,dy-gap};
    }
    void layOutTargets(){
        const int nextColumns=qBound(6,width()/64,36),nextRows=qBound(5,height()/64,36);
        if(nextColumns==columns&&nextRows==rows)return;
        columns=nextColumns;
        rows=nextRows;
        targets.clear();
        remaining.clear();direct.clear();inferred.clear();touches.clear();mouseActive=false;
        for(int column=0;column<columns;++column){
            const int diagonal=qRound(qreal(column)*(rows-1)/(columns-1));
            for(int row=0;row<rows;++row){
                if(column==0||column==columns-1||row==0||row==rows-1||
                   row==diagonal||row==rows-1-diagonal){
                    const QPoint target(column,row);
                    targets.append(target);
                    remaining.insert(indexOf(target));
                }
            }
        }
        finishDelay.stop();
        leave->show();
        updateProgress();
    }
    void updateProgress(){
        const bool complete=remaining.isEmpty();
        const auto progress=QString("%1 / %2").arg(targets.size()-remaining.size()).arg(targets.size());
        instruction->setText(complete?"触摸测试通过":
            QString("沿两条对角线和四周滑动\n已覆盖 %1").arg(progress));
        setAccessibleDescription(progress);
        if(complete){
            leave->hide();
            if(!finishDelay.isActive())finishDelay.start(550);
        }
        update();
    }
public:
    explicit DiagnosticTouchTest(QWidget *parent):QDialog(parent,Qt::Dialog|Qt::FramelessWindowHint){
        clock.start();
        setWindowTitle("全屏触摸测试");
        setObjectName("diagnosticTouchTest");
        setModal(true);
        setAttribute(Qt::WA_AcceptTouchEvents);
        auto *layout=new QVBoxLayout(this);
        layout->setContentsMargins(0,0,0,0);
        layout->addStretch(2);
        instruction=new QLabel(this);
        instruction->setAttribute(Qt::WA_TransparentForMouseEvents);
        instruction->setAlignment(Qt::AlignCenter);
        instruction->setStyleSheet("color:#f1f5fd;background:#192534;border-radius:18px;padding:12px 20px;font-size:30px;");
        layout->addWidget(instruction,0,Qt::AlignHCenter);
        layout->addStretch(5);
        leave=new TouchAction("退出测试",this);
        leave->setMinimumSize(208,88);
        leave->setAutoDefault(false);
        leave->setStyleSheet("QPushButton{color:white;background:#2a3644;border:1px solid #52718d;"
                             "border-radius:20px;font-size:30px;text-align:center;}"
                             "QPushButton:pressed{background:#237ee0;}");
        connect(leave,&QPushButton::clicked,this,&QDialog::reject);
        layout->addWidget(leave,0,Qt::AlignHCenter);
        layout->addStretch(2);
        finishDelay.setSingleShot(true);
        connect(&finishDelay,&QTimer::timeout,this,&QDialog::accept);
    }
    void present(){presentDiagnosticFullscreen(this);}
    int sampledCells()const{return direct.size();}
    int bridgedCells()const{return inferred.size();}
protected:
    void resizeEvent(QResizeEvent *event)override{
        QDialog::resizeEvent(event);
        layOutTargets();
    }
    bool event(QEvent *event)override{
        const auto type=event->type();
        if(type==QEvent::TouchCancel||type==QEvent::WindowDeactivate){
            touches.clear();mouseActive=false;
            if(type==QEvent::TouchCancel){event->accept();return true;}
        }
        if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&type!=QEvent::TouchEnd)
            return QDialog::event(event);
        mouseActive=false;
        if(type==QEvent::TouchBegin)touches.clear();
        bool changed=false;
        const auto now=clock.elapsed();
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        for(const auto &touch:static_cast<QTouchEvent*>(event)->points()){
            const auto point=touch.globalPosition()-QPointF(mapToGlobal(QPoint()));
            const bool pressed=touch.state()==QEventPoint::State::Pressed;
            const bool released=touch.state()==QEventPoint::State::Released;
            const bool moved=touch.state()==QEventPoint::State::Updated;
#else
        for(const auto &touch:static_cast<QTouchEvent*>(event)->touchPoints()){
            const auto point=touch.screenPos()-QPointF(mapToGlobal(QPoint()));
            const bool pressed=touch.state()==Qt::TouchPointPressed;
            const bool released=touch.state()==Qt::TouchPointReleased;
            const bool moved=touch.state()==Qt::TouchPointMoved;
#endif
            const int id=touch.id();
            if(pressed){
                if(inside(point)&&!leave->geometry().contains(point.toPoint())){
                    touches.insert(id,{point,now,false});changed|=mark(point,true);
                }
                continue;
            }
            auto track=touches.find(id);
            if(track==touches.end())continue;
            if(moved||released||type==QEvent::TouchEnd)changed|=sample(track.value(),point,now,released||type==QEvent::TouchEnd);
            if(released)touches.erase(track);
        }
        if(type==QEvent::TouchEnd)touches.clear();
        if(changed)updateProgress();
        event->accept();
        return true;
    }
    void mousePressEvent(QMouseEvent *event)override{
        if(event->button()!=Qt::LeftButton||event->source()!=Qt::MouseEventNotSynthesized||!touches.isEmpty()){
            event->ignore();return;
        }
        const auto point=QPointF(event->pos());
        mouseActive=inside(point)&&!leave->geometry().contains(point.toPoint());
        if(mouseActive){mouseTrace={point,clock.elapsed(),false};if(mark(point,true))updateProgress();}
        event->accept();
    }
    void mouseMoveEvent(QMouseEvent *event)override{
        if(mouseActive&&event->source()==Qt::MouseEventNotSynthesized&&(event->buttons()&Qt::LeftButton))
            if(sample(mouseTrace,event->pos(),clock.elapsed(),false))updateProgress();
        event->accept();
    }
    void mouseReleaseEvent(QMouseEvent *event)override{
        if(mouseActive&&event->button()==Qt::LeftButton&&event->source()==Qt::MouseEventNotSynthesized)
            if(sample(mouseTrace,event->pos(),clock.elapsed(),true))updateProgress();
        mouseActive=false;event->accept();
    }
    void paintEvent(QPaintEvent*)override{
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(),QColor("#101820"));
        painter.setPen(Qt::NoPen);
        for(const auto &cell:targets){
            painter.setBrush(remaining.contains(indexOf(cell))?QColor("#5e7f9e"):inferred.contains(indexOf(cell))?QColor("#32b8a0"):QColor("#25cc81"));
            painter.drawRoundedRect(tile(cell),6,6);
        }
    }
};
