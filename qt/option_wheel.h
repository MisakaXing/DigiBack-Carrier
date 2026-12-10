#pragma once
#include "touch_motion.h"
#include <QtWidgets>

// Local drag position follows the finger. Only a settled selection reaches the camera.
class OptionWheel final : public QWidget {
    QComboBox *source;
    QPushButton *applyButton;
    qreal position, startPosition=0, startY=0, lastY=0;
    bool dragging=false,commitAfterSnap=false;
    int deferredIndex=-1;
    QVariantAnimation snap;
    const int pitch;
    bool available() const {return source->count()>0 && source->isEnabled() && (!applyButton||applyButton->isEnabled());}
    bool selectable(int index) const {
        return index>=0&&index<source->count()&&source->model()->flags(
            source->model()->index(index,source->modelColumn())).testFlag(Qt::ItemIsEnabled);
    }
    qreal bounded(qreal value) const {return qBound(0.,value,qreal(qMax(0,source->count()-1)));}
    void start(qreal y){if(!available()||deferredIndex>=0)return;snap.stop();startY=lastY=y;startPosition=position;dragging=true;}
    void moveFinger(qreal y){lastY=y;position=bounded(startPosition+(startY-y)/pitch);update();}
    void select(int index){
        dragging=false;
        index=qRound(bounded(index));
        if(deferredIndex>=0)return;
        if(available() && selectable(index) && index!=source->currentIndex()){
            if(commitAfterSnap)deferredIndex=index;
            else{
                source->setCurrentIndex(index);
                if(applyButton)applyButton->click();
            }
        }
        snap.stop();snap.setDuration(TouchMotion::duration(125,50));
        snap.setStartValue(position);
        snap.setEndValue(qreal(deferredIndex>=0?deferredIndex:qMax(0,source->currentIndex())));
        snap.start();
    }
    void step(int direction){
        if(!available()||deferredIndex>=0)return;
        for(int i=source->currentIndex()+direction;i>=0&&i<source->count();i+=direction)
            if(selectable(i)){select(i);return;}
    }
    void finish(qreal y){
        if(!dragging)return;
        if(qAbs(y-startY)<QApplication::startDragDistance())select(qRound(startPosition+(y-height()/2.)/pitch));
        else {moveFinger(y);select(qRound(position));}
    }
public:
    OptionWheel(const QString &label,QComboBox *combo,QPushButton *apply=nullptr,int rowHeight=55)
        :source(combo),applyButton(apply),position(qMax(0,combo->currentIndex())),pitch(rowHeight){
        setAccessibleName(label);setFocusPolicy(Qt::StrongFocus);setFixedHeight(3*pitch);setAttribute(Qt::WA_AcceptTouchEvents);
        setAccessibleDescription(combo->currentText());
        setMinimumWidth(pitch>55?0:260);
        if(applyButton)applyButton->installEventFilter(this);
        combo->installEventFilter(this);
        connect(combo->model(),&QAbstractItemModel::rowsInserted,this,[this]{update();});
        connect(combo->model(),&QAbstractItemModel::rowsRemoved,this,[this]{update();});
        connect(combo->model(),&QAbstractItemModel::dataChanged,this,[this]{update();});
        snap.setDuration(125);snap.setEasingCurve(QEasingCurve::OutCubic);
        connect(&snap,&QVariantAnimation::valueChanged,this,[this](QVariant v){position=v.toReal();update();});
        connect(&snap,&QVariantAnimation::finished,this,[this]{
            if(deferredIndex<0)return;
            const int i=deferredIndex;deferredIndex=-1;
            if(available()&&selectable(i)){
                source->setCurrentIndex(i);
                if(applyButton)applyButton->click();
            }else{
                position=qMax(0,source->currentIndex());
                update();
            }
        });
        connect(combo,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int i){
            setAccessibleDescription(source->currentText());
            if(!dragging && !applying){deferredIndex=-1;snap.stop();position=qMax(0,i);update();}
        });
    }
    // Persistent settings may disable the model while saving. Settle first
    // so the enabled wheel finishes its move before the write can lock it.
    void settleBeforeCommit(){commitAfterSnap=true;}
protected:
    bool applying=false;
    void commit(qreal y){applying=true;finish(y);applying=false;}
    bool eventFilter(QObject *object,QEvent *event) override {
        if(event->type()==QEvent::EnabledChange)update();
        return QWidget::eventFilter(object,event);
    }
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);qreal cy=height()/2.;
        bool light=false;
        for(auto *parent=parentWidget();parent;parent=parent->parentWidget()){
            const auto theme=parent->property("lightTheme");
            if(theme.isValid()){light=theme.toBool();break;}
        }
        const bool active=available();
        const auto selectedInk=QColor(light?"#102c4b":"#ffffff");
        const auto secondaryInk=QColor(light?"#42566e":"#c3cfdf");
        const QRectF slot(4,cy-pitch/2.,width()-8,pitch);
        p.setPen(QPen(QColor(light?"#adc9ec":"#688cbe"),hasFocus()?2:1));
        p.setBrush(QColor(active?(light?"#e0ecfc":"#304d70"):(light?"#e8ebf0":"#313740")));
        p.drawRoundedRect(slot,14,14);
        if(!source->count()){p.setPen(secondaryInk);p.drawText(rect(),Qt::AlignCenter,"—");return;}
        for(int i=qMax(0,qFloor(position)-2);i<=qMin(source->count()-1,qCeil(position)+2);++i){
            qreal delta=i-position;bool selected=qAbs(delta)<.5;auto f=font();
            f.setPixelSize(pitch>55?(selected?34:28):(selected?30:24));f.setBold(selected);
            auto r=QRectF(8,cy+(delta-.5)*pitch,width()-16,pitch);
            const auto text=source->itemText(i);
            while(f.pixelSize()>24&&QFontMetrics(f).horizontalAdvance(text)>r.width())f.setPixelSize(f.pixelSize()-1);
            p.setFont(f);
            p.setPen(!active||!selectable(i)?QColor(light?"#66768b":"#8996a8"):selected?selectedInk:secondaryInk);
            p.drawText(r,Qt::AlignCenter,QFontMetrics(f).elidedText(text,Qt::ElideRight,int(r.width())));
        }
    }
    bool event(QEvent *e)override{
        if(e->type()==QEvent::TouchBegin||e->type()==QEvent::TouchUpdate||e->type()==QEvent::TouchEnd||e->type()==QEvent::TouchCancel){
            auto *touch=static_cast<QTouchEvent*>(e);
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
            const auto points=touch->points();
            if(!points.isEmpty())lastY=mapFromGlobal(points.first().globalPosition()).y();
#else
            const auto points=touch->touchPoints();
            if(!points.isEmpty())lastY=mapFromGlobal(points.first().screenPos().toPoint()).y();
#endif
            if(e->type()==QEvent::TouchCancel||points.size()>1){
                dragging=false;if(deferredIndex<0){position=qMax(0,source->currentIndex());update();}
            }else if(e->type()==QEvent::TouchBegin&&!points.isEmpty()){
                start(lastY);
            }else if(e->type()==QEvent::TouchEnd){
                commit(lastY);
            }else if(dragging&&!points.isEmpty()){
                moveFinger(lastY);
            }
            e->accept();return true;
        }
        return QWidget::event(e);
    }
    void mousePressEvent(QMouseEvent *e)override{start(e->pos().y());}
    void mouseMoveEvent(QMouseEvent *e)override{if(dragging)moveFinger(e->pos().y());}
    void mouseReleaseEvent(QMouseEvent *e)override{commit(e->pos().y());}
    void wheelEvent(QWheelEvent *e)override{if(e->angleDelta().y())step(e->angleDelta().y()>0?-1:1);}
    void keyPressEvent(QKeyEvent *e)override{if(e->key()==Qt::Key_Down||e->key()==Qt::Key_Up)step(e->key()==Qt::Key_Up?-1:1);else QWidget::keyPressEvent(e);}
};
