#include "../qt/operation_feedback.h"
#include "../qt/settings_widgets.h"
#include <cstdio>
#include <cstdlib>

static void require(bool ok,const char *message){
    if(!ok){std::fprintf(stderr,"%s\n",message);std::exit(1);}
}
static void settle(){
    for(int i=0;i<8;++i)QCoreApplication::processEvents();
}
static void touch(QWidget *widget){
    const QPoint pos=widget->rect().center();const QPoint screen=widget->mapToGlobal(pos);
    for(auto state:{Qt::TouchPointPressed,Qt::TouchPointReleased}){
        const auto type=state==Qt::TouchPointPressed?QEvent::TouchBegin:QEvent::TouchEnd;
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        static const QPointingDevice device("Test touchscreen",1919,QInputDevice::DeviceType::TouchScreen,
            QPointingDevice::PointerType::Finger,QInputDevice::Capability::Position,2,0);
        QTouchEvent event(type,&device,Qt::NoModifier,{QEventPoint(0,static_cast<QEventPoint::State>(state),pos,screen)});
#else
        static QTouchDevice device;
        device.setType(QTouchDevice::TouchScreen);device.setCapabilities(QTouchDevice::Position);
        QTouchEvent::TouchPoint point(0);point.setState(state);point.setPos(pos);point.setScreenPos(screen);
        QTouchEvent event(type,&device,Qt::NoModifier,state,{point});
#endif
        QApplication::sendEvent(widget,&event);
    }
    settle();
}
static void select(QLineEdit *edit){
    const QPoint p=edit->rect().center();
    QMouseEvent down(QEvent::MouseButtonPress,p,edit->mapToGlobal(p),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent up(QEvent::MouseButtonRelease,p,edit->mapToGlobal(p),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(edit,&down);QApplication::sendEvent(edit,&up);settle();
}
int main(int argc,char **argv){
    QApplication app(argc,argv);
    QWidget owner;
    const bool compact=qEnvironmentVariableIsSet("PHASEONE_TEST_COMPACT");
    owner.resize(compact?1280:1920,compact?720:1080);
    QPalette theme=owner.palette();
    const bool light=qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT");
    theme.setColor(QPalette::Window,light?QColor("#f5f7fb"):QColor("#17191d"));
    theme.setColor(QPalette::WindowText,light?QColor("#18222d"):Qt::white);
    owner.setPalette(theme);
    owner.setStyleSheet(QString("QWidget{color:%1;font-size:24px;}QWidget#dialogCard{background:%2;border:1px solid %3;border-radius:32px;}"
                                "QPushButton{background:%4;border:1px solid %3;border-radius:13px;padding:12px 20px;}"
                                "QLineEdit{background:%4;border:1px solid %3;border-radius:12px;padding:10px;min-height:40px;}"
                                "QPushButton:pressed{background:#0575df;color:white;}QWidget#keyboardFixtureForm,QWidget#touchKeyboardDock{background:%2;}")
                      .arg(light?"#18212b":"#f2f4f6",light?"#ffffff":"#222224",light?"#c3ccda":"#4a5058",light?"#f7f9fd":"#282d32"));
    owner.show();
    TouchSettings::CardDialog d(&owner,"键盘测试",1120,false);
    auto *scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setMinimumHeight(110);
    auto *form=new QWidget;form->setObjectName("keyboardFixtureForm");auto *fields=new QVBoxLayout(form);scroll->setWidget(form);
    d.body->addWidget(scroll,1);
    auto *name=new QLineEdit;auto *port=new QLineEdit;auto *hidden=new QLineEdit;auto *password=new QLineEdit;
    hidden->hide();port->setProperty("touchKeyboardMode","numeric");
    password->setEchoMode(QLineEdit::Password);
    fields->addWidget(TouchSettings::row("名称",name));fields->addSpacing(180);
    fields->addWidget(TouchSettings::row("端口",port));fields->addWidget(hidden);fields->addSpacing(240);
    fields->addWidget(TouchSettings::row("密码",password));
    auto *actions=new QHBoxLayout;auto *footer=new QPushButton("Save");actions->addWidget(footer);d.pinActions(actions);
    auto *dock=TouchSettings::dockKeyboard(&d,static_cast<QVBoxLayout*>(d.layout()),scroll,{name,port,hidden,password});
    const bool motion=true;
    dock->setSlideEnabled(motion);
    auto waitMs=[](int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
    TouchSettings::sizeAction(footer);
    footer->setFocus();d.show();settle();
    auto find=[&](const char *id){auto *b=dock->findChild<QPushButton*>(id);require(b&&b->isVisible(),id);return b;};
    auto key=[&](const QString &letter){
        for(auto *b:dock->findChildren<QPushButton*>("touchKeyboardKey"))
            if(b->isVisible()&&b->text()==letter)return b;
        std::fprintf(stderr,"missing key %s\n",qPrintable(letter));std::exit(2);
    };
    auto visible=[&](QLineEdit *editor){
        const auto area=QRect(scroll->viewport()->mapToGlobal({0,0}),scroll->viewport()->size());
        require(area.contains(QRect(editor->mapToGlobal({0,0}),editor->size())),"focused field inside viewport");
        require(editor->mapToGlobal({0,editor->height()}).y()<=dock->mapToGlobal({0,0}).y(),"field above keyboard");
        require(d.height()<=owner.height()-44,"dialog within physical height");
        require(footer->mapToGlobal({0,footer->height()}).y()<=dock->mapToGlobal({0,0}).y(),"CTA above keyboard");
        require(footer->isVisible()&&d.rect().contains(footer->mapTo(&d,footer->rect().center())),"fixed footer visible");
    };
    require(!dock->isVisible(),"keyboard remains closed until field is selected");
    select(name);
    if(motion){
        auto *surface=dock->findChild<QWidget*>("touchKeyboardSurface");require(surface,"slide surface");
        const auto windowSize=d.size();waitMs(45);
        auto *proxy=dock->findChild<QLabel*>("keyboardMotionKeys");require(proxy&&proxy->isVisible()&&proxy->y()>0&&proxy->y()<dock->height()&&d.size()==windowSize,"in-flight translated surface, stable dialog");
        waitMs(190);require(surface->pos()==QPoint(0,0)&&name->hasFocus(),"settled dock and retained focus");
    }
    require(dock->isVisible(),"field tap opens dock");visible(name);
    QSet<QChar> ascii{QChar(' ')};
    auto row=[&](int index){
        QList<QPushButton*> row;
        for(auto *b:dock->findChildren<QPushButton*>("touchKeyboardKey")){
            if(!b->isVisible())continue;
            if(b->text().size()==1)ascii.insert(b->text().at(0));
            if(b->property("keyboardRow").toInt()==index)row.append(b);
        }
        std::sort(row.begin(),row.end(),[](const auto *a,const auto *b){return a->x()<b->x();});
        QString text;
        for(const auto *k:row)text+=k->text();
        return text;
    };
    auto screenshot=[&](const char *kind){
        const QString output=qEnvironmentVariable("PHASEONE_TEST_KEYBOARD_OUTPUT");
        if(!output.isEmpty())require(d.grab().save(output+"/"+(compact?"compact-":"full-")+
                      (light?"light-":"dark-")+kind+".png"),"capture keyboard screenshot");
    };
    require(row(0)=="qwertyuiop"&&row(1)=="asdfghjkl"&&row(2)=="zxcvbnm","standard physical letter rows only");
    require(key("q")->y()<key("a")->y()&&key("a")->y()<key("z")->y()&&
        key("q")->x()<key("a")->x()&&key("a")->x()<key("z")->x(),"letter rows staggered");
    require(key("q")->width()>=57&&key("q")->height()>=(compact?52:74),"actual letter hit bounds");
    std::fprintf(stderr,"compact=%d light=%d letter key %dx%d px pitch=%d px\n",
                 compact,light,key("q")->width(),key("q")->height(),key("w")->x()-key("q")->x());
    screenshot("letters");
    touch(key("a"));touch(find("touchKeyboardPeriod"));touch(find("touchKeyboardSlash"));
    require(name->text()=="a./","touch letters and common path separators");
    touch(find("touchKeyboardBackspace"));require(name->text()=="a.","touch erase");
    touch(find("touchKeyboardShift"));
    require(row(0)=="QWERTYUIOP"&&row(1)=="ASDFGHJKL"&&row(2)=="ZXCVBNM","shift preserves standard order");
    touch(key("Z"));require(name->text()=="a.Z","touch upper case");
    touch(find("touchKeyboardLayer"));require(row(0)=="1234567890","separate digit row");
    row(1);row(2);screenshot("numbers-symbols");
    touch(find("touchKeyboardPage"));row(0);row(1);row(2);screenshot("more-symbols");
    for(int c=32;c<=126;++c)require(ascii.contains(QChar(c)),"all printable ASCII available");
    touch(find("touchKeyboardNext"));require(port->hasFocus(),"next focuses port");visible(port);
    require(!dock->findChild<QPushButton*>("touchKeyboardLayer")->isVisible(),"numeric port");
    require(row(0)=="1234567890"&&row(1).isEmpty()&&row(2).isEmpty(),"port digits only");
    touch(key("4"));require(port->text()=="4","touch numeric key");
    touch(find("touchKeyboardNext"));require(password->hasFocus(),"skip hidden field");visible(password);
    touch(find("touchKeyboardLayer"));touch(find("touchKeyboardPage"));touch(key("|"));require(password->text()=="|","ASCII password symbols");
    require(password->displayText()!=password->text(),"password remains masked");
    touch(find("touchKeyboardDone"));
    if(motion){waitMs(42);auto *proxy=dock->findChild<QLabel*>("keyboardMotionKeys");
        require(proxy&&proxy->isVisible()&&proxy->y()>0&&proxy->y()<dock->height(),"close presents an intermediate moving key layer");
        dock->openFor(port);waitMs(200);require(port->hasFocus()&&dock->isVisible()&&row(0)=="1234567890","closing reversed and numeric field retargeted");
        dock->dismiss();waitMs(170);}
    require(!dock->isVisible(),"Done closes dock");
    select(password);require(dock->isVisible(),"same field tap reopens dock");visible(password);
    return 0;
}
