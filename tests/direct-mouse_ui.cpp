// Real mouse/wheel events against the production viewer; no camera or GPU needed.
#define main phaseoneApplicationMain
#include "../qt/main.cpp"
#undef main
#include <QTemporaryDir>
#include <QtTest>

namespace {
template<class Device>
auto smokeTouch(QWindow *target,Device *dev) {
    using Seq=decltype(QTest::touchEvent(target,dev,false));
    struct Adapter {
        QWindow *target;
        Seq sequence;
        Adapter &press(int n,QPoint p){sequence.press(n,p,target);return *this;}
        Adapter &move(int n,QPoint p){sequence.move(n,p,target);return *this;}
        Adapter &release(int n,QPoint p){sequence.release(n,p,target);return *this;}
        Adapter &stationary(int n){sequence.stationary(n);return *this;}
        void commit(){sequence.commit();}
    };
    return Adapter{target,QTest::touchEvent(target,dev,false)};
}
}
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
class BoardTrace final : public QObject {
    bool eventFilter(QObject *o,QEvent *e) override {
        const int t=e->type();
        if(t==QEvent::TouchBegin||t==QEvent::TouchUpdate||t==QEvent::TouchEnd||t==QEvent::TouchCancel){
            auto *x=static_cast<QTouchEvent *>(e);
            qInfo()<<"trace touch"<<t<<"owner"<<o->metaObject()->className()<<o->objectName()
                   <<"count"<<x->touchPoints().count()<<"accepted_before"<<x->isAccepted();
            for(const auto &p:x->touchPoints())qInfo()<<p.id()<<p.state()<<p.pos()<<p.screenPos();
        }
        return false;
    }
};
static int checkTouchPreview(){
    QTemporaryDir fixture;
    check(fixture.isValid(),"create synthetic preview fixture");
    qputenv("PHASEONE_SETTINGS_FILE",fixture.filePath("settings.ini").toUtf8());
    qputenv("PHASEONE_PHOTO_DIR",fixture.path().toUtf8());
    qputenv("PHASEONE_CLI","/nonexistent");
    qputenv("PHASEONE_SETTINGS_HELPER","/nonexistent");
    qputenv("PHASEONE_APPLIANCE_MANAGED","0");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,fixture.path());
    QSettings::setPath(QSettings::IniFormat,QSettings::SystemScope,fixture.path());
    const auto frame=[](QSize size,bool next){
        QImage pixels(size,QImage::Format_RGB32);
        pixels.fill(next?QColor("#20ae40"):QColor("#e03420"));
        QPainter p(&pixels);
        p.fillRect(0,size.height()/2,size.width(),size.height()/2,next?QColor("#f5cb38"):QColor("#254fe6"));
        return pixels;
    };
    const auto small=frame({1800,1200},false);
    const auto large=frame({4800,3200},false);
    const auto next=frame(large.size(),true);
    const QString smallPath=fixture.filePath("small.png"),largePath=fixture.filePath("large.png"),
                  nextPath=fixture.filePath("next.png");
    check(small.save(smallPath)&&large.save(largePath)&&next.save(nextPath),"write synthetic photos");
    Viewer viewer(nullptr);
    viewer.setAutomatic(false);
    viewer.resize(960,680);
    viewer.move(20,60);
    viewer.show();
    viewer.showPreview(smallPath);
    QTest::qWait(200);
    auto *scroll=viewer.findChild<QScrollArea *>("previewScroll");
    auto *label=viewer.findChild<QLabel *>("preview");
    auto *zoom=viewer.findChild<QPushButton *>("previewZoom");
    auto *viewport=scroll->viewport();
    const bool hardware=qEnvironmentVariableIsSet("PHASEONE_EXPECT_ALBUM_GL");
    const auto layer=[&]{return viewer.findChild<QOpenGLWidget *>("pinchGpuComposition");};
    const auto stat=[&](const char *name){return layer()?layer()->property(name).toULongLong():0;};
    const auto sample=[&](const QImage &source,QPoint at){
        const auto image=hardware?viewer.screen()->grabWindow(viewer.winId()).toImage():viewer.grab().toImage();
        const auto local=label->mapFrom(&viewer,at);
        const auto sourcePos=QPoint(local.x()*source.width()/label->width(),local.y()*source.height()/label->height());
        check(!image.isNull()&&source.rect().contains(sourcePos),"sample a visible preview pixel");
        const auto actual=image.pixelColor(at*image.devicePixelRatio());
        const auto expected=source.pixelColor(sourcePos);
        check(qAbs(actual.red()-expected.red())+qAbs(actual.green()-expected.green())+
              qAbs(actual.blue()-expected.blue())<=35,"window pixel matches the transformed preview");
    };
    BoardTrace trace; qApp->installEventFilter(&trace);
    auto *device=QTest::createTouchDevice();
    auto touch=smokeTouch(viewer.windowHandle(),device);
    const auto center=viewport->mapTo(&viewer,viewport->rect().center());
    touch.press(0,center-QPoint(75,0)).press(1,center+QPoint(75,0)).commit();
    touch.move(0,center-QPoint(152,0)).move(1,center+QPoint(158,0)).commit();
    QTest::qWait(25);
    check(label->width()>viewport->width(),"window pinch zooms real Viewer preview");
    if(hardware)check(layer()&&layer()->isVisible()&&stat("drawFrames")>0&&stat("textureUploads")==1,
                      "pinch draws the fitted preview texture");
    else check(!layer(),"raster preview has no GL surface");
    sample(small,center-QPoint(0,100));
    sample(small,center+QPoint(0,100));
    touch.release(0,center-QPoint(152,0)).release(1,center+QPoint(158,0)).commit();

    viewer.showPreview(largePath);
    if(!scroll->property("zoomed").toBool())zoom->click();
    else {zoom->click();zoom->click();}
    auto *horizontal=scroll->horizontalScrollBar();
    auto *vertical=scroll->verticalScrollBar();
    horizontal->setValue(280);
    vertical->setValue(1310);
    QTest::qWait(180);
    check(label->size()==large.size()&&vertical->value()==1310,"large preview enters 100% at the requested offset");
    check(horizontal->value()==280&&horizontal->maximum()>318&&vertical->maximum()>1353,"large preview has known x/y offsets and headroom");
    const auto panCenter=viewport->mapTo(&viewer,viewport->rect().center());
    check(viewer.childAt(panCenter)==label||viewer.childAt(panCenter)==viewport,"touch starts on the preview");
    auto *panDevice=QTest::createTouchDevice();
    auto pan=smokeTouch(viewer.windowHandle(),panDevice);
    qInfo()<<"start second sequence"<<scroll->property("zoomed")<<scroll->property("picking");
    auto direct=[&](QEvent::Type type,QPoint at){
        const auto state=type==QEvent::TouchBegin?Qt::TouchPointPressed:
                         type==QEvent::TouchEnd?Qt::TouchPointReleased:Qt::TouchPointMoved;
        QTouchEvent::TouchPoint point(0);point.setState(state);
        point.setScreenPos(viewer.mapToGlobal(at));point.setPos(label->mapFrom(&viewer,at));
        QTouchEvent event(type,panDevice,Qt::NoModifier,state,{point});
        QApplication::sendEvent(label,&event); QApplication::processEvents();
    };
    direct(QEvent::TouchBegin,panCenter);
    QTest::qWait(25);
    direct(QEvent::TouchUpdate,panCenter-QPoint(26,34));
    QTest::qWait(26);
    qInfo()<<"first independent home pan"<<horizontal->value()<<vertical->value()<<stat("drawFrames");
    const auto after=stat("textureUploads"),draws=stat("drawFrames");
    direct(QEvent::TouchUpdate,panCenter-QPoint(38,43));
    QTest::qWait(26);
    qInfo()<<"board home pan"<<horizontal->value()<<vertical->value()<<"scale"<<viewer.devicePixelRatioF()
          <<"viewport"<<viewport->rect()<<"current coordinates"<<center<<"child"<<viewer.childAt(center)
          <<"GL"<<(layer()&&layer()->isVisible())<<stat("drawFrames")<<stat("textureUploads");
    check(horizontal->value()==318&&vertical->value()==1353,"window drag uses the original scroll coordinates");
    if(hardware)check(layer()->isVisible()&&stat("textureUploads")==after&&stat("drawFrames")>draws,
                      "large preview pan reuses resident tiles");
    sample(large,center-QPoint(0,135));
    sample(large,center+QPoint(0,135));
    viewer.showPreview(nextPath);
    QTest::qWait(30);
    sample(next,center-QPoint(0,135));
    sample(next,center+QPoint(0,135));
    direct(QEvent::TouchEnd,panCenter-QPoint(38,43));
    QTest::qWait(180);
    const auto idle=stat("drawFrames");
    QTest::qWait(220);
    check(stat("drawFrames")==idle,"home preview does not request continuous idle draws");
    if(hardware)qInfo("Viewer preview: GL_RENDERER=%s uploads=%llu drawFrames=%llu",
        qPrintable(layer()->property("renderer").toString()),stat("textureUploads"),idle);
    else qInfo("Viewer preview: raster");
    return 0;
}
static void mouse(QWidget *w,QEvent::Type type,QPoint local,Qt::MouseButton button,Qt::MouseButtons buttons){const QPoint global=w->mapToGlobal(local);QMouseEvent event(type,QPointF(local),QPointF(global),button,buttons,Qt::NoModifier);QApplication::sendEvent(w,&event);QApplication::processEvents();}
static void wheel(QWidget *w,QPoint global,int delta){QWheelEvent event(w->mapFromGlobal(global),global,QPoint(),QPoint(0,delta),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);QApplication::sendEvent(w,&event);QApplication::processEvents();}
int main(int argc,char **argv){QApplication app(argc,argv);try{check(argc==2,"Usage: mouse-ui-test report.json | --touch-preview");if(QByteArray(argv[1])=="--touch-preview")return checkTouchPreview();QTemporaryDir temp;QDir root(temp.path());qputenv("PHASEONE_SETTINGS_FILE",root.filePath("settings.ini").toUtf8());QImage image(2000,1400,QImage::Format_RGB32);image.fill(Qt::gray);check(image.save(root.filePath("preview.png")),"Cannot save fixture");Viewer viewer(nullptr);viewer.setAutomatic(false);viewer.show();viewer.showPreview(root.filePath("preview.png"));QApplication::processEvents();auto *preview=static_cast<PreviewLabel*>(viewer.findChild<QLabel*>("preview"));auto *scroll=viewer.findChild<QScrollArea*>("previewScroll");auto *zoom=viewer.findChild<QPushButton*>("previewZoom");check(preview&&scroll&&zoom,"Missing preview widgets");check(preview->cursor().shape()!=Qt::BlankCursor,"Mouse cursor hidden");
 zoom->click();QApplication::processEvents();check(preview->size()==QSize(2000,1400),"100% button size wrong");scroll->horizontalScrollBar()->setValue(400);scroll->verticalScrollBar()->setValue(400);const QPoint anchor=scroll->viewport()->mapToGlobal(scroll->viewport()->rect().center()+QPoint(70,-20));const QPoint before=preview->mapFromGlobal(anchor);wheel(preview,anchor,120);const QPoint after=preview->mapFromGlobal(anchor);check(std::abs(after.x()/1.2-before.x())<2&&std::abs(after.y()/1.2-before.y())<2,"Wheel did not preserve cursor anchor");check(preview->width()==2400&&zoom->text()=="适合窗口","Wheel/button state mismatch");
 const int hx=scroll->horizontalScrollBar()->value(),vy=scroll->verticalScrollBar()->value();const QPoint press=preview->mapFromGlobal(anchor);mouse(preview,QEvent::MouseButtonPress,press,Qt::LeftButton,Qt::LeftButton);mouse(preview,QEvent::MouseMove,press+QPoint(30,20),Qt::NoButton,Qt::LeftButton);mouse(preview,QEvent::MouseButtonRelease,preview->mapFromGlobal(anchor+QPoint(30,20)),Qt::LeftButton,Qt::NoButton);check(scroll->horizontalScrollBar()->value()==hx-30&&scroll->verticalScrollBar()->value()==vy-20,"Drag did not pan scrollbars");
 wheel(preview,anchor,12000);check(preview->width()==16000,"Upper zoom bound is not 800%");check(preview->sourceImage.size()==QSize(2000,1400),"Zoom allocated a scaled source image");wheel(preview,anchor,-12000);check(preview->width()==100,"Lower zoom bound is not 5%");mouse(preview,QEvent::MouseButtonDblClick,preview->rect().center(),Qt::LeftButton,Qt::LeftButton);check(preview->width()<=scroll->viewport()->width()&&preview->height()<=scroll->viewport()->height()&&zoom->text()=="显示 100%","Double-click did not fit");
 bool menuChecked=false;QTimer::singleShot(0,&viewer,[&]{auto *menu=viewer.findChild<QDialog*>("previewMenu");check(menu,"No themed right click menu");for(auto name:{"previewFitAction","previewActualAction","previewRotateAction","previewNeutralAction","previewRedevelopAction"})check(menu->findChild<QPushButton*>(name),"Menu action missing");menu->findChild<QPushButton*>("previewActualAction")->click();menuChecked=true;});QContextMenuEvent context(QContextMenuEvent::Mouse,preview->rect().center(),preview->mapToGlobal(preview->rect().center()));QApplication::sendEvent(preview,&context);QApplication::processEvents();check(menuChecked&&preview->size()==QSize(2000,1400),"Right-click 100% failed");
 const QSize original=preview->sourceImage.size();auto *rotate=viewer.findChild<QPushButton*>("rotatePreview");rotate->click();check(preview->sourceImage.size()==QSize(original.height(),original.width()),"Rotate did not update source");
 PreviewLabel picker;picker.resize(160,120);picker.show();int picks=0,pans=0;QPoint chosen;picker.picked=[&](QPoint p){++picks;chosen=p;};picker.panBy=[&](QPoint){++pans;};picker.beginPick();mouse(&picker,QEvent::MouseButtonPress,QPoint(24,32),Qt::LeftButton,Qt::LeftButton);mouse(&picker,QEvent::MouseButtonRelease,QPoint(24,32),Qt::LeftButton,Qt::NoButton);check(picks==1&&chosen==QPoint(24,32)&&pans==0&&!picker.panning,"Neutral click became drag");
 QJsonObject result{{"test","mouse-preview"},{"passed",true},{"cursor_anchor_zoom",true},{"zoom_bounds_percent",QJsonArray{5,800}},{"original_pixmap_retained_at_800_percent",true},{"drag_pan",true},{"double_click_fit",true},{"right_click_actions",true},{"neutral_picker_click_priority",true},{"cursor_visible",true}};QFile report(QString::fromLocal8Bit(argv[1]));check(report.open(QIODevice::WriteOnly),"Cannot write report");report.write(QJsonDocument(result).toJson(QJsonDocument::Indented));std::cout<<QJsonDocument(result).toJson(QJsonDocument::Compact).constData()<<std::endl;viewer.close();return 0;}catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}}
