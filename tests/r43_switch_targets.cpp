#include "../qt/operation_feedback.h"
#include "../qt/settings_widgets.h"
#include <QtTest>
#include <stdexcept>
static void sendTouchPoints(QWidget *widget,QEvent::Type type,std::initializer_list<QPoint> positions){
    const auto state=type==QEvent::TouchBegin?Qt::TouchPointPressed:
        type==QEvent::TouchEnd?Qt::TouchPointReleased:Qt::TouchPointMoved;
    QList<QTouchEvent::TouchPoint> points;
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    static const QPointingDevice device("Test touchscreen",1919,QInputDevice::DeviceType::TouchScreen,
        QPointingDevice::PointerType::Finger,QInputDevice::Capability::Position,2,0);
    for(auto pos:positions)
        points.append(QEventPoint(points.size(),static_cast<QEventPoint::State>(state),pos,widget->mapToGlobal(pos)));
    QTouchEvent event(type,&device,Qt::NoModifier,points);
#else
    static QTouchDevice device;
    device.setType(QTouchDevice::TouchScreen);
    for(auto pos:positions){
        QTouchEvent::TouchPoint point(points.size());
        point.setState(state);point.setPos(pos);point.setScreenPos(widget->mapToGlobal(pos));
        points.append(point);
    }
    QTouchEvent event(type,&device,Qt::NoModifier,points.isEmpty()?Qt::TouchPointStates():state,points);
#endif
    QApplication::sendEvent(widget,&event);
}
static void sendTouch(QWidget *widget,QEvent::Type type,QPoint position){
    sendTouchPoints(widget,type,{position});
}
static void touchTap(QWidget *widget,QPoint position){
    sendTouch(widget,QEvent::TouchBegin,position);
    sendTouch(widget,QEvent::TouchEnd,position);
}

using namespace TouchSettings;
static void require(bool ok,const char *why){ if(!ok)throw std::runtime_error(why); }
int main(int argc,char **argv){
 QApplication app(argc,argv);
 for(bool light:{false,true}){
  QCheckBox model,requestModel;
  SettingsScroll scroll;
  scroll.setProperty("lightTheme",light);
  auto *panel=new QWidget;
  auto *layout=new QVBoxLayout(panel);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
  auto *toggle=new Switch(&model),*request=new Switch(&requestModel,Switch::Interaction::Request);
  auto *r=row("峰值对焦",toggle),*s=row("个人热点",request);
  layout->addWidget(r);layout->addWidget(s);layout->addSpacing(1000);
  scroll.setWidget(panel);scroll.resize(640,400);scroll.show();app.processEvents();
  QWidget *v=scroll.viewport();
  auto rowPt=[&](QWidget *w,int x,int y){return w->mapTo(v,QPoint(x,y));};
  QSignalSpy clicks(toggle,&QAbstractButton::clicked),requests(request,&QAbstractButton::clicked);
  for(QPoint p:{rowPt(r,2,2),rowPt(r,80,50),rowPt(toggle,5,5),rowPt(toggle,61,50)}){
    int before=clicks.count();const bool old=model.isChecked();touchTap(v,p);
    require(clicks.count()==before+1 && model.isChecked()!=old,"each distinct hit must toggle once");
  }
  auto neighbor=rowPt(s,4,1);touchTap(v,neighbor);
  require(requests.count()==1 && !requestModel.isChecked() && !request->isChecked() && clicks.count()==4,"neighbor and backend request");
  request->reflect(true);require(requestModel.isChecked() && request->isChecked(),"backend reflection");
  auto center=rowPt(r,80,55);
  sendTouch(v,QEvent::TouchBegin,center);sendTouch(v,QEvent::TouchUpdate,center+QPoint(40,0));
  sendTouch(v,QEvent::TouchUpdate,center);sendTouch(v,QEvent::TouchEnd,center);
  require(clicks.count()==4,"drag re-entry must not click");
  sendTouch(v,QEvent::TouchBegin,center);sendTouchPoints(v,QEvent::TouchCancel,{});
  require(!toggle->isDown() && clicks.count()==4,"cancel must clear press");
  sendTouch(v,QEvent::TouchBegin,center);QTest::qWait(8);
  sendTouch(v,QEvent::TouchUpdate,center-QPoint(0,33));sendTouch(v,QEvent::TouchEnd,center-QPoint(0,33));
  const int scrollAtRelease=scroll.verticalScrollBar()->value();
  require(scrollAtRelease>0,"vertical drag should scroll");
  QTest::qWait(25);require(scroll.verticalScrollBar()->value()>scrollAtRelease,"glide should be running");
  touchTap(v,rowPt(s,50,60));require(requests.count()==1 && clicks.count()==4,"coast interruption must not activate");
  QTest::mouseClick(r,Qt::LeftButton,{},QPoint(80,50));require(clicks.count()==5,"desktop fallback");
  QTest::mouseClick(toggle,Qt::LeftButton,{},QPoint(3,3));require(clicks.count()==6,"desktop switch corner target");
  QTest::mousePress(r,Qt::LeftButton,{},QPoint(80,50));QTest::mouseMove(r,QPoint(130,50));
  QTest::mouseRelease(r,Qt::LeftButton,{},QPoint(80,50));require(clicks.count()==6,"desktop row drag");
  qInfo()<<"passed theme"<<(light?"light":"dark");
 }
}
