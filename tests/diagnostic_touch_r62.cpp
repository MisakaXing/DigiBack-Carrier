#include "../qt/diagnostic_touch_test.h"
#include <QApplication>
struct Contact {int id;QPoint pos;Qt::TouchPointState state;};
static void send(QWidget &w,QEvent::Type type,std::initializer_list<Contact> contacts){
    QList<QTouchEvent::TouchPoint> points;
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    static const QPointingDevice device("R62 touch fixture",345,QInputDevice::DeviceType::TouchScreen,
        QPointingDevice::PointerType::Finger,QInputDevice::Capability::Position,4,0);
    for(const auto &c:contacts)points.append(QEventPoint(c.id,static_cast<QEventPoint::State>(c.state),c.pos,w.mapToGlobal(c.pos)));
    QTouchEvent event(type,&device,Qt::NoModifier,points);
#else
    static QTouchDevice device;
    device.setType(QTouchDevice::TouchScreen);
    Qt::TouchPointStates states;
    for(const auto &c:contacts){
        QTouchEvent::TouchPoint point(c.id);point.setState(c.state);
        point.setPos(c.pos);point.setScreenPos(w.mapToGlobal(c.pos));points.append(point);states|=c.state;
    }
    QTouchEvent event(type,&device,Qt::NoModifier,states,points);
#endif
    QApplication::sendEvent(&w,&event);
}
static void require(bool value,const char *message){if(!value)qFatal("%s",message);}
int main(int argc,char **argv){
    QApplication app(argc,argv);
    QWidget owner;owner.resize(app.arguments().contains("compact")?QSize(1280,720):QSize(1920,1080));owner.show();
    DiagnosticTouchTest trace(&owner);trace.resize(owner.size());trace.show();app.processEvents();
    const int nx=qBound(6,trace.width()/64,36),ny=qBound(5,trace.height()/64,36);
    const auto at=[&](qreal x,qreal y){return QPoint(qRound((x+.5)*trace.width()/nx),qRound((y+.5)*trace.height()/ny));};
    const auto begin=[&](int id,QPoint p){send(trace,QEvent::TouchBegin,{{id,p,Qt::TouchPointPressed}});};
    const auto move=[&](int id,QPoint p){send(trace,QEvent::TouchUpdate,{{id,p,Qt::TouchPointMoved}});};
    const auto end=[&](int id,QPoint p){send(trace,QEvent::TouchEnd,{{id,p,Qt::TouchPointReleased}});};
    begin(4,at(0,0));
    require(trace.sampledCells()==1&&trace.bridgedCells()==0,"begin visually records a light tap immediately");
    end(4,at(nx-1,0));
    require(trace.sampledCells()==1&&trace.bridgedCells()==0,"distant release is not a swipe");
    begin(4,at(0,0));move(4,at(2,0));
    require(trace.sampledCells()==2&&trace.bridgedCells()==1,"fast same-ID sweep bridges one missed sample");
    end(4,at(2,0));begin(4,at(1,0));end(4,at(1,0));
    require(trace.sampledCells()==3&&trace.bridgedCells()==0,"direct verification supersedes interpolation");
    begin(8,at(3,0));move(9,at(5,0));
    require(trace.sampledCells()==4&&trace.bridgedCells()==0,"foreign update cannot bridge a tracked contact");
    move(8,at(8,0));
    require(trace.sampledCells()==5&&trace.bridgedCells()==0,"long move counts endpoints only");
    send(trace,QEvent::TouchCancel,{});
    move(8,at(10,0));
    require(trace.sampledCells()==5&&trace.bridgedCells()==0,"cancel discards old pointer history");
    begin(13,QPoint(-1,10));move(13,at(0,1));end(13,at(0,1));
    require(trace.sampledCells()==5,"outside-origin contact cannot seed a tracked gesture");
    begin(13,QPoint(0,trace.height()-1));end(13,QPoint(0,trace.height()-1));
    require(trace.sampledCells()==6,"inclusive last pixel at bottom edge is valid");
    send(trace,QEvent::TouchBegin,{{31,at(3,ny-1),Qt::TouchPointPressed},{44,at(8,ny-1),Qt::TouchPointPressed}});
    send(trace,QEvent::TouchUpdate,{{44,at(8,ny-1),Qt::TouchPointStationary},{31,at(5,ny-1),Qt::TouchPointMoved}});
    require(trace.sampledCells()==9&&trace.bridgedCells()==1,"reordered two-contact packet only bridges the moving ID's local path");
    send(trace,QEvent::TouchEnd,{{31,at(5,ny-1),Qt::TouchPointReleased},{44,at(8,ny-1),Qt::TouchPointReleased}});
    const auto stroke=[&](std::initializer_list<QPoint> path){
        begin(1,*path.begin());QPoint origin=*path.begin();
        for(const auto target:path){
            for(int n=1;n<=180;++n)move(1,origin+(target-origin)*qreal(n)/180.);
            origin=target;
        }
        end(1,origin);
    };
    const QPoint tl=at(0,0),tr=at(nx-1,0),bl=at(0,ny-1),br=at(nx-1,ny-1);
    stroke({tl,br});stroke({tr,bl});
    require(trace.isVisible()&&trace.result()==QDialog::Rejected,"diagonals alone do not complete");
    stroke({tl,tr,br,bl,tl});
    QEventLoop settle;QTimer::singleShot(700,&settle,&QEventLoop::quit);settle.exec();
    require(trace.result()==QDialog::Accepted&&!trace.isVisible(),"full perimeter and diagonals pass after delay");
    DiagnosticTouchTest quit(&owner);quit.resize(owner.size());quit.show();app.processEvents();
    auto *button=quit.findChild<QPushButton*>();
    require(button&&button->height()>=88&&button->width()>=208,"easy-to-reach escape target");
    button->click();require(!quit.isVisible()&&quit.result()==QDialog::Rejected,"exit never passes the diagnostic");
}
