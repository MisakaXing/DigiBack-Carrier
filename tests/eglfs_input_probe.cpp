// Probe real Linux input -> Qt events, without a camera or a capture backend.
#include <QApplication>
#include <QWidget>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QCursor>
#include <QTimer>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScreen>

class InputProbe : public QObject {
public:
    QString report;
    int moves=0, presses=0, releases=0, wheels=0, clicks=0;
    QPoint start=QCursor::pos();
    void save() {
        const auto cursor=QCursor::pos();
        QJsonObject value{{"moves",moves},{"presses",presses},{"releases",releases},
            {"wheels",wheels},{"button_clicks",clicks},{"cursor_x",cursor.x()},
            {"cursor_y",cursor.y()},{"initial_x",start.x()},{"initial_y",start.y()},
            {"platform",QGuiApplication::platformName()},
            {"evdev",qEnvironmentVariable("QT_QPA_EGLFS_NO_LIBINPUT")},
            {"screen_width",QGuiApplication::primaryScreen()->size().width()},
            {"screen_height",QGuiApplication::primaryScreen()->size().height()}};
        QSaveFile file(report);
        if(file.open(QIODevice::WriteOnly)) {file.write(QJsonDocument(value).toJson());file.commit();}
    }
    bool eventFilter(QObject *, QEvent *event) override {
        if(event->type()==QEvent::MouseMove) ++moves;
        else if(event->type()==QEvent::MouseButtonPress) ++presses;
        else if(event->type()==QEvent::MouseButtonRelease) ++releases;
        else if(event->type()==QEvent::Wheel) ++wheels;
        return false;
    }
};
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if(argc!=2)return 2;
    InputProbe probe;probe.report=QString::fromLocal8Bit(argv[1]);app.installEventFilter(&probe);
    QWidget window;window.setMouseTracking(true);
    auto *layout=new QVBoxLayout(&window);
    auto *label=new QLabel("鼠标输入测试：无需连接后背\n移动鼠标、单击或滚动；测试完成后自动恢复拍摄界面");
    label->setMouseTracking(true);layout->addWidget(label);
    auto *button=new QPushButton("鼠标点击测试");button->setMouseTracking(true);layout->addWidget(button);
    QObject::connect(button,&QPushButton::clicked,[&]{++probe.clicks;});
    window.showFullScreen();
    QTimer timer;QObject::connect(&timer,&QTimer::timeout,[&]{probe.save();});timer.start(100);
    QTimer::singleShot(15000,&app,[&]{probe.save();app.quit();});
    return app.exec();
}
