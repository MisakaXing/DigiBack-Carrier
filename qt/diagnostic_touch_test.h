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

    QPoint cellAt(QPoint point)const{
        return {qMin(columns-1,point.x()*columns/width()),qMin(rows-1,point.y()*rows/height())};
    }
    int indexOf(QPoint cell)const{return cell.y()*columns+cell.x();}
    QRectF tile(QPoint cell)const{
        const qreal dx=qreal(width())/columns,dy=qreal(height())/rows;
        const qreal side=qMin(dx,dy)-8.;
        return {dx*(cell.x()+.5)-side/2,dy*(cell.y()+.5)-side/2,side,side};
    }
    void layOutTargets(){
        const int nextColumns=qBound(6,width()/64,36),nextRows=qBound(5,height()/64,36);
        if(nextColumns==columns&&nextRows==rows)return;
        columns=nextColumns;
        rows=nextRows;
        targets.clear();
        remaining.clear();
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
            QString("沿两条对角线和四周滑动\n%1").arg(progress));
        setAccessibleDescription(progress);
        if(complete){
            leave->hide();
            finishDelay.start(550);
        }
        update();
    }
public:
    explicit DiagnosticTouchTest(QWidget *parent):QDialog(parent,Qt::Dialog|Qt::FramelessWindowHint){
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
        instruction->setStyleSheet("color:#f1f5fd;background:#192534;border-radius:18px;padding:12px 20px;font-size:24px;");
        layout->addWidget(instruction,0,Qt::AlignHCenter);
        layout->addStretch(5);
        leave=new TouchAction("退出测试",this);
        leave->setMinimumSize(170,70);
        leave->setAutoDefault(false);
        leave->setStyleSheet("QPushButton{color:white;background:#2a3644;border:1px solid #52718d;"
                             "border-radius:20px;font-size:24px;text-align:center;}"
                             "QPushButton:pressed{background:#237ee0;}");
        connect(leave,&QPushButton::clicked,this,&QDialog::reject);
        layout->addWidget(leave,0,Qt::AlignHCenter);
        layout->addStretch(2);
        finishDelay.setSingleShot(true);
        connect(&finishDelay,&QTimer::timeout,this,&QDialog::accept);
    }
    void present(){presentDiagnosticFullscreen(this);}
protected:
    void resizeEvent(QResizeEvent *event)override{
        QDialog::resizeEvent(event);
        layOutTargets();
    }
    bool event(QEvent *event)override{
        const auto type=event->type();
        if(type==QEvent::TouchCancel){event->accept();return true;}
        if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&type!=QEvent::TouchEnd)
            return QDialog::event(event);
        bool changed=false;
        for(const auto &touch:static_cast<QTouchEvent*>(event)->touchPoints()){
            const auto point=mapFromGlobal(touch.screenPos().toPoint());
            if(rect().contains(point)&&columns)changed|=remaining.remove(indexOf(cellAt(point)));
        }
        if(changed)updateProgress();
        event->accept();
        return true;
    }
    void paintEvent(QPaintEvent*)override{
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(),QColor("#101820"));
        painter.setPen(Qt::NoPen);
        for(const auto &cell:targets){
            painter.setBrush(remaining.contains(indexOf(cell))?QColor("#3a536b"):QColor("#25cc81"));
            painter.drawRoundedRect(tile(cell),6,6);
        }
    }
};
