#include "../qt/touch_shell.h"
#include "../qt/touch_preferences.h"
#include "../qt/album_photo.h"
#include "../qt/album_grid.h"
#include "../qt/status_controls.h"
#include "../qt/board_self_test.h"
#include "../qt/diagnostic_history.h"
#include "../qt/display_paths.h"
#include "../qt/power_menu.h"
#include "../qt/sound_feedback.h"
#include "../qt/battery_runtime.h"
#include <QtWidgets>
#include <QtTest/QTest>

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
#include <QWindow>
#include <stdexcept>
#include <functional>
static void check(bool b,const char*m){if(!b)throw std::runtime_error(m);}
static void wait(int ms){QEventLoop l;QTimer::singleShot(ms,Qt::PreciseTimer,&l,&QEventLoop::quit);l.exec();}
static void checkEventually(const std::function<bool()> &condition,const char *message,int timeout=6000){
    QElapsedTimer elapsed;elapsed.start();
    while(!condition()&&elapsed.elapsed()<timeout)wait(25);
    check(condition(),message);
}
static void albumKey(QWidget *widget,int key,Qt::KeyboardModifiers modifiers=Qt::NoModifier){
    QKeyEvent event(QEvent::KeyPress,key,modifiers);
    QApplication::sendEvent(widget,&event);
}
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
static QColor snapshotPixel(const QImage &image,QPoint position){
    return image.pixelColor(position*image.devicePixelRatio());
}
static double contrast(QColor a,QColor b){
    const auto luminance=[](QColor color){
        const auto linear=[](double channel){
            return channel<=.04045?channel/12.92:std::pow((channel+.055)/1.055,2.4);
        };
        return .2126*linear(color.redF())+.7152*linear(color.greenF())+.0722*linear(color.blueF());
    };
    const double x=luminance(a),y=luminance(b);
    return (qMax(x,y)+.05)/(qMin(x,y)+.05);
}
static QColor outlinePixel(QWidget *capsule){
    const auto image=capsule->grab().toImage();
    return image.pixelColor(image.width()/2,qRound(image.devicePixelRatio()*1.5));
}
static bool redOutline(QWidget *capsule){
    const auto color=outlinePixel(capsule);
    return color.red()>160&&color.green()<120&&color.blue()<120;
}
static void checkBatteryRuntimeEstimate(){
    BatteryRuntime battery;
    const auto discharge=[&](double percent,double watts,std::int64_t now){
        return battery.update(percent,-watts,false,false,now).minutes;
    };
    for(int seconds:{0,5,10,15})
        check(!discharge(50,5,1000*seconds),"battery runtime warms up from real power samples");
    check(discharge(50,5,20'000)==160,"battery runtime samples yield a ten-minute estimate");
    check(discharge(50,6,22'000)==160,"exactly twenty percent stays on the slow path");
    for(int seconds=25;seconds<80;seconds+=5)
        check(discharge(50,6,1000*seconds)==160,"small changes follow the display cadence");
    check(discharge(50,6,80'000)==150,"small changes move up to one ten-minute step");
    check(discharge(50,7.2,82'000)==110,"large power rise publishes without the display cadence");
    check(discharge(50,4,84'000)==200,"large power fall publishes without the display cadence");
    check(battery.update(-1,std::nullopt,false,false,94'000).minutes==200,"a brief ADC dropout keeps the last estimate");
    check(!battery.update(-1,std::nullopt,false,false,100'000).minutes,"expired measurements remove the old estimate");
    check(!discharge(2,4,102'000),"returning telemetry starts a fresh estimate");
    check(discharge(2,5,104'000)==0,"large change can report less than ten minutes immediately");
    auto reading=battery.update(80,5,true,false,106'000);
    check(reading.flow==BatteryFlow::Charging&&!reading.minutes,"direction changes start with a clean estimate");
    reading=battery.update(80,8,true,false,108'000);
    check(reading.flow==BatteryFlow::Charging&&!reading.minutes,"one large spike cannot bypass charging warmup");
    BatteryRuntime charge;
    check(!charge.update(80,12,true,false,0).minutes,"plug-in spike does not yield a charge ETA");
    check(!charge.update(80,5,true,false,2000).minutes,"two paired reads do not yield an ETA");
    check(!charge.update(80,5,true,false,2000).minutes,"duplicate delivery is not a third read");
    check(charge.update(80,5,true,false,4000).minutes==60,"three paired reads at 2 s cadence seed a median ETA");
    BatteryRuntime slowCharge;
    check(!slowCharge.update(80,5,true,false,0).minutes,"cold charging waits for samples");
    check(!slowCharge.update(80,5,true,false,5000).minutes,"saving cadence still needs three samples");
    check(slowCharge.update(80,5,true,false,10000).minutes==60,"5 s cadence reports after 10 s");
    BatteryRuntime gapCharge;
    check(!gapCharge.update(80,5,true,false,0).minutes,"start first estimate");
    check(!gapCharge.update(-1,5,true,false,2000).minutes,"missing SOC does not count");
    check(!gapCharge.update(80,std::nullopt,true,false,4000).minutes,"missing power does not count");
    check(!gapCharge.update(80,5,true,false,6000).minutes,"only two valid pairs despite dropouts");
    check(gapCharge.update(80,5,true,false,8000).minutes==60,"short dropouts do not restart the warmup");
    for(int i=3;i<=10;++i)reading=charge.update(80,5,true,false,i*2000);
    check(reading.minutes==60,"charging estimates use remaining energy");
    for(int i=1;i<=4;++i)
        check(charge.update(80,std::nullopt,true,false,20000+i*2000).minutes==60,"four partial readings retain ETA");
    check(!charge.update(80,std::nullopt,true,false,30000).minutes,"fifth partial clears ETA");
    for(int i=0;i<=10;++i)reading=charge.update(80,5,true,false,32000+i*2000);
    check(charge.update(80,10,true,false,54000).minutes==60,"isolated charging spike is smoothed");
    check(!charge.update(80,std::nullopt,false,false,55000).minutes,"unplug invalidates charging estimate");
    check(!charge.update(80,5,true,false,56000).minutes,"replug starts clean");
    check(charge.update(100,std::nullopt,true,true,58000).flow==BatteryFlow::Outlet,"verified full ends ETA immediately");
    for(int i=0;i<=10;++i)reading=charge.update(80,5,true,false,60000+i*2000);
    for(int i=1;i<=4;++i)
        check(charge.update(-1,5,true,false,80000+i*2000).minutes==60,"four missing SoC retain ETA");
    reading=charge.update(-1,5,true,false,90000);
    check(reading.flow==BatteryFlow::Charging&&!reading.minutes,"fifth missing SoC clears ETA but not current flow");
    for(int i=0;i<=10;++i)reading=charge.update(80,5,true,false,92000+i*2000);
    check(charge.update(-1,5,true,false,131999).minutes==60,"paired ETA remains below 20 seconds");
    reading=charge.update(-1,5,true,false,132000);
    check(reading.flow==BatteryFlow::Charging&&!reading.minutes,"paired ETA expires at 20 seconds despite fresh current");
    auto outlet=battery.update(80,.15,true,false,110'000);
    check(outlet.flow==BatteryFlow::Outlet&&!outlet.minutes,"near-zero power shows the outlet without an estimate");
    outlet=battery.update(80,-.35,true,false,112'000);
    check(outlet.flow==BatteryFlow::Outlet&&!outlet.minutes,"near-zero reversals keep the outlet stable");
    outlet=battery.update(80,.5,true,false,114'000);
    check(outlet.flow==BatteryFlow::Outlet&&!outlet.minutes,"the outlet holds at the neutral boundary");
    outlet=battery.update(80,-.5,true,false,116'000);
    check(outlet.flow==BatteryFlow::Outlet&&!outlet.minutes,"opposite boundary readings do not make the outlet flicker");
    check(battery.update(80,-2,true,false,118'000).flow==BatteryFlow::Discharging,
          "net battery discharge is recognized with the adapter present");
}
static void checkAlbumExif(){
    QTemporaryDir fixture(QDir::current().filePath(".album-exif-XXXXXX"));
    check(fixture.isValid(),"create JPEG details fixture");
    // Big endian, with inline make/orientation/ISO and offset-based text and rationals.
    QByteArray tiff=QByteArray::fromHex("4d4d002a00000008");
    const auto word=[&](quint16 n){char bytes[2];qToBigEndian(n,bytes);tiff.append(bytes,2);};
    const auto number=[&](quint32 n){char bytes[4];qToBigEndian(n,bytes);tiff.append(bytes,4);};
    const auto field=[&](quint16 tag,quint16 type,quint32 count,quint32 value){
        word(tag);word(type);number(count);number(value);
    };
    word(4);
    field(271,2,4,0x504f0000);                         // PO
    field(272,2,7,140);
    field(274,3,1,1u<<16);
    field(34665,4,1,62);
    number(0);
    word(6);
    const int exposureField=tiff.size();
    field(33434,5,1,174);
    field(33437,5,1,182);
    field(34855,3,1,200u<<16);
    field(36867,2,20,147);
    field(36881,2,7,167);
    field(37386,5,1,190);
    number(0);
    check(tiff.size()==140,"build big-endian EXIF directory offsets");
    tiff.append("IQ-260",7);
    tiff.append("2043:07:08 12:34:56",20);
    tiff.append("+05:30",7);
    number(2);number(250);number(56);number(10);number(80);number(1);
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    buffer.open(QIODevice::WriteOnly);
    QImage pixels(1920,1280,QImage::Format_RGB32);
    pixels.fill(Qt::red);
    check(pixels.save(&buffer,"JPEG"),"encode details JPEG");
    const auto write=[&](const QString &name,const QByteArray &data){
        QByteArray encoded=jpeg;
        if(!data.isEmpty()){
            QByteArray app1=QByteArray::fromHex("ffe1");
            char length[2];qToBigEndian(quint16(data.size()+8),length);
            app1.append(length,2);app1.append("Exif\0\0",6);app1.append(data);
            encoded.insert(2,app1);
        }
        QFile file(fixture.filePath(name));
        check(file.open(QIODevice::WriteOnly)&&file.write(encoded)==encoded.size(),"write details JPEG");
    };
    write("capture.jpg",tiff);
    const QString longName=QString(120,'W')+".jpg";
    write(longName,tiff);
    write("plain.jpg",{});
    auto malformed=tiff;
    qToBigEndian(quint32(0xffffffff),malformed.data()+exposureField+8);
    qToBigEndian(quint32(0),malformed.data()+186);
    write("edge.jpg",malformed);
    const auto edge=AlbumCatalog::jpegExif(fixture.filePath("edge.jpg"));
    check(edge.present&&edge.readable&&!edge.fields.join('\n').contains("曝光时间")&&
          !edge.fields.join('\n').contains("光圈")&&edge.fields.contains("焦距  80 mm"),
          "overflowing rational offset and zero denominator skip only malformed fields");
    write("broken.jpg",tiff.left(15));
    const auto broken=AlbumCatalog::jpegExif(fixture.filePath("broken.jpg"));
    check(broken.present&&!broken.readable,"truncated TIFF is detected without reading beyond APP1");
    const std::atomic<bool> cancel{false};
    const auto snapshot=AlbumCatalog::scan(fixture.path(),cancel);
    const auto entry=[&](const QString &name){
        for(const auto &photo:snapshot.photos)if(photo.jpeg==fixture.filePath(name))return photo;
        throw std::runtime_error("missing details JPEG in the catalog");
    };
    const auto capture=entry("capture.jpg"),plain=entry("plain.jpg");
    AlbumPhoto viewer(nullptr);
    viewer.resize(800,480);viewer.show();viewer.open(capture);
    auto *label=viewer.findChild<QLabel *>("albumPhotoInfo");
    auto *sheet=viewer.findChild<QWidget *>("albumDetailsSheet");
    auto *details=viewer.findChild<QPushButton *>("albumDetails");
    auto *close=viewer.findChild<QPushButton *>("albumDetailsClose");
    checkEventually([&]{return label->text().contains("JPEG EXIF");},"real fitted JPEG retains EXIF");
    const auto text=label->text();
    for(const auto &value:QStringList{"capture.jpg","1920 × 1280","JPEG EXIF","制造商  PO","型号  IQ-260",
            "2043-07-08 12:34:56 +05:30","ISO  200","1/125 s","f/5.6","80 mm","方向  1"})
        check(text.contains(value),qPrintable("details contain "+value));
    check(!sheet->isVisible()&&!details->isVisible()&&!viewer.findChild<QPushButton *>("albumPixel"),
          "playback starts with hidden chrome and no scale button");
    const QPoint sample(48,viewer.height()/2);
    const auto photo=snapshotPixel(viewer.grab().toImage(),sample);
    touchTap(&viewer,viewer.rect().center());
    touchTap(&viewer,details->geometry().center());
    checkEventually([&]{return sheet->isVisible()&&sheet->geometry().right()==viewer.width()-1;},"EXIF drawer reached its visible endpoint");
    const auto overlay=viewer.grab().toImage();
    const auto dimmed=snapshotPixel(overlay,sample),panel=snapshotPixel(overlay,{viewer.width()-10,viewer.height()-10});
    check(sheet->isVisible()&&photo.red()>240&&dimmed.red()>130&&dimmed.red()<photo.red()&&
           panel==AlbumTheme{false}.panel(),"Qt screenshot contains dimmed photo beside the overlaid details sheet");
    viewer.open(plain,nullptr,1);
    check(label->text()==text&&sheet->isVisible(),"pending navigation leaves the displayed JPEG EXIF on the sheet");
    checkEventually([&]{return viewer.displayedId()==plain.id()&&label->text().contains("无 JPEG EXIF");},
                    "details update to the newly displayed JPEG without EXIF");
    check(label->text().contains("plain.jpg")&&!label->text().contains("IQ-260"),"old EXIF never follows a new file");
    albumKey(&viewer,Qt::Key_Escape);
    checkEventually([&]{return !sheet->isVisible()&&details->isVisible();},"Escape closes the sheet before leaving playback");
    viewer.resize(320,600);
    touchTap(&viewer,details->geometry().center());
    check(sheet->isVisible()&&sheet->width()<viewer.width()&&close->isVisibleTo(sheet)&&
          close->height()*viewer.devicePixelRatioF()>=138,"narrow portrait keeps photo visible and a large close target");
    touchTap(close,close->rect().center());
    checkEventually([&]{return !sheet->isVisible();},"touching Close dismisses the sheet");

    const qreal dpr=viewer.devicePixelRatioF();
    viewer.resize(qRound(1920/dpr),qRound(1080/dpr));
    auto *title=sheet->findChild<QLabel *>("albumDetailsTitle");
    auto *back=viewer.findChild<QPushButton *>("albumBack");
    const auto fontPixels=[dpr](QWidget *widget){return widget->font().pixelSize()*dpr;};
    const auto atTarget=[&](QWidget *widget,int target){return qAbs(fontPixels(widget)-target)<=dpr/2;};
    qInfo("Album at 1920x1080, DPR %.2f: body %.1f px, title %.1f px, back/details/close %.1f/%.1f/%.1f px",
          dpr,fontPixels(label),fontPixels(title),fontPixels(back),fontPixels(details),fontPixels(close));
    check(atTarget(label,33)&&atTarget(title,40),
          "board details body and title reach their physical font sizes");
    for(auto *button:{back,details,close})
        check(atTarget(button,34),"board chrome reaches its physical font size");

    viewer.resize(320,220);
    viewer.open(entry(longName));
    checkEventually([&]{return label->text().startsWith(longName+"\n");},"long filename is preserved in details");
    touchTap(&viewer,viewer.rect().center());
    touchTap(&viewer,details->geometry().center());
    auto *scroll=sheet->findChild<QScrollArea *>();
    checkEventually([&]{
        return sheet->isVisible()&&scroll->verticalScrollBar()->maximum()>0;
    },"short metadata viewport has a vertical scroll range");
    check(title->fontMetrics().horizontalAdvance(title->text())<=title->width()&&
          close->fontMetrics().horizontalAdvance(close->text())+close->iconSize().width()<close->width(),
          "details title and close control fit in the narrow heading");
    const int wrappedHeight=label->heightForWidth(scroll->viewport()->width());
    check(wrappedHeight>label->heightForWidth(4096)&&label->height()>=wrappedHeight&&
          scroll->horizontalScrollBar()->maximum()==0&&
          scroll->verticalScrollBarPolicy()==Qt::ScrollBarAlwaysOff,
          "long metadata wraps in the viewport and scrolls without visible indicators");
    QScroller::scroller(scroll->viewport())->scrollTo(QPointF(0,scroll->verticalScrollBar()->maximum()),0);
    checkEventually([&]{
        return scroll->verticalScrollBar()->value()==scroll->verticalScrollBar()->maximum();
    },"metadata scroller reaches the end of the wrapped text");
}
static void checkAlbum(){
    QTemporaryDir fixture(QDir::current().filePath(".album-fixture-XXXXXX"));
    check(fixture.isValid(),"create isolated album fixture");
    const auto jpeg=fixture.filePath("orientation-6.jpg");
    const QByteArray exif=QByteArray::fromHex(
        "45786966000049492a0008000000020012010300010000000600000069870400010000002600000000000000"
        "010003900200140000003800000000000000")+QByteArray("2040:02:08 14:15:16\0",20);
    QByteArray encoded;
    QBuffer buffer(&encoded);
    buffer.open(QIODevice::WriteOnly);
    QImage landscape(300,200,QImage::Format_RGB32);
    landscape.fill(Qt::red);
    {QPainter painter(&landscape);painter.fillRect(280,0,20,200,Qt::green);}
    check(landscape.save(&buffer,"JPEG"),"encode EXIF fixture");
    QByteArray app1=QByteArray::fromHex("ffe100");
    app1.append(char(exif.size()+2));app1.append(exif);
    encoded.insert(2,app1);
    QFile file(jpeg);
    check(file.open(QIODevice::WriteOnly)&&file.write(encoded)==encoded.size(),"write EXIF fixture");
    file.close();
    const std::atomic<bool> cancel{false};
    const auto first=AlbumCatalog::scan(fixture.path(),cancel);
    check(first.photos.size()==1&&first.photos[0].date.date()==QDate(2040,2,8)&&
          first.photos[0].dimensions==QSize(200,300),"JPEG EXIF date and orientation precede filesystem date and geometry");
    const auto rotated=AlbumCatalog::decode(first.photos[0],QSize(100,90));
    check(rotated.pixels.size()==QSize(60,90)&&rotated.sourceSize==QSize(200,300)&&
          rotated.pixels.pixelColor(30,2).red()>220&&rotated.pixels.pixelColor(30,87).green()>220,
           "oriented scaled JPEG keeps both subject boundaries");
    check(rotated.exif.fields.contains("方向  6")&&rotated.exif.fields.contains("拍摄时间  2040-02-08 14:15:16"),
          "little-endian EXIF is carried by the oriented preview");
    check(file.open(QIODevice::Append)&&file.write("version",7)==7,"change the file version");
    file.close();
    const auto second=AlbumCatalog::scan(fixture.path(),cancel,first);
    check(second.photos.size()==1&&second.photos[0].id()==first.photos[0].id()&&
          second.photos[0].key()!=first.photos[0].key()&&AlbumCatalog::decode(first.photos[0],QSize(100,100)).pixels.isNull(),
          "stale version cannot decode under an old cache key");
    const auto anotherVolume=AlbumCatalog::scan(fixture.path(),cancel,second,"another-volume");
    check(anotherVolume.photos[0].key()!=second.photos[0].key(),"logical volumes have distinct cache keys");
    check(file.remove()&&AlbumCatalog::scan(fixture.path(),cancel,second).photos.isEmpty(),"deleted files leave the index");
    check(AlbumCatalog::scan(fixture.filePath("missing"),cancel,second).stamp.isEmpty(),"missing volume returns no cached snapshot");

    QList<AlbumCatalog::Photo> entries;
    const QVector<QSize> shapes{{300,200},{200,300},{200,200},{10,1000},{300,200},{2000,100},{200,300},{200,200},{200,300}};
    for(int i=0;i<shapes.size();++i){
        AlbumCatalog::Photo photo;
        photo.jpeg=fixture.filePath(QString("frame-%1.jpg").arg(i));
        photo.jpegVersion.path=photo.jpeg;
        photo.dimensions=shapes[i];
        photo.date=QDateTime(i<7?QDate(2040,2,8):i==7?QDate(2040,2,5):QDate(2039,7,1),QTime(12,0));
        entries.append(photo);
    }
    AlbumGridModel model;
    AlbumGridView view(&model,nullptr);
    view.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view.resize(1202,677);
    view.show();
    QApplication::processEvents();
    model.setPhotos(entries,view.viewport()->size());
    view.doItemsLayout();
    const auto item=[&](int i){return model.itemForId(entries[i].id());};
    check(model.rows().size()==8&&model.months().size()==2&&model.index(0).data().toString()=="2040年2月8日",
          "day headers are independent of the sparse month timeline");
    for(int i=0;i<5;++i){
        const auto frame=model.frame(item(i));
        check(model.lineFor(item(i))==model.lineFor(item(0))&&qAbs(frame.height()-model.frame(item(0)).height())<.01&&
              qAbs(frame.width()/frame.height()-shapes[i].width()/qreal(shapes[i].height()))<.001,
              "justified landscape, portrait and square images share height without cropping");
    }
    const auto tall=view.visualRect(model.index(item(3)));
    check(tall.width()>=96&&view.indexAt(tall.topLeft()+QPoint(3,10)).row()==item(3),"ultra-tall photo keeps a wide touch target");
    check(qAbs(model.frame(item(4)).right()-view.viewport()->width())<.1&&model.frame(item(5)).left()==0&&
          model.lineFor(item(5))!=model.lineFor(item(6))&&model.frame(item(6)).left()==0&&
          model.frame(item(6)).right()<view.viewport()->width()/2,"full row, dedicated panorama and unstretched ragged final row");
    view.setCurrentIndex(model.index(item(0)));
    QKeyEvent right(QEvent::KeyPress,Qt::Key_Right,Qt::NoModifier);
    QApplication::sendEvent(&view,&right);
    check(view.currentIndex().row()==item(1),"grid keyboard navigation follows photo indices");
    int opened=-1;
    QObject::connect(&view,&QListView::clicked,&view,[&](const QModelIndex &index){opened=index.row();});
    QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
    QApplication::sendEvent(&view,&enter);
    check(opened==item(1),"keyboard activates the focused photo");
    const auto anchor=model.anchor(model.hitRect(item(5)).top()+23);
    view.resize(702,1002);
    QApplication::processEvents();
    model.resize(view.viewport()->size());
    view.restore(anchor);
    check(view.visualRect(model.index(item(5))).top()==-23,"rotation keeps the same photo and pixel offset");
    auto remaining=entries;
    remaining.removeAt(5);
    model.setPhotos(remaining,view.viewport()->size());
    view.restore(anchor);
    check(model.resolve(anchor)==item(6),"deleting the anchor falls forward to its nearest neighbor");
    view.scrollTo(model.index(model.months().last().row),QAbstractItemView::PositionAtTop);
    check(view.visualRect(model.index(model.months().last().row)).top()==0,"one-row oldest month can reach the top");

    struct DecodeGate {
        QSemaphore waiting,release,nextWaiting,nextRelease;
        std::atomic<bool> returned{false};
        std::atomic<int> first{0},unbounded{0},failures{0};
    };
    auto gate=std::make_shared<DecodeGate>();
    const auto blocked=entries[0].id(),next=entries[1].id(),bad=entries[2].id();
    const auto makeImage=[](QColor color,QSize size){
        QImage pixels(size,QImage::Format_RGB32);pixels.fill(color);
        return AlbumCatalog::Image{pixels,QSize(2304,1296),false};
    };
    AlbumPhoto viewer(nullptr,[=](const AlbumCatalog::Photo &entry,QSize limit){
        if(limit.isEmpty())++gate->unbounded;
        if(entry.id()==blocked&&++gate->first==1){
            gate->waiting.release();
            gate->release.tryAcquire(1,5000);
            gate->returned=true;
            return makeImage(Qt::green,AlbumCatalog::scaledSize({2304,1296},limit));
        }
        if(entry.id()==next){
            gate->nextWaiting.release();
            gate->nextRelease.tryAcquire(1,5000);
        }
        if(entry.id()==bad){++gate->failures;return AlbumCatalog::Image{};}
        return makeImage(entry.id()==next?Qt::blue:Qt::red,AlbumCatalog::scaledSize({2304,1296},limit));
    });
    viewer.resize(960,540);viewer.show();
    QApplication::processEvents();
    auto *back=viewer.findChild<QPushButton *>("albumBack");
    auto *details=viewer.findChild<QPushButton *>("albumDetails");
    auto *info=viewer.findChild<QLabel *>("albumPhotoInfo");
    auto *retry=viewer.findChild<QPushButton *>("albumRetry");
    const auto thumbnail=makeImage(Qt::red,{96,54});
    viewer.open(entries[0],&thumbnail);
    check(gate->waiting.tryAcquire(1,2000)&&viewer.displayedId()==blocked&&!back->isVisible(),
          "cached thumbnail is an immediate first frame with hidden controls");
    const QPoint center=viewer.rect().center();
    int direction=0;
    viewer.adjacent=[&](int delta){
        direction=delta;
        viewer.open(entries[delta>0?1:0],delta>0?nullptr:&thumbnail,delta);
    };
    touchTap(&viewer,center);
    check(back->isVisible()&&details->isVisible()&&back->height()*viewer.devicePixelRatioF()>=138&&
          viewer.childAt(back->geometry().center())==back,"back and details controls are touch-sized and above the pixels");
    const auto backGeometry=back->geometry(),detailsGeometry=details->geometry();
    const auto old=viewer.grab().toImage();
    // Start in the center of the scrim: only the two buttons should receive input.
    const QPoint from(center.x(),back->height()/2),to=from-QPoint(150,0);
    check(viewer.childAt(from)==nullptr,"center of scrim has no input-catching widget");
    sendTouch(&viewer,QEvent::TouchBegin,from);
    sendTouch(&viewer,QEvent::TouchUpdate,to);
    sendTouch(&viewer,QEvent::TouchEnd,to);
    check(direction==1&&gate->nextWaiting.tryAcquire(1,2000),"a left swipe requests the next photo");
    wait(60);
    check(viewer.grab().toImage()==old&&viewer.displayedId()==blocked&&info->text().contains("frame-0"),
          "delayed adjacent decode keeps the old pixels, chrome and metadata");
    gate->nextRelease.release();
    const auto split=[&](QColor left,QColor right){
        const auto shot=viewer.grab().toImage();
        const int y=shot.height()/2;
        if(shot.pixelColor(0,y)!=left||shot.pixelColor(shot.width()-1,y)!=right)return false;
        bool reachedRight=false;
        for(int x=0;x<shot.width();++x){
            const auto pixel=shot.pixelColor(x,y);
            if(pixel==right)reachedRight=true;
            else check(pixel==left&&!reachedRight,"moving page edges meet without a gap, flash or overlap");
        }
        return true;
    };
    checkEventually([&]{return split(Qt::red,Qt::blue);},"left swipe moves old red left and reveals blue from the right",1000);
    check(viewer.displayedId()==blocked&&info->text().contains("frame-0")&&
          back->geometry()==backGeometry&&details->geometry()==detailsGeometry,"chrome and details stay still during the slide");
    // Reverse before the first transition finishes. Its direction is independent
    // of the new target and the old worker still running behind it.
    albumKey(&viewer,Qt::Key_Left);
    check(direction==-1&&viewer.targetId()==blocked&&split(Qt::red,Qt::blue),"rapid reversal does not flip the in-flight slide");
    checkEventually([&]{return viewer.displayedId()==next;},"first slide settles while the stale upgrade is blocked");
    checkEventually([&]{return split(Qt::red,Qt::blue);},"reverse slide reveals red from the left",1000);
    checkEventually([&]{return viewer.displayedId()==blocked;},"latest request wins after rapid navigation");
    gate->release.release();
    checkEventually([&]{return gate->returned.load()&&gate->first==2;},"the stale upgrade returns after the latest request");
    wait(50);
    check(gate->unbounded==0&&snapshotPixel(viewer.grab().toImage(),center)==Qt::red,
          "stale green pixels cannot replace the latest fitted frame");
    bool wentBack=false;
    viewer.back=[&]{wentBack=true;};
    touchTap(&viewer,back->geometry().center());
    check(wentBack,"the floating back control receives input");
    viewer.open(entries[2],nullptr,1);
    checkEventually([&]{return retry->isVisible();},"bad candidate shows a recoverable state");
    check(viewer.displayedId()==blocked&&info->text().contains("frame-0")&&
          snapshotPixel(viewer.grab().toImage(),center)==Qt::red,"failure retains the previous frame and matching metadata");
    touchTap(&viewer,retry->geometry().center());
    checkEventually([&]{return retry->isVisible()&&gate->failures==2;},"bad candidate can be retried");
}
static void checkAlbumFitUpgrade(){
    AlbumCatalog::Photo entry;
    entry.jpeg=entry.jpegVersion.path="/test/fit-retry.jpg";
    entry.raw=entry.rawVersion.path="/test/fit-retry.iiq";
    const QSize original(2400,1600),previewSize(120,80);
    const auto makeImage=[](QSize pixels,QSize source,QColor color,bool embedded=false){
        QImage image(pixels,QImage::Format_RGB32);
        image.fill(color);
        AlbumCatalog::Image result{image,source,embedded};
        if(!embedded){
            result.exif.present=result.exif.readable=true;
            result.exif.fields.append("ISO  200");
        }
        return result;
    };
    const auto cached=makeImage(previewSize,original,Qt::blue);
    for(const auto &failedFit:{AlbumCatalog::Image{},makeImage(previewSize,original,Qt::red),
                               makeImage(previewSize,previewSize,Qt::red,true)}){
        struct Calls {std::atomic<int> count{0};QSemaphore waiting,release;QSize limit;};
        const auto calls=std::make_shared<Calls>();
        AlbumPhoto viewer(nullptr,[=](const AlbumCatalog::Photo &,QSize limit){
            if(++calls->count==1){
                calls->limit=limit;
                calls->waiting.release();
                calls->release.tryAcquire(1,5000);
                return failedFit;
            }
            return makeImage(AlbumCatalog::scaledSize(original,limit),original,Qt::green);
        });
        viewer.resize(600,400);viewer.show();viewer.open(entry,&cached);
        auto *info=viewer.findChild<QLabel *>("albumPhotoInfo");
        auto *retry=viewer.findChild<QPushButton *>("albumRetry");
        const auto center=viewer.rect().center();
        check(calls->waiting.tryAcquire(1,2000)&&calls->limit==viewer.size()*viewer.devicePixelRatioF(),
              "cache upgrade requests display pixels, bounded by the viewport");
        const auto text=info->text();
        check(text.contains("2400 × 1600")&&text.contains("ISO  200")&&text.contains("fit-retry.jpg")&&
              snapshotPixel(viewer.grab().toImage(),center)==Qt::blue,"cache paints immediately with true dimensions and EXIF");
        calls->release.release();
        checkEventually([&]{return retry->isVisible();},"failed cache upgrade offers a fitted retry");
        check(info->text()==text&&snapshotPixel(viewer.grab().toImage(),center)==Qt::blue,
              "empty, undersized and IIQ fallback results retain the cached JPEG and its metadata");
        albumKey(&viewer,Qt::Key_1);
        wait(50);
        check(calls->count==1,"no automatic retry or full-size decode follows");
        retry->click();
        checkEventually([&]{return snapshotPixel(viewer.grab().toImage(),center)==Qt::green;},
                        "explicit retry displays the successful viewport-sized upgrade");
        check(calls->count==2&&!retry->isVisible()&&info->text()==text,"fitted upgrade retains the original details");
    }
}
static void checkAlbumFit(){
    const QSize viewport(360,440);
    QTemporaryDir fixture(QDir::current().filePath(".album-fit-XXXXXX"));
    check(fixture.isValid(),"create fitted photo fixtures");
    for(const auto size:{QSize(1400,700),QSize(700,1400),QSize(80,40)}){
        QImage photo(size,QImage::Format_RGB32);
        photo.fill(Qt::white);
        const int w=size.width()/8,h=size.height()/8;
        QPainter p(&photo);
        p.fillRect(0,0,w,h,Qt::red);
        p.fillRect(size.width()-w,0,w,h,Qt::green);
        p.fillRect(0,size.height()-h,w,h,Qt::blue);
        p.fillRect(size.width()-w,size.height()-h,w,h,Qt::yellow);
        p.fillRect(0,size.height()/2-h/2,size.width(),h,Qt::magenta);
        p.end();
        check(photo.save(fixture.filePath(QString("%1.jpg").arg(size.width())),"JPEG",100),"write patterned JPEG");
    }
    std::atomic<bool> cancel{false};
    const auto photos=AlbumCatalog::scan(fixture.path(),cancel).photos;
    const auto calls=std::make_shared<std::atomic<int>>(0);
    AlbumPhoto viewer(nullptr,[calls](const AlbumCatalog::Photo &entry,QSize limit){
        ++*calls;
        if(limit.isEmpty())return AlbumCatalog::Image{};
        return AlbumCatalog::decode(entry,limit);
    });
    viewer.resize(viewport);viewer.show();
    check(photos.size()==3,"all fitted fixtures indexed");
    for(const auto &entry:photos){
        viewer.open(entry);
        checkEventually([&]{return viewer.displayedId()==entry.id();},"bounded JPEG is presented");
        const auto shot=viewer.grab().toImage();
        const auto fit=entry.dimensions.scaled(viewport,Qt::KeepAspectRatio);
        const auto topLeft=QPoint((viewport.width()-fit.width())/2,(viewport.height()-fit.height())/2);
        const auto sample=[&](int x,int y){return snapshotPixel(shot,topLeft+QPoint(x,y));};
        const auto near=[](QColor a,QColor b){
            return qAbs(a.red()-b.red())+qAbs(a.green()-b.green())+qAbs(a.blue()-b.blue())<25;
        };
        const int x=fit.width()/16,y=fit.height()/16;
        check(near(sample(x,y),Qt::red)&&near(sample(fit.width()-x,y),Qt::green)&&
              near(sample(x,fit.height()-y),Qt::blue)&&near(sample(fit.width()-x,fit.height()-y),Qt::yellow)&&
              near(sample(2,fit.height()/2),Qt::magenta)&&near(sample(fit.width()-3,fit.height()/2),Qt::magenta),
              "all four corners and both ends of the stripe survive fit");
        const bool portrait=fit.height()==viewport.height();
        check(snapshotPixel(shot,portrait?QPoint(2,220):QPoint(180,2))==Qt::black&&
              snapshotPixel(shot,portrait?QPoint(357,220):QPoint(180,437))==Qt::black,
              "centered fitted portraits and landscapes have true black bars on both sides");
    }
    wait(50);
    check(*calls==3,"direct playback uses one bounded decode per photo");
    const auto shot=viewer.grab().toImage();
    const QPoint center=viewer.rect().center();
    QWheelEvent wheel(center,viewer.mapToGlobal(center),{},QPoint(0,480),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
    QApplication::sendEvent(&viewer,&wheel);
    albumKey(&viewer,Qt::Key_1);
    check(viewer.grab().toImage()==shot,"wheel and former scale key cannot zoom");
    int swipes=0;
    viewer.adjacent=[&](int direction){swipes+=direction;};
    sendTouch(&viewer,QEvent::TouchBegin,center);
    sendTouch(&viewer,QEvent::TouchEnd,center-QPoint(100,0));
    check(swipes==1&&viewer.grab().toImage()==shot,"horizontal release navigates without translating the photo");
    albumKey(&viewer,Qt::Key_Left);
    check(swipes==0,"plain arrow key navigates to the previous photo");
    sendTouch(&viewer,QEvent::TouchBegin,center);
    sendTouch(&viewer,QEvent::TouchUpdate,center-QPoint(0,80));
    sendTouch(&viewer,QEvent::TouchEnd,center-QPoint(0,80));
    check(viewer.grab().toImage()==shot&&swipes==0,"vertical gestures leave the fitted frame in place");
    albumKey(&viewer,Qt::Key_Up);
    check(viewer.grab().toImage()==shot,"Up leaves the fitted photo in place");
    const auto one=center-QPoint(40,0),two=center+QPoint(40,0);
    sendTouch(&viewer,QEvent::TouchBegin,one);
    sendTouchPoints(&viewer,QEvent::TouchUpdate,{one,two});
    sendTouchPoints(&viewer,QEvent::TouchUpdate,{one-QPoint(70,0),two+QPoint(70,0)});
    sendTouch(&viewer,QEvent::TouchUpdate,two-QPoint(100,0));
    sendTouch(&viewer,QEvent::TouchEnd,two-QPoint(100,0));
    check(viewer.grab().toImage()!=shot&&swipes==0&&
          !viewer.findChild<QPushButton *>("albumBack")->isVisible(),
           "pinch changes the view without navigating or toggling controls");
    touchTap(&viewer,center);
    albumKey(&viewer,Qt::Key_Left,Qt::ShiftModifier);
    check(viewer.grab().toImage()==shot&&swipes==0,"Shift+Left cannot pan or change photos");
}
static void checkAlbumSourceControl(){
    QWidget host;
    int selected=0,changes=0;
    CapsuleSegments *source=nullptr;
    source=new CapsuleSegments({"机内存储","SD 卡"},0,[&](int index){
        selected=index;
        ++changes;
        source->reflect(index);
    },&host);
    host.resize(320,220);
    source->setGeometry(20,20,280,145);
    host.show();
    const QPoint left(3,source->height()-3),right(source->width()-3,source->height()-3);
    check(host.childAt(source->mapTo(&host,left))==source&&host.childAt(source->mapTo(&host,right))==source,
          "both halves accept input out to the control edges");
    touchTap(source,right);
    check(selected==1&&changes==1,"right half selects SD");
    touchTap(source,left);
    check(selected==0&&changes==2,"left half selects internal storage");
    sendTouch(source,QEvent::TouchBegin,left);
    sendTouch(source,QEvent::TouchUpdate,right);
    sendTouchPoints(source,QEvent::TouchCancel,{});
    sendTouch(source,QEvent::TouchEnd,right);
    check(selected==0&&changes==2,"cancel rolls the drag back without selecting");
    sendTouch(source,QEvent::TouchBegin,left);
    sendTouch(source,QEvent::TouchUpdate,left-QPoint(0,60));
    sendTouch(source,QEvent::TouchEnd,right);
    check(selected==0&&changes==2,"vertical drag cannot change source even on release in the other half");
    sendTouch(source,QEvent::TouchBegin,left);
    sendTouch(source,QEvent::TouchUpdate,right);
    sendTouch(source,QEvent::TouchEnd,right);
    check(selected==1&&changes==3,"horizontal drag commits once on release");
    sendTouch(source,QEvent::TouchBegin,left);
    sendTouch(source,QEvent::TouchEnd,{left.x(),source->height()+1});
    check(selected==1&&changes==3,"release outside the control does not select");
}
static void checkAlbumMountId(){
    QByteArray table=
        "20 1 8:1 / / rw - ext4 /dev/root rw\n"
        "45 20 8:2 / /media/My\\040Card rw - ext4 /dev/card rw\n"
        "46 45 8:2 /sub /media/My\\040Card/a\\134040\\011b\\012c rw - ext4 /dev/card rw\n";
    QBuffer mountinfo(&table);
    mountinfo.open(QIODevice::ReadOnly);
    const auto id=[&](const QByteArray &path){mountinfo.seek(0);return AlbumCatalog::mountId(mountinfo,path);};
    check(id("/media/My Card/a\\040\tb\nc/photo")=="46"&&id("/media/My Card/photo")=="45"&&
          id("/media/My Cardboard/photo")=="20","mountinfo uses the deepest component match with escaped paths");
    table.replace("45 20","51 20");
    check(id("/media/My Card/photo")=="51","a remount at the same path changes the mount ID");
    table.replace("46 45","46 51");
    table.append("60 51 8:2 / /media/My\\040Card rw - ext4 /dev/card rw\n");
    check(id("/media/My Card/a\\040\tb\nc/photo")=="60","an overmount hides the old branch and its nested mounts");
}
static void checkIiqAlbum(){
    QTemporaryDir fixture(QDir::current().filePath(".album-iiq-XXXXXX"));
    const auto path=fixture.filePath("LightPhase.IIQ");
    const QByteArray captured("2040:02:08 14:15:16\0",20);
    QByteArray raw("II*\0",4);
    const auto word=[&](quint16 value){const auto le=qToLittleEndian(value);raw.append(reinterpret_cast<const char *>(&le),2);};
    const auto dword=[&](quint32 value){const auto le=qToLittleEndian(value);raw.append(reinterpret_cast<const char *>(&le),4);};
    const auto field=[&](quint16 tag,quint16 type,quint32 count,quint32 value){
        word(tag);word(type);dword(count);dword(value);
    };
    constexpr quint32 pixels=545*409*3,exif=8+2+10*12+4,date=exif+2+3*12+4,preview=date+20;
    dword(8);word(10);
    field(256,3,1,545);field(257,3,1,409);field(259,3,1,1);
    field(262,3,1,2);field(273,4,1,preview);field(274,3,1,1);field(277,3,1,3);
    field(279,4,1,pixels);field(284,3,1,1);field(34665,4,1,exif);dword(0);
    word(3);field(36867,2,20,date);field(40962,3,1,3056);field(40963,3,1,2032);dword(0);
    raw.append(captured);
    check(raw.size()==preview,"synthetic IIQ TIFF offsets");
    raw.append(QByteArray(pixels,char(65)));
    QFile file(path);
    check(file.open(QIODevice::WriteOnly)&&file.write(raw)==raw.size(),"write synthetic IIQ");
    file.close();
    check(PhotoOutput::captureTime(path).date()==QDate(2040,2,8),"IIQ capture date comes from the original EXIF");
    const auto fitted=PhotoOutput::albumImage({},path,QSize(512,512));
    check(!fitted.isNull()&&qAbs(double(fitted.width())/fitted.height()-3056./2032)<.01&&
          PhotoOutput::embedded(path).size()==QSize(545,409),"gallery extracts the LightPhase frame from the IIQ preview canvas");
    raw[8+2+5*12+8]=6; // TIFF orientation of the same frame, stored sideways.
    check(file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.write(raw)==raw.size(),"write rotated IIQ");
    file.close();
    const auto portrait=PhotoOutput::albumImage({},path,QSize(512,512));
    check(portrait.size()==fitted.size().transposed(),"gallery applies the IIQ orientation tag");
    const std::atomic<bool> cancel{false};
    const auto rawOnly=AlbumCatalog::scan(fixture.path(),cancel);
    check(rawOnly.photos.size()==1,"index the synthetic IIQ");
    const auto embedded=AlbumCatalog::decode(rawOnly.photos.first(),{});
    check(embedded.embedded&&embedded.sourceSize==rawOnly.photos.first().dimensions&&
          embedded.sourceSize==embedded.pixels.size()&&embedded.sourceSize==PhotoOutput::embedded(path,true).size(),
          "IIQ decoding reports its oriented embedded frame size");
    const auto pairedJpeg=fixture.filePath("LightPhase.jpg");
    check(portrait.save(pairedJpeg),"write a developed JPEG with the same stem");
    const auto pair=AlbumCatalog::scan(fixture.path(),cancel,rawOnly);
    check(pair.photos.size()==1&&pair.photos.first().jpeg==pairedJpeg&&pair.photos.first().raw==path&&
          pair.photos.first().date.date()==QDate(2040,2,8)&&pair.photos.first().id()==rawOnly.photos.first().id(),
          "JPEG and IIQ share one identity and the original capture date");
    const auto developed=AlbumCatalog::decode(pair.photos.first(),QSize(200,200));
    check(!developed.pixels.isNull()&&!developed.embedded,"JPEG takes precedence over the embedded preview");
}
static void checkAlbumMetadataTheme(QWidget *root,AlbumPhoto *album){
    QCheckBox *lightToggle=nullptr;
    for(auto *candidate:root->findChildren<QCheckBox *>())
        if(candidate->accessibleName()=="浅色界面")lightToggle=candidate;
    check(lightToggle,"find the Shell appearance switch");

    auto *sheet=album->findChild<QWidget *>("albumDetailsSheet");
    auto *label=sheet->findChild<QLabel *>("albumPhotoInfo");
    auto *title=sheet->findChild<QLabel *>("albumDetailsTitle");
    auto *viewport=sheet->findChild<QScrollArea *>()->viewport();
    albumKey(album,Qt::Key_I);
    QApplication::processEvents();
    checkEventually([&]{return sheet->isVisible()&&sheet->geometry().right()==album->width()-1&&!label->text().isEmpty();},"open the real Shell metadata sheet");

    // QScrollArea normally stretches the label; expose the viewport below it as well.
    const int maxHeight=label->maximumHeight();
    label->setMaximumHeight(label->heightForWidth(viewport->width()));
    auto nativePalette=label->palette();
    nativePalette.setColor(label->backgroundRole(),QColor("#efefef"));
    label->setPalette(nativePalette);
    for(bool light:{false,true,false}){
        if(lightToggle->isChecked()!=light)lightToggle->click();
        QApplication::processEvents();
        check(root->property("lightTheme").toBool()==light,"Shell applies the appearance switch");

        // Keep the scroll widget's native autofill even on styles that suppress it.
        label->setAutoFillBackground(true);
        const AlbumTheme theme{light};
        const auto shot=album->grab().toImage();
        const QPoint padding(label->width()/2,label->contentsMargins().top()/2);
        check(snapshotPixel(shot,label->mapTo(album,padding))==theme.panel(),
              light?"light metadata body paints the panel color":"dark metadata body paints the panel color");
        const QPoint unused(20,viewport->height()-12);
        check(unused.y()>label->geometry().bottom()&&
              snapshotPixel(shot,viewport->mapTo(album,unused))==theme.panel(),
              light?"unused light viewport paints the panel color":"unused dark viewport paints the panel color");

        const auto ink=theme.ink();
        const auto hasInk=[&](QWidget *widget,QRect area){
            area.translate(widget->mapTo(album,QPoint()));
            for(int y=area.top();y<=area.bottom();++y)
                for(int x=area.left();x<=area.right();++x){
                    const auto pixel=snapshotPixel(shot,{x,y});
                    if(qAbs(pixel.red()-ink.red())<24&&qAbs(pixel.green()-ink.green())<24&&
                       qAbs(pixel.blue()-ink.blue())<24)return true;
                }
            return false;
        };
        auto filename=label->contentsRect();
        filename.setHeight(label->fontMetrics().height());
        check(hasInk(label,filename),light?"light metadata renders dark ink":"dark metadata renders light ink");
        check(hasInk(title,title->contentsRect()),"details title renders the current theme's ink");
        check(snapshotPixel(shot,{20,album->height()-24})==Qt::black,"photo bars stay black in both themes");
    }
    label->setMaximumHeight(maxHeight);
    albumKey(album,Qt::Key_Escape);
}
static void checkWindowAlbumTouch(QWidget *root,AlbumPhoto *album,QListView *list,const QRect &cell){
    auto *device=QTest::createTouchDevice();
    auto *window=root->windowHandle();
    auto touch=smokeTouch(window,device);
    const auto tap=[&](QPoint p){touch.press(0,p).commit();touch.release(0,p).commit();};
    tap(list->viewport()->mapTo(root,cell.center()));
    checkEventually([&]{return album->isVisible()&&!album->displayedId().isEmpty();},
                    "a window touchscreen tap opens the real grid item");
    auto *back=album->findChild<QPushButton *>("albumBack");
    auto *details=album->findChild<QPushButton *>("albumDetails");
    auto *sheet=album->findChild<QWidget *>("albumDetailsSheet");
    const auto id=album->displayedId();
    const auto center=QRect(QPoint(),album->size()).center();
    const auto point=[&](QPoint p){return album->mapTo(root,p);};
    const auto c=point(center);
    const auto shot=[&]{
        QApplication::processEvents();
        auto *layer=album->findChild<QOpenGLWidget *>("albumGlLayer");
        if(layer&&layer->isVisible()&&album->property("albumRenderBackend")=="hardware-opengl"){
            auto pixels=layer->grabFramebuffer();
            pixels.setDevicePixelRatio(layer->devicePixelRatioF());
            return pixels;
        }
        return album->grab().toImage();
    };
    const auto fitted=shot();
    const auto bar=QPoint(center.x(),album->height()-10);
    check(snapshotPixel(fitted,bar)==Qt::black&&!back->isVisible(),"real entry starts fitted with black bars");
    check(snapshotPixel(fitted,center-QPoint(100,180)).red()>170&&
          snapshotPixel(fitted,center-QPoint(100,-180)).blue()>170,"fitted texture has the correct vertical orientation");
    const auto backend=album->property("albumRenderBackend").toString();
    auto *layer=album->findChild<QOpenGLWidget *>("albumGlLayer");
    const bool hardware=backend=="hardware-opengl";
    check(hardware==qEnvironmentVariableIsSet("PHASEONE_EXPECT_ALBUM_GL"),"expected backend is actually in use");
    const int uploads=hardware?layer->property("textureUploads").toInt():0;
    if(hardware)check(uploads>=1&&!layer->property("renderer").toString().isEmpty(),"real driver and texture upload recorded");

    // A move that could have become a swipe is superseded by the late finger.
    touch.press(0,c-QPoint(220,0)).commit();
    touch.move(0,c-QPoint(80,0)).commit();
    touch.stationary(0).press(1,c+QPoint(80,0)).commit();
    touch.move(0,c-QPoint(190,-80)).move(1,c+QPoint(290,80)).commit();
    auto enlarged=shot();
    check(snapshotPixel(enlarged,bar)!=Qt::black&&album->targetId()==id&&!back->isVisible(),
          "late two-finger pinch zooms about its moving midpoint without swiping or revealing chrome");
    const auto anchorSample=QPoint(center.x()+50,center.y()+48);
    check(snapshotPixel(enlarged,anchorSample).red()>170&&
          snapshotPixel(enlarged,anchorSample+QPoint(0,64)).blue()>170,"image point under the old midpoint follows the new one");
    touch.release(0,c-QPoint(190,-80)).stationary(1).commit();
    check(shot()==enlarged,"lifting the first finger does not jump");
    touch.move(1,c+QPoint(140,250)).commit();
    check(shot()!=enlarged,"remaining finger pans the enlarged photo");
    touch.release(1,c+QPoint(140,250)).commit();
    touch.press(0,c).commit();
    touch.move(0,c+QPoint(290,300)).commit();
    touch.release(0,c+QPoint(290,300)).commit();
    check(album->targetId()==id&&!back->isVisible()&&snapshotPixel(shot(),QPoint(2,center.y()))!=Qt::black,
          "fresh one-finger zoom drag is clamped and does not navigate");
    if(hardware)check(layer->property("textureUploads").toInt()==uploads,"pinch and pan reused the same texture");

    tap(c);
    check(shot()==fitted,"one tap at zoom returns to the exact fit");
    tap(c);
    check(back->isVisible(),"single tap still shows controls");
    const auto backPoint=point(back->geometry().center());
    touch.press(0,backPoint).commit();
    touch.stationary(0).press(1,c).commit();
    sendTouchPoints(album,QEvent::TouchCancel,{});
    touch.release(0,backPoint).stationary(1).commit();
    touch.release(1,c).commit();
    check(album->isVisible()&&back->isVisible()&&!back->isDown()&&album->targetId()==id,
          "pinch from Back followed by cancellation neither activates Back nor toggles chrome");
    tap(point(details->geometry().center()));
    checkEventually([&]{return sheet->isVisible()&&sheet->geometry().right()==album->width()-1;},"a single Details tap still activates its control");
    auto *close=sheet->findChild<QPushButton *>("albumDetailsClose");
    tap(close->mapTo(root,close->rect().center()));
    checkEventually([&]{return !sheet->isVisible();},"details keeps its own close control");
    tap(c);tap(c);
    check(snapshotPixel(shot(),bar)!=Qt::black&&back->isVisible(),"a nearby double tap zooms with the original chrome state");
    tap(c);
    check(snapshotPixel(shot(),bar)==Qt::black,"a light tap after double tap returns to fit");
    touch.press(0,c).commit();
    touch.move(0,c+QPoint(180,0)).commit();
    touch.release(0,c+QPoint(180,0)).commit();
    checkEventually([&]{return album->displayedId()!=id;},"fresh horizontal swipe changes photos once back at fit");
    check(snapshotPixel(shot(),bar)==Qt::black,"adjacent photo enters fitted");
    touch.press(0,c).commit();
    touch.move(0,c-QPoint(180,0)).commit();
    touch.release(0,c-QPoint(180,0)).commit();
    checkEventually([&]{return album->displayedId()==id;},"opposite window swipe returns to the original photo");
    qInfo("Album touchscreen regression: backend=%s; gesture texture uploads=%d",qPrintable(backend),uploads);
}

static void checkGpuSweep(QWidget *root,QListView *list){
    const bool hardware=qEnvironmentVariableIsSet("PHASEONE_EXPECT_ALBUM_GL");
    auto *device=QTest::createTouchDevice();
    auto touch=smokeTouch(root->windowHandle(),device);
    auto *pageGpu=root->findChild<QOpenGLWidget *>("homeGpuComposition");
    check(bool(pageGpu)==hardware,"requested compositor platform");
    auto stats=[&](QOpenGLWidget *layer,const char *path){
        if(!hardware){check(!layer,"no GL layer in raster mode");return;}
        check(layer&&layer->property("fallbackReason").isNull()&&
              !layer->property("renderer").toString().isEmpty()&&
              layer->property("drawFrames").toULongLong()>0&&
              layer->property("textureUploads").toULongLong()>0,path);
        qInfo("%s: GL_RENDERER=%s uploads=%llu drawFrames=%llu",path,
              qPrintable(layer->property("renderer").toString()),
              layer->property("textureUploads").toULongLong(),layer->property("drawFrames").toULongLong());
    };
    const auto counter=[](QObject *layer,const char *property){
        return layer?layer->property(property).toULongLong():0;
    };
    const auto checkReleaseDraw=[&](QOpenGLWidget *layer,QScrollBar *bar,int releaseOffset,
                                    qulonglong releaseFrames,const char *message){
        if(!hardware)return;
        checkEventually([&]{
            return bar->value()>releaseOffset&&layer&&layer->isVisible()&&layer->isValid()&&
                layer->property("fallbackReason").isNull()&&layer->property("scrollFallbackReason").isNull()&&
                GpuCompositionLayer::isHardwareRenderer(layer->property("renderer").toString())&&
                counter(layer,"drawFrames")>releaseFrames;
        },message);
        qInfo("%s: GL_RENDERER=%s delta=%d draws=%llu",message,
              qPrintable(layer->property("renderer").toString()),bar->value()-releaseOffset,
              counter(layer,"drawFrames")-releaseFrames);
    };
    const auto shot=[&]{
        if(!hardware)return root->grab().toImage();
        return root->screen()->grabWindow(root->winId()).toImage();
    };
    const auto checkSameSurface=[&](const QImage &a,const QImage &b,QRect region,const char *message){
        check(!a.isNull()&&!b.isNull(),"capture moving and settled window");
        int total=0,matching=0;
        for(int y=region.top();y<=region.bottom();y+=4)
            for(int x=region.left();x<=region.right();x+=4){
                const auto p=snapshotPixel(a,{x,y}),q=snapshotPixel(b,{x,y});
                const int delta=qAbs(p.red()-q.red())+qAbs(p.green()-q.green())+qAbs(p.blue()-q.blue());
                ++total;
                if(delta<=28)++matching;
            }
        check(total>0&&matching*100>=total*93,message);
    };
    root->resize(960,680);
    root->move(20,60);
    wait(120);
    const QPoint center(root->width()/2,root->height()/2);
    auto *gallery=list->parentWidget();

    // At the top a down drag goes back to home rather than scrolling past zero.
    auto *viewport=list->viewport();
    const auto galleryStart=viewport->mapTo(root,QPoint(40,60));
    touch.press(0,galleryStart).commit();
    touch.move(0,galleryStart+QPoint(0,120)).commit();
    wait(25);
    stats(pageGpu,"gallery return while finger is down");
    touch.release(0,galleryStart+QPoint(0,120)).commit();
    checkEventually([&]{return root->property("currentPage")=="home";},"gallery return settles");
    const auto home=shot();
    check(!home.isNull(),"capture the actual test window pixels");
    const auto idle=counter(pageGpu,"drawFrames");
    wait(230);
    check(counter(pageGpu,"drawFrames")==idle,"home page compositor stays idle");

    touch.press(0,center).commit();
    touch.move(0,center-QPoint(0,30)).commit();
    wait(370);
    touch.release(0,center-QPoint(0,30)).commit();
    checkEventually([&]{return !gallery->isVisible()&&root->property("currentPage")=="home";},
                     "short slow pull cancels back to home");
    touch.press(0,center).commit();
    touch.move(0,center-QPoint(0,130)).commit();
    wait(35);
    const auto uploads=counter(pageGpu,"textureUploads");
    const auto frames=counter(pageGpu,"drawFrames");
    const auto moving=shot();
    check(!moving.isNull(),"capture the open drag");
    int changed=0;
    for(int y=root->height()-115;y<root->height()-10;y+=3)
        for(int x=12;x<root->width()-12;x+=3){
            const auto a=snapshotPixel(home,{x,y}),b=snapshotPixel(moving,{x,y});
            if(qAbs(a.red()-b.red())+qAbs(a.green()-b.green())+qAbs(a.blue()-b.blue())>28)++changed;
        }
    qInfo("gallery open strip changed samples: %d",changed);
    check(changed>40,"the moving page exposes a visible strip");
    checkSameSurface(moving,home,QRect(20,100,root->width()-40,100),"uncovered home retains its pixels");
    touch.move(0,center-QPoint(0,200)).commit();
    wait(30);
    if(hardware)check(counter(pageGpu,"textureUploads")==uploads&&counter(pageGpu,"drawFrames")>frames,
                      "finger motion redraws without page reupload");
    touch.release(0,center-QPoint(0,200)).commit();
    wait(65);
    if(hardware)check(counter(pageGpu,"textureUploads")==uploads&&pageGpu->isVisible(),
                      "release animation continues the same texture");
    checkEventually([&]{return root->property("currentPage")=="gallery";},"up pull settles on gallery");

    auto *bar=list->verticalScrollBar();
    bar->setValue(0);
    checkEventually([&]{return viewport->isVisible()&&bar->maximum()>250&&
           dynamic_cast<AlbumGridModel*>(list->model())->photoCount()==25&&(!hardware||!pageGpu->isVisible());},
           "reopened gallery has all photos, a valid scroll range and no covering GPU transition");
    wait(180); // Allow the async gallery verify callback to reach the real viewport.
    auto *rawScroller=QScroller::scroller(viewport);
    const auto gridStart=viewport->mapTo(root,QPoint(viewport->width()/3,viewport->height()-30));
    check(root->childAt(gridStart)==viewport,"the swipe starts in the gallery's actual input viewport");
    touch.press(0,gridStart).commit();
    for(int i=1;i<=7;++i){wait(27);touch.move(0,gridStart-QPoint(0,26*i)).commit();}
    checkEventually([&]{return bar->value()>15;},"gallery drag scrolls by the existing model");
    auto *gridGpu=root->findChild<QOpenGLWidget *>("galleryGridGpu");
    stats(gridGpu,"gallery grid during drag");
    const auto before=bar->value();
    wait(10);
    touch.release(0,gridStart-QPoint(0,182)).commit();
    const auto gridReleaseOffset=bar->value();
    const auto gridReleaseFrames=counter(gridGpu,"drawFrames");
    checkEventually([&]{return rawScroller->state()==QScroller::Scrolling;},"gallery starts genuine release inertia");
    checkEventually([&]{return bar->value()>before;},"gallery keeps its release inertia");
    checkReleaseDraw(gridGpu,bar,gridReleaseOffset,gridReleaseFrames,"gallery grid draws on hardware GL after lift");
    // Opt-in visual evidence pass: readbacks perturb gesture timing, so do
    // not perform them in a cadence/latency run. The fixtures contain cyan
    // thumbnails; checking draw counters alone also passes all-black frames.
    if(hardware&&qEnvironmentVariableIntValue("PHASEONE_SWEEP_PIXELS")!=0){
        const QImage frame=gridGpu->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
        int sampled=0,photoPixels=0;
        for(int y=0;y<frame.height();y+=8)
            for(int x=0;x<frame.width();x+=8){
                const auto c=frame.pixel(x,y);
                ++sampled;
                if(qGreen(c)>qRed(c)+30&&qBlue(c)>qRed(c)+30)++photoPixels;
            }
        qInfo("album release FBO: sampled=%d colored=%d",sampled,photoPixels);
        check(sampled>0&&photoPixels>sampled/100,"the moving gallery actually contains photograph pixels");
    }
    rawScroller->stop();
    wait(190);
    auto *timeline=root->findChild<QWidget *>("galleryTimeline");
    auto *date=root->findChild<QWidget *>("galleryDateBubble");
    const auto dateStart=timeline->mapTo(root,QPoint(timeline->width()/2,timeline->height()/2));
    touch.press(0,dateStart).commit();
    touch.move(0,dateStart+QPoint(0,45)).commit();
    wait(28);
    check(date->isVisible(),"timeline displays a date during scrubbing");
    stats(root->findChild<QOpenGLWidget *>("galleryTimelineGpu"),"gallery timeline thumb");
    touch.release(0,dateStart+QPoint(0,45)).commit();
    check(!date->isVisible()&&bar->value()>0,"date release jumps in the original model");
    bar->setValue(0);
    const auto go=[&](QPoint start,int delta){
        const auto end=start+QPoint(0,delta);
        touch.press(0,start).commit();
        touch.move(0,end).commit();
        touch.release(0,end).commit();
    };
    wait(200);
    go(galleryStart,130);
    checkEventually([&]{return root->property("currentPage")=="home";},"gallery top return after coasting");
    go(center,145);
    checkEventually([&]{return root->property("currentPage")=="settings";},"down pull opens settings");

    QPushButton *power=nullptr;
    for(auto *button:root->findChildren<QPushButton *>())
        if(button->accessibleName()=="电源与电池")power=button;
    check(power,"find an actual settings module");
    auto *side=power->parentWidget()->parentWidget();
    auto *sideArea=qobject_cast<QScrollArea *>(side->parentWidget());
    check(sideArea&&sideArea->verticalScrollBar()->maximum()>0,"sidebar has a scroll range");
    sideArea->ensureWidgetVisible(power,0,0);
    wait(220);
    const auto powerPoint=power->mapTo(root,power->rect().center());
    touch.press(0,powerPoint).commit();
    touch.release(0,powerPoint).commit();
    wait(40);
    stats(root->findChild<QOpenGLWidget *>("settingsTransitionGpu"),"settings module fade");
    wait(180);
    QScrollArea *content=nullptr;
    for(auto *area:root->findChildren<QScrollArea *>()){
        if(area!=sideArea&&area->isVisible()&&area->property("settingsTouchScroll").toBool())content=area;
    }
    check(content&&content->verticalScrollBar()->maximum()>0,"settings body scroll range");
    auto *settingsBar=content->verticalScrollBar();
    // Exercise the actual edge through the OS-style touch dispatcher, including
    // the composited position marker and the existing release-inertia checks.
    const auto start=content->viewport()->mapTo(root,QPoint(content->viewport()->width()-5,content->viewport()->height()-45));
    touch.press(0,start).commit();
    const auto settingsLayer=[&]{return content->findChild<QOpenGLWidget *>("settingsScrollGpu");};
    for(int i=1;i<=4;++i){wait(24);touch.move(0,start-QPoint(0,28*i)).commit();}
    wait(22);
    stats(settingsLayer(),"settings content during drag");
    if(hardware&&!(counter(settingsLayer(),"drawFrames")>=3&&settingsLayer()->isVisible()))
        throw std::runtime_error(QString("normal settings drag lost GL: %1, event=%2")
            .arg(settingsLayer()->property("scrollFallbackReason").toString())
            .arg(settingsLayer()->property("scrollFallbackEvent").toInt()).toStdString());
    const auto scrollBefore=settingsBar->value();
    check(scrollBefore>=90&&root->property("currentPage")=="settings","settings content follows the finger");
    touch.release(0,start-QPoint(0,112)).commit();
    const auto settingsReleaseOffset=settingsBar->value();
    const auto settingsReleaseFrames=counter(settingsLayer(),"drawFrames");
    checkEventually([&]{return settingsBar->value()>scrollBefore;},"settings preserves release inertia");
    checkReleaseDraw(settingsLayer(),settingsBar,settingsReleaseOffset,settingsReleaseFrames,
                     "settings body draws on hardware GL after lift");
    if(hardware)checkEventually([&]{return !settingsLayer()->isVisible();},"settings body GPU layer returns to idle");
    else wait(300);
    settingsBar->setValue(0);
    wait(190);
    touch.press(0,start).commit();
    touch.move(0,start-QPoint(0,110)).commit();
    wait(28);
    const auto scrollPixels=shot();
    const auto recorded=settingsBar->value();
    wait(180);
    const auto nativePixels=shot();
    check(settingsBar->value()==recorded,"held at the same scroll offset");
    const auto compare=content->viewport()->rect().adjusted(8,8,-18,-8);
    checkSameSurface(scrollPixels,nativePixels,compare.translated(content->viewport()->mapTo(root,QPoint())),
                     "cached settings tiles match the live viewport after motion");
    touch.release(0,start-QPoint(0,110)).commit();
    auto *sideBar=sideArea->verticalScrollBar();
    sideBar->setValue(0);
    wait(180);
    const auto sideStart=sideArea->viewport()->mapTo(root,QPoint(70,sideArea->viewport()->height()-35));
    auto *sideHit=root->childAt(sideStart);
    while(sideHit&&sideHit!=sideArea&&sideHit->objectName()!="moduleEntry")sideHit=sideHit->parentWidget();
    check(sideHit&&sideHit->objectName()=="moduleEntry","sidebar flick begins on an actual module button");
    const int moduleStep=qMin(26,sideBar->maximum()/8);
    check(moduleStep*4>32,"sidebar module drag has unclamped headroom after threshold");
    touch.press(0,sideStart).commit();
    for(int i=1;i<=4;++i){wait(24);touch.move(0,sideStart-QPoint(0,moduleStep*i)).commit();}
    wait(24);
    auto *sideGpu=sideArea->findChild<QOpenGLWidget *>("settingsScrollGpu");
    stats(sideGpu,"settings sidebar module button drag");
    touch.release(0,sideStart-QPoint(0,moduleStep*4)).commit();
    const auto moduleRelease=sideBar->value();
    const auto moduleReleaseFrames=counter(sideGpu,"drawFrames");
    check(moduleRelease>20&&root->property("currentPage")=="settings"&&power->isChecked(),
          "sidebar button drag keeps the previous module selected");
    checkEventually([&]{return sideBar->value()>moduleRelease;},"sidebar button drag continues after lift");
    checkReleaseDraw(sideGpu,sideBar,moduleRelease,moduleReleaseFrames,
                     "settings sidebar button release inertia draws on hardware GL");
    wait(440);
    sideBar->setValue(0);
    wait(180);
    // Also check the independent sidebar gutter input path.
    const auto gutter=sideArea->viewport()->mapTo(root,QPoint(5,sideArea->viewport()->height()-35));
    const int step=qMin(26,sideBar->maximum()/8);
    check(step*4>QApplication::startDragDistance(),"sidebar has room for a drag and coast");
    touch.press(0,gutter).commit();
    for(int i=1;i<=4;++i){wait(24);touch.move(0,gutter-QPoint(0,step*i)).commit();}
    wait(24);
    check(sideBar->value()>0&&sideBar->value()<sideBar->maximum(),"sidebar gutter drag leaves room for inertia");
    touch.release(0,gutter-QPoint(0,step*4)).commit();
    const auto sideReleaseOffset=sideBar->value();
    const auto sideReleaseFrames=counter(sideGpu,"drawFrames");
    checkEventually([&]{return sideBar->value()>sideReleaseOffset;},"settings sidebar preserves release inertia");
    checkReleaseDraw(sideGpu,sideBar,sideReleaseOffset,sideReleaseFrames,
                     "settings sidebar draws on hardware GL after lift");
    if(hardware)checkEventually([&]{return !sideGpu->isVisible();},"settings sidebar GPU layer returns to idle");
    settingsBar->setValue(settingsBar->maximum());
    wait(170);
    go(start,-100);
    checkEventually([&]{return root->property("currentPage")=="home";},"settings bottom return after coasting");
    qInfo("Touch and scroll regression: %s",hardware?"hardware OpenGL":"raster");
}

static void checkAlbumShell(QWidget *root,const QTemporaryDir &photos,bool windowTouch,bool gpuSweep=false){
    QImage pixels(160,120,QImage::Format_RGB32);
    pixels.fill(Qt::darkCyan);
    if(windowTouch){
        QPainter painter(&pixels);
        painter.fillRect(0,0,pixels.width(),pixels.height()/2,Qt::red);
        painter.fillRect(0,pixels.height()/2,pixels.width(),pixels.height()/2,Qt::blue);
    }
    for(int i=0;i<24;++i){
        QFile file(photos.filePath(QString("dated-%1.jpg").arg(i)));
        check(pixels.save(file.fileName()),"write shell gallery fixture");
        check(file.open(QIODevice::ReadOnly)&&file.setFileTime(QDateTime(QDate(2001,1,1).addMonths(i),QTime(12,0)),
              QFileDevice::FileModificationTime),"date shell gallery fixture");
    }
    for(auto *shortcut:root->findChildren<QShortcut*>())
        if(shortcut->key()==QKeySequence("Ctrl+Up"))QMetaObject::invokeMethod(shortcut,"activated");
    auto *list=root->findChild<QListView *>("galleryGrid");
    auto *model=dynamic_cast<AlbumGridModel *>(list->model());
    auto *source=root->findChild<QAbstractButton *>("gallerySource");
    QPushButton *select=root->findChild<QPushButton *>("gallerySelect");
    QPushButton *share=root->findChild<QPushButton *>("galleryShare");
    QPushButton *remove=root->findChild<QPushButton *>("galleryDelete");
    auto *timeline=root->findChild<QWidget *>("galleryTimeline");
    auto *bubble=root->findChild<QLabel *>("galleryDateBubble");
    QAbstractButton *lightSwitch=nullptr;
    for(auto *button:root->findChildren<QAbstractButton *>())
        if(button->accessibleName()=="浅色界面")lightSwitch=button;
    check(lightSwitch,"find the live app appearance switch");
    const auto setLight=[&](bool light){
        if(root->property("lightTheme").toBool()!=light)lightSwitch->click();
        QApplication::processEvents();
        check(root->property("lightTheme").toBool()==light,"the real switch updates the live theme");
    };
    const auto pixel=[](QWidget *widget,QPoint pos){return snapshotPixel(widget->grab().toImage(),pos);};
    checkEventually([&]{return root->property("currentPage")=="gallery"&&model->photoCount()==25;},
                     "open the real shell gallery on a populated source");
    if(gpuSweep){setLight(qEnvironmentVariableIntValue("PHASEONE_SWEEP_LIGHT")!=0);checkGpuSweep(root,list);return;}
    if(windowTouch&&qEnvironmentVariableIsSet("PHASEONE_BOARD_ALBUM_GESTURE_ONLY")){
        root->resize(720,960);root->move(20,45);root->raise();root->activateWindow();wait(210);
        const int row=model->months().last().row;
        list->scrollTo(model->index(row),QAbstractItemView::PositionAtTop);
        auto *album=dynamic_cast<AlbumPhoto *>(root->findChild<QWidget *>("albumPhoto"));
        checkWindowAlbumTouch(root,album,list,list->visualRect(model->index(row+1)));
        return;
    }
    for(const auto size:{QSize(1080,1920),QSize(320,720)}){
        root->resize(size);
        QApplication::processEvents();
        const auto sourceRect=QRect(source->mapTo(root,QPoint()),source->size());
        check(root->rect().contains(sourceRect)&&source->height()*source->devicePixelRatioF()>=140,
              "full-height source selector fits inside portrait and narrow shell layouts");
        for(const bool light:{false,true}){
            setLight(light);
            const AlbumTheme theme{light};
            check(pixel(source,{source->width()*3/4,5})==theme.track()&&
                  contrast(theme.ink(),theme.track())>4.5&&contrast(theme.accent(),theme.selected())>4.5,
                  "storage uses a contrast-safe neutral track and contextual selection in either theme");
            source->setFocus();
            check(source->hasFocus()&&pixel(source,{source->width()/2,1})==theme.accent(),
                  "storage focus is visible in either theme");
            sendTouch(timeline,QEvent::TouchBegin,timeline->rect().center());
            const int thumbY=timeline->mapFromGlobal(bubble->mapToGlobal(bubble->rect().center())).y();
            const int thumbX=timeline->width()/2+qMin(13,timeline->height()/14);
            check(bubble->isVisible()&&pixel(bubble,{bubble->width()/2,5})==theme.panel()&&
                  contrast(theme.ink(),theme.panel())>4.5&&
                  pixel(timeline,{thumbX,thumbY})==theme.selectedPressed(),
                  "adaptive timeline opens a themed, high-contrast date bubble");
            sendTouchPoints(timeline,QEvent::TouchCancel,{});
            check(!bubble->isVisible(),"cancelling timeline scrubbing dismisses the date bubble");
        }
    }
    root->resize(1080,1920);
    QApplication::processEvents();
    const int row=model->months().last().row;
    list->scrollTo(model->index(row),QAbstractItemView::PositionAtTop);
    const int offset=list->verticalScrollBar()->value();
    check(offset>0,"scroll to an older month before opening playback");
    auto *album=dynamic_cast<AlbumPhoto *>(root->findChild<QWidget *>("albumPhoto"));
    if(windowTouch){
        checkWindowAlbumTouch(root,album,list,list->visualRect(model->index(row+1)));
        return;
    }
    emit list->clicked(model->index(row+1));
    checkEventually([&]{return album->isVisible()&&!album->displayedId().isEmpty();},"open a photo from the older month");
    checkAlbumMetadataTheme(root,album);
    const auto id=album->displayedId();
    albumKey(album,Qt::Key_Left);
    checkEventually([&]{return album->displayedId()!=id;},"shell routes adjacent input through the real gallery model");
    albumKey(album,Qt::Key_Right);
    checkEventually([&]{return album->displayedId()==id;},"shell can navigate back to the original photo");
    touchTap(album,album->rect().center());
    auto *back=album->findChild<QPushButton *>("albumBack");
    auto *details=album->findChild<QPushButton *>("albumDetails");
    auto *sheet=album->findChild<QWidget *>("albumDetailsSheet");
    checkEventually([&]{return back->isVisible()&&back->y()==0;},"chrome settles before sampling hit geometry");
    const auto backGeometry=back->geometry();
    const auto chromeInk=[&]{
        const auto icon=back->icon().pixmap(back->iconSize()).toImage();
        QColor ink(0,0,0,0);
        for(int y=0;y<icon.height();++y)for(int x=0;x<icon.width();++x){
            const auto candidate=icon.pixelColor(x,y);
            if(candidate.alpha()>ink.alpha())ink=candidate;
        }
        check(ink.alpha()>220,"back icon has a strongly rendered foreground stroke");
        return ink;
    };
    touchTap(album,details->geometry().center());
    checkEventually([&]{return sheet->isVisible()&&sheet->geometry().right()==album->width()-1;},"theme sample uses settled EXIF drawer");
    for(const bool light:{true,false}){
        setLight(light);
        const AlbumTheme theme{light};
        const auto panel=pixel(sheet,{sheet->width()-6,sheet->height()-6});
        const auto scrim=pixel(album,{back->width()/2,4});
        check(sheet->isVisible()&&back->geometry()==backGeometry&&panel==theme.panel()&&
              contrast(theme.ink(),panel)>4.5&&contrast(chromeInk(),scrim)>4.5&&
              pixel(album,{20,album->height()-20})==Qt::black,
              "live theme updates the details and preview chrome without moving controls or tinting black bars");
    }
    albumKey(album,Qt::Key_Escape);
    touchTap(album,back->geometry().center());
    check(!album->isVisible()&&list->verticalScrollBar()->value()==offset,"return from playback retains the gallery scroll offset");
    const QPoint internal(4,source->height()-4),sd(source->width()-4,source->height()-4);
    select->click();
    emit list->clicked(model->index(row+1));
    check(select->isChecked()&&share->isVisible()&&remove->isVisible(),"selection mode exposes the touch actions");
    sendTouch(source,QEvent::TouchBegin,internal);
    sendTouch(source,QEvent::TouchUpdate,sd);
    sendTouchPoints(source,QEvent::TouchCancel,{});
    check(source->accessibleDescription()=="机内存储"&&list->verticalScrollBar()->value()==offset&&
          select->isChecked()&&share->isVisible(),"cancelled storage drag preserves source, scroll and selection mode");
    bool sawShare=false;
    QTimer::singleShot(0,root,[&]{
        auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if(!dialog)return;
        sawShare=dialog->property("albumDialog").toBool();
        auto *card=dialog->findChild<QWidget *>("dialogCard");
        for(const bool light:{false,true}){
            setLight(light);
            const AlbumTheme theme{light};
            check(TouchSettings::lightTheme(dialog)==light&&card&&
                  pixel(card,{card->width()/2,12})==theme.panel()&&
                  contrast(theme.danger(),theme.track())>4.5&&
                  contrast(theme.danger(),theme.dangerSurface())>4.5,
                  "an open share dialog inherits live theme changes and danger stays legible");
        }
        dialog->reject();
    });
    share->click();
    check(sawShare&&select->isChecked(),"cancelling themed sharing preserves selection mode");
    remove->click();
    auto *deleteDialog=qobject_cast<QDialog *>(QApplication::activeModalWidget());
    check(deleteDialog&&deleteDialog->property("albumDialog").toBool()&&
          TouchSettings::lightTheme(deleteDialog),"delete confirmation inherits the live theme");
    deleteDialog->reject();
    setLight(false);
    touchTap(source,sd);
    check(source->accessibleDescription()=="SD 卡","touch at the edge of the right half switches source");
    touchTap(source,internal);
    checkEventually([&]{return source->accessibleDescription()=="机内存储"&&model->photoCount()==25&&
          list->verticalScrollBar()->value()==offset;},"switching back restores the internal album offset");
}

static int checkR61PowerUsbSound(QWidget *root,const QTemporaryDir &photos){
    const auto named=[&](QString name)->QAbstractButton*{
        for(auto *b:root->findChildren<QAbstractButton*>())
            if(b->isVisible()&&(b->text()==name||b->accessibleName()==name))return b;
        return nullptr;
    };
    const auto go=[&](const QString &section){
        checkEventually([&]{return named(section)!=nullptr;},"setting category visible");
        named(section)->click();wait(420);
    };
    for(auto *s:root->findChildren<QShortcut*>())
        if(s->key()==QKeySequence("Ctrl+Down"))QMetaObject::invokeMethod(s,"activated");
    checkEventually([&]{return root->property("currentPage")=="settings";},"R61 settings entry");
    wait(400);
    go("电源与电池");
    auto *voltage=root->findChild<QLabel*>("powerSubtext");
    auto *soc=root->findChild<QLabel*>("powerSoc");
    auto *power=root->findChild<QLabel*>("powerStatus");
    auto *bar=root->findChild<QProgressBar*>("powerBar");
    check(soc&&soc->isVisible()&&bar&&bar->isVisible()&&power&&power->isVisible()&&voltage,
          "Overview displays battery SOC, battery status, and gauge");
    check(named("省电模式")&&named("熄屏时关闭后背 12 V"),"Both original power controls remain");
    checkEventually([&]{return soc->text().contains("%")&&!power->text().isEmpty();},"Real-source fixture updates SOC and power text");
    if(auto out=qEnvironmentVariable("PHASEONE_R61_CAPTURE");!out.isEmpty())
        check(root->grab().save(out+"/power.png"),"save R61 power fixture");
    go("声音");
    auto *master=named("开启声音"),*raw=named("收到 RAW 时"),*boot=named("开机时"),*wake=named("待机唤醒时");
    check(master&&raw&&boot&&wake&&named("解码完成时")&&named("后背预位时")&&named("拍摄失败时")&&named("按键点击时"),"All eight original sound controls");
    check(raw->isChecked()&&boot->isChecked()&&wake->isChecked()&&!named("解码完成时")->isChecked(),"Original sound defaults");
    check(raw->mapToGlobal(QPoint()).x()<boot->mapToGlobal(QPoint()).x(),"Sound settings are separate columns");
    boot->click();check(!SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot)&&SoundFeedback::enabled(touchPreferences(),SoundFeedback::Wake),"Independent sound callbacks");
    boot->click();master->click();check(boot->isChecked()&&!SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot),"Master does not clear event choice");
    master->click();
    if(auto out=qEnvironmentVariable("PHASEONE_R61_CAPTURE");!out.isEmpty())
        check(root->grab().save(out+"/sound.png"),"save R61 sound fixture");
    QKeyEvent esc(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
    QApplication::sendEvent(root,&esc);
    checkEventually([&]{return root->property("currentPage")=="home";},"Return home after settings");
    QFile usb(photos.filePath("usb-host"));
    check(usb.open(QIODevice::WriteOnly),"create test USB host marker");usb.close();
    checkEventually([]{auto *w=QApplication::activeModalWidget();return w&&w->objectName()=="usbReadOnlyConsent";},"USB consent appeared through status event",6000);
    auto *dialog=QApplication::activeModalWidget();
    auto *scope=dialog->findChild<QLabel*>("transferDestination");
    auto *notice=dialog->findChild<QLabel*>("transferStatus");
    auto *kind=dialog->findChild<QLabel*>("transferSelection");
    check(scope&&scope->text()=="机内照片与已导出的日志"&&kind&&kind->text()=="只读访问"&&notice&&notice->text().contains("暂停拍摄"),"USB read-only scope and capture warning");
    QPushButton *cont=nullptr,*allow=nullptr;
    for(auto *b:dialog->findChildren<QPushButton*>()){
        if(b->text()=="继续拍摄"&&b->isVisible())cont=b;
        if(b->text()=="允许读取"&&b->isVisible())allow=b;
    }
    check(cont&&allow&&cont->isEnabled()&&allow->isEnabled(),"USB consent actions remain independently available");
    if(auto out=qEnvironmentVariable("PHASEONE_R61_CAPTURE");!out.isEmpty())
        check(dialog->grab().save(out+"/usb.png"),"save R61 USB fixture");
    check(usb.remove(),"remove USB injection");
    cont->click();
    checkEventually([]{return !QApplication::activeModalWidget();},"Declining USB returns without starting an export");
    qInfo()<<"R61 page 10 power, 11 USB consent, 12 sound passed";
    return 0;
}

static int checkR62AboutEdge(QWidget *root){
    const auto button=[&](QString name)->QAbstractButton*{
        for(auto *b:root->findChildren<QAbstractButton*>())
            if(b->isVisible()&&(b->text()==name||b->accessibleName()==name))return b;
        return nullptr;
    };
    for(auto *s:root->findChildren<QShortcut*>())
        if(s->key()==QKeySequence("Ctrl+Down"))QMetaObject::invokeMethod(s,"activated");
    checkEventually([&]{return root->property("currentPage")=="settings"&&button("系统");},"R62 enter Settings");
    wait(450);button("系统")->click();
    checkEventually([&]{return button("关于本机     ›")!=nullptr;},"R62 System exposes About");
    button("关于本机     ›")->click();
    QWidget *about=nullptr;
    checkEventually([&]{
        for(auto *label:root->findChildren<QLabel*>("aboutValue")){
            if(!label->isVisible()||label->property("aboutField")!="model")continue;
            for(auto *w=label->parentWidget();w&&!qobject_cast<QScrollArea*>(w);w=w->parentWidget()){
                if(w->layout()&&w->layout()->count()==6&&w->findChildren<QLabel*>("aboutValue").size()==35){
                    about=w;return true;
                }
            }
        }
        return false;
    },"Original six About groups are reachable and retain all 35 fields");
    wait(350);
    check(!root->findChild<QWidget*>("aboutFlatPage"),"R62 custom layout has been removed");
    check(!root->findChild<QPushButton*>("aboutDetailsToggle"),"Original About does not fold");
    QScrollArea *area=nullptr;
    for(auto *w=about->parentWidget();w;w=w->parentWidget())
        if((area=qobject_cast<QScrollArea*>(w)))break;
    check(area&&area->verticalScrollBar()->maximum()>120,"About overflows and can exercise edge gestures");
    auto *view=area->viewport();auto *bar=area->verticalScrollBar();
    check(area->verticalScrollBarPolicy()==Qt::ScrollBarAlwaysOff,"native thumb is not touchable");
    if(auto out=qEnvironmentVariable("PHASEONE_R62_CAPTURE");!out.isEmpty()){
        auto frame=root->grab();check(frame.save(out+"/about.png"),"About capture");
    }
    bar->setValue(0);const QPoint edge(view->width()-5,view->height()-85);
    const bool light=root->property("lightTheme").toBool();
    sendTouch(view,QEvent::TouchBegin,edge);sendTouch(view,QEvent::TouchEnd,edge);
    check(bar->value()==0&&root->property("lightTheme").toBool()==light,"edge tap cannot drag native bar or activate a control");
    sendTouch(view,QEvent::TouchBegin,edge);
    for(int i=1;i<=4;++i){wait(28);sendTouch(view,QEvent::TouchUpdate,edge-QPoint(0,22*i));}
    const int last=bar->value();
    sendTouch(view,QEvent::TouchEnd,edge-QPoint(0,88));
    wait(62);
    check(last>=65&&bar->value()>=last,"edge swipe scrolls, including the release settle");
    check(root->property("currentPage")=="settings","edge swipe remains in Settings");
    wait(400);bar->setValue(bar->maximum());
    sendTouch(view,QEvent::TouchBegin,edge);sendTouch(view,QEvent::TouchUpdate,edge-QPoint(0,100));
    sendTouch(view,QEvent::TouchEnd,edge-QPoint(0,100));wait(250);
    check(root->property("currentPage")=="settings","edge swipe at bottom cannot dismiss Settings");
    qInfo()<<"Original six-group 35-field About + edge tap, drag and bottom boundary passed";
    return 0;
}
int main(int argc,char**argv){QApplication app(argc,argv);
 const auto snapshotPath=[](const QString &name){
     return QDir(qEnvironmentVariable("PHASEONE_TEST_SNAPSHOT_DIR","/tmp")).filePath(name);
 };
 const bool albumOnly=app.arguments().contains("--album-only");
 const bool albumTouch=app.arguments().contains("--album-touch");
 const bool gpuSweep=app.arguments().contains("--gpu-sweep");
 if(albumOnly){
     checkAlbumMountId();checkIiqAlbum();checkAlbum();checkAlbumExif();
     checkAlbumFitUpgrade();checkAlbumFit();checkAlbumSourceControl();
 }
QTemporaryDir photos;
checkBatteryRuntimeEstimate();
check(DisplayPaths::file("/mnt/phaseone-sd/Photo Files/001.IIQ")=="/SD卡/Photo Files/001.IIQ",
      "SD display path preserves the relative filename");
check(DisplayPaths::resolveLocation("/机内存储/photo/001.IIQ")=="/mnt/phaseone-internal/photo/001.IIQ",
      "display path resolves to the original volume");
check(DisplayPaths::text("故障：/mnt/phaseone-internal/run/file.log，/dev/fw0")==
      "故障：/机内存储/run/file.log，系统设备（fw0）","error text maps media and device paths");
check(DisplayPaths::text("http://db.link/mnt/phaseone-sd/file.jpg")=="http://db.link/mnt/phaseone-sd/file.jpg",
      "web addresses stay unchanged");
check(!DisplayPaths::text("/mnt/phaseone-sd-copy/log").contains("/SD卡"),
      "only exact media mount prefixes are mapped");
   if(!albumOnly&&!albumTouch&&!gpuSweep)checkIiqAlbum();
qputenv("XDG_CONFIG_HOME",photos.path().toUtf8());
QSettings::setDefaultFormat(QSettings::IniFormat);
for(auto format:{QSettings::IniFormat,QSettings::NativeFormat}){
    QSettings::setPath(format,QSettings::UserScope,photos.path());
    QSettings::setPath(format,QSettings::SystemScope,photos.path()+"/system");
}
auto prefs=touchPreferences();prefs.setValue("medium","internal");prefs.setValue("sleep",60);qputenv("PHASEONE_PHOTO_DIR",photos.path().toUtf8());
const auto photoStem=photos.path()+"/session/frame/developed";
QDir().mkpath(QFileInfo(photoStem).absolutePath());
QImage image(30,20,QImage::Format_RGB32);image.fill(Qt::gray);
{QPainter painter(&image);painter.fillRect(0,0,9,20,Qt::darkCyan);}
check(image.save(photoStem+".jpg"),"write album JPEG fixture");
QFile pairedRaw(photoStem+".IIQ");
check(pairedRaw.open(QIODevice::WriteOnly),"write paired IIQ fixture");pairedRaw.close();
TouchShellControls c{};
const bool updateUiTest=app.arguments().contains("--update-ui");
const bool quickStorageTest=app.arguments().contains("--quick-storage");
const bool settingsCapsulesTest=app.arguments().contains("--settings-capsules");
const bool r61PageTest=app.arguments().contains("--r61-power-usb-sound");
const bool r62PageTest=app.arguments().contains("--r62-about-edge");
if(quickStorageTest||r62PageTest||r61PageTest||settingsCapsulesTest||qEnvironmentVariableIntValue("PHASEONE_TEST_COLD_SIDEBAR")>0){
    prefs.setValue("lightTheme",app.arguments().contains("--light"));
    prefs.sync();
}
bool updateFixtureWorkersIdle=true;
if(updateUiTest){
    const bool light=app.arguments().contains("--light");prefs.setValue("lightTheme",light);prefs.sync();
    c.rollbackHostEntry=photos.filePath("rollback.py");c.updateVerifyHelper=photos.filePath("verify.py");c.updateSystemdRunner=photos.filePath("fake-systemd");
    const auto file=[](const QString &path,const QByteArray &data,bool executable=false){
        QFile f(path);check(f.open(QIODevice::WriteOnly)&&f.write(data)==data.size(),"write isolated update helper");f.close();
        if(executable)check(f.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner),"mark fake systemd executable");
    };
    file(c.rollbackHostEntry,R"PY(import sys,json
from pathlib import Path
p=Path(__file__).parent
old="2026.12.09-37"
new="2026.12.09-38"
used=(p/"used").exists()
if sys.argv[1:] == ["rollback-info"]:
    if (p/"invalid").exists(): print("invalid");sys.exit(3)
    print(json.dumps({"active":old if used else new,"previous":None if used else old}))
elif sys.argv[1:] == ["apply-rollback",new,old] and not used and not (p/"stale").exists():
    (p/"used").touch()
else:
    print("回滚槽已变化",file=sys.stderr);sys.exit(7)
)PY");
    file(c.updateVerifyHelper,R"PY(import sys,json
from pathlib import Path
p=Path(__file__).parent
assert sys.argv[1:]==['verify-sd','/sd/release.bin']
print(json.dumps(dict(release='2026.12.10-39',sha256='a'*64,active=False,files=12,built_at='2026-12-09T08:00:00Z')))
)PY");
    file(c.updateSystemdRunner,R"PY(#!/usr/bin/python3
import sys
from pathlib import Path
p=Path(__file__).parent
assert sys.argv[-3:]==['apply-sd','/sd/release.bin','a'*64]
if (p/'changed-package').exists(): print('所选更新包已改变，请重新验证',file=sys.stderr);sys.exit(1)
(p/'applied').touch()
)PY",true);
}
int tapSoundEvents=0,wakeSoundEvents=0;
c.sound=[&](const QString &event){
    if(event==SoundFeedback::Tap)++tapSoundEvents;
    if(event==SoundFeedback::Wake)++wakeSoundEvents;
};
c.devices=new QComboBox;c.iso=new QComboBox;c.iso->addItem("50",50);c.iso->addItem("100",100);c.refresh=new QPushButton;c.setIso=new QPushButton;c.capture=new QPushButton;c.cancel=new QPushButton;c.load=new QPushButton;c.features=new QPushButton;c.preview=new QScrollArea;c.preview->setWidget(new QLabel);c.status=new QLabel;c.summary=new QLabel;c.log=new QPlainTextEdit;c.cli=new QLineEdit("/nonexistent");c.whiteBalance={new QComboBox};auto *wb=qobject_cast<QComboBox*>(c.whiteBalance[0]);wb->addItems({"自动","日光","闪光灯"});wb->setCurrentIndex(1);c.color={new QComboBox};QString selected;c.openPhoto=[&](QString s){selected=s;};c.state=[] {return QJsonObject{{"has_image",false}};};
bool listening=false,armed=false,failed=false,publishing=false;int starts=0,stops=0,singles=0;
bool rejectArming=false,armFailed=false;
QString mockWork;
const QString dmaError="Incomplete ISO DMA payload at slot 10201 offset 2064 length 4096; frame discarded\n"
                       "/mnt/phaseone-internal/photos/"+QString(480,'a');
c.startCapture=[&](bool single){if(rejectArming){armFailed=true;return false;}listening=true;if(single)++singles;else ++starts;return true;};
QObject::connect(c.cancel,&QPushButton::clicked,[&]{listening=false;++stops;});
c.state=[&]{return QJsonObject{{"listening",listening},{"has_image",false},{"work",mockWork},{"busy",mockWork=="接收 RAW"||mockWork=="转码 JPEG"},{"ready",armed},{"capture_failed",failed||armFailed},{"arm_failed",armFailed},{"failure_detail",armFailed?QString("后背准备失败：模拟后端错误"):failed?dmaError:QString()},{"frame_receiving",mockWork=="接收 RAW"},{"frame_publishing",publishing}};};
int resetCalls=0,restartCalls=0;
c.resetViewerPreferences=[&]{++resetCalls;return true;};
c.restartViewer=[&]{++restartCalls;};
QFile boardFixture(photos.path()+"/board-fixture");
check(boardFixture.open(QIODevice::WriteOnly),"backlight fixture");
boardFixture.write(R"SH(#!/bin/sh
if [ "$1" = board-status ]; then
    echo '{"backlights":[{"device":"mock","brightness":70,"maximum":100}]}'
elif [ "$1" = board-backlight ]; then
    printf '%s' "$5" > "$(dirname "$0")/brightness-written"
fi
)SH");
boardFixture.close();
check(boardFixture.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner),"backlight fixture executable");
c.cli->setText(boardFixture.fileName());
QFile storageFixture(photos.path()+"/mock-storage.py");
check(storageFixture.open(QIODevice::WriteOnly),"storage fixture");
storageFixture.write(R"PY(import json, sys, time
from pathlib import Path
status = {"internal":{"ready":True,"photo_path":"/internal","free_bytes":38400000000,"total_bytes":64000000000},"sd":{"ready":True,"present":True,"photo_path":"/sd","free_bytes":15500000000,"total_bytes":128000000000}}
command = sys.argv[1]
if command == "status" and Path(__file__).with_name("update-delay-status").exists():
    Path(__file__).with_name("update-status-in-progress").touch()
    time.sleep(1)
failure = Path(__file__).with_name("format-fail")
unmounted = Path(__file__).with_name("internal-unmounted")
host = Path(__file__).with_name("usb-host")
shared = Path(__file__).with_name("usb-shared")
if command == "export":
    shared.touch()
elif command == "end-export":
    shared.unlink(missing_ok=True)
status["host_connected"] = host.exists()
status["exported"] = shared.exists()
if shared.exists():
    status["internal"]["ready"] = False
    if command == "status" and Path(__file__).with_name("usb-delay-status").exists():
        Path(__file__).with_name("usb-status-in-progress").touch()
        time.sleep(1)
elif command == "end-export":
    status["host_connected"] = False  # Original gadget has not re-enumerated yet.
if command != "status":
    Path(__file__).with_name("storage-command").write_text(" ".join(sys.argv[1:]))
if command == "format-medium":
    time.sleep(.15)
    if failure.exists():
        unmounted.touch()
        status = {"error":"照片卷暂时无法重新挂载"}
    else:
        status["formatted_medium"] = sys.argv[2]
elif command == "update-packages":
    status["packages"] = [
        {"name":"release.bin", "path":"/sd/release.bin", "size_bytes":1048576, "release":"v2",
         "built_at":"2026-11-29T11:00:00Z", "latest":True},
        {"name":"legacy.bin", "path":"/sd/legacy.bin", "size_bytes":1048576}]
    if Path(__file__).with_name("empty-update-card").exists(): status["packages"] = []
elif command == "export-logs":
    if Path(__file__).with_name("log-fail").exists():
        status = {"error": "/mnt/phaseone-sd/" + "detail" * 150}
    else:
        mount = "/mnt/phaseone-sd" if sys.argv[2] == "sd" else "/mnt/phaseone-internal"
        status["log_path"] = mount + "/logs/exported.txt"
elif command == "status" and unmounted.exists():
    time.sleep(.4)
    status["internal"]["ready"] = False
if "sd" in status and Path(__file__).with_name("sd-unavailable").exists():
    status["sd"].update(ready=False, present=True, error="SD 卡未找到支持的文件系统")
if "sd" in status and Path(__file__).with_name("sd-absent").exists():
    status["sd"].update(ready=False, present=False, error="已拔出的 SD 卡曾报错")
if "internal" in status and Path(__file__).with_name("internal-unavailable").exists():
    status["internal"].update(ready=False, error="模拟机内卷只读")
print(json.dumps(status))
)PY");
storageFixture.close();
qputenv("PHASEONE_STORAGE_HELPER",storageFixture.fileName().toUtf8());
QString primary,duplicate;
c.selectStorage=[&](QString one,QString two){primary=one;duplicate=two;return true;};
QString formatted;
c.clearAfterFormat=[&](QString medium){formatted=medium;};
bool storageBlocked=false;
c.blockCapture=[&](bool blocked){storageBlocked=blocked;};
int zoomResets=0;
QPoint photoPan;
c.resetPhotoZoom=[&]{++zoomResets;};
c.panPhoto=[&](QPoint delta){photoPan+=delta;};
QFile powerFixture(photos.path()+"/mock-power.py");
check(powerFixture.open(QIODevice::WriteOnly),"power fixture");
powerFixture.write(R"PY(import json
from pathlib import Path
import sys
state = Path(__file__).with_name("power-state")
action = sys.argv[1]
if action in ("on", "off"):
    state.write_text(action)
print(json.dumps({"configured": True, "enabled": not state.exists() or state.read_text() == "on"}))
)PY");
powerFixture.close();
qputenv("PHASEONE_PORT_POWER_HELPER",powerFixture.fileName().toUtf8());
bool blocked=false,workersIdle=true;
c.blockCameraPower=[&](bool value){blocked=value;};
QList<bool> confirmedPower;
c.cameraPowerChanged=[&](bool enabled){confirmedPower.append(enabled);};
c.workersIdle=[&]{return workersIdle&&updateFixtureWorkersIdle;};
QFile batteryFixture(photos.path()+"/mock-battery.py");
check(batteryFixture.open(QIODevice::WriteOnly),"battery fixture");
batteryFixture.write(R"PY(import json, sys
from pathlib import Path
pending = Path(__file__).with_name("battery-startup-pending")
if sys.argv[1:2] == ["--startup"] and pending.exists():
    pending.with_name("battery-startup-attempted").touch()
    print(json.dumps({"connected": False, "battery_adc_error": "sample unavailable"}))
    sys.exit(0)
if Path(__file__).with_name("battery-driver-missing").exists():
    print(json.dumps({"error": "charger IC unavailable"}))
    sys.exit(0)
override = Path(__file__).with_name("battery-complete-override")
if override.is_file():
    print(override.read_text())
    sys.exit(0)
connected = not Path(__file__).with_name("battery-unplugged").exists()
if sys.argv[1:2] == ["--factory-reset-device-power"]:
    import os, importlib.util
    if os.environ.get("PHASEONE_FACTORY_POWER_RESET_TEST"):
        root = Path(__file__).resolve().parent
        assert (root/"reset-fixture-owned").read_text() == "fixture"
        spec = importlib.util.spec_from_file_location("isolated_power",
            os.environ["PHASEONE_TEST_REAL_BATTERY_HELPER"])
        helper = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(helper)
        helper.VOLTAGE_CALIBRATION = root/"legacy-cal.json"
        helper.CHARGE_PROFILE = root/"legacy-charge.json"
        helper.DEVICE_POWER_CONFIG = root/"device-power.json"
        helper.SOC_STATE = root/"synthetic-soc.json"
        helper.CHIP_ID = root/"synthetic-chip-id"
        def forbidden(*args, **kwargs):
            raise AssertionError("UI reset fixture attempted hardware I/O")
        helper.transfer = forbidden
        if (root/"deny-device-power-reset").exists():
            helper.calibration_identity = lambda: None
        try:
            assert helper.reset_device_power_config()["reset"] is True
        except Exception as e:
            print(json.dumps({"error":str(e)}));sys.exit(1)
    Path(__file__).with_name("device-power-reset").touch()
    print(json.dumps({"reset":True}))
    sys.exit(0)
if sys.argv[1:2] == ["--calibrate-voltage"]:
    if connected:
        print(json.dumps({"error": "请拔掉充电器后再校准"}))
        sys.exit(1)
    Path(__file__).with_name("calibration-reference").write_text(sys.argv[2])
    print(json.dumps({"voltage_calibration_factor": int(sys.argv[2]) / 12004}))
    sys.exit(0)
host_power = connected and Path(__file__).with_name("battery-host-power").exists()
sample = {"connected": connected, "charging": connected and not host_power, "millivolts": 11920, "estimate": 72,
          "external_power_only": host_power, "protocol": "无快充协议" if host_power else "USB PD",
          "status": "电池没有在充电" if host_power else "正在充电" if connected else "电池供电",
          "calibration_allowed": not connected, "adc_millivolts": 12004, "voltage_calibration_factor": 0.9929925147}
estimate_file = Path(__file__).with_name("battery-estimate")
if estimate_file.exists():
    sample["estimate"] = int(estimate_file.read_text())
    sample["millivolts"] = 9600 + sample["estimate"] * 180
if host_power:
    sample["soc_estimate"] = 72
    if Path(__file__).with_name("battery-adc-missing").exists():
        del sample["estimate"], sample["millivolts"]
    else:
        sample["estimate"], sample["millivolts"] = 86, 12320
if connected:
    power_file = Path(__file__).with_name("battery-charge-milliwatts")
    charge_power = int(power_file.read_text()) if power_file.exists() else 14304
    sample["charge_milliwatts"] = 0 if host_power else charge_power
    if host_power and Path(__file__).with_name("battery-net-discharge").exists():
        sample["discharge_milliwatts"] = 12400
else:
    power_file = Path(__file__).with_name("battery-discharge-milliwatts")
    sample["discharge_milliwatts"] = int(power_file.read_text()) if power_file.exists() else 4200
net_power = Path(__file__).with_name("battery-net-power-milliwatts")
if net_power.exists():
    watts = int(net_power.read_text())
    sample["charge_milliwatts"] = max(0, watts)
    sample["discharge_milliwatts"] = max(0, -watts)
if Path(__file__).with_name("battery-adc-missing").exists():
    sample.pop("charge_milliwatts", None)
    sample.pop("discharge_milliwatts", None)
print(json.dumps(sample))
)PY");
batteryFixture.close();
qputenv("PHASEONE_BATTERY_HELPER",batteryFixture.fileName().toUtf8());
QFile settingsFixture(photos.path()+"/mock-settings.py");
check(settingsFixture.open(QIODevice::WriteOnly),"settings fixture");
settingsFixture.write(R"PY(import json, sys
from pathlib import Path
command = sys.argv[1]
request = sys.stdin.read() if command in ("wifi-connect", "wifi-radio", "hotspot-start", "hotspot-save", "set-time", "auto-time-set") else ""
if request:
    Path(__file__).with_name("settings-input").write_text(command + " " + request)
if command in ("auto-time-status", "auto-time-set"):
    mode = Path(__file__).with_name("network-time-off")
    if command == "auto-time-set":
        if json.loads(request)["enabled"]:
            mode.unlink(missing_ok=True)
        else:
            mode.touch()
    print(json.dumps({"enabled": not mode.exists()}))
    sys.exit(0)
if command == "set-time":
    value = json.loads(request)["unix_seconds"]
    assert type(value) is int
    print(json.dumps({"unix_seconds":value}))
    sys.exit(0)
base = Path(__file__).parent
ap = base / "fixture-hotspot"
wifi_off = base / "fixture-wifi-off"
station = base / "fixture-wifi-station"
band = base / "fixture-hotspot-band"
ap_kept_radio = base / "fixture-ap-kept-radio"
channels = {"2.4": "6", "5": "36"}
configured_band = band.read_text() if band.exists() else "2.4"
if command in ("hotspot-start", "hotspot-stop", "hotspot-save"):
    with (base / "hotspot-mutations").open("a") as log:
        log.write(command + "\n")
if command == "wifi-off-all":
    (base / "wifi-power-saver").touch()
    ap_kept_radio.unlink(missing_ok=True)
    ap.unlink(missing_ok=True)
    station.unlink(missing_ok=True)
    wifi_off.touch()
elif command == "hotspot-start":
    # Latch the live channel until this AP session stops.
    ap.write_text(channels[json.loads(request).get("band", configured_band)])
    ap_kept_radio.touch()
    wifi_off.touch()
    station.unlink(missing_ok=True)
elif command == "hotspot-stop":
    wifi_off.touch()
    ap.unlink(missing_ok=True)
elif command == "hotspot-save":
    if ap.exists():
        sys.exit("Hotspot settings are locked while the AP is active")
    configured_band = json.loads(request)["band"]
    band.write_text(configured_band)
elif command == "wifi-radio":
    ap_kept_radio.unlink(missing_ok=True)
    if json.loads(request)["enabled"]:
        ap.unlink(missing_ok=True)
        wifi_off.unlink(missing_ok=True)
    else:
        wifi_off.touch()
        station.unlink(missing_ok=True)
elif command == "wifi-connect":
    station.write_text(json.loads(request)["ssid"])
active_channel = ap.read_text() if ap.exists() else None
active_band = "5" if active_channel == channels["5"] else "2.4"
wifi_enabled = active_channel is None and not wifi_off.exists()
wireless = {"interface":"wlan0", "wifi_enabled":wifi_enabled,
            "radio_enabled":active_channel is not None or wifi_enabled or ap_kept_radio.exists(), "hotspot_supported":True,
            "status":"个人热点已开启" if active_channel else "未连接" if wifi_enabled else "Wi-Fi 已关闭",
            "hotspot_ssid":"DigiBack_Carrier_4567", "hotspot_password":"AB23CD4567",
            "hotspot_active":active_channel is not None,
            "hotspot_band":active_band if active_channel else configured_band,
            "hotspot_address":"10.42.0.1" if active_channel else None}
ssid = station.read_text() if station.exists() else ""
wireless["known_networks"] = [{"ssid":"Saved Nearby", "security":"wpa-psk"},
                              {"ssid":"Saved Away", "security":"wpa-psk"}]
wireless["networks"] = []
if ssid:
    wireless["status"] = "已连接"
    wireless["station_uuid"] = "example-profile"
    wireless["connected_ssid"] = ssid
    wireless["known_networks"].append({"ssid":ssid, "security":""})
    wireless["networks"].extend([{"ssid":ssid, "signal":85, "bssid":"02:00:00:00:00:01", "security":""},
                                 {"ssid":ssid, "signal":42, "bssid":"02:00:00:00:00:02", "security":"", "in_use":True}])
if command == "wifi-scan":
    other = "Fresh Neighbor" if ssid else "Fixture Wi-Fi"
    wireless["networks"].extend([{"ssid":other, "signal":83, "bssid":"02:00:00:00:00:03", "security":""},
                                 {"ssid":"Saved Nearby", "signal":80, "security":"WPA2"},
                                 {"ssid":"Saved Nearby", "signal":15, "security":"WPA2"}])
identity = {"board_model":"TS1F fixture", "cpu":"RK3566", "cpu_cores":4, "serial_number":"AB23CD4567",
            "emmc":{"model":"FixtureMMC", "remaining_percent":[90, 100], "reserve_state":"normal"},
            "wireless":{"model":"Realtek RTL8812CU","mac_address":"02:13:24:35:46:57","usb_id":"0bda:c812"}}
if ssid:
    identity["wireless"]["connection"] = {"ssid":ssid, "interface":"wlan0",
        "ipv4":{"addresses":["192.0.2.12/24"], "gateway":"192.0.2.1", "dns":["192.0.2.53"]},
        "ipv6":{"addresses":["2001:db8::12/64"], "gateway":"fe80::1", "dns":["2001:db8::53"]}}
telemetry = {"cpu_percent":17, "gpu_percent":4.2, "temperatures":[{"name":"SoC", "celsius":49.3}]}
print(json.dumps({"identity":identity, "telemetry":telemetry}.get(command,wireless)))
)PY");
settingsFixture.close();
qputenv("PHASEONE_SETTINGS_HELPER",settingsFixture.fileName().toUtf8());
QFile albumFixture(photos.path()+"/mock-album-share.py");
check(albumFixture.open(QIODevice::WriteOnly),"album sharing fixture");
albumFixture.write(R"PY(import json, signal, sys, time
from pathlib import Path
if sys.argv[1] == "delete":
    Path(__file__).with_name("album-delete-request").write_text(sys.stdin.read())
    print(json.dumps({"files": 2}))
elif sys.argv[1] == "remote-list":
    sys.stdin.read()
    print(json.dumps({"servers": [], "protocols": [{"id":"webdav","supported":True}]}))
elif sys.argv[1] == "smart":
    sys.stdin.read()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    qr = ["0"*21]*21
    print(json.dumps({"ready":True, "ssid":"DigiBack_Carrier_4567", "password":"AB23CD4567",
                      "url":"http://db.link/a7k2m9", "ip_url":"http://10.42.0.1/a7k2m9",
                      "qr":qr, "wifi_qr":qr}), flush=True)
    time.sleep(20)
)PY");
albumFixture.close();
qputenv("PHASEONE_SHARE_HELPER",albumFixture.fileName().toUtf8());
QFile rotationFixture(photos.path()+"/rotation.py");
check(rotationFixture.open(QIODevice::WriteOnly),"rotation fixture");
rotationFixture.write(R"PY(from pathlib import Path
import json, sys, time
root=Path(__file__).parent
command=sys.argv[1]
if command in ("normal", "reverse"):
    if (root/"rotation-delay").exists(): time.sleep(.3)
    if (root/"rotation-fail").exists(): sys.exit(1)
    (root/"rotation").write_text(command)
else:
    if command=="hdmi-status" and (root/"hdmi-delay").exists():
        (root/"hdmi-polling").touch()
        time.sleep(.8)
    if command=="hdmi-mirror":
        (root/"hdmi-changed").write_text(sys.argv[2]+" "+sys.argv[3])
    connected=(root/"hdmi-connected").exists()
    modes=[{"mode":"1920x1080","rate":"60.00","current":command=="hdmi-mirror"}] if connected else []
    geometry=[1920,1080,0,0] if connected and command=="hdmi-mirror" else []
    print(json.dumps({"connector":"HDMI-1","connected":connected,"modes":modes,"geometry":geometry}))
)PY");
rotationFixture.close();
qputenv("PHASEONE_DISPLAY_HELPER",rotationFixture.fileName().toUtf8());
QFile displayFixture(photos.path()+"/xset");
check(displayFixture.open(QIODevice::WriteOnly),"display fixture");
displayFixture.write(R"SH(#!/bin/sh
root=$(dirname "$0")
if [ "$1" = q ]; then
    state=On
    if [ -f "$root/display-off" ]; then state=Off; fi
    printf 'Monitor is %s\n' "$state"
    printf '%s' "$state" > "$root/display-observed"
elif [ "$1" = +dpms ] || [ "$1" = -dpms ]; then
    printf '%s' "$*" > "$root/display-timeout"
elif [ "$*" = 'dpms force on' ]; then
    rm -f "$root/display-off"
    touch "$root/display-woke"
fi
)SH");
displayFixture.close();
check(displayFixture.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner),"display fixture executable");
qputenv("PATH",photos.path().toUtf8()+":"+qgetenv("PATH"));
const bool touchWakeTest=qEnvironmentVariableIntValue("PHASEONE_TEST_TOUCH_WAKE")==1;
if(touchWakeTest){
    QFile helper(photos.path()+"/mock-power-events.py");
    check(helper.open(QIODevice::WriteOnly),"screen guard power-event fixture");
    helper.write(R"PY(import json, select, sys
from pathlib import Path
root = Path(__file__).parent
def send(event, **data):
    print(json.dumps(dict(event=event, **data)), flush=True)
send("power-ready")
while True:
    if select.select([sys.stdin], [], [], .05)[0]:
        command = sys.stdin.readline()
        if not command:
            break
        command = command.strip()
        (root / "screen-policy").write_text(command)
        if command == "screen-off":
            (root / "display-off").touch()
            send("display-state", screen_on=False)
    power_key = root / "power-key-pressed"
    if power_key.exists():
        power_key.unlink()
        send("power-key", screen_on=not (root / "display-off").exists())
)PY");
    helper.close();
    qputenv("PHASEONE_DIAGNOSTICS_HELPER",helper.fileName().toUtf8());
    qputenv("PHASEONE_DIAGNOSTIC_TEST_KEYS","1");
}
const QString batteryProtectionTest=qEnvironmentVariable("PHASEONE_TEST_BATTERY_PROTECTION");
const QString runtimeScreenshot=qEnvironmentVariable("PHASEONE_TEST_BATTERY_RUNTIME_SCREENSHOT");
const bool batteryRuntimeTest=qEnvironmentVariableIntValue("PHASEONE_TEST_BATTERY_RUNTIME")==1;
const bool thermalProtectionTest=qEnvironmentVariableIntValue("PHASEONE_TEST_THERMAL_PROTECTION")==1;
const QString shutdownRecord=photos.path()+"/poweroff-called";
const QString pendingStartupSample=photos.path()+"/battery-startup-pending";
QWidget *root=nullptr,*startupWarning=nullptr;
int startupDecisions=0;
auto setBatteryEstimate=[&](int estimate){
    QFile fixture(photos.path()+"/battery-estimate");
    check(fixture.open(QIODevice::WriteOnly),"set battery percentage fixture");
    fixture.write(QByteArray::number(estimate));
};
if(!batteryProtectionTest.isEmpty()||thermalProtectionTest){
    QFile fakePoweroff(photos.path()+"/fake-poweroff");
    check(fakePoweroff.open(QIODevice::WriteOnly),"simulated poweroff program");
    fakePoweroff.write("#!/bin/sh\n[ \"$1\" = poweroff ] || exit 1\nprintf 'poweroff\\n' >> \"$(dirname \"$0\")/poweroff-called\"\n");
    fakePoweroff.close();
    check(fakePoweroff.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner),"mark simulated poweroff executable");
    qputenv("PHASEONE_POWEROFF_TOOL",fakePoweroff.fileName().toUtf8());
    if(!batteryProtectionTest.isEmpty()){
        setBatteryEstimate(batteryProtectionTest=="startup-zero"?0:batteryProtectionTest=="startup"?1:2);
        QFile pending(pendingStartupSample);
        check(pending.open(QIODevice::WriteOnly),"hold the first valid startup battery sample");
        QFile usbHost(photos.path()+"/usb-host");
        check(usbHost.open(QIODevice::WriteOnly),"simulate an OTG host at startup");
        c.startupBatteryReady=[&](QWidget *warning){
            check(root&&!root->isVisible(),"desktop stays hidden until the startup battery decision");
            ++startupDecisions;
            startupWarning=warning;
            if(!warning)root->show();
        };
    }
}
const QString thermalFixture=photos.path()+"/thermal";
qputenv("PHASEONE_THERMAL_ROOT",thermalFixture.toUtf8());
auto writeTemperatureFile=[](const QString &path,const QByteArray &data){
    QFile fixture(path);
    check(fixture.open(QIODevice::WriteOnly),"write simulated thermal sensor file");
    check(fixture.write(data)==data.size(),"store simulated thermal sensor value");
};
auto setCpuTemperature=[&](int value){writeTemperatureFile(thermalFixture+"/thermal_zone1/temp",QByteArray::number(value));};
if(thermalProtectionTest){
    check(QDir().mkpath(thermalFixture+"/thermal_zone0")&&QDir().mkpath(thermalFixture+"/thermal_zone1"),"create fake CPU and GPU thermal zones");
    writeTemperatureFile(thermalFixture+"/thermal_zone0/type","gpu-thermal\n");
    writeTemperatureFile(thermalFixture+"/thermal_zone0/temp","110000\n");
    writeTemperatureFile(thermalFixture+"/thermal_zone1/type","soc-thermal\n");
    setCpuTemperature(79000);
}
root=createTouchShell(c);root->resize(1920,1080);
if((r62PageTest||r61PageTest||updateUiTest||settingsCapsulesTest||quickStorageTest)&&app.arguments().contains("--compact"))root->resize(1280,720);
QWidget updateNativeOwner;
if(updateUiTest){
    // Match Viewer::setCentralWidget(shell), not a standalone themed window:
    // rollback dialogs parent window() but must source styles from the Shell.
    updateNativeOwner.setObjectName("unstyledViewerFixture");
    updateNativeOwner.resize(root->size());
    root->setParent(&updateNativeOwner);
    root->setGeometry(updateNativeOwner.rect());
    updateNativeOwner.show();
}
if(batteryProtectionTest.isEmpty())root->show();
const int coldSidebar=qEnvironmentVariableIntValue("PHASEONE_TEST_COLD_SIDEBAR");
if(coldSidebar>0){
    wait(5);
    check(root->property("lightTheme").toBool()==app.arguments().contains("--light"),"cold sidebar fixture theme");
    auto *settings=root->findChild<QWidget*>("settingsNav");
    check(settings,"sidebar constructed");
    const auto rows=settings->findChildren<QPushButton*>("moduleEntry",Qt::FindDirectChildrenOnly);
    check(coldSidebar<=rows.size(),"valid sidebar row fixture");
    auto *row=rows[coldSidebar-1];
    auto *settingsPage=settings;
    while(settingsPage&&settingsPage->property("role")!="settings")settingsPage=settingsPage->parentWidget();
    check(settingsPage,"settings page found");
    int clicks=0;QObject::connect(row,&QPushButton::clicked,root,[&]{++clicks;});
    for(auto *sc:root->findChildren<QShortcut*>())
        if(sc->key()==QKeySequence("Ctrl+Down"))QMetaObject::invokeMethod(sc,"activated");
    checkEventually([&]{return settingsPage->isVisible()&&settingsPage->y()<0&&settingsPage->y()>-50;},
                    "opening settings reaches a visible stable sidebar row",170);
    const QPoint global=root->mapToGlobal(row->mapTo(settingsPage,row->rect().center()));
    auto *native=root->windowHandle();
    check(native,"native dispatch surface");
    for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
        const auto pos=native->mapFromGlobal(global);
        QMouseEvent event(type,pos,global,Qt::LeftButton,type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(native,&event);
        if(type==QEvent::MouseButtonPress)
            check(root->property("currentPage")=="settings","opening press hands off Settings before the release");
    }
    checkEventually([&]{return clicks==1&&row->isChecked()&&root->property("currentPage")=="settings";},
                    "first native sidebar press selects exactly once");
    qInfo()<<"cold opening sidebar native press passed"<<row->accessibleName();
    // Let fixture subprocess completion dispatch before destroying the shell.
    wait(350);
    check(clicks==1&&row->isChecked(),"no duplicate activation after the first tap");
    delete root;return 0;
}
 wait(100);check(root->cursor().shape()==Qt::BlankCursor,"cursor hidden");
 if(r61PageTest){int result=checkR61PowerUsbSound(root,photos);wait(320);delete root;return result;}
 if(r62PageTest){int result=checkR62AboutEdge(root);wait(320);delete root;return result;}
  if(albumOnly||albumTouch||gpuSweep){
     checkAlbumShell(root,photos,albumTouch,gpuSweep);
     delete root;
     return 0;
 }
if(quickStorageTest){
    QPushButton *storage=nullptr,*battery=nullptr;
    for(auto *b:root->findChildren<QPushButton*>()){
        if(b->accessibleName()=="—")storage=b;
        if(b->accessibleName()=="电池")battery=b;
    }
    check(storage&&battery,"original homepage controls");
    checkEventually([&]{return storage->accessibleDescription()=="38.4G 机内剩余";},"unchanged compact storage reading");
    storage->click();wait(300);
    auto *panel=root->findChild<QWidget*>("quickPanel");
    const auto tiles=panel->findChildren<QPushButton*>("gaugeTile");
    check(panel->isVisible()&&tiles.size()==2&&tiles[0]->width()==tiles[1]->width(),"equal rendered capacity cards");
    check(tiles[0]->accessibleDescription()=="38.4 GB"&&tiles[1]->accessibleDescription()=="15.5 GB","both use actual free bytes");
    auto *hint=panel->findChild<QLabel*>("quickStorageHint");
    auto *dest=panel->findChild<QLabel*>("quickStorageDestination");
    check(hint&&dest&&hint->visibleRegion().boundingRect()==hint->rect(),"full guidance visible without scrolling");
    check(dest->text()=="保存位置：机内存储","initial destination");
    const auto tap=[](QPushButton *b){QTest::mouseClick(b,Qt::LeftButton,Qt::NoModifier,QPoint(20,20));};
    tap(tiles[0]);check(tiles[0]->isChecked()&&!tiles[1]->isChecked(),"cannot clear last location");
    tap(tiles[1]);
    checkEventually([&]{return primary=="/internal"&&duplicate=="/sd"&&dest->text()=="保存位置：同时保存";},"card corner selects dual saving");
    const auto screenshot=QString("storage-%1-%2.png").arg(root->property("lightTheme").toBool()?"light":"dark").arg(root->width());
    check(panel->grab().save(snapshotPath(screenshot)),"save rendered panel");
    tap(tiles[0]);
    checkEventually([&]{return primary=="/sd"&&duplicate.isEmpty();},"SD-only remains selectable");
    tap(tiles[0]);tap(tiles[1]);
    checkEventually([&]{return primary=="/internal"&&duplicate.isEmpty();},"back to internal");
    QFile absent(photos.filePath("sd-absent"));
    check(absent.open(QIODevice::WriteOnly),"simulate unplugging SD");absent.close();
    checkEventually([&]{return !tiles[1]->isEnabled()&&tiles[1]->accessibleDescription()=="无SD";},"absent SD disabled, reads unavailable");
    check(!panel->findChild<QTextEdit*>("storageErrorDetail")->isVisible(),"absent optional media isn't a fault");
    check(absent.remove(),"remove absent fixture");
    QFile fault(photos.filePath("sd-unavailable"));
    check(fault.open(QIODevice::WriteOnly),"simulate faulty SD");fault.close();
    checkEventually([&]{return panel->findChild<QTextEdit*>("storageErrorDetail")->toPlainText().contains("未找到支持的文件系统");},
                    "media failure still shows readable cause");
    storage->click();wait(300);battery->click();wait(300);
    check(panel->isVisible()&&panel->styleSheet().isEmpty(),"other capsules keep original styles");
    wait(300);delete root;return 0;
}
if(settingsCapsulesTest){
    const auto namedButton=[&](const QString &name)->QPushButton*{
        for(auto *button:root->findChildren<QPushButton*>())
            if(button->isVisible()&&(button->text()==name||button->accessibleName()==name))return button;
        return nullptr;
    };
    for(auto *sc:root->findChildren<QShortcut*>())
        if(sc->key()==QKeySequence("Ctrl+Down"))QMetaObject::invokeMethod(sc,"activated");
    checkEventually([&]{return root->property("currentPage")=="settings";},"open settings");
    wait(380);
    auto *system=namedButton("系统");
    check(system,"find System settings category");
    system->click();
    wait(330);
    auto *date=namedButton("日期与时间     ›");
    check(date,"open Date and Time");
    date->click();
    auto *autoTime=root->findChild<QCheckBox*>("networkTimeSync");
    checkEventually([&]{return autoTime&&autoTime->isVisible()&&autoTime->isEnabled()&&autoTime->isChecked();},
                    "automatic time sync defaults on after helper readback");
    autoTime->click();
    checkEventually([&]{return autoTime->isEnabled()&&!autoTime->isChecked()&&QFileInfo::exists(photos.filePath("network-time-off"));},
                    "user can turn automatic time off");
    check(namedButton("手动设置时间"),"manual date entry remains available");
    autoTime->click();
    checkEventually([&]{return autoTime->isEnabled()&&autoTime->isChecked()&&!QFileInfo::exists(photos.filePath("network-time-off"));},
                    "user can re-enable automatic time");
    auto *camera=namedButton("相机");
    check(camera,"find Camera settings category");
    touchTap(camera,camera->rect().center());
    wait(400);
    check(root->property("lightTheme").toBool()==app.arguments().contains("--light"),"verify appearance");
    check(!namedButton("接收状态"),"Camera settings does not duplicate the homepage work capsule");
    const auto visibleLabel=[&](const QString &name)->QLabel*{
        for(auto *label:root->findChildren<QLabel*>())
            if(label->isVisible()&&label->text()==name)return label;
        return nullptr;
    };
    check(!namedButton("后背与感光度")&&!visibleLabel("拍摄"),"Camera settings has no duplicated back capsule or empty shooting section");
    check(visibleLabel("照片输出")&&visibleLabel("照片命名")&&visibleLabel("型号-序列号-累计拍摄张数"),"Camera settings retain photo output");
    const auto wheelVisible=[&](const char *label){
        for(auto *w:root->findChildren<QWidget*>("settingsOptionWheel"))
            if(w->accessibleName()==QString::fromUtf8(label)&&w->isVisible())return true;
        return false;
    };
    check(wheelVisible("RAW 接收后")&&wheelVisible("照片目录"),"Camera retains output and folder pickers");
    const auto prefix=QString("settings-capsules-%1-%2").arg(app.arguments().contains("--light")?"light":"dark").arg(root->width());
    check(root->grab().save(snapshotPath(prefix+".png")),"save Camera settings frame");
    auto *quick=root->findChild<QWidget*>("quickPanel");
    check(quick&&!quick->isVisible(),"no capsule opens when entering Camera settings");
    const auto escape=[&]{QKeyEvent evt(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(root,&evt);};
    escape();
    checkEventually([&]{return root->property("currentPage")=="home";},"return to home");
    auto *back=namedButton("后背");
    check(back,"home camera capsule remains available");
    QTest::mouseClick(back,Qt::LeftButton);
    checkEventually([&]{auto *iso=root->findChild<QWidget*>("isoWheel");return quick->isVisible()&&iso&&iso->isVisible();},"home back capsule opens ISO control");
    escape();
    checkEventually([&]{return !quick->isVisible();},"home back capsule dismisses");
    auto *work=namedButton("待拍摄");
    check(work,"home work capsule remains available");
    QTest::mouseClick(work,Qt::LeftButton);
    checkEventually([&]{return quick->isVisible();},"home work capsule opens");
    delete root;
    return 0;
}
if(updateUiTest){
    const QString prefix=QString("update-%1-%2-").arg(root->property("lightTheme").toBool()?"light":"dark").arg(root->width());
    auto shot=[&](QWidget *w,QString token){wait(150);check(w->grab().save(snapshotPath(prefix+token+".png")),"save update UI frame");};
    auto btn=[](QWidget *w,QString text)->QAbstractButton*{
        if(w)for(auto *b:w->findChildren<QAbstractButton*>())if(b->isVisible()&&(b->text()==text||b->accessibleName()==text))return b;
        return nullptr;
    };
    auto hits=[&](QAbstractButton *b){
        check(b&&b->isVisible(),"touch target shown");auto *top=b->window();
        for(auto pt:{QPoint(12,12),QPoint(b->width()-13,12),QPoint(12,b->height()-13),QPoint(b->width()-13,b->height()-13),b->rect().center()}){
            const auto at=b->mapTo(top,pt);auto *hit=top->childAt(at);
            if(!top->rect().contains(at)||!(hit==b||(hit&&b->isAncestorOf(hit))))throw std::runtime_error(
                QString("button [%1] clipped or covered at (%2,%3) in %4×%5; target %6×%7")
                   .arg(b->text()).arg(at.x()).arg(at.y()).arg(top->width()).arg(top->height()).arg(b->width()).arg(b->height()).toStdString());
        }
    };
    auto click=[&](QWidget *w,QString t){auto *b=btn(w,t);if(!b)throw std::runtime_error(("missing button "+t).toStdString());b->click();};
    auto marker=[&](QString n){QFile f(photos.filePath(n));check(f.open(QIODevice::WriteOnly),"mock state marker");};
    for(auto *sc:root->findChildren<QShortcut*>())if(sc->key()==QKeySequence("Ctrl+Down"))QMetaObject::invokeMethod(sc,"activated");
    checkEventually([&]{return root->property("currentPage")=="settings";},"open settings");wait(380);
    click(root,"系统");wait(200);click(root,"软件更新     ›");
    auto *active=root->findChild<QLabel*>("updateActiveVersion"),*previous=root->findChild<QLabel*>("rollbackStatus");
    auto *rollback=root->findChild<QPushButton*>("rollbackAction"),*scan=root->findChild<QPushButton*>("updateScan");
    auto *list=root->findChild<QListWidget*>("updatePackageList");
    check(active&&previous&&rollback&&scan&&list,"find real update page controls");
    checkEventually([&]{return active->text().contains("09-38")&&previous->text().contains("09-37")&&scan->isEnabled();},"host-state and SD ready");
    shot(root,"home");hits(scan);hits(rollback);touchTap(rollback,rollback->rect().center());wait(180);auto *dlg=QApplication::activeModalWidget();check(dlg,"rollback review sheet opened");
    check(dlg->parentWidget()==&updateNativeOwner&&updateNativeOwner.styleSheet().isEmpty(),"rollback dialog owned by unstyled outer window");
    check(dlg->property("lightTheme")==root->property("lightTheme")&&!dlg->styleSheet().isEmpty(),"rollback explicitly sources Shell theme");
    const bool narrow=root->width()<=1400;
    auto verifyText=[&](const char *id,int px){
        auto *label=dlg->findChild<QLabel*>(id);
        if(!label||label->font().pixelSize()!=px)throw std::runtime_error(
            QString("rollback style [%1] font %2, expected %3").arg(id).arg(label?label->font().pixelSize():-999).arg(px).toStdString());
        check(label->isVisible()&&label->height()>=label->fontMetrics().height(),"rollback text fits");
    };
    verifyText("rollbackHeading",narrow?42:48);
    verifyText("rollbackFromVersion",narrow?38:46);verifyText("rollbackToVersion",narrow?38:46);
    verifyText("updateSheetBody",narrow?29:32);verifyText("rollbackWarning",narrow?29:32);
    check(dlg->width()==(narrow?960:1180)&&dlg->height()<=(narrow?570:690),"rollback review fits and uses intended width");
    {
        auto whole=root->grab();const auto sheet=dlg->grab();QPainter painter(&whole);
        painter.fillRect(root->rect(),QColor(8,12,20,114));
        const QPoint at((root->width()-dlg->width())/2,(root->height()-dlg->height())/2);
        QPainterPath shape;shape.addRoundedRect(QRectF(QRect(at,dlg->size())),32,32);
        painter.setRenderHint(QPainter::Antialiasing);painter.setClipPath(shape);painter.drawPixmap(at,sheet);painter.end();
        check(whole.save(snapshotPath(prefix+"rollback-in-context.png")),"save full-size rollback review context");
    }
    shot(dlg,"rollback");hits(btn(dlg,"取消"));hits(btn(dlg,"确认回滚"));click(dlg,"取消");wait(80);check(!QFile::exists(photos.filePath("used")),"cancel preserves slot");
    marker("empty-update-card");scan->click();
    auto *feedback=root->findChild<QLabel*>("updateFeedback");
    checkEventually([&]{return feedback&&feedback->text().contains("没有找到")&&list->count()==0;},"empty inserted card is distinct from no card");
    QFile::remove(photos.filePath("empty-update-card"));checkEventually([&]{return scan->isEnabled();},"may rescan");
    scan->click();checkEventually([&]{return list->count()==2;},"scan lists two packages");shot(root,"packages");
    check(!QFile::exists(photos.filePath("applied")),"scan cannot install");
    list->itemClicked(list->item(0));checkEventually([&]{auto *b=btn(QApplication::activeModalWidget(),"安装更新");return b&&b->isEnabled();},"verifies package before enabling install");
    dlg=QApplication::activeModalWidget();shot(dlg,"install");hits(btn(dlg,"取消"));hits(btn(dlg,"安装更新"));click(dlg,"取消");wait(100);check(!QFile::exists(photos.filePath("applied")),"review and cancel cannot apply update");
    list->itemClicked(list->item(0));checkEventually([&]{auto *b=btn(QApplication::activeModalWidget(),"安装更新");return b&&b->isEnabled();},"verify package again");
    marker("changed-package");click(QApplication::activeModalWidget(),"安装更新");
    checkEventually([&]{return btn(QApplication::activeModalWidget(),"关闭")!=nullptr;},"replacement after verification fails safely");
    check(!QFile::exists(photos.filePath("applied")),"changed package never activates");click(QApplication::activeModalWidget(),"关闭");wait(100);
    QFile::remove(photos.filePath("changed-package"));list->itemClicked(list->item(0));checkEventually([&]{auto *b=btn(QApplication::activeModalWidget(),"安装更新");return b&&b->isEnabled();},"manual reopen freshly verifies");
    click(QApplication::activeModalWidget(),"安装更新");checkEventually([&]{return QFile::exists(photos.filePath("applied"));},"explicit install uses original digest in protected command");
    checkEventually([&]{return btn(QApplication::activeModalWidget(),"关闭")!=nullptr;},"successful fake apply dismissible");click(QApplication::activeModalWidget(),"关闭");wait(100);
    rollback->click();dlg=QApplication::activeModalWidget();marker("stale");click(dlg,"确认回滚");
    for(int tap=0;tap<20;++tap){
        wait(125);auto *confirm=btn(dlg,"确认回滚");
        if(!confirm||!confirm->property("rollbackDeferred").toBool())break;
        confirm->click();
    }
    checkEventually([&]{return btn(dlg,"完成")!=nullptr;},"stale rollback reports failure");
    check(!QFile::exists(photos.filePath("used")),"stale rollback cannot consume helper slot");click(dlg,"完成");wait(100);QFile::remove(photos.filePath("stale"));
    checkEventually([&]{return rollback->isEnabled();},"rollback status refreshed");
    rollback->click();dlg=QApplication::activeModalWidget();check(dlg,"open verified rollback target");
    updateFixtureWorkersIdle=false;click(dlg,"确认回滚");
    auto *retryConfirm=btn(dlg,"确认回滚");check(retryConfirm&&retryConfirm->property("rollbackDeferred").toBool()
        &&dlg->findChild<QLabel*>("updateSheetBody")->text().contains("稍候")&&!QFile::exists(photos.filePath("used")),
        "busy rollback retains original confirmation and never invokes protected helper");
    qInfo("Busy rollback reported; waiting alone must not invoke protected helper");
    wait(180);check(!QFile::exists(photos.filePath("used")),"no automatic retry");
    updateFixtureWorkersIdle=true;
    for(int tap=0;tap<20;++tap){
        wait(125);auto *confirm=btn(dlg,"确认回滚");if(!confirm)break;
        confirm->click();if(!confirm->property("rollbackDeferred").toBool())break;
    }

    checkEventually([&]{return previous->text().contains("无回滚包可用")&&!rollback->isVisible()&&active->text().contains("09-37");},"successful rollback consumes slot and updates current version");
    checkEventually([&]{return btn(QApplication::activeModalWidget(),"完成")!=nullptr;},"successful rollback dismissible");click(QApplication::activeModalWidget(),"完成");marker("sd-absent");
    checkEventually([&]{return list->count()==0&&!scan->isEnabled();},"media removal clears scan list");shot(root,"empty");
    click(root,"‹ 返回系统");wait(180);click(root,"软件更新     ›");checkEventually([&]{return previous->text().contains("无回滚包可用")&&!rollback->isVisible();},"empty persists on revisit");
    marker("invalid");click(root,"‹ 返回系统");wait(180);click(root,"软件更新     ›");
    auto *retry=root->findChild<QPushButton*>("rollbackRetry");checkEventually([&]{return retry&&retry->isVisible()&&!rollback->isVisible();},"invalid info not mistaken for empty");
    QFile::remove(photos.filePath("invalid"));retry->click();checkEventually([&]{return previous->text().contains("无回滚包可用")&&!retry->isVisible();},"manual retry recovers");
    delete root;return 0;
}
#include "diagnostic_motion_scenario.inc"
if(batteryRuntimeTest){
    QPushButton *capsule=nullptr;
    for(auto *candidate:root->findChildren<QPushButton*>())
        if(candidate->accessibleName()=="电池")capsule=candidate;
    check(capsule,"find home battery capsule");
    const auto labelIs=[&](const QString &label){return capsule->accessibleDescription().endsWith(" · "+label);};
    checkEventually([&]{return labelIs("约 30 分钟充满");},"show initial charge ETA without the former 20 s warmup",13000);
    const auto netPower=photos.filePath("battery-net-power-milliwatts");
    writeTemperatureFile(netPower,"8000");
    wait(2400);
    check(labelIs("约 30 分钟充满"),"a one-sample charging power change does not rewrite the estimate");
    writeTemperatureFile(netPower,"9000");
    wait(2400);
    check(labelIs("约 30 分钟充满"),"ordinary charging fluctuations keep the visible estimate stable");
    writeTemperatureFile(netPower,"120");
    checkEventually([&]{return capsule->accessibleDescription()=="72% 电池 · 外部供电";},
                    "near-zero power shows the outlet and hides the time row");
    for(const auto &small:QList<QByteArray>{"-350","170","-300"}){
        writeTemperatureFile(netPower,small);
        wait(2400);
        check(capsule->accessibleDescription()=="72% 电池 · 外部供电","alternating near-zero power keeps the time row hidden");
    }
    const auto unplugged=photos.filePath("battery-unplugged");
    const auto power=photos.filePath("battery-discharge-milliwatts");
    setBatteryEstimate(62);
    check(QFile::remove(netPower),"clear the near-zero fixture");
    writeTemperatureFile(power,"4800");
    writeTemperatureFile(unplugged,{});
    auto *gauge=root->findChild<QWidget*>("chargePowerGauge");
    check(gauge,"find net battery power gauge");
    checkEventually([&]{return labelIs("估算中")&&gauge->accessibleDescription()=="−4.8 W";},
                    "collect samples after switching to battery");
    writeTemperatureFile(power,"6200");
    checkEventually([&]{return labelIs("约 2 小时 40 分续航");},"large discharging power change refreshes on the next sample");
    if(!runtimeScreenshot.isEmpty())
        check(root->grab().save(runtimeScreenshot),"save production battery runtime rendering");
    setBatteryEstimate(2);
    writeTemperatureFile(power,"8000");
    checkEventually([&]{return labelIs("续航不足 10 分钟");},"show the short-runtime label");
    check(QFile::remove(unplugged),"restore charging input");
    checkEventually([&]{return labelIs("估算中");},"charging clears a previous discharge estimate");
    delete root;
    return 0;
}
if(qEnvironmentVariableIsSet("PHASEONE_FACTORY_POWER_RESET_TEST")){
    const auto visibleButton=[](QWidget *w,const QString &name)->QAbstractButton*{
        if(w)for(auto *b:w->findChildren<QAbstractButton*>())
            if(b->isVisible()&&(b->text()==name||b->accessibleName()==name))return b;
        throw std::runtime_error(("factory reset: missing "+name).toStdString());
    };
    const auto answer=[&](const QString &name){visibleButton(QApplication::activeModalWidget(),name)->click();};
    const auto mark=[]{
        auto *w=QApplication::activeModalWidget();auto *m=w?w->findChild<QWidget*>("operationMark"):nullptr;
        return m?m->property("operationState").toInt():0;
    };
    for(auto *sc:root->findChildren<QShortcut*>())if(sc->key()==QKeySequence("Ctrl+Down"))
        QMetaObject::invokeMethod(sc,"activated");
    checkEventually([&]{return root->property("currentPage")=="settings";},"open settings to reset");
    wait(400);visibleButton(root,"系统")->click();wait(300);
    auto *reset=visibleButton(root,"恢复出厂设置");
    prefs.setValue("readySound",true);prefs.sync();
    const auto marker=photos.filePath("device-power-reset");
    qputenv("PHASEONE_TEST_REAL_BATTERY_HELPER",QFileInfo(QString::fromUtf8(__FILE__)).absoluteDir()
        .absoluteFilePath("../modules/appliance/battery_adc.py").toUtf8());
    writeTemperatureFile(photos.filePath("reset-fixture-owned"),"fixture");
    writeTemperatureFile(photos.filePath("synthetic-chip-id"),"123456789abcdeffedcba01234567890");
    const auto oldCal=photos.filePath("legacy-cal.json");
    writeTemperatureFile(oldCal,R"({"reference_millivolts":12000,"adc_millivolts":12050})");
    const auto host=photos.filePath("device-power.json");
    reset->click();answer("取消");wait(70);
    check(!QFileInfo::exists(marker)&&!QFileInfo::exists(host)&&QFileInfo::exists(oldCal)&&resetCalls==0&&prefs.value("readySound").toBool(),"cancel keeps calibration and preferences");
    const auto deny=photos.filePath("deny-device-power-reset");writeTemperatureFile(deny,{});
    reset->click();answer("恢复设置");
    checkEventually([&]{return mark()==3;},"helper failure shows reset failure");
    check(!QFileInfo::exists(marker)&&!QFileInfo::exists(host)&&QFileInfo::exists(oldCal)&&resetCalls==0&&restartCalls==0&&prefs.value("readySound").toBool(),"failed calibration reset preserves preferences and does not restart");
    answer("完成");check(QFile::remove(deny),"remove reset failure fixture");
    reset->click();answer("恢复设置");
    checkEventually([&]{return mark()==2;},"successful calibration reset reports success");
    prefs.sync();
    check(QFileInfo::exists(marker)&&resetCalls==1&&restartCalls==0&&!prefs.contains("readySound")&&
        QFileInfo::exists(photoStem+".jpg"),"success retains photo, calls power service, clears preference");
    QFile hostFile(host);
    check(hostFile.open(QIODevice::ReadOnly),"open newly regenerated power file");
    const auto restored=QJsonDocument::fromJson(hostFile.readAll()).object();
    check(!QFileInfo::exists(oldCal)&&restored.value("device_serial").toString().size()==10&&
        restored.value("measurement").isNull()&&restored.value("charge_profile").isNull(),
        "production reset entry retires old calibration and creates a fresh local config");
    answer("完成");check(restartCalls==1,"restart only on acknowledgement");
    delete root;return 0;
}
if(qEnvironmentVariableIsSet("PHASEONE_BATTERY_COMPLETE_UI_TEST")){
    QPushButton *capsule=nullptr;
    for(auto *candidate:root->findChildren<QPushButton*>())
        if(candidate->accessibleName()=="电池")capsule=candidate;
    check(capsule,"find battery capsule");
    const auto override=photos.filePath("battery-complete-override");
    const auto expect=[&](const QByteArray &sample,const QString &prefix,const char *message){
        writeTemperatureFile(override,sample);
        checkEventually([&]{return capsule->accessibleDescription().startsWith(prefix);},message,15000);
    };
    expect(R"JSON({"connected":true,"complete":false,"hardware_terminated":true,"millivolts":11147,"estimate":27,"soc_estimate":27,"charging":false,"charge_milliwatts":0})JSON",
           "27% 电池","chip termination below target does not imply full");
    expect(R"JSON({"connected":true,"complete":false,"hardware_terminated":true,"soc_unreliable":true,"millivolts":11147,"estimate":27,"status":"芯片报告充电结束 · 满电未确认","charge_milliwatts":0})JSON",
           "— 电池 · 芯片报告充电结束 · 满电未确认","invalidated SoC is not replaced with a voltage-only estimation");
    expect(R"JSON({"connected":true,"complete":true,"hardware_terminated":true,"millivolts":12670,"estimate":98,"soc_estimate":100,"charging":false,"charge_milliwatts":0})JSON",
           "100% 电池 · 已充满","a confirmed full pack keeps its valid SoC");
    writeTemperatureFile(override,R"JSON({"connected":true,"complete":true,"charging":false,"charge_milliwatts":0})JSON");
    wait(7900);
    check(capsule->accessibleDescription().startsWith("100% 电池 · 已充满"),
          "a transient incomplete sample retains the last verified UI");
    checkEventually([&]{return capsule->accessibleDescription().contains("无法读取充电芯片");},
                    "a sustained loss expires the previous data",16000);
    expect(R"JSON({"connected":false,"complete":false,"soc_unreliable":true,"millivolts":11147,"estimate":27,"status":"电池供电"})JSON",
           "— 电池 · 电池供电","recovery after unplug does not display contradicted charge");
    expect(R"JSON({"connected":true,"complete":false,"millivolts":11838,"estimate":75,"soc_estimate":75,"soc_voltage_estimated":true,"status":"恒流充电","charge_milliwatts":12800})JSON",
           "75% 电池 · 恒流充电 · 电量估算","stable re-anchored percentage continues to show charging");
    delete root;
    return 0;
}
if(qEnvironmentVariableIsSet("PHASEONE_R27_ROTATION_TEST")){
 auto button=[&](QString label)->QAbstractButton*{
    for(auto b:root->findChildren<QAbstractButton*>())if(b->isVisible()&&(b->text()==label||b->accessibleName()==label))return b;
    throw std::runtime_error(("rotation button missing "+label).toStdString());
 };
 auto settingsOpen=[&]{
    for(auto *sc:root->findChildren<QShortcut*>())if(sc->key()==QKeySequence("Ctrl+Down"))QMetaObject::invokeMethod(sc,"activated");
    checkEventually([&]{return root->property("currentPage")=="settings";},"settings opens");
    button(QString::fromUtf8("显示与亮度"))->click();wait(220);
 };
 auto wheel=[&]()->QWidget*{
    for(auto w:root->findChildren<QWidget*>("settingsOptionWheel"))if(w->isVisible()&&w->accessibleName()==QString::fromUtf8("显示方向"))return w;
    throw std::runtime_error("rotation wheel not visible");
 };
 auto flip=[&](bool to180){auto *w=wheel();auto p=w->rect().center(),q=p+QPoint(0,to180?-58:58);
    sendTouch(w,QEvent::TouchBegin,p);sendTouch(w,QEvent::TouchUpdate,q);sendTouch(w,QEvent::TouchEnd,q);};
 auto done=[&](bool v){checkEventually([&]{return prefs.value("reverse",false).toBool()==v && wheel()->isEnabled();},"direction and touch picker settle");wait(150);};
 auto leave=[&]{QKeyEvent ev(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(root,&ev);};
 auto verifyHome=[&]{checkEventually([&]{return root->property("currentPage")=="home"&&c.preview->isVisible();},"home restored");};
 auto marker=[&](QString n){QFile f(photos.filePath(n));check(f.open(QIODevice::WriteOnly),"rotation control fixture marker");};
 for(bool light:{false,true}){
    const auto onlyTheme=qgetenv("PHASEONE_R27_THEME");
    if(!onlyTheme.isEmpty()&&onlyTheme!=(light?"light":"dark"))continue;
    settingsOpen();
    auto *theme=button(QString::fromUtf8("浅色界面"));
    if(prefs.value("lightTheme",false).toBool()!=light){theme->click();wait(150);}
    check(root->property("lightTheme").toBool()==light,"test theme applied");
    for(bool v:{true,false}){flip(v);done(v);check(!c.preview->isVisible()&&root->property("currentPage")=="settings","settled settings excludes underlying home"); check(root->grab().save(snapshotPath(QString("rotation-%1-%2.png").arg(light?"light":"dark").arg(v?180:0))),"save settled software frame");}
    leave();verifyHome();wait(180);settingsOpen();
    marker("rotation-fail");flip(true);wait(700);check(!prefs.value("reverse",false).toBool()&&wheel()->isEnabled()&&c.preview->isVisible(),"failed rotation keeps original ownership");QFile::remove(photos.filePath("rotation-fail"));
    marker("rotation-delay");QElapsedTimer completion;completion.start();flip(true);leave();verifyHome();
    while(!prefs.value("reverse").toBool()&&completion.elapsed()<11000)wait(25);
    const auto completedAt=completion.elapsed();
    wait(220); // observe after both 0 and 100ms completion repaint callbacks
    qInfo("delayed rotation completedAtMs=%lld previewVisible=%d currentPage=%s reverse=%d",
          (long long)completedAt,c.preview->isVisible(),
          qPrintable(root->property("currentPage").toString()),prefs.value("reverse").toBool());
    check(prefs.value("reverse").toBool(),"delayed rotation helper never completed");
    check(root->property("currentPage")=="home","delayed rotation changed page");
    check(c.preview->isVisible(),"delayed rotation hid home preview");
    settingsOpen();flip(false);button(QString::fromUtf8("照片预览"))->click();wait(220);
    button(QString::fromUtf8("白平衡"))->click();
    checkEventually([&]{return !prefs.value("reverse").toBool();},"quick panel rotation helper completed",11000);wait(220);
    auto *quick=root->findChild<QWidget*>("quickPanel");check(quick&&quick->isVisible(),"settings quick survives rotation");
    auto *hit=root->childAt(quick->mapTo(root,quick->rect().center()));
    check(hit&&(hit==quick||quick->isAncestorOf(hit)),"rotation leaves quick panel frontmost for pointer hits");
    leave();leave();verifyHome();QFile::remove(photos.filePath("rotation-delay"));
    qInfo("R27 rotation theme=%s checks=passed",light?"light":"dark");
 }
 delete root;return 0;
}
if(touchWakeTest){
    auto marker=[&](const QString &name){
        QFile f(photos.path()+"/"+name);
        check(f.open(QIODevice::WriteOnly),"write mock power key event");
    };
    auto *sleepAction=root->findChild<QPushButton*>("displaySleepAction");
    check(sleepAction,"manual sleep control exists");
    marker("power-key-pressed");
    checkEventually([&]{return sleepAction->isVisible();},"the first power key press opens the menu on the awake home screen");
    check(tapSoundEvents==0&&wakeSoundEvents==0,"the awake power key is silent when key sounds are off");
    prefs.setValue(SoundFeedback::Tap,true);
    prefs.sync();
    marker("power-key-pressed");
    checkEventually([&]{return !sleepAction->isVisible()&&tapSoundEvents==1;},"the power key closes the menu and plays the enabled key sound");
    for(auto *shortcut:root->findChildren<QShortcut*>()){
        if(shortcut->key()==QKeySequence("Ctrl+Down"))
            QMetaObject::invokeMethod(shortcut,"activated");
    }
    auto *displaySettings=static_cast<QAbstractButton*>(nullptr);
    for(auto *item:root->findChildren<QAbstractButton*>()){
        if(item->accessibleName()=="显示与亮度"||item->text()=="显示与亮度"){
            displaySettings=item;
            break;
        }
    }
    check(displaySettings,"find display settings");
    displaySettings->click();
    QCheckBox *wake=nullptr;
    for(auto *candidate:root->findChildren<QCheckBox*>()){
        if(candidate->accessibleName()=="熄屏后触摸唤醒"){wake=candidate;break;}
    }
    check(wake&&wake->isVisible()&&wake->isChecked(),"screen touch wake defaults to on");
    auto policy=[&]{
        QFile f(photos.path()+"/screen-policy");
        return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();
    };
    wake->click();
    checkEventually([&]{return policy()=="screen-guard 60";},"disable touch wake uses the guarded idle policy");
    auto freshPrefs=touchPreferences();freshPrefs.sync();
    check(!freshPrefs.value("screenTouchWake",true).toBool(),"disable touch wake is saved");
    const int beforeMenuPress=tapSoundEvents;
    marker("power-key-pressed");
    checkEventually([&]{return sleepAction->isVisible();},"power key opens the menu while awake");
    check(tapSoundEvents==beforeMenuPress+1,"opening the menu plays the enabled power key click");
    sleepAction->click();
    checkEventually([&]{return policy()=="screen-off"&&QFileInfo::exists(photos.path()+"/display-off");},
                    "manual sleep goes through the touch guard");
    const int beforeWakePress=tapSoundEvents;
    marker("power-key-pressed");
    checkEventually([&]{return wakeSoundEvents==1&&QFileInfo::exists(photos.path()+"/display-woke");},
                    "physical power key wakes when touch wake is off");
    check(tapSoundEvents==beforeWakePress,"a power-key wake uses one sound when both sounds are enabled");
    wake->click();
    checkEventually([&]{return policy()=="screen-normal 60";},"reenable touch wake restores native X11 idle policy");
    delete root;
    return 0;
}
if(thermalProtectionTest){
    QPushButton *workCapsule=nullptr;
    for(auto *button:root->findChildren<QPushButton*>())
        if(button->accessibleName()=="待拍摄")workCapsule=button;
    check(workCapsule,"work capsule present for temperature alerts");
    auto spinFrame=[&]{
        return workCapsule->grab(QRect(40,workCapsule->height()/9,workCapsule->width()-80,workCapsule->height()/4)).toImage();
    };
    auto footerHasColor=[&](bool red){
        const auto image=workCapsule->grab().toImage();
        for(int y=image.height()*5/6;y<image.height();++y)
            for(int x=0;x<image.width();++x){
                const auto pixel=image.pixelColor(x,y);
                if(pixel.red()>185&&pixel.blue()<115&&(red?pixel.green()<130:pixel.green()>140))return true;
            }
        return false;
    };
    auto amberOutline=[&]{
        const auto color=outlinePixel(workCapsule);
        return color.red()>165&&color.green()>90&&color.green()<210&&color.blue()<90;
    };
    check(!workCapsule->accessibleDescription().contains("CPU")&&!QFile::exists(shutdownRecord),
          "79 C CPU is below the warning, and high GPU temperature is ignored");
    setCpuTemperature(80000);mockWork="接收 RAW";
    checkEventually([&]{const auto state=workCapsule->accessibleDescription();return state.startsWith("接收 RAW")&&state.endsWith("CPU 温度过高");},"80 C adds a footer to RAW receive");
    const auto receiving=spinFrame();wait(130);
    check(spinFrame()!=receiving&&footerHasColor(false)&&amberOutline(),"the RAW spinner keeps animating with an amber footer and outline");
    mockWork="转码 JPEG";
    checkEventually([&]{return workCapsule->accessibleDescription().startsWith("转码 JPEG");},"JPEG status remains primary when hot");
    mockWork.clear();
    checkEventually([&]{return !storageBlocked&&workCapsule->accessibleDescription().startsWith("单次拍摄");},"single image mode is ready when warm");
    const QPoint center=workCapsule->rect().center();
    const QPoint global=workCapsule->mapToGlobal(center);
    QMouseEvent press(QEvent::MouseButtonPress,center,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(workCapsule,&press);
    wait(240);
    check(workCapsule->property("holdProgress").toReal()>.05,"single-shot hold animates while the temperature footer is visible");
    checkEventually([&]{return singles==1;},"warm single-shot hold completes once");
    QMouseEvent release(QEvent::MouseButtonRelease,center,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(workCapsule,&release);
    listening=false;
    workCapsule->click();
    auto *temperature=root->findChild<QLabel*>("workCpuTemperature");
    checkEventually([&]{return temperature->isVisible()&&temperature->text().contains("80.0 °C")&&
                               temperature->text().contains("性能受限");},"work panel shows CPU temperature and performance limit");
    for(int reading:{79000,81000,79000}){
        setCpuTemperature(reading);
        checkEventually([&]{return temperature->text().contains(QString::number(reading/1000.,'f',1)+" °C");},"sample crossed the warm boundary");
        check(amberOutline()&&workCapsule->accessibleDescription().contains("CPU 温度过高"),"79 and 81 C preserve the warning across threshold jitter");
    }
    setCpuTemperature(90000);
    checkEventually([&]{return workCapsule->accessibleDescription().contains("即将自动关机");},"90 C displays imminent shutdown");
    check(footerHasColor(true)&&redOutline(workCapsule),"90 C uses a red footer and outline even with the panel selected");
    check(!QFile::exists(shutdownRecord),"90 C does not yet power off");
    setCpuTemperature(89000);
    checkEventually([&]{return temperature->text().contains("89.0 °C");},"sample crossed the hot boundary");
    check(redOutline(workCapsule)&&workCapsule->accessibleDescription().contains("即将自动关机"),"89 C preserves the red warning");
    setCpuTemperature(87000);
    checkEventually([&]{return temperature->text().contains("87.0 °C")&&amberOutline();},"87 C returns to amber");
    setCpuTemperature(77000);
    checkEventually([&]{return !workCapsule->accessibleDescription().contains("CPU");},"77 C clears the warning");
    check(!amberOutline()&&!redOutline(workCapsule),"77 C restores the normal outline");
    workersIdle=false;
    setCpuTemperature(95000);
    checkEventually([&]{return QFile::exists(shutdownRecord);},"95 C powers off despite busy receiver",2500);
    QFile record(shutdownRecord);
    check(record.open(QIODevice::ReadOnly)&&record.readAll()=="poweroff\n","thermal shutdown is requested exactly once");
    delete root;
    return 0;
}
if(!batteryProtectionTest.isEmpty()){
    checkEventually([&]{return QFileInfo::exists(photos.path()+"/battery-startup-attempted");},"the fresh battery sample was attempted");
    wait(200);
    check(!root->isVisible()&&!startupDecisions&&!QFile::exists(shutdownRecord),"an unavailable sample leaves the startup gate closed while retrying");
    check(!QApplication::activeModalWidget(),"USB consent cannot interrupt the startup splash");
    check(QFile::remove(photos.path()+"/usb-host"),"remove the simulated startup OTG host");
    if(batteryProtectionTest=="startup-unavailable"){
        checkEventually([&]{return root->isVisible();},"unavailable battery hardware times out without blocking the device",8000);
        check(startupDecisions==1&&!startupWarning&&!QFile::exists(shutdownRecord),"timeout is distinct from a low battery result");
        delete root;
        return 0;
    }
    check(QFile::remove(pendingStartupSample),"make the next fresh battery sample available");
    QPushButton *capsule=nullptr;
    for(auto *button:root->findChildren<QPushButton*>())
        if(button->accessibleName()=="电池")capsule=button;
    check(capsule,"battery available");
    auto currentWarning=[&]{return root->findChild<QDialog*>("criticalBatteryScreen");};
    auto iconUsesRed=[&]{
        const auto image=capsule->grab().toImage();
        for(int y=image.height()/6;y<image.height()/3;++y)
            for(int x=0;x<image.width();++x){
                const auto pixel=image.pixelColor(x,y);
                if(pixel.red()>190&&pixel.green()<100&&pixel.blue()<100)return true;
            }
        return false;
    };
    if(batteryProtectionTest=="running"){
        checkEventually([&]{return capsule->accessibleDescription().startsWith("2%");},"2% permits startup");
        check(root->isVisible()&&startupDecisions==1&&!currentWarning()&&iconUsesRed()&&redOutline(capsule),
              "2% opens the desktop with a red battery and outline");
        setBatteryEstimate(20);
        checkEventually([&]{return capsule->accessibleDescription().startsWith("20%");},"20% sampled");
        check(!iconUsesRed()&&!redOutline(capsule),"20% uses the normal battery icon and outline");
        setBatteryEstimate(19);
        checkEventually([&]{return capsule->accessibleDescription().startsWith("19%");},"19% sampled");
        check(iconUsesRed()&&redOutline(capsule),"19% uses a red battery icon and outline");
        setBatteryEstimate(1);
        checkEventually([&]{return capsule->accessibleDescription().startsWith("1%");},"1% sampled while running");
        check(!currentWarning()&&!QFile::exists(shutdownRecord),"1% does not shut down an already running unit");
        workersIdle=false;
        setBatteryEstimate(0);
    }
    checkEventually([&]{return currentWarning()&&currentWarning()->isVisible();},"critical battery warning is visible");
    if(batteryProtectionTest!="running")
        check(startupDecisions==1&&startupWarning==currentWarning()&&!root->isVisible(),
              "low startup battery opens the warning without mapping the desktop");
    check(currentWarning()->isFullScreen()&&currentWarning()->geometry()==currentWarning()->screen()->geometry()&&
          currentWarning()->accessibleName()=="电池电压过低",
          "critical battery warning fills the display");
    check(!QFile::exists(shutdownRecord),"warning appears before the forced shutdown request");
    checkEventually([&]{return QFile::exists(shutdownRecord);},"automatic shutdown is sent even if workers are busy",10000);
    QFile record(shutdownRecord);
    check(record.open(QIODevice::ReadOnly)&&record.readAll()=="poweroff\n","poweroff is requested exactly once");
    delete root;
    return 0;
}
const auto click=[&](QString name){for(auto*b:root->findChildren<QPushButton*>())if(b->text()==name||b->accessibleName()==name){b->click();return;}throw std::runtime_error("button missing");};
auto *work=c.capture;
QPushButton *backCapsule=nullptr;
for(auto *candidate:root->findChildren<QPushButton*>()){
    if(candidate->accessibleName()=="待拍摄")work=candidate;
    if(candidate->accessibleName()=="后背")backCapsule=candidate;
}
check(work!=c.capture&&backCapsule,"work and back capsules");
auto workPointer=[&](QEvent::Type type,const QPoint &pos){
    QMouseEvent event(type,pos,work->mapToGlobal(pos),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                      type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(work,&event);
};
const QPoint nearEdge(work->width()-8,work->height()/2),drifted=nearEdge+QPoint(20,6);
workPointer(QEvent::MouseButtonPress,nearEdge);wait(250);
check(work->property("holdProgress").toDouble()>0&&work->property("holdProgress").toDouble()<1,"green ring progresses during hold");
workPointer(QEvent::MouseMove,drifted);
check(work->isDown()&&work->property("holdProgress").toDouble()>0,"light drift outside the capsule retains the press");
wait(470);
check(work->property("holdProgress").toDouble()==1,"long press completes the ring");
workPointer(QEvent::MouseButtonRelease,drifted);
check(singles==1&&!root->findChild<QWidget*>("quickPanel")->isVisible(),"long press arms one shot without opening popup");
listening=false;
const QPoint workCenter=work->rect().center();
workPointer(QEvent::MouseButtonPress,workCenter);wait(140);
workPointer(QEvent::MouseMove,workCenter+QPoint(0,65));
workPointer(QEvent::MouseMove,workCenter);wait(600);
workPointer(QEvent::MouseButtonRelease,workCenter);
check(singles==1&&!work->isDown()&&!root->findChild<QWidget*>("quickPanel")->isVisible(),
      "a clear drag cancels even after moving back and releasing inside");
workPointer(QEvent::MouseButtonPress,workCenter);wait(100);
workPointer(QEvent::MouseButtonRelease,workCenter);wait(650);
check(singles==1&&root->findChild<QWidget*>("quickPanel")->isVisible(),"releasing early only opens the menu");
work->click();listening=true;
mockWork="接收 RAW";wait(300);
check(work->accessibleDescription().contains("接收 RAW"),"home work capsule shows RAW receive");
mockWork="转码 JPEG";wait(300);
check(work->accessibleDescription().contains("转码 JPEG"),"home work capsule shows JPEG processing");
const auto ringPixel=[&]{
    const auto tile=work->grab().toImage();
    const qreal scale=qMin(work->width()/180.,work->height()/300.);
    return tile.pixelColor(qRound((work->width()/2)*tile.devicePixelRatio()),
                           qRound((qRound(work->height()*.27)-26*scale)*tile.devicePixelRatio()));
};
mockWork="待拍摄";armed=true;wait(300);
const auto readyRing=ringPixel();
check(readyRing.green()>readyRing.red()+70,"armed shows green inner ring");
const auto tileGeometry=work->geometry();
mockWork="接收失败";armed=false;failed=true;wait(300);
const auto errorRing=ringPixel();
check(errorRing.red()>errorRing.green()+70,"receive failure shows red inner ring");
check(work->geometry()==tileGeometry&&work->accessibleDescription()=="接收失败 点按查看详情",
      "home keeps the compact error hint");
root->resize(1280,720);wait(100);work->click();wait(250);
auto *workPanel=root->findChild<QWidget*>("quickPanel");
auto *errorDetail=workPanel->findChild<QTextEdit*>("workErrorDetail");
check(errorDetail&&errorDetail->isVisible()&&
      errorDetail->toPlainText()==QString(dmaError).replace("/mnt/phaseone-internal","/机内存储"),
      "capsule keeps the full backend error with a friendly storage path");
check(errorDetail->horizontalScrollBar()->maximum()==0&&errorDetail->verticalScrollBar()->maximum()>0,
      "unbroken diagnostic text wraps and scrolls vertically");
check(root->rect().contains(workPanel->geometry()),"work error panel fits the smaller screen");
 root->grab().save(snapshotPath("phaseone-work-error.png"));
work->click();root->resize(1920,1080);wait(100);work->click();wait(250);
mockWork.clear();failed=false;listening=false;wait(300);
check(!errorDetail->isVisible()&&workPanel->height()==490,"clearing the error restores the compact work menu");
auto *mode=root->findChild<QAbstractButton*>("receiveModes");
check(mode&&mode->isVisible(),"receive segment visible");
auto *sound=root->findChild<QAbstractButton*>("captureSoundModes");
check(sound&&sound->isVisible()&&sound->accessibleDescription()=="开启声音","sound defaults to on");
auto *workScroll=root->findChild<QWidget*>("quickPanel")->findChild<QScrollArea*>();
check(workScroll->verticalScrollBarPolicy()==Qt::ScrollBarAlwaysOff,"work panel hides scrollbar");
auto key=[&](QWidget *target,int key){QKeyEvent e(QEvent::KeyPress,key,Qt::NoModifier);QApplication::sendEvent(target,&e);};
key(sound,Qt::Key_Left);check(!prefs.value("captureSound").toBool(),"sound off saved");
key(sound,Qt::Key_Right);check(prefs.value("captureSound").toBool(),"sound on saved");
key(mode,Qt::Key_Left);key(mode,Qt::Key_Left);key(mode,Qt::Key_Right);
check(starts==1&&stops==1&&singles==1,"receive modes commit once and single remains idle until held");
c.devices->addItem("Unsupported fixture",QJsonObject{{"model","Unsupported fixture"},{"recognized",true},{"supported",false}});
checkEventually([&]{return backCapsule->accessibleDescription().startsWith("后背未适配\n");},"recognized but unsupported is not ready for RAW");
c.devices->clear();
c.devices->addItem("H25",QJsonObject{{"model","H25"},{"recognized",true},{"supported",true}});
checkEventually([&]{return backCapsule->accessibleDescription().startsWith("H25\n");},"connected model before power off");
workersIdle=false;key(mode,Qt::Key_Right);wait(300);
check(blocked&&!QFile::exists(photos.path()+"/power-state"),"GPIO stays enabled until workers drain");
check(confirmedPower==QList<bool>{true}&&backCapsule->accessibleDescription().startsWith("H25\n"),
      "draining does not yet report power off");
workersIdle=true;
checkEventually([&]{return blocked&&mode->isEnabled()&&mode->accessibleDescription()=="关闭后背"&&
    QFile::exists(photos.path()+"/power-state");},"GPIO off blocks receive");
check(confirmedPower==QList<bool>{true,false}&&backCapsule->accessibleDescription()=="供电已关\n板载 12 V"&&
      backCapsule->property("lastPaintState").toString().contains("#777b80"),
      "confirmed power off hides a cached model and ISO and grays the connection indicator");
c.devices->clear(); // The viewer drops its old catalog on the confirmed off callback.
checkEventually([&]{
    if(mode->isEnabled()&&mode->accessibleDescription()=="关闭后背")key(mode,Qt::Key_Left);
    return !blocked&&mode->accessibleDescription()=="单次拍摄";
},"GPIO on restores single mode");
check(confirmedPower==QList<bool>{true,false,true}&&backCapsule->accessibleDescription().startsWith("未连接\n"),
      "after restoring power the capsule waits for a fresh model");
 root->grab().save(snapshotPath("phaseone-work-dashboard.png"));
work->click();
auto *batteryPanel=root->findChild<QWidget*>("chargePowerGauge");
check(batteryPanel&&!batteryPanel->isVisible(),"closed battery panel");
const QRect uncoveredHome(900,980,20,20);
const auto darkBackground=root->grab(uncoveredHome).toImage();
click("电池");
auto *batteryQuick=root->findChild<QWidget*>("quickPanel");
QPushButton *batteryCapsule=nullptr;
for(auto *candidate:root->findChildren<QPushButton*>())
    if(candidate->accessibleName()=="电池")batteryCapsule=candidate;
check(batteryCapsule,"battery capsule present");
checkEventually([&]{return batteryQuick->isVisible()&&
    batteryQuick->geometry().right()==batteryCapsule->mapTo(root,QPoint()).x()-21;},
    "battery opening animation settles before measuring geometry");
check(batteryPanel->isVisible(),"charge power dial shown while plugged");
check(root->grab(uncoveredHome).toImage()==darkBackground,"opening the battery capsule does not dim the dark preview");
check(batteryCapsule->accessibleDescription().startsWith("72% 电池 · 正在充电 · "),
      "home battery announces its charge state alongside the percentage");
 root->grab().save(snapshotPath("phaseone-battery-dashboard.png"));
auto *voltageGauge=root->findChild<QWidget*>("batteryVoltageGauge");
check(voltageGauge&&voltageGauge->isVisible(),"voltage dial shown");
const auto panelGeometry=batteryQuick->geometry();
const int compactHeight=voltageGauge->height();
check(compactHeight==batteryPanel->height()&&voltageGauge->geometry().bottom()<batteryPanel->geometry().top(),
      "two gauges share one vertical column");
auto *batteryScroll=batteryQuick->findChild<QScrollArea*>();
check(batteryScroll->viewport()->isAncestorOf(batteryPanel)&&
      batteryPanel->mapTo(batteryScroll->viewport(),batteryPanel->rect().bottomRight()).y()<batteryScroll->viewport()->height(),
      "both gauges fit inside the battery panel");
const auto checkPowerTransition=[&](const QString &mode){
    checkEventually([&]{return batteryPanel->accessibleName()==mode;},"power dial mode changes live");
    check(batteryPanel->isVisible()&&voltageGauge->height()==compactHeight&&
          batteryQuick->geometry()==panelGeometry,"both gauges and the panel keep their dimensions");
};
QFile unplugged(photos.path()+"/battery-unplugged");
check(unplugged.open(QIODevice::WriteOnly),"unplug charger fixture");unplugged.close();
checkPowerTransition("放电功率");
checkEventually([&]{return batteryPanel->accessibleDescription()=="−4.2 W";},"discharge gauge uses signed measured power");
const auto unpluggedBattery=batteryCapsule->grab().toImage();
check(unplugged.remove(),"plug charger fixture");
checkPowerTransition("充电功率");
checkEventually([&]{return batteryPanel->accessibleDescription()=="+14.3 W";},"charging gauge uses signed measured power");
check(batteryPanel->isVisible(),"power gauge revealed after plug animation");
const auto chargeArcIsFull=[&]{
    const auto image=batteryPanel->grab().toImage();
    const qreal radius=qMin(140.,qMin(batteryPanel->width()/2.-15.,batteryPanel->height()-72.));
    const auto x=qRound((batteryPanel->width()/2.+radius)*image.devicePixelRatio());
    const auto y=qRound((8.+radius)*image.devicePixelRatio());
    const auto color=image.pixelColor(x,y);
    return color.green()>color.red()+30&&color.green()>color.blue()+30;
};
checkEventually(chargeArcIsFull,"above-range charging power fills the gauge without clipping the reading");
QFile chargingFullScale(photos.path()+"/battery-charge-milliwatts");
check(chargingFullScale.open(QIODevice::WriteOnly),"set charging full-scale fixture");
chargingFullScale.write("12000");chargingFullScale.close();
checkEventually([&]{return batteryPanel->accessibleDescription()=="+12.0 W"&&chargeArcIsFull();},
                "12 W fills the charging gauge");
check(chargingFullScale.remove(),"restore normal charging fixture");
QFile hostPower(photos.path()+"/battery-host-power");
check(hostPower.open(QIODevice::WriteOnly),"external power fixture");hostPower.close();
checkEventually([&]{return batteryCapsule->accessibleDescription()=="72% 电池 · 外部供电";},
                "capsule distinguishes external power without charging");
bool hostStatus=false,noFastCharge=false;
for(auto *label:batteryQuick->findChildren<QLabel*>())if(label->isVisible()){
    hostStatus|=label->text()=="电池没有在充电";
    noFastCharge|=label->text()=="无快充协议";
}
checkEventually([&]{return hostStatus&&noFastCharge&&batteryPanel->accessibleDescription()=="0.0 W";},
      "expanded battery panel shows external power and no fast-charge agreement");
const auto dischargeArcIsFull=[&]{
    const auto image=batteryPanel->grab().toImage();
    const qreal radius=qMin(140.,qMin(batteryPanel->width()/2.-15.,batteryPanel->height()-72.));
    const auto x=qRound((batteryPanel->width()/2.-radius)*image.devicePixelRatio());
    const auto y=qRound((8.+radius)*image.devicePixelRatio());
    const auto color=image.pixelColor(x,y);
    return color.red()>color.green()+30&&color.red()>color.blue()+30;
};
QFile netDischarge(photos.path()+"/battery-net-discharge");
check(netDischarge.open(QIODevice::WriteOnly),"simulate a plugged-in battery providing net power");
netDischarge.close();
checkEventually([&]{return batteryPanel->accessibleName()=="放电功率"&&
    batteryPanel->accessibleDescription()=="−12.4 W"&&dischargeArcIsFull()&&!chargeArcIsFull();},
    "plugged-in net discharge fills only the red quarter and keeps the measured value");
check(netDischarge.remove(),"restore external power without battery discharge");
checkEventually([&]{return batteryPanel->accessibleDescription()=="0.0 W"&&
    !dischargeArcIsFull()&&!chargeArcIsFull();},"zero returns both halves to their neutral track");
QFile missingAdc(photos.path()+"/battery-adc-missing");
check(missingAdc.open(QIODevice::WriteOnly),"simulate ADC dropout with adapter attached");
missingAdc.close();
checkEventually([&]{return voltageGauge->accessibleDescription()=="上次 12.32 V"&&
    batteryPanel->accessibleDescription()=="上次 0.0 W";},"ADC dropout identifies the last valid readings");
check(batteryCapsule->accessibleDescription().startsWith("72% 电池 · "),
      "missing live voltage preserves integrated state of charge");
check(missingAdc.remove(),"restore simulated voltage");
checkEventually([&]{return voltageGauge->accessibleDescription()=="12.32 V"&&
    batteryPanel->accessibleDescription()=="0.0 W";},"fresh readings clear the previous-reading label");
QFile lostDriver(photos.path()+"/battery-driver-missing");
check(lostDriver.open(QIODevice::WriteOnly),"lose whole charger backend");lostDriver.close();
checkEventually([&]{return batteryCapsule->accessibleDescription().contains("电池状态未知")&&
    voltageGauge->accessibleDescription()=="—";},"lost charger clears prior charge badge and live voltage");
check(lostDriver.remove(),"restore charger backend");
checkEventually([&]{return voltageGauge->accessibleDescription()=="12.32 V";},"charger telemetry restores");
const auto hostBattery=batteryCapsule->grab().toImage();
const QPoint backgroundSample(hostBattery.width()/2,12);
check(hostBattery.pixelColor(backgroundSample)==unpluggedBattery.pixelColor(backgroundSample),
      "battery background follows the theme with or without external power");
check(hostPower.remove(),"clear external power fixture");
for(auto *area:root->findChildren<QAbstractScrollArea*>())
    check(area->horizontalScrollBarPolicy()==Qt::ScrollBarAlwaysOff&&
          area->verticalScrollBarPolicy()==Qt::ScrollBarAlwaysOff,"scroll indicators hidden");
click("电池");
click("—");wait(220);
const auto tiles=root->findChildren<QPushButton*>("gaugeTile");
check(tiles.size()==2&&tiles[0]->isVisible()&&tiles[1]->isVisible(),"clickable storage dials");
checkEventually([&]{return tiles[1]->isEnabled();},"SD dial is enabled");
tiles[1]->click();
checkEventually([&]{return primary=="/internal"&&duplicate=="/sd"&&tiles[0]->isChecked()&&tiles[1]->isChecked();},"dual storage");
 root->grab().save(snapshotPath("phaseone-storage-dashboard.png"));
QPushButton *storage=nullptr;
checkEventually([&]{
    for(auto *candidate:root->findChildren<QPushButton*>())
        if(candidate->accessibleDescription().contains("同时保存"))storage=candidate;
    return storage&&storage->accessibleDescription()=="15.5G 同时保存剩余";
},"lesser free capacity for dual storage");
checkEventually([&]{return tiles[0]->isEnabled();},"internal dial is enabled");
tiles[0]->click();
checkEventually([&]{return primary=="/sd"&&duplicate.isEmpty()&&storage->accessibleDescription()=="15.5G SD卡剩余";},"SD free capacity label and unit");
checkEventually([&]{return tiles[0]->isEnabled()&&tiles[1]->isEnabled();},"both dials are enabled");
tiles[0]->click();tiles[1]->click();
checkEventually([&]{return primary=="/internal"&&duplicate.isEmpty()&&storage->accessibleDescription()=="38.4G 机内剩余";},"internal free capacity label and unit");
tiles[0]->click();
check(tiles[0]->isChecked()&&!tiles[1]->isChecked(),"last selected medium cannot be cleared");
storage->click();
auto setStorageFixture=[&](const QString &marker){
    QFile file(photos.path()+"/"+marker);
    check(file.open(QIODevice::WriteOnly),"create unavailable storage fixture");
};
auto *storageDetail=root->findChild<QTextEdit*>("storageErrorDetail");
auto sdDialShows=[&](const QString &reading){
    return tiles[1]->accessibleDescription()==reading;
};
setStorageFixture("sd-absent");
checkEventually([&]{return !tiles[1]->isEnabled()&&storage->accessibleDescription()=="38.4G 机内剩余";},
                "no card leaves the active internal capacity visible",5000);
storage->click();wait(250);
check(sdDialShows("无SD")&&!storageDetail->isVisible()&&!redOutline(storage),
      "an absent card has a neutral label and suppresses stale SD errors");
QFile::remove(photos.path()+"/sd-absent");
setStorageFixture("sd-unavailable");
checkEventually([&]{return sdDialShows("—")&&storageDetail->isVisible()&&
                          storageDetail->toPlainText().contains("未找到支持的文件系统")&&redOutline(storage);},
                "an inserted unsupported card alerts even when internal storage is selected",5000);
check(storage->accessibleDescription()=="38.4G 机内剩余","a fault on the spare card preserves the active capacity label");
setStorageFixture("internal-unavailable");
checkEventually([&]{return storageBlocked&&storage->accessibleDescription()=="存储不可用 点按查看详情";},
                "both unavailable media surface a compact error",5000);
check(redOutline(storage),"unavailable storage has a red outline");
check(redOutline(storage),"the storage warning outline remains red with the panel selected");
check(tiles[0]->isChecked()&&!tiles[1]->isChecked()&&storageDetail->isVisible()&&
      storageDetail->toPlainText().contains("模拟机内卷只读")&&storageDetail->toPlainText().contains("未找到支持的文件系统"),
      "the retained choice and per-medium errors appear in the expanded capsule");
storage->click();
workPointer(QEvent::MouseButtonPress,workCenter);wait(720);
workPointer(QEvent::MouseButtonRelease,workCenter);
check(work->accessibleDescription().startsWith("正在预位")&&singles==1,"blocked single hold animates and never starts the backend");
checkEventually([&]{return work->accessibleDescription()=="预位失败 点按查看详情";},"blocked single hold settles to failure");
work->click();wait(200);
check(errorDetail->isVisible()&&errorDetail->toPlainText().contains("模拟机内卷只读"),"single failure shows storage reason");
key(mode,Qt::Key_Left);
check(work->accessibleDescription().startsWith("正在预位")&&starts==1,"blocked continuous arming also animates");
checkEventually([&]{return work->accessibleDescription()=="预位失败 点按查看详情";},"blocked continuous arming settles to failure");
QFile::remove(photos.path()+"/internal-unavailable");QFile::remove(photos.path()+"/sd-unavailable");
checkEventually([&]{return !storageBlocked;}, "storage recovery removes the block",5000);
rejectArming=true;
const QPoint continuousSegment(mode->width()/6,mode->height()/2);
for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
    QMouseEvent event(type,continuousSegment,mode->mapToGlobal(continuousSegment),Qt::LeftButton,
                      type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(mode,&event);
}
check(work->accessibleDescription().startsWith("正在预位"),"continuous retry animates after a backend rejection");
checkEventually([&]{return errorDetail->isVisible()&&errorDetail->toPlainText()=="后背准备失败：模拟后端错误";},
                "backend rejection opens with the original reason");
rejectArming=false;armFailed=false;key(mode,Qt::Key_Right);work->click();
 root->grab().save(snapshotPath("phaseone-new-home.png"));click("后背");wait(250);check(root->findChild<QWidget*>("isoWheel")->isVisible(),"ISO wheel");auto *wheel=root->findChild<QWidget*>("isoWheel");
int applies=0;QObject::connect(c.setIso,&QPushButton::clicked,[&]{++applies;});
QKeyEvent next(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);QApplication::sendEvent(wheel,&next);
check(c.iso->currentData().toInt()==100&&applies==1,"wheel updates camera once");wait(180);
 root->grab().save(snapshotPath("phaseone-camera-wheel.png"));click("后背");checkEventually([&]{return !root->findChild<QWidget*>("quickPanel")->isVisible();},"capsule dismisses");
for(auto *b:root->findChildren<QPushButton*>())check(b->text()!="⌄ 设置"&&b->text()!="⌃ 相册","unexpected home navigation buttons");
c.devices->addItem("LightPhase",QJsonObject{{"model","LightPhase"},{"recognized",true},{"supported",true}});
checkEventually([&]{return backCapsule->accessibleDescription().startsWith("LightPhase\n");},"full LightPhase model name");
root->resize(1280,720);wait(80);
 check(backCapsule->grab().save(snapshotPath("phaseone-lightphase-capsule.png")),"LightPhase capsule capture");
root->resize(1920,1080);wait(80);
const auto swipe=[&](int dy,QWidget *v=nullptr){
    if(!v)v=c.preview->viewport();
    QPoint start(400,500),end=start+QPoint(0,dy);
    for(auto type:{QEvent::MouseButtonPress,QEvent::MouseMove,QEvent::MouseButtonRelease}){
        QPoint pos=type==QEvent::MouseButtonPress?start:end;
        QMouseEvent ev(type,pos,v->mapToGlobal(pos),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(v,&ev);
    }
};
 swipe(270);wait(60);QWidget*settings=nullptr;for(auto*w:root->findChildren<QWidget*>())if(w->property("role")=="settings")settings=w;check(settings&&settings->y()<0,"transition has intermediate position");wait(300);check(settings->geometry()==root->rect(),"settings full screen");check(root->property("currentPage")=="settings","settings page settled");root->grab().save(snapshotPath("phaseone-new-settings.png"));
const auto settingButton=[&](const QString &name){
    for(auto *button:settings->findChildren<QAbstractButton*>())
        if(button->isVisible()&&(button->accessibleName()==name||button->text()==name))return button;
    throw std::runtime_error(("settings control missing: "+name).toStdString());
};
const auto hasSettingsText=[&](const QString &query){
    for(auto *label:settings->findChildren<QLabel*>())if(label->isVisible()&&label->text().contains(query))return true;
    return false;
};
const auto fixtureContents=[&](const char *name){
    QFile file(photos.path()+"/"+name);
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
};
const auto touchSwipe=[&](QWidget *target,QPoint start,int dy,int pause=365){
    const auto origin=target->mapToGlobal(start);
    const auto send=[&](QEvent::Type type,int offset){
        sendTouch(target,type,target->mapFromGlobal(origin+QPoint(0,offset)));
    };
    send(QEvent::TouchBegin,0);
    send(QEvent::TouchUpdate,dy/3);
    if(pause)wait(pause);
    send(QEvent::TouchUpdate,dy);
    send(QEvent::TouchEnd,dy);
};
auto *sidebar=settings->findChild<QWidget*>("settingsNav");
const auto entries=sidebar->findChildren<QPushButton*>("moduleEntry",Qt::FindDirectChildrenOnly);
check(entries.size()==9&&entries.last()->geometry().bottom()>=sidebar->height()-16,
      "nine settings groups fill the sidebar");
auto *cameraEntry=settingButton("相机");
const auto center=cameraEntry->rect().center();
const int soundsBeforeSidebar=tapSoundEvents;
sendTouch(cameraEntry,QEvent::TouchBegin,center);
sendTouch(cameraEntry,QEvent::TouchUpdate,center+QPoint(0,30));
sendTouch(cameraEntry,QEvent::TouchEnd,center);
check(!cameraEntry->isChecked(),"sidebar touch drag does not select");
check(tapSoundEvents==soundsBeforeSidebar,"sidebar drag does not play a tap sound");
sendTouch(cameraEntry,QEvent::TouchBegin,center);
sendTouch(cameraEntry,QEvent::TouchUpdate,center+QPoint(4,-20));
sendTouch(cameraEntry,QEvent::TouchEnd,center+QPoint(4,-20));
check(cameraEntry->isChecked(),"sidebar tap with upward finger drift selects");
check(tapSoundEvents==soundsBeforeSidebar+1,"sidebar taps emit exactly one tap sound");
auto *cover=settings->findChild<QWidget*>("settingsTransition");
check(cover&&cover->isVisible(),"settings transitions keep a visible raster cover during the pane animation");
const auto visibleWheel=[&](QWidget *scope,const QString &name){
    for(auto *wheel:scope->findChildren<QWidget*>("settingsOptionWheel"))
        if(wheel->isVisible()&&wheel->accessibleName()==name)return wheel;
    throw std::runtime_error(("Missing wheel: "+name).toStdString());
};
const auto noVisibleCombo=[&](QWidget *scope){
    for(auto *combo:scope->findChildren<QComboBox*>())
        if(combo->isVisible())return false;
    return true;
};
const auto settingsViewport=[](QWidget *control)->QWidget*{
    for(auto *parent=control->parentWidget();parent;parent=parent->parentWidget())
        if(parent->property("settingsTouchScroll").toBool())
            return static_cast<QScrollArea*>(parent)->viewport();
    throw std::runtime_error("settings touch viewport missing");
};
const auto tapSetting=[&](QWidget *control){
    auto *viewport=settingsViewport(control);
    const auto point=viewport->mapFromGlobal(control->mapToGlobal(control->rect().center()));
    sendTouch(viewport,QEvent::TouchBegin,point);
    sendTouch(viewport,QEvent::TouchEnd,point);
};
auto *formatWheel=visibleWheel(settings,"RAW 接收后");
check(noVisibleCombo(settings)&&formatWheel->accessibleDescription()=="全分辨率 JPEG",
      "initial output is full JPEG with no visible dropdown");
const auto origin=formatWheel->rect().center();
checkEventually([&]{return !settings->findChild<QWidget*>("settingsTransition");},
                "settings fade releases the overlay");
const auto pickerImage=formatWheel->grab().toImage();
const qreal pickerScale=pickerImage.devicePixelRatio();
check(pickerImage.pixelColor(qRound(20*pickerScale),qRound(origin.y()*pickerScale))==QColor("#304d70"),
      "dark wheel uses a dark selection fill even with an unthemed native palette");
 check(root->grab().save(snapshotPath("phaseone-settings-dark-wheel-1920.png")),"dark settings screenshot");
sendTouch(formatWheel,QEvent::TouchBegin,origin);
sendTouch(formatWheel,QEvent::TouchUpdate,origin-QPoint(0,54));
check(!prefs.value("embeddedPreviewOnly",false).toBool(),"wheel changes only on release");
sendTouch(formatWheel,QEvent::TouchEnd,origin-QPoint(0,54));
check(prefs.value("embeddedPreviewOnly").toBool()&&formatWheel->accessibleDescription()=="内嵌预览",
      "vertical touch selects the output mode");
for(auto *button:settings->findChildren<QAbstractButton*>())
    check(!button->isVisible()||button->text()!="后背与感光度","Camera duplicate removed");
QKeyEvent closeQuick(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
settingButton("显示与亮度")->click();
check(visibleWheel(settings,"显示方向")&&visibleWheel(settings,"自动熄屏"),"display options use wheels");
auto *orientation=visibleWheel(settings,"显示方向");
auto *sleepPicker=visibleWheel(settings,"自动熄屏");
auto *hdmiPicker=visibleWheel(settings,"HDMI 分辨率与刷新率");
for(auto *picker:{orientation,sleepPicker,hdmiPicker}){
    auto *viewport=settingsViewport(picker);
    const auto horizontal=picker->mapTo(viewport,QPoint());
    check(picker->height()>=222&&horizontal.x()>=0&&horizontal.x()+picker->width()<=viewport->width(),
          "display and HDMI wheels fit the width of the scroll viewport");
}
QFile hdmiConnected(photos.path()+"/hdmi-connected");
check(hdmiConnected.open(QIODevice::WriteOnly),"create HDMI hot-plug fixture");
hdmiConnected.close();
auto *mirror=settingButton("启用画面镜像");
checkEventually([&]{return mirror->isEnabled();},"HDMI mirror is available after hot plug");
QFile hdmiDelay(photos.path()+"/hdmi-delay");
check(hdmiDelay.open(QIODevice::WriteOnly),"delay HDMI status fixture");
hdmiDelay.close();
checkEventually([&]{return QFile::exists(photos.path()+"/hdmi-polling");},"HDMI status poll is in flight");
mirror->click();
check(!mirror->isEnabled(),"queued HDMI action is acknowledged immediately");
checkEventually([&]{return fixtureContents("hdmi-changed")=="auto auto";},"HDMI click waits for the status poll");
check(hdmiConnected.remove()&&hdmiDelay.remove(),"simulate HDMI unplug");
checkEventually([&]{return hasSettingsText("未接入")&&!mirror->isEnabled();},"HDMI UI returns to the disconnected state");
const auto rotationCentre=orientation->rect().center();
sendTouch(orientation,QEvent::TouchBegin,rotationCentre);
sendTouch(orientation,QEvent::TouchUpdate,rotationCentre-QPoint(0,58));
sendTouch(orientation,QEvent::TouchEnd,rotationCentre-QPoint(0,58));
checkEventually([&]{return fixtureContents("rotation")=="reverse"&&prefs.value("reverse").toBool()
    &&orientation->isEnabled()&&orientation->accessibleDescription().contains("180");},
    "rotation completes and updates the display control without another gesture");
wait(160);
auto rotationExclusive=[&]{
    return root->property("currentPage").toString()=="settings" &&
           settings->isVisible() && !c.preview->isVisible();
};
check(rotationExclusive(),"dark rotation does not paint home through settings");
auto *lightToggle=settingButton("浅色界面");
auto *lightViewport=settingsViewport(lightToggle);
const auto touchAt=lightViewport->mapFromGlobal(lightToggle->mapToGlobal(lightToggle->rect().center()));
sendTouch(lightViewport,QEvent::TouchBegin,touchAt);
sendTouch(lightViewport,QEvent::TouchUpdate,touchAt-QPoint(0,42));
sendTouch(lightViewport,QEvent::TouchEnd,touchAt);
check(!prefs.value("lightTheme",false).toBool(),"drag across a settings toggle does not change its state");
wait(300);
tapSetting(lightToggle);
check(prefs.value("lightTheme").toBool()&&root->property("lightTheme").toBool(),"touch toggles light appearance");
sendTouch(orientation,QEvent::TouchBegin,rotationCentre);
sendTouch(orientation,QEvent::TouchUpdate,rotationCentre+QPoint(0,58));
sendTouch(orientation,QEvent::TouchEnd,rotationCentre+QPoint(0,58));
checkEventually([&]{return fixtureContents("rotation")=="normal" &&
    !prefs.value("reverse").toBool() && orientation->isEnabled();},"light theme restores zero degrees");
wait(160);
check(rotationExclusive(),"light rotation does not paint home through settings");
wait(230);
 check(root->grab().save(snapshotPath("phaseone-settings-light-1920.png")),"light settings screenshot");
QApplication::sendEvent(root,&closeQuick);
wait(300);
check(c.preview->isVisible(),"home preview returns when leaving rotated settings");
const auto lightBackground=root->grab(uncoveredHome).toImage();
click("电池");
wait(220);
check(!batteryQuick->mask().contains(QPoint(0,0))&&batteryQuick->mask().contains(batteryQuick->rect().center()),
      "light capsule has no square background outside its rounded corners");
check(root->grab(uncoveredHome).toImage()==lightBackground,"opening the capsule leaves the light preview unchanged");
 check(root->grab().save(snapshotPath("phaseone-r16-battery-light.png")),"light capsule screenshot");
click("屏幕");
check(root->findChild<QPushButton*>("screenFlip")->isVisible()&&!batteryPanel->isVisible(),
    "a second capsule replaces the first panel immediately");
auto *homePreview=c.preview->viewport();
const auto outside=homePreview->mapFromGlobal(root->mapToGlobal(QPoint(450,100)));
sendTouch(homePreview,QEvent::TouchBegin,outside);
sendTouch(homePreview,QEvent::TouchEnd,outside);
check(!batteryQuick->isVisible(),"touch outside dismisses the panel without an overlay widget");
const QPoint previewCenter=homePreview->rect().center();
c.preview->setProperty("zoomed",true);
sendTouch(homePreview,QEvent::TouchBegin,previewCenter);
sendTouch(homePreview,QEvent::TouchUpdate,previewCenter+QPoint(40,0));
sendTouch(homePreview,QEvent::TouchEnd,previewCenter+QPoint(40,0));
check(photoPan==QPoint(40,0)&&zoomResets==0,"one finger drags a zoomed preview without resetting");
sendTouch(homePreview,QEvent::TouchBegin,previewCenter);
sendTouch(homePreview,QEvent::TouchEnd,previewCenter);
check(zoomResets==1,"tap resets the zoomed home preview");
c.preview->setProperty("zoomed",false);
swipe(270);wait(320);
tapSetting(lightToggle);
check(!root->property("lightTheme").toBool(),"dark appearance restores immediately");
root->resize(1280,720);
wait(160);
auto *displayArea=static_cast<QScrollArea*>(lightViewport->parentWidget());
check(displayArea->verticalScrollBar()->maximum()>0,"settings overflow at reduced height");
const QPoint scrollStart(40,lightViewport->height()-40);
sendTouch(lightViewport,QEvent::TouchBegin,scrollStart);
sendTouch(lightViewport,QEvent::TouchUpdate,scrollStart-QPoint(0,80));
sendTouch(lightViewport,QEvent::TouchUpdate,scrollStart-QPoint(0,220));
sendTouch(lightViewport,QEvent::TouchEnd,scrollStart-QPoint(0,220));
checkEventually([&]{return displayArea->verticalScrollBar()->value()>0;},
                "a vertical page drag scrolls when the panel overflows");
check(root->property("currentPage")=="settings","ordinary content scroll stays in settings");
displayArea->verticalScrollBar()->setValue(0);
const QPoint edgeStart(lightViewport->width()-5,lightViewport->height()-40);
const bool priorTheme=root->property("lightTheme").toBool();
sendTouch(lightViewport,QEvent::TouchBegin,edgeStart);
sendTouch(lightViewport,QEvent::TouchEnd,edgeStart);
check(displayArea->verticalScrollBar()->value()==0&&root->property("lightTheme").toBool()==priorTheme,
      "touching the trailing indicator does not jump or activate an underlying control");
sendTouch(lightViewport,QEvent::TouchBegin,edgeStart);
sendTouch(lightViewport,QEvent::TouchUpdate,edgeStart-QPoint(0,80));
sendTouch(lightViewport,QEvent::TouchEnd,edgeStart-QPoint(0,80));
check(displayArea->verticalScrollBar()->value()>0&&root->property("currentPage")=="settings"&&
      root->property("lightTheme").toBool()==priorTheme,
      "trailing-edge drag scrolls content without leaving settings or toggling a control");
displayArea->verticalScrollBar()->setValue(displayArea->verticalScrollBar()->maximum());
wait(260);
displayArea->verticalScrollBar()->setValue(displayArea->verticalScrollBar()->maximum());
touchSwipe(lightViewport,QPoint(70,lightViewport->height()-45),-95);
checkEventually([&]{return root->property("currentPage")=="home";},"settings content returns from its bottom");
touchSwipe(homePreview,QPoint(390,240),120);
checkEventually([&]{return root->property("currentPage")=="settings";},"swipe reopens settings");
auto *returnEntry=settingButton("电源与电池");
auto *sideArea=qobject_cast<QScrollArea*>(settingsViewport(returnEntry)->parentWidget());
if(sideArea&&sideArea->verticalScrollBar()->maximum()>0){
    touchSwipe(returnEntry,returnEntry->rect().center(),-95);
    check(sideArea->verticalScrollBar()->value()>0&&root->property("currentPage")=="settings",
          "compact sidebar scrolls before returning home");
    sideArea->verticalScrollBar()->setValue(sideArea->verticalScrollBar()->maximum());
}
touchSwipe(returnEntry,returnEntry->rect().center(),-95);
checkEventually([&]{return root->property("currentPage")=="home";},"sidebar touch drag returns home");
touchSwipe(homePreview,QPoint(390,240),120);
checkEventually([&]{return root->property("currentPage")=="settings";},"return gesture leaves touch available");
root->resize(1920,1080);
wait(160);
settingButton("电源与电池")->click();
tapSetting(settingButton("熄屏时关闭后背 12 V"));
check(prefs.value("sleepCutsFirewire").toBool(),"sleep power switch is persisted");
const auto simulateDisplay=[&](bool off){
    QFile observed(photos.path()+"/display-observed");
    observed.remove();
    QFile marker(photos.path()+"/display-off");
    if(off){check(marker.open(QIODevice::WriteOnly),"create display marker");marker.close();}
    else check(marker.remove(),"remove display marker");
    checkEventually([&]{return fixtureContents("display-observed")==QByteArray(off?"Off":"On");},
                    "X11 display power state observed");
};
int powerChanges=confirmedPower.size();
publishing=true;
simulateDisplay(true);
wait(350);
check(!blocked&&confirmedPower.size()==powerChanges,"screen off waits for frame publishing");
publishing=false;
checkEventually([&]{return blocked&&confirmedPower.size()==powerChanges+1&&!confirmedPower.last();},"idle screen sleep powers down the back");
simulateDisplay(false);
checkEventually([&]{return !blocked&&confirmedPower.size()==powerChanges+2&&confirmedPower.last();},"waking restores automatically suspended back");
check(wakeSoundEvents==1,"waking plays exactly one sound");
swipe(-270,settings);wait(300);
checkEventually([&]{return root->property("currentPage")=="home"&&work->isVisible();},
                "settings dismiss before opening manual power controls");
if(!mode->isVisible())work->click();
checkEventually([&]{return mode->isVisible()&&mode->isEnabled();},"manual power controls open");
key(mode,Qt::Key_Right);
checkEventually([&]{return blocked&&mode->isEnabled()&&confirmedPower.size()==powerChanges+3&&!confirmedPower.last();},"manual power off completes");
if(mode->isVisible())work->click();
check(!mode->isVisible(),"manual power controls close before display suspend");
simulateDisplay(true);
simulateDisplay(false);
wait(350);
check(blocked&&confirmedPower.size()==powerChanges+3,"waking leaves a manually switched-off back unpowered");
check(wakeSoundEvents==2,"wake sound is independent of back power");
if(!mode->isVisible())work->click();
checkEventually([&]{return mode->isVisible()&&mode->isEnabled();},"manual power controls are visible");
key(mode,Qt::Key_Left);
checkEventually([&]{return !blocked&&mode->isEnabled()&&confirmedPower.size()==powerChanges+4&&confirmedPower.last();},"restore manual power for remaining tests");
work->click();
swipe(270);wait(300);
settingButton("熄屏时关闭后背 12 V")->click();
auto *sleepChoices=root->findChild<QComboBox*>("screenSleepChoices");
check(sleepChoices,"shared automatic screen-off selector");
const int previousTimeout=sleepChoices->currentIndex();
sleepChoices->setCurrentIndex(sleepChoices->findData(0));
tapSetting(settingButton("省电模式"));
check(prefs.value("powerSaver").toBool(),"power saver switch is persisted");
check(sleepChoices->currentData().toInt()==60&&prefs.value("sleep").toInt()==60,
      "enabling power saver moves Never to one minute in the shared selector and preferences");
checkEventually([&]{return fixtureContents("display-timeout")=="+dpms dpms 0 0 60";},"one-minute screen timeout is applied");
check(TouchMotion::reduced()&&TouchMotion::duration(180)<90,"power saver shortens UI transitions");
checkEventually([&]{return QFileInfo::exists(photos.path()+"/wifi-power-saver");},"power saver requests shutdown of both wireless roles");
sleepChoices->setCurrentIndex(sleepChoices->findData(0));
check(prefs.value("powerSaver").toBool()&&prefs.value("sleep").toInt()==0,"manual Never choice keeps power saver on");
checkEventually([&]{return fixtureContents("display-timeout")=="-dpms";},"manual Never choice disables automatic screen-off in power saver");
settingButton("省电模式")->click();
check(!TouchMotion::reduced()&&TouchMotion::duration(180)==180,"normal motion returns when power saver is disabled");
sleepChoices->setCurrentIndex(previousTimeout);
settingButton("无线")->click();
auto *wifiToggle=settingButton("无线网络");
checkEventually([&]{return wifiToggle->isEnabled()&&hasSettingsText("Wi-Fi 已关闭");},"wifi interface status loaded");
tapSetting(wifiToggle);
check(hasSettingsText("正在开启 Wi-Fi…"),"station switch shows the operation in progress");
checkEventually([&]{return wifiToggle->isChecked()&&hasSettingsText("未连接");},"station mode enabled");
tapSetting(settingButton("个人热点"));
checkEventually([&]{return hasSettingsText("DigiBack_Carrier_4567")&&hasSettingsText("AB23CD4567");},
      "hotspot settings show the factory name and password value");
auto *allowDevices=settingButton("个人热点");
checkEventually([&]{return allowDevices->isEnabled()&&!settings->findChild<QWidget*>("settingsTransition");},
      "the hotspot page has settled before the switch is tapped");
const auto respondMode=[&](bool accept) {
    QDialog *modal=nullptr;
    checkEventually([&]{modal=qobject_cast<QDialog*>(QApplication::activeModalWidget());
        return modal&&modal->objectName()=="wirelessModeConfirm";},"switching roles opens one confirmation");
    QPushButton *found=nullptr;
    for(auto *button:modal->findChildren<QPushButton*>())
        if(button->isVisible()&&button->property(accept?"dialogPrimary":"dialogCancel").toBool())found=button;
    check(found,"mode dialog has a visible choice");
    found->click();
};
const auto hotspotMutations=[&]{return fixtureContents("hotspot-mutations");};
const auto hotspotActive=[&]{return QFileInfo::exists(photos.path()+"/fixture-hotspot");};
const auto wifiOffIntent=[&]{return QFileInfo::exists(photos.path()+"/fixture-wifi-off");};
tapSetting(allowDevices);respondMode(false);
check(!allowDevices->isChecked()&&wifiToggle->isChecked()&&!hotspotActive()&&hotspotMutations().isEmpty(),
      "cancel keeps station, no AP command");
tapSetting(allowDevices);respondMode(true);
check(hasSettingsText("正在开启热点…"),"hotspot progress is visible on its own page");
checkEventually([&]{return allowDevices->isChecked()&&allowDevices->isEnabled()&&
                           hasSettingsText("http://db.link/")&&hasSettingsText("http://10.42.0.1/");},
      "hotspot uses the single control origin and shows the fallback address");
auto *bandWheel=visibleWheel(settings,"热点频段");
check(noVisibleCombo(settings)&&!bandWheel->isEnabled()&&bandWheel->accessibleDescription()=="2.4 GHz"&&
      fixtureContents("fixture-hotspot")=="6"&&hasSettingsText("本次热点信道固定。关闭热点后可修改设置。"),
      "the active 2.4 GHz hotspot locks the band picker and explains how to unlock it");
touchSwipe(bandWheel,bandWheel->rect().center(),-54,0);
wait(350);
check(allowDevices->isChecked()&&!bandWheel->isEnabled()&&bandWheel->accessibleDescription()=="2.4 GHz"&&
      fixtureContents("fixture-hotspot")=="6"&&hotspotMutations()=="hotspot-start\n",
      "touch cannot change the active band or submit a hotspot save");

tapSetting(allowDevices);
checkEventually([&]{return !hotspotActive()&&wifiOffIntent()&&QFileInfo::exists(photos.path()+"/fixture-ap-kept-radio")&&
                            !allowDevices->isChecked()&&
                           !wifiToggle->isChecked()&&bandWheel->isEnabled()&&hasSettingsText("未开启");},
                "touching the hotspot switch off leaves both wireless roles off without cycling the radio and unlocks the band picker");
const auto stoppedHotspot=hotspotMutations();
check(stoppedHotspot=="hotspot-start\nhotspot-stop\n","the hotspot was stopped through the helper");
const auto bandStart=bandWheel->rect().center(),bandEnd=bandStart-QPoint(0,54);
sendTouch(bandWheel,QEvent::TouchBegin,bandStart);
sendTouch(bandWheel,QEvent::TouchUpdate,bandEnd);
wait(350);
check(hotspotMutations()==stoppedHotspot&&bandWheel->accessibleDescription()=="2.4 GHz",
      "dragging the band picker does not submit while the finger is down");
sendTouch(bandWheel,QEvent::TouchEnd,bandEnd);
checkEventually([&]{return fixtureContents("fixture-hotspot-band")=="5"&&bandWheel->isEnabled()&&
                           bandWheel->accessibleDescription()=="5 GHz";},
                "releasing the band picker saves 5 GHz");
const auto bandRequest=fixtureContents("settings-input");
const QByteArray saveCommand="hotspot-save ";
check(hotspotMutations()==stoppedHotspot+"hotspot-save\n"&&bandRequest.startsWith(saveCommand)&&
      QJsonDocument::fromJson(bandRequest.mid(saveCommand.size())).object()==
          QJsonObject{{"band","5"},{"_expected_mode","off"}}&&
      !hotspotActive()&&wifiOffIntent()&&!allowDevices->isChecked()&&!wifiToggle->isChecked(),
      "the helper saves 5 GHz once without turning either wireless role on");

tapSetting(allowDevices);
checkEventually([&]{return allowDevices->isChecked()&&allowDevices->isEnabled()&&!bandWheel->isEnabled()&&
                           bandWheel->accessibleDescription()=="5 GHz"&&fixtureContents("fixture-hotspot")=="36";},
                "touching the hotspot switch on starts a new session on the saved 5 GHz channel");
tapSetting(settingButton("‹ 无线局域网"));
checkEventually([&]{return hasSettingsText("5 GHz")&&!wifiToggle->isChecked()&&wifiToggle->isEnabled();},
                "the wireless summary shows the active 5 GHz hotspot with station mode off");
tapSetting(wifiToggle);respondMode(false);
check(allowDevices->isChecked()&&!wifiToggle->isChecked()&&fixtureContents("fixture-hotspot")=="36",
      "cancel keeps hotspot and attached clients");
tapSetting(wifiToggle);respondMode(true);
checkEventually([&]{return !hotspotActive()&&wifiToggle->isChecked()&&hasSettingsText("未连接")&&hasSettingsText("未开启");},
                "turning on Wi-Fi switches off the hotspot");

check(!settingButton("添加 FTP 服务器"),"the old Wireless FTP form is not duplicated");
auto *wifiList=settings->findChild<QListWidget*>("wirelessNetworks");
checkEventually([&]{return wifiList&&wifiList->count()==2;},"nearby networks are scanned automatically and include visible saved networks");
check(wifiList->isVisible(),"scanned Wi-Fi list is visible");
check(wifiList->item(1)->text().contains("已知"),"nearby saved network is identified");
auto *knownWifiList=settings->findChild<QListWidget*>("knownWirelessNetworks");
auto *knownEntry=settings->findChild<QPushButton*>("knownWirelessEntry");
const auto activeSignalArc=[](const QListWidgetItem *item,int y){
    return item->icon().pixmap(68,48).toImage().pixelColor(23,y).alpha()>127;
};
check(knownWifiList&&knownWifiList->count()==2,"saved networks remain listed after scanning");
check(activeSignalArc(knownWifiList->item(0),10),"saved network uses the strongest visible access point");
check(!activeSignalArc(knownWifiList->item(1),26),"unseen saved network has no highlighted signal arc");
check(knownEntry&&knownEntry->isEnabled()&&!knownWifiList->isVisible(),"known networks have their own page");
const auto wifiTouch=[&](QEvent::Type type,QPoint position){sendTouch(wifiList->viewport(),type,position);};
const auto hit=wifiList->visualItemRect(wifiList->item(0)).center();
wifiTouch(QEvent::TouchBegin,hit);
wifiTouch(QEvent::TouchUpdate,hit-QPoint(0,70));
wifiTouch(QEvent::TouchUpdate,hit);
wifiTouch(QEvent::TouchEnd,hit);
wait(350);
check(!fixtureContents("settings-input").startsWith("wifi-connect"),"touch-drag does not accidentally select a network");
checkEventually([&]{return QScroller::scroller(wifiList->viewport())->state()==QScroller::Inactive;},
                "Wi-Fi list finishes scrolling before a new tap");
const auto tapHit=wifiList->visualItemRect(wifiList->item(0)).center();
wifiTouch(QEvent::TouchBegin,tapHit);
wifiTouch(QEvent::TouchEnd,tapHit);
auto *networkName=settings->findChild<QLabel*>("activeWifiName");
checkEventually([&]{return networkName&&networkName->text().contains("Fixture Wi-Fi");},"wifi connection status updates");
check(wifiList->count()==1&&wifiList->item(0)->text().contains("Saved Nearby"),
      "the previous nearby result stays visible during the connection response");
checkEventually([&]{return wifiList->count()==2&&wifiList->item(0)->text()=="Fresh Neighbor";},
      "Wi-Fi refreshes nearby networks while connected");
auto *activeSignal=settings->findChild<QLabel*>("activeWifiSignal");
check(activeSignal&&activeSignal->isVisible(),"the current network row shows signal strength");
knownEntry->click();
check(knownWifiList->isVisible()&&!networkName->isVisible(),"the saved network page is separate from the connection list");
check(knownWifiList->count()==3&&knownWifiList->item(2)->text().startsWith("✓")&&
      activeSignalArc(knownWifiList->item(2),18)&&!activeSignalArc(knownWifiList->item(2),10),
      "connected saved network uses the associated access point signal");
settings->findChild<QPushButton*>("knownWirelessBack")->click();
for(auto *button:settings->findChildren<QPushButton*>())
    if(button->text().contains("认证网页"))check(!button->isVisible(),"ordinary station has no portal action");
check(fixtureContents("settings-input").startsWith("wifi-connect {")&&fixtureContents("settings-input").contains("Fixture Wi-Fi"),"wifi selection passes configuration to the service");
 check(root->grab().save(snapshotPath("phaseone-settings-wireless-1920.png")),"wireless settings screenshot");
settingButton("存储")->click();
check(settingButton("管理远程存储")!=nullptr,"remote storage has one Settings entry, under Storage");

for(auto *button:settings->findChildren<QPushButton*>())
    check(!button->text().contains("存储位置与 USB 访问"),
          "storage settings does not duplicate the homepage storage/USB action");
const auto internalCard=settings->findChildren<QFrame*>();int capacityCards=0;
for(auto *card:internalCard)if(card->property("capacityCard").isValid()){
    ++capacityCards;check(card->findChild<QProgressBar*>()&&card->findChild<QLabel*>("storageCapacityPrimary"),
        "capacity card has a separate metric and gauge");
}
check(capacityCards==2,"both local capacities retain distinct status cards");
auto *format=settingButton("格式化 SD 卡");
checkEventually([&]{return format->isEnabled();},"SD format enabled for present idle card");
check(format->minimumHeight()>=108&&format->property("touchSettingsAction").toBool(),
      "format entry has the shared large touch action style");
const auto answerDialog=[&](const QString &answer){
    for(auto *window:QApplication::topLevelWidgets()){
        if(!window->isVisible()||window->objectName()!="themedDialog")continue;
        for(auto *button:window->findChildren<QPushButton*>())
            if(button->text()==answer&&button->isVisible()){button->click();return;}
    }
    throw std::runtime_error("missing themed dialog button");
};
const auto markState=[]{
    auto *dialog=QApplication::activeModalWidget();
    auto *mark=dialog?dialog->findChild<QWidget*>("operationMark"):nullptr;
    return mark?mark->property("operationState").toInt():0;
};
const auto holdDialog=[&](const QString &label,int duration){
    auto *dialog=QApplication::activeModalWidget();
    check(dialog!=nullptr,"hold-confirmation dialog exists");
    QPushButton *control=nullptr;
    for(auto *button:dialog->findChildren<QPushButton*>())
        if(button->text()==label&&button->isVisible()){control=button;break;}
    check(control!=nullptr,"hold-confirmation button exists");
    sendTouch(control,QEvent::TouchBegin,control->rect().center());
    wait(duration);
    sendTouch(control,QEvent::TouchEnd,control->rect().center());
};
const auto verifyDialogShape=[]{
    auto *window=QApplication::activeModalWidget();
    check(window&&window->objectName()=="themedDialog","themed modal exists");
    const auto area=window->rect().adjusted(1,1,-1,-1);
    const auto shape=window->mask();
    check(shape.contains(area.center())&&!shape.contains(area.topLeft())&&
          !shape.contains(area.topRight())&&!shape.contains(area.bottomLeft())&&
          !shape.contains(area.bottomRight()),"the modal window clips all four native corners");
};
format->click();verifyDialogShape();
{
    auto *modal=QApplication::activeModalWidget();
    int actions=0;
    for(auto *control:modal->findChildren<QPushButton*>()){
        if(control->text()=="取消"||control->text()=="按住格式化"){
            check(control->minimumHeight()>=108,"format modal actions retain a large hit region");
            ++actions;
        }
    }
    check(actions==2,"format confirmation has a separate cancel and hold action");
}
answerDialog("取消");
check(formatted.isEmpty()&&!fixtureContents("storage-command").startsWith("format-medium"),"cancel never starts formatting");
format->click();holdDialog("按住格式化",350);
check(!fixtureContents("storage-command").startsWith("format-medium"),"early release cannot format");
holdDialog("按住格式化",2080);
check(markState()==1||markState()==3,"format shows progress or a themed busy error");
checkEventually([&]{
    if(markState()==3&&hasSettingsText("正忙")&&format->isEnabled()){
        answerDialog("完成");format->click();holdDialog("按住格式化",2080);
    }
    return formatted=="sd"&&hasSettingsText("格式化完成");
},"real confirmation reaches mock SD format and invalidates gallery");
checkEventually([&]{return markState()==2;},"format shows themed success state");
verifyDialogShape();
answerDialog("完成");
check(fixtureContents("storage-command")=="format-medium sd","format targets only requested medium");
QFile failFormat(photos.path()+"/format-fail");
check(failFormat.open(QIODevice::WriteOnly),"format failure fixture");failFormat.close();
auto *internalFormat=settingButton("格式化机内照片");
checkEventually([&]{return internalFormat->isEnabled();},"internal format available");
internalFormat->click();holdDialog("按住格式化",2080);
checkEventually([&]{
    if(markState()==3&&hasSettingsText("正忙")&&internalFormat->isEnabled()){
        answerDialog("完成");internalFormat->click();holdDialog("按住格式化",2080);
    }
    return hasSettingsText("格式化失败");
},"format error shown");
checkEventually([&]{return markState()==3;},"format shows themed failure state");
verifyDialogShape();
answerDialog("查看详情");
auto *formatErrorDetail=QApplication::activeModalWidget()->findChild<QTextEdit*>("errorDetails");
check(formatErrorDetail&&formatErrorDetail->isVisible()&&formatErrorDetail->toPlainText().contains("照片卷暂时无法重新挂载"),
      "format error detail expands without overflowing the dialog");
answerDialog("完成");
check(storageBlocked,"format error cannot unblock capture from an old mount snapshot");
checkEventually([&]{return !internalFormat->isEnabled();},"failed format reloads live mount status");
check(storageBlocked,"capture remains blocked while selected photo volume is unmounted");
check(QFile::remove(photos.path()+"/internal-unmounted")&&failFormat.remove(),"recover mock internal volume");
auto device=c.devices->currentData().toJsonObject();
device["back_info"]=QJsonObject{{"firmware_version","1.34"},{"fpga_version","2.01"},
    {"boot_version","1.0.1d3"},{"pavr_version","1.02"},{"lifetime_captures",1734}};
c.devices->setItemData(c.devices->currentIndex(),device);
settingButton("系统")->click();
settingButton("关于本机     ›")->click();

checkEventually([&]{return hasSettingsText("AB23CD4567")&&hasSettingsText("02:13:24:35:46:57")
    &&hasSettingsText("RTL8812CU")&&hasSettingsText("1734 张")&&hasSettingsText("2.01")
    &&hasSettingsText("1.0.1d3")&&hasSettingsText("1.02");},
    "about page renders serial, wireless identity and discovered back metadata in separate rows");
check(hasSettingsText("FixtureMMC")&&hasSettingsText("约 90–100% · 备用块正常"),
      "about page reports the eMMC model and estimated remaining life as a range");
checkEventually([&]{return hasSettingsText("192.0.2.12/24")&&hasSettingsText("192.0.2.1")&&
    hasSettingsText("2001:db8::12/64")&&hasSettingsText("fe80::1")&&
    hasSettingsText("192.0.2.53")&&hasSettingsText("2001:db8::53");},
    "about page shows both address families, gateways and DNS for the active Wi-Fi");
wait(200);
 check(root->grab().save(snapshotPath("phaseone-settings-about-1920.png")),"about settings screenshot");
settingButton("‹ 返回系统")->click();
settingButton("日期与时间     ›")->click();
settingButton("手动设置时间")->click();
checkEventually([]{return QApplication::activeModalWidget()!=nullptr;},"manual clock opens");
{
    auto *dialog=QApplication::activeModalWidget();
    const auto fields=dialog->findChildren<QComboBox*>();
    check(fields.size()==6,"manual clock has six picker columns");
    const auto choose=[&](int field,int value){
        const auto index=fields.at(field)->findData(value);
        check(index>=0,"calendar picker value exists");
        fields.at(field)->setCurrentIndex(index);
    };
    choose(0,2024);choose(1,2);choose(2,29);
    choose(0,2025);
    check(fields.at(2)->count()==28&&fields.at(2)->currentData().toInt()==28,"changing year clamps leap day");
    choose(0,2024);choose(2,29);choose(3,8);choose(4,19);choose(5,36);
    QWidget *seconds=nullptr;
    for(auto *wheel:dialog->findChildren<QWidget*>())
        if(wheel->accessibleName()=="秒")seconds=wheel;
    check(seconds,"seconds picker supports touch");
    const QPoint nextSecond=seconds->rect().center()+QPoint(0,55);
    sendTouch(seconds,QEvent::TouchBegin,nextSecond);
    sendTouch(seconds,QEvent::TouchEnd,nextSecond);
    check(fields.at(5)->currentData().toInt()==37,"one wheel tap sets the adjacent second");
    answerDialog("保存时间");
    checkEventually([&]{return markState()==2;},"manual clock reports success from the helper");
    const auto request=fixtureContents("settings-input");
    const auto expected=QDateTime(QDate(2024,2,29),QTime(8,19,37),Qt::LocalTime).toSecsSinceEpoch();
    check(request.startsWith("set-time ")&&QJsonDocument::fromJson(request.mid(9)).object()
          ["unix_seconds"].toDouble()==expected,"clock applies the picked local time to the exact second");
    answerDialog("完成");
}
settingButton("‹ 返回系统")->click();
settingButton("软件更新     ›")->click();

QFile delayedStatus(photos.path()+"/update-delay-status");
check(delayedStatus.open(QIODevice::WriteOnly),"enable storage polling delay");delayedStatus.close();
checkEventually([&]{return QFileInfo::exists(photos.path()+"/update-status-in-progress");},
                "storage status poll is running");
wait(300);
auto *scanUpdates=settings->findChild<QPushButton*>("updateScan");check(scanUpdates,"find SD package scan");
check(scanUpdates->isEnabled(),"background storage status does not disable scanning");
scanUpdates->click();
check(!scanUpdates->isEnabled()&&hasSettingsText("正在读取 SD 卡"),"scan waits for the pending storage status");
check(delayedStatus.remove(),"remove storage polling delay");
checkEventually([&]{return hasSettingsText("找到 2 个更新包");},"queued scan runs once the status poll ends");
auto *updatePackages=settings->findChild<QListWidget*>("updatePackageList");
check(updatePackages&&updatePackages->count()==2&&updatePackages->itemWidget(updatePackages->item(0))&&
    updatePackages->item(0)->data(Qt::AccessibleTextRole).toString().contains("最新构建")&&
    !updatePackages->item(1)->data(Qt::AccessibleTextRole).toString().contains("最新构建"),
    "update packages are cards and only the latest build is badged");
settingButton("‹ 返回系统")->click();
settingButton("系统日志     ›")->click();
auto *logs=settingButton("导出到 SD 卡");
checkEventually([&]{return logs->isEnabled();},"SD log export enabled");
checkEventually([&]{
    if(hasSettingsText("/SD卡/logs/exported.txt"))return true;
    if(logs->isEnabled()&&!hasSettingsText("正在导出系统日志"))logs->click();
    return false;
},"log export shows written artifact location");
check(fixtureContents("storage-command")=="export-logs sd","log export targets selected medium");
auto *internalLogs=settingButton("导出到机内照片卷");
checkEventually([&]{
    if(hasSettingsText("/机内存储/logs/exported.txt"))return true;
    if(internalLogs->isEnabled()&&!hasSettingsText("正在导出系统日志"))internalLogs->click();
    return false;
},"internal log export shows its friendly device path");
check(fixtureContents("storage-command")=="export-logs internal","internal log export targets the internal volume");
QFile failLog(photos.path()+"/log-fail");
check(failLog.open(QIODevice::WriteOnly),"log failure fixture");failLog.close();
checkEventually([&]{
    if(hasSettingsText("日志导出失败"))return true;
    if(logs->isEnabled()&&!hasSettingsText("正在导出系统日志"))logs->click();
    return false;
},"log failure shows compact status first");
check(!hasSettingsText("/mnt/phaseone-sd/"),"helper detail stays out of the status label");
settingButton("查看详情")->click();
QTextEdit *logDetail=nullptr;
for(auto *detail:settings->findChildren<QTextEdit*>("errorDetails"))
    if(detail->isVisible())logDetail=detail;
check(logDetail&&logDetail->toPlainText()=="/SD卡/"+QString("detail").repeated(150)
    &&logDetail->horizontalScrollBar()->maximum()==0,"expanded log failure wraps the full helper message");
settingButton("收起详情")->click();
check(!logDetail->isVisible()&&failLog.remove(),"log detail collapses");
settingButton("开发者")->click();
settingButton("系统监控浮窗")->click();
auto *osd=root->findChild<QLabel*>("developerOsd");
checkEventually([&]{return osd&&osd->isVisible()&&osd->text().contains("49.3 °C");},"developer OSD shows live system telemetry");
settingButton("系统监控浮窗")->click();
check(!osd->isVisible(),"developer mode hides the OSD immediately when disabled");
auto *calibration=settingButton("校准电池电压");
check(!calibration->isEnabled()&&hasSettingsText("0.992993")&&hasSettingsText("12.004 V"),
      "developer settings show factor and raw voltage but block calibration while plugged in");
check(unplugged.open(QIODevice::WriteOnly),"unplug for voltage calibration");unplugged.close();
checkEventually([&]{return calibration->isEnabled();},"unplug enables voltage calibration");
calibration->click();
auto *calibrationWindow=qobject_cast<QDialog*>(QApplication::activeModalWidget());
check(calibrationWindow,"calibration opens themed modal");
QPushButton *saveCalibration=nullptr;
for(auto *button:calibrationWindow->findChildren<QPushButton*>())
    if(button->text()=="保存校准")saveCalibration=button;
check(saveCalibration&&saveCalibration->isEnabled(),"calibration save is enabled on battery power");
for(int i=0;i<5;++i)
    check(calibrationWindow->findChild<QWidget*>(QString("calibrationDigit%1").arg(i)),"five voltage digit wheels");
check(unplugged.remove(),"reconnect charger with calibration open");
checkEventually([&]{return !saveCalibration->isEnabled();},"live connection blocks open calibration form");
check(unplugged.open(QIODevice::WriteOnly),"unplug again for calibration");unplugged.close();
checkEventually([&]{return saveCalibration->isEnabled();},"calibration form recovers after unplug");
QKeyEvent advanceDigit(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);
QApplication::sendEvent(calibrationWindow->findChild<QWidget*>("calibrationDigit4"),&advanceDigit);
saveCalibration->click();
checkEventually([&]{return saveCalibration->text()=="完成";},"calibration operation shows completion");
check(fixtureContents("calibration-reference")=="11921","digit wheels send exact millivolts");
saveCalibration->click();
check(unplugged.remove(),"restore plugged-in test configuration");
settingButton("声音")->click();
check(settingButton("收到 RAW 时")->isChecked()&&!settingButton("解码完成时")->isChecked()&&
      !settingButton("按键点击时")->isChecked(),"RAW is the only capture sound enabled by default");
auto *failureSound=settingButton("拍摄失败时");
auto *bootSound=settingButton("开机时");
auto *wakeSound=settingButton("待机唤醒时");
check(failureSound&&bootSound&&wakeSound&&!hasSettingsText("启动与唤醒")&&
      failureSound->mapToGlobal(QPoint()).x()<bootSound->mapToGlobal(QPoint()).x()&&
      bootSound->mapToGlobal(QPoint()).y()<wakeSound->mapToGlobal(QPoint()).y(),
      "capture and system sounds occupy separate columns with boot above wake");
auto *soundSettings=qobject_cast<QScrollArea*>(settingsViewport(wakeSound)->parentWidget());
check(soundSettings,"sound settings scroll area");
const auto tapSoundSetting=[&](QAbstractButton *control){
    soundSettings->ensureWidgetVisible(control);
    tapSetting(control);
};
check(bootSound->isChecked()&&wakeSound->isChecked(),"boot and wake sounds default to on");
tapSoundSetting(bootSound);
check(!SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot)&&
       SoundFeedback::enabled(touchPreferences(),SoundFeedback::Wake),"boot sound is saved independently");
tapSoundSetting(bootSound);
tapSoundSetting(wakeSound);
check(SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot)&&
      !SoundFeedback::enabled(touchPreferences(),SoundFeedback::Wake),"wake sound is saved independently");
tapSoundSetting(wakeSound);
tapSoundSetting(settingButton("开启声音"));
check(!SoundFeedback::enabled(touchPreferences(),SoundFeedback::Boot)&&
      !SoundFeedback::enabled(touchPreferences(),SoundFeedback::Wake)&&
      bootSound->isChecked()&&wakeSound->isChecked(),"master mutes boot and wake while preserving event choices");
tapSoundSetting(settingButton("开启声音"));
tapSoundSetting(settingButton("后背预位时"));
check(prefs.value("readySound").toBool(),"sound events are configured independently");
QKeyEvent esc(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
swipe(-270,settings);
checkEventually([&]{return root->property("currentPage")=="home";},"animated return");
swipe(-270);
auto *list=root->findChild<QListView*>("galleryGrid");
checkEventually([&]{return root->property("currentPage")=="gallery"&&list&&list->model()->rowCount()==2;},
                "JPEG and IIQ are grouped in the album",6000);
const auto pairedIndex=list->model()->index(1,0);
const auto photoFiles=pairedIndex.data(Qt::UserRole+1).toJsonObject();
check(photoFiles["jpeg"].toString()==photoStem+".jpg"&&photoFiles["raw"].toString()==photoStem+".IIQ",
      "the album retains both matching files");
const auto tileCenter=list->visualRect(pairedIndex).center();
sendTouch(list->viewport(),QEvent::TouchBegin,tileCenter);
const auto driftedCenter=tileCenter+QPoint(12,-7);
sendTouch(list->viewport(),QEvent::TouchUpdate,driftedCenter);
wait(570);
sendTouch(list->viewport(),QEvent::TouchEnd,driftedCenter);
auto *share=root->findChild<QPushButton*>("galleryShare");
check(share&&share->isVisible()&&share->text()=="共享 · 1","long press selects instead of opening the preview");
QTimer::singleShot(0,root,[&]{answerDialog("发送到智能设备");});
share->click();
answerDialog("开启热点");
checkEventually([]{
    auto *dialog=QApplication::activeModalWidget();
    if(!dialog)return false;
    QLabel *domain=nullptr,*ip=nullptr,*title=nullptr;
    for(auto *label:dialog->findChildren<QLabel*>()){
        if(label->text()=="http://db.link/a7k2m9")domain=label;
        if(label->text()=="http://10.42.0.1/a7k2m9")ip=label;
        if(label->text()=="下载地址")title=label;
    }
    const auto *wifiQr=dialog->findChild<QLabel*>("shareWifiQr");
    const auto *downloadQr=dialog->findChild<QLabel*>("shareDownloadQr");
    return domain&&ip&&title&&domain->isVisible()&&ip->isVisible()&&
        title->mapToGlobal(QPoint()).y()<domain->mapToGlobal(QPoint()).y()&&
        domain->mapToGlobal(QPoint()).y()<ip->mapToGlobal(QPoint()).y()&&
        wifiQr&&downloadQr&&wifiQr->width()>=280&&downloadQr->size()==wifiQr->size();
},"share dialog has two large QR codes and stacked domain/IP lines");
 QApplication::activeModalWidget()->grab().save(snapshotPath("phaseone-album-share-dialog.png"));
answerDialog("结束共享");
wait(350);
auto *deletePhotos=root->findChild<QPushButton*>("galleryDelete");
check(deletePhotos&&deletePhotos->isVisible()&&deletePhotos->width()>=264&&deletePhotos->height()>=92&&
      share->size()==deletePhotos->size()&&deletePhotos->y()==share->y(),
      "selected photos have large equal-sized delete and share targets");
deletePhotos->click();verifyDialogShape();
holdDialog("按住删除",480);
check(fixtureContents("album-delete-request").isEmpty(),"early release cannot delete photos");
holdDialog("按住删除",2080);
checkEventually([&]{return markState()==2;},"two-second hold deletes the selection");
check(fixtureContents("album-delete-request").contains("developed.jpg")&&
      fixtureContents("album-delete-request").contains("developed.IIQ"),"deletion requests both files in the pair");
answerDialog("完成");
checkEventually([&]{return list->model()->rowCount()==2;},"successful delete reloads gallery");
check(!deletePhotos->isVisible(),"successful delete clears multi-select");
const auto mouseHold=[&](QEvent::Type type){
    QMouseEvent event(type,QPointF(tileCenter),QPointF(list->viewport()->mapToGlobal(tileCenter)),
                      Qt::LeftButton,type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(list->viewport(),&event);
};
mouseHold(QEvent::MouseButtonPress);
wait(570);
mouseHold(QEvent::MouseButtonRelease);
check(share->isVisible(),"mouse hold enters selection without re-opening the photo on release");
auto *done=root->findChild<QPushButton*>("gallerySelect");
sendTouch(done,QEvent::TouchBegin,done->rect().center());
sendTouch(done,QEvent::TouchEnd,done->rect().center());
check(done->text()=="选择"&&!share->isVisible(),"a touch on Done exits album selection");
 root->grab().save(snapshotPath("phaseone-new-gallery.png"));
emit list->clicked(list->model()->index(1,0));wait(300);
check(selected.isEmpty()&&root->property("currentPage")=="gallery","album preview stays in gallery");
AlbumPhoto *album=nullptr;
for(auto *widget:root->findChildren<QWidget*>())
    if(auto *preview=dynamic_cast<AlbumPhoto*>(widget))album=preview;
check(album&&album->isVisible(),"album photo viewer is open");
 auto *albumInfo=album->findChild<QLabel *>("albumPhotoInfo");
  checkEventually([&]{return albumInfo->text().contains("30 × 20");},"small fitted JPEG retains its original dimensions");
 const auto nativePlayback=album->grab().toImage();
const QPointF albumCenter=album->rect().center();
QWheelEvent zoomAlbum(albumCenter,album->mapToGlobal(albumCenter.toPoint()),{},QPoint(0,480),
                      Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
QApplication::sendEvent(album,&zoomAlbum);
 check(album->grab().toImage()==nativePlayback,"album wheel leaves the native preview unchanged");
 auto *albumBack=album->findChild<QPushButton *>("albumBack");
 auto *albumDetails=album->findChild<QPushButton *>("albumDetails");
 check(albumBack&&!albumBack->isVisible(),"normal playback starts with controls hidden");
 touchTap(album,albumCenter.toPoint());
 check(albumBack->isVisible()&&albumDetails->isVisible(),"one tap reveals the playback controls");
 touchTap(album,albumDetails->geometry().center());
 check(albumInfo->isVisible()&&albumInfo->text().contains("developed.jpg")&&albumInfo->text().contains("无 JPEG EXIF"),
       "the album sheet shows the displayed JPEG name and its lack of EXIF");
 albumKey(album,Qt::Key_Escape);
 checkEventually([&]{return album->isVisible()&&!albumInfo->isVisible();},"Escape closes details and keeps the viewer open");
 touchTap(album,albumBack->geometry().center());
touchSwipe(list->viewport(),QPoint(145,90),105);
checkEventually([&]{return root->property("currentPage")=="home";},"downward touch from gallery grid returns home");
{
    QStringList reviewPhotos;
    const auto add=[&](const QString &name,const QDate &date,QSize size){
        QImage fixture(size,QImage::Format_RGB32);
        fixture.fill(Qt::darkCyan);
        const auto path=photos.filePath(name+".jpg");
        check(fixture.save(path),"write month index fixture");
        QFile photo(path);
        check(photo.open(QIODevice::ReadOnly)&&photo.setFileTime(QDateTime(date,QTime(12,0)),QFileDevice::FileModificationTime),
              "date month index fixture");
        reviewPhotos<<path;
    };
    for(int i=0;i<12;++i)add(QString("month-new-%1").arg(i),QDate(2045,2,12),QSize(96,72));
    for(int i=0;i<3;++i)add(QString("month-old-%1").arg(i),QDate(2001,7,12),QSize(72,96));
    swipe(-270);
    auto *model=dynamic_cast<AlbumGridModel *>(list->model());
    auto *timeline=root->findChild<QWidget *>("galleryTimeline");
    auto *month=root->findChild<QLabel *>("galleryMonth");
    auto *bubble=root->findChild<QLabel *>("galleryDateBubble");
    checkEventually([&]{return root->property("currentPage")=="gallery"&&model->photoCount()==16&&
          timeline&&timeline->isVisible();},"gallery indexes both old and new photos");
    const int firstPhoto=model->firstPhotoAt(0);
    const auto &firstRow=model->rows()[model->lineFor(firstPhoto)];
    check(firstRow.last>firstPhoto&&model->frame(firstPhoto).height()==model->frame(firstRow.last).height()&&
          qAbs(model->frame(firstRow.last).right()-list->viewport()->width())<1,
          "the landscape gallery fills a justified photo row below the date header");
    const QPoint newest(timeline->width()/2,52),oldest(timeline->width()/2,timeline->height()-52);
    sendTouch(timeline,QEvent::TouchBegin,newest);
    sendTouch(timeline,QEvent::TouchEnd,newest);
    checkEventually([&]{return month->text()=="2045年2月";},"jump to the newest month after restoring the previous album position");
    sendTouch(timeline,QEvent::TouchBegin,newest);
    sendTouch(timeline,QEvent::TouchUpdate,oldest);
    check(bubble->isVisible()&&bubble->text()=="2001年7月"&&list->verticalScrollBar()->value()==0,
          "drag shows the candidate month without scrolling the grid");
    sendTouch(timeline,QEvent::TouchEnd,oldest);
     checkEventually([&]{return !bubble->isVisible()&&month->text()=="2001年7月"&&
            list->visualRect(model->index(model->months().last().row)).top()<=2;},
           "releasing jumps to the oldest month even when it has only one photo row");
    sendTouch(timeline,QEvent::TouchBegin,newest);
    sendTouch(timeline,QEvent::TouchEnd,newest);
    checkEventually([&]{return list->verticalScrollBar()->value()==0;}, "timeline can jump directly back to the latest month");
    touchSwipe(list->viewport(),QPoint(145,90),105);
    checkEventually([&]{return root->property("currentPage")=="home";},"month jump preserves the return gesture");
    for(const auto &path:reviewPhotos)check(QFile::remove(path),"remove month index fixtures");
}
QFile usbHost(photos.path()+"/usb-host");
QFile delayUsbStatus(photos.path()+"/usb-delay-status");
check(delayUsbStatus.open(QIODevice::WriteOnly),"delay storage polling during USB export");delayUsbStatus.close();
check(usbHost.open(QIODevice::WriteOnly),"usb host fixture");usbHost.close();
checkEventually([&]{return QApplication::activeModalWidget()!=nullptr;},"USB consent appears",4300);
auto *usbConsent=QApplication::activeModalWidget();
check(usbConsent->objectName()=="usbReadOnlyConsent","USB consent uses the approved sheet");
check(usbConsent->findChild<QLabel*>("transferDestination")->text()=="机内照片与已导出的日志"&&
      usbConsent->findChild<QLabel*>("transferSelection")->text()=="只读访问",
      "USB consent shows the exact read-only export scope");
check(usbConsent->findChild<QLabel*>("transferStatus")->text()=="允许读取后会暂停拍摄。",
      "USB explicitly warns capture pauses after consent");
bool canContinueShooting=false;
for(auto *button:usbConsent->findChildren<QPushButton*>())
    canContinueShooting|=button->isVisible()&&button->isEnabled()&&button->text()=="继续拍摄";
check(canContinueShooting,"USB offers an explicit continue shooting action");
answerDialog("允许读取");
checkEventually([&]{
    auto *dialog=QApplication::activeModalWidget();
    return dialog&&dialog->windowTitle()=="电脑可以读取照片";
},"share session stays in foreground");
auto *accessDialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
accessDialog->reject();
check(accessDialog->isVisible()&&storageBlocked,"escape cannot dismiss USB access or unblock capture");
check(!accessDialog->close(),"external close cannot dismiss USB access");
checkEventually([&]{return QFile::exists(photos.path()+"/usb-status-in-progress");},
                "status request is in flight during disconnect",4300);
QPushButton *disconnectUsb=nullptr;
for(auto *button:accessDialog->findChildren<QPushButton*>())
    if(button->isVisible()&&button->text()=="断开电脑")disconnectUsb=button;
check(disconnectUsb,"USB dialog has a disconnect action");
auto *usbWindow=accessDialog->windowHandle();
check(usbWindow,"USB dialog has its own native window");
const auto usbClick=disconnectUsb->mapToGlobal(disconnectUsb->rect().center());
for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
    QMouseEvent event(type,usbWindow->mapFromGlobal(usbClick),usbClick,Qt::LeftButton,
                      type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
    QCoreApplication::sendEvent(usbWindow,&event);
}
check(markState()==1&&storageBlocked,"disconnect shows immediate progress without unlocking capture");
checkEventually([&]{return !QApplication::activeModalWidget()&&!storageBlocked;},"explicit disconnect unlocks UI and capture");
check(fixtureContents("storage-command")=="end-export","waiting disconnect executes after the status request");
wait(3300);
check(!QApplication::activeModalWidget(),"USB re-enumeration with the same cable does not reopen consent");
check(usbHost.remove(),"remove USB host fixture");
click("屏幕");wait(250);check(root->findChild<QPushButton*>("screenFlip")->isVisible(),"screen flip in capsule");auto *sleep=root->findChild<QWidget*>("sleepWheel");
auto *slider=root->findChild<QWidget*>("quickPanel")->findChild<QSlider*>("brightnessSlider");
check(slider&&slider->height()>=72&&slider->isEnabled(),"large capsule brightness target");
auto *brightnessViewport=settingsViewport(slider);
const auto sliderPoint=brightnessViewport->mapFromGlobal(slider->mapToGlobal(slider->rect().center()));
QFile::remove(photos.path()+"/brightness-written");
sendTouch(brightnessViewport,QEvent::TouchBegin,sliderPoint);
sendTouch(brightnessViewport,QEvent::TouchUpdate,sliderPoint+QPoint(85,0));
checkEventually([&]{return !fixtureContents("brightness-written").isEmpty();},
    "hardware brightness changes with finger still down");
sendTouch(brightnessViewport,QEvent::TouchEnd,sliderPoint+QPoint(85,0));
check(sleep&&sleep->isVisible(),"vertical screen timeout selector");
key(sleep,Qt::Key_Down);check(prefs.value("sleep").toInt()==300,"screen timeout wheel updates setting");
 root->grab().save(snapshotPath("phaseone-new-quick.png"));click("屏幕");
// The visible page must track each motion while the finger is still down.
QWidget *galleryPage=nullptr;
for(auto *page:root->findChildren<QWidget*>())
    if(page->property("role")=="gallery")galleryPage=page;
check(galleryPage!=nullptr,"find the gallery page itself");
auto *viewport=c.preview->viewport();
const QPoint swipeOrigin(400,500);
const int height=root->height();
sendTouch(viewport,QEvent::TouchBegin,swipeOrigin);
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin+QPoint(0,32));
check(settings->isVisible()&&settings->y()==-height+32,"settings follows the first downward motion");
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin+QPoint(0,5));
check(settings->y()==-height+5,"settings follows the finger backwards");
sendTouch(viewport,QEvent::TouchEnd,swipeOrigin+QPoint(0,5));
checkEventually([&]{return !settings->isVisible();},"a short reversed swipe closes settings");
sendTouch(viewport,QEvent::TouchBegin,swipeOrigin);
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin-QPoint(0,45));
check(galleryPage->isVisible()&&galleryPage->y()==height-45,"album follows the first upward motion");
sendTouch(viewport,QEvent::TouchUpdate,swipeOrigin-QPoint(0,260));
check(galleryPage->y()==height-260,"album keeps up before release");
sendTouch(viewport,QEvent::TouchEnd,swipeOrigin-QPoint(0,260));
checkEventually([&]{return root->property("currentPage")=="gallery";},"drag settles");
QApplication::sendEvent(root,&esc);
wait(300);
swipe(270);
wait(350);
settingButton("系统")->click();
if(!hasSettingsText("恢复出厂设置"))settingButton("‹ 返回系统")->click();
listening=false;workersIdle=true;publishing=false;
auto *reset=settingButton("恢复出厂设置");
reset->click();answerDialog("取消");
check(resetCalls==0&&prefs.value("readySound").toBool()&&!QFileInfo::exists(photos.path()+"/device-power-reset"),"cancel preserves user settings");
reset->click();answerDialog("恢复设置");
checkEventually([&]{
    if(markState()==3){
        for(auto *lbl:QApplication::activeModalWidget()->findChildren<QLabel*>())qWarning().noquote()<<lbl->text();
        throw std::runtime_error("factory reset was refused");
    }
    return markState()==2;
},"factory reset reports success");
check(resetCalls==1&&restartCalls==0&&!prefs.contains("readySound")&&
    QFileInfo::exists(photos.path()+"/session/frame/developed.jpg"),"reset only clears preferences");
answerDialog("完成");
check(restartCalls==1,"restart follows the reset acknowledgement");
{
    PowerMenu menu(root);
    int blanks=0, shutdowns=0;
    menu.displayOff=[&]{++blanks;};
    menu.shutdown=[&]{++shutdowns;};
    menu.present();wait(220);
    auto *slider=menu.findChild<QWidget*>("shutdownSlider");
    auto *sleep=menu.findChild<QPushButton*>("displaySleepAction");
    auto *powerCard=menu.findChild<QWidget*>("dialogCard");
    check(powerCard&&powerCard->width()>700&&menu.rect().contains(powerCard->geometry()),
          "power menu uses the wider card and fits the screen");
    check(slider&&sleep&&slider->size()==sleep->size()&&slider->height()>=120,
          "shutdown and sleep controls have equal large touch targets");
    const auto knob=QPoint(slider->height()/2,slider->height()/2);
    sendTouch(slider,QEvent::TouchBegin,knob);
    sendTouch(slider,QEvent::TouchUpdate,slider->rect().center());
    sendTouch(slider,QEvent::TouchEnd,slider->rect().center());
    wait(210);
    check(shutdowns==0&&menu.isVisible(),"partial shutdown slide returns without powering off");
    sendTouch(&menu,QEvent::TouchBegin,QPoint(15,15));
    checkEventually([&]{return !menu.isVisible();},"touch outside fades the power menu out");
    menu.present();wait(200);
    sendTouch(sleep,QEvent::TouchBegin,sleep->rect().center());
    sendTouch(sleep,QEvent::TouchEnd,sleep->rect().center());
    checkEventually([&]{return blanks==1&&!menu.isVisible();},"display sleep fires after fade-out");
    menu.present();wait(200);
    const auto end=QPoint(slider->width()-20,knob.y());
    QMouseEvent pressed(QEvent::MouseButtonPress,knob,slider->mapToGlobal(knob),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(slider,&pressed);
    QMouseEvent moved(QEvent::MouseMove,end,slider->mapToGlobal(end),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(slider,&moved);
    QMouseEvent released(QEvent::MouseButtonRelease,end,slider->mapToGlobal(end),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(slider,&released);
    checkEventually([&]{return shutdowns==1&&!menu.isVisible();},"full shutdown slide fires once");
}
{
    QFile backend(photos.path()+"/diagnostics-fixture.py");
    check(backend.open(QIODevice::WriteOnly),"diagnostics fixture");
    backend.write(R"PY(import json,sys,time
from pathlib import Path
command=sys.argv[1]
root=Path(__file__).parent
ready=(root/"diagnostic-peripherals").is_file()
hdmi=(root/"diagnostic-hdmi").is_file()
if command=="board":
    (root/"diagnostic-args").write_text(" ".join(sys.argv[2:]))
if command=="list-reports" and (root/"diagnostic-read-args").exists():
    time.sleep(0.65)
if command=="read-report":
    (root/"diagnostic-read-args").write_text(json.dumps(sys.argv[2:]))
if command=="save-report":
    report=json.load(sys.stdin)
    (root/"diagnostic-report").write_text(json.dumps(report,ensure_ascii=False))
    time.sleep(0.35)
    if not (root/"report-writable").exists():
        print(json.dumps({"event":"error","detail":"机内存储暂不可写"}))
        sys.exit(1)
responses={
  "ready":[{"event":"ready","sd_present":ready,"sd_ready":ready,"back_present":ready,"hdmi_present":hdmi}],
  "board":[{"event":"result","name":"板载扫描样例","status":"pass","detail":"fixture","measurements":{"fault_flags":0}},{"event":"inventory","devices":[{"address":"0-0020","chip":"rk809"}]},{"event":"done"}],
  "charger":[{"event":"charger","connected":True,"ok":True,"pd_ok":True,"detail":"正在充电 12.0 V","protocol":"USB PD","measurements":{"CH224A":{"register":"0x09","raw":136},"input_mv":11850}}],
  "beep":[{"event":"beep"}],
  "capture":[{"event":"armed","iso":50},{"event":"raw","packets":4820,"width":4000,"height":5000,"size":40000000}],
  "save-report":[{"event":"report-saved","path":"/mnt/phaseone-internal/Test_Results/report.json"}],
  "list-reports":[{"event":"report-entry","date":"2026-11-29T09:30:00","medium":"internal","name":"report.json"},
                  {"event":"report-entry","date":"2026-11-28T09:30:00","medium":"sd","name":"older.pdf"}],
  "read-report":[{"event":"report-detail","text":"SD 卡旧报告中文明细"}] if sys.argv[2:]==["sd","older.pdf"] else
                [{"event":"report-detail","report":json.loads((root/"diagnostic-report").read_text())}] if command=="read-report" else [],
}
for row in responses.get(command,[]):print(json.dumps(row))
)PY");
    backend.close();
    qputenv("PHASEONE_DIAGNOSTICS_HELPER",backend.fileName().toUtf8());
    bool captureBlocked=false;
    auto *wizard=new BoardSelfTest(root,"/nonexistent",[&](bool held){captureBlocked=held;},[]{return true;});
    wizard->open();
    const auto diagnosticButton=[&](const QString &label){
        for(auto *control:wizard->findChildren<QPushButton*>())
            if(control->isVisible()&&control->text()==label)return control;
        return static_cast<QPushButton*>(nullptr);
    };
    const auto confirm=[&](const QString &label){
        const auto missing=("diagnostic step ready: "+label).toStdString();
        checkEventually([&]{const auto b=diagnosticButton(label);return b&&b->isEnabled();},missing.c_str());
        diagnosticButton(label)->click();
    };
    for(auto *source:wizard->findChildren<QCheckBox*>())
        if(source->text()=="检测 SD 卡"||source->text()=="检测后背"||source->text()=="检测 HDMI")source->setChecked(true);
    check(wizard->height()<900,"diagnostic preparation fits its optional switches without a tall blank area");
    check(!diagnosticButton("开始自检")->isEnabled(),"diagnostic interlock blocks missing optional peripherals");
    QFile connected(photos.path()+"/diagnostic-peripherals");
    check(connected.open(QIODevice::WriteOnly),"attach diagnostic fixture");connected.close();
    wait(1200);
    check(!diagnosticButton("开始自检")->isEnabled(),"selected HDMI requires a connected display");
    QFile hdmiFixture(photos.path()+"/diagnostic-hdmi");
    check(hdmiFixture.open(QIODevice::WriteOnly),"attach HDMI diagnostic fixture");hdmiFixture.close();
    confirm("开始自检");
    checkEventually([&]{return captureBlocked;},"diagnostics pauses formal capture");
    checkEventually([&]{return fixtureContents("diagnostic-args").contains("--hdmi");},
                    "selected HDMI reaches the board scan");
    const auto openPatterns=[&]{
        checkEventually([&]{return diagnosticButton("开始色卡")!=nullptr;},"display test actions are available");
        auto *start=diagnosticButton("开始色卡");
        check(wizard->width()>1100&&wizard->height()>650&&
              wizard->rect().contains(QRect(start->mapTo(wizard,QPoint()),start->size())),
              "large diagnostic wizard keeps the display action inside its viewport");
        confirm("开始色卡");
        checkEventually([]{return dynamic_cast<DisplayPatterns*>(QApplication::activeModalWidget())!=nullptr;},
                        "color test enters the fullscreen pattern window");
        auto *patterns=QApplication::activeModalWidget();
        check(patterns->geometry()==patterns->windowHandle()->screen()->geometry(),
              "color test covers its entire screen");
        return patterns;
    };
    auto *patterns=openPatterns();
    for(auto *button:patterns->findChildren<QPushButton*>()){
        if(button->text()!="退出色卡")continue;
        sendTouch(button,QEvent::TouchBegin,button->rect().center());
        sendTouch(button,QEvent::TouchEnd,button->rect().center());
    }
    check(QApplication::activeModalWidget()==wizard&&!diagnosticButton("画面正常")->isEnabled(),
          "touch exit returns to the wizard without confirming the display");
    openPatterns();
    check(wizard->powerKey()&&QApplication::activeModalWidget()==wizard,
          "short power press exits the fullscreen pattern window");
    patterns=openPatterns();
    const QPoint colorSample=patterns->rect().center();
    for(const QColor color:{QColor(Qt::red),QColor(Qt::green),QColor(Qt::blue),
                            QColor(Qt::white),QColor(Qt::black),QColor("#808080")}){
        check(patterns->grab().toImage().pixelColor(colorSample)==color,"one touch advances exactly one color");
        sendTouch(patterns,QEvent::TouchBegin,colorSample);
        sendTouch(patterns,QEvent::TouchEnd,colorSample);
    }
    confirm("画面正常");
    confirm("开始触摸测试");
    auto *trace=dynamic_cast<DiagnosticTouchTest*>(QApplication::activeModalWidget());
    check(trace&&trace->geometry()==trace->windowHandle()->screen()->geometry(),
          "touch test covers its entire screen");
    const qreal left=.5/qBound(6,trace->width()/64,36),top=.5/qBound(5,trace->height()/64,36);
    const QPointF tl(left,top),tr(1-left,top),bl(left,1-top),br(1-left,1-top);
    const auto screenPoint=[trace](const QPointF &point){
        return QPoint(qRound(point.x()*trace->width()),qRound(point.y()*trace->height()));
    };
    sendTouch(trace,QEvent::TouchBegin,screenPoint(tl));
    sendTouch(trace,QEvent::TouchEnd,screenPoint(br));
    wait(580);
    check(QApplication::activeModalWidget()==trace,"distant touches cannot complete the track");
    const auto stroke=[&](const QVector<QPointF> &route){
        sendTouch(trace,QEvent::TouchBegin,screenPoint(route.first()));
        for(int segment=1;segment<route.size();++segment)
            for(int step=1;step<=128;++step)
                sendTouch(trace,QEvent::TouchUpdate,screenPoint(route[segment-1]+(route[segment]-route[segment-1])*(step/128.)));
        sendTouch(trace,QEvent::TouchEnd,screenPoint(route.last()));
    };
    stroke({tl,br});stroke({tr,bl});
    wait(580);
    check(QApplication::activeModalWidget()==trace,"both diagonals still require the perimeter");
    stroke({tl,tr,br,bl,tl});
    checkEventually([&]{return QApplication::activeModalWidget()==wizard;},
                    "completed tiles automatically return to the diagnostic wizard");
    confirm("确认并继续");
    // The charger helper can still be exiting after it reports its result.
    wait(250);
    confirm("播放提示音");confirm("听到了");
    check(wizard->powerKey(),"power key is consumed by the diagnostic step");
    confirm("继续");confirm("画面正常");
    checkEventually([&]{return diagnosticButton("保存报告")&&diagnosticButton("完成");},
                    "results offer report saving beside finish");
    check(qAbs(diagnosticButton("保存报告")->width()-diagnosticButton("完成")->width())<=1&&
          diagnosticButton("保存报告")->height()==diagnosticButton("完成")->height(),
          "save and finish have equal dimensions");
    const auto reportMark=[&]{
        for(auto *widget:wizard->findChildren<QWidget*>()){
            const auto state=widget->property("operationState");
            if(state.isValid())return state.toInt();
        }
        return -1;
    };
    const auto pathShown=[&](const QString &value){
        for(auto *label:wizard->findChildren<QLabel*>())
            if(label->isVisible()&&label->text().contains(value))return true;
        return false;
    };
    confirm("保存报告");
    check(reportMark()==int(TouchSettings::StatusMark::Loading)&&!diagnosticButton("完成")->isEnabled(),
          "report saving enters animated progress");
    checkEventually([&]{return reportMark()==int(TouchSettings::StatusMark::Failure)&&
       pathShown("机内存储暂不可写")&&diagnosticButton("保存报告")->isEnabled();},"failed save can be retried");
    QFile reportWritable(photos.path()+"/report-writable");
    check(reportWritable.open(QIODevice::WriteOnly),"restore report volume");reportWritable.close();
    confirm("保存报告");
    checkEventually([&]{return reportMark()==int(TouchSettings::StatusMark::Success)&&
       pathShown("/机内存储/Test_Results/report.json")&&diagnosticButton("完成")->isEnabled();},"saved report shows exact path");
    const auto written=fixtureContents("diagnostic-report");
    check(written.contains("fault_flags")&&written.contains("rk809")&&written.contains("11850")&&written.contains("0x09")&&written.contains("RAW 图像检查")&&!written.contains("硬件复位")&&!written.contains("双电池"),
          "report includes verified tests and omits the untestable row");
    confirm("完成");
    check(!captureBlocked,"finishing diagnostics releases formal capture");
    auto *history=new DiagnosticHistory(root);
    history->open();
    auto *records=history->findChild<QListWidget*>("diagnosticReportList");
    checkEventually([&]{return records&&records->count()==2;},"diagnostic history loads both volumes");
    check(records->item(0)->text().contains("机内存储")&&records->item(1)->text().contains("SD 卡"),
          "diagnostic list sorts by date and displays its source");
     history->grab().save(snapshotPath("phaseone-diagnostic-history.png"));
    const QPoint card=records->visualItemRect(records->item(0)).center();
    touchSwipe(records->viewport(),card,70,25);
    check(records->isVisible()&&records->selectedItems().isEmpty(),"swiping a report card leaves the list open");
    QScroller::scroller(records->viewport())->stop();
    sendTouch(records->viewport(),QEvent::TouchBegin,card);
    sendTouch(records->viewport(),QEvent::TouchEnd,card);
    auto *recordDetail=history->findChild<QTextBrowser*>("diagnosticReportDetail");
    checkEventually([&]{return recordDetail&&recordDetail->toPlainText().contains("CH224A 协议识别");},"structured report renders the chip results");
     history->grab().save(snapshotPath("phaseone-diagnostic-detail.png"));
    auto *reportView=recordDetail->viewport();
    auto *reportBar=recordDetail->verticalScrollBar();
    const QPoint start=reportView->rect().center();
    touchSwipe(reportView,start,-155,35);
    checkEventually([&]{return reportBar->value()>0;},"touch swipe scrolls diagnostic text");
    QScroller::scroller(reportView)->stop();
    check(!recordDetail->textCursor().hasSelection(),"touch scrolling leaves diagnostic text unselected");
    reportBar->setValue(reportBar->maximum());
    const int beforeDrag=reportBar->value();
    const auto mouseInput=[&](QEvent::Type type,QPoint point){
        QMouseEvent event(type,point,reportView->mapToGlobal(point),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                          type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(reportView,&event);
    };
    mouseInput(QEvent::MouseButtonPress,start);
    mouseInput(QEvent::MouseMove,start+QPoint(0,50));wait(35);
    mouseInput(QEvent::MouseMove,start+QPoint(0,150));wait(35);
    mouseInput(QEvent::MouseButtonRelease,start+QPoint(0,150));
    checkEventually([&]{return reportBar->value()<beforeDrag;},"X11 mouse drag scrolls diagnostic text");
    check(!recordDetail->textCursor().hasSelection(),"mouse drag leaves diagnostic text unselected");
    QScroller::scroller(reportView)->stop();
    reportBar->setValue(reportBar->maximum());
    const auto entry=recordDetail->document()->find("总线设备清单");
    const auto linkPoint=recordDetail->cursorRect(entry).center()-QPoint(5,0);
    check(recordDetail->anchorAt(linkPoint)=="entry:devices","inventory link is visible");
    sendTouch(reportView,QEvent::TouchBegin,linkPoint);
    sendTouch(reportView,QEvent::TouchEnd,linkPoint);
    check(recordDetail->toPlainText().contains("rk809"),"expanding inventory renders device measurements");
    for(auto *button:history->findChildren<QPushButton*>())if(button->text()=="返回列表")button->click();
    check(records->isVisible()&&records->count()==2&&!records->isEnabled(),
          "report rows are disabled while their list refreshes");
    checkEventually([&]{return records->isEnabled()&&records->count()==2;},
                    "report list is available again after its refresh");
    const auto older=records->visualItemRect(records->item(1)).center();
    sendTouch(records->viewport(),QEvent::TouchBegin,older);
    sendTouch(records->viewport(),QEvent::TouchEnd,older);
    checkEventually([&]{return recordDetail&&recordDetail->toPlainText().contains("SD 卡旧报告中文明细");},
                    "opening an old SD report displays its legacy text");
    QFile readArgs(photos.path()+"/diagnostic-read-args");
    check(readArgs.open(QIODevice::ReadOnly)&&QJsonDocument::fromJson(readArgs.readAll()).array()==QJsonArray{"sd","older.pdf"},
          "opening an old SD report passes its source and filename to the helper");
    history->reject();
    qunsetenv("PHASEONE_DIAGNOSTICS_HELPER");
}
delete root;wait(50);}
