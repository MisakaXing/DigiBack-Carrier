#pragma once

#include <QGuiApplication>
#include <QImage>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QPainter>
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
#include <QtOpenGLWidgets/QOpenGLWidget>
#else
#include <QOpenGLWidget>
#endif

// Cache the raster contents once. OpenGL composites the cached textures
// while touch and window state continue to use the existing widgets.
class GpuCompositionLayer final : public QOpenGLWidget {
public:
    explicit GpuCompositionLayer(QWidget *parent):QOpenGLWidget(parent){
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_AlwaysStackOnTop);
        setUpdateBehavior(NoPartialUpdate);
        hide();
    }
    static bool availablePlatform(){
        const auto platform=QGuiApplication::platformName();
        return ((platform=="xcb"||platform=="cocoa")
                &&qEnvironmentVariableIntValue("PHASEONE_GPU_UI")!=0);
    }
    bool begin(const QRect &bounds, const QColor &background, const QPixmap &base,
               const QPixmap &primary, const QRect &target){
        if(failed||!parentWidget()->isVisible()||primary.isNull())return false;
        backdrop=base;image=primary;fill=background;destination=target;
        setGeometry(bounds);
        raise();
        show();
        if(!isValid()||!hardware){
            failed=true;
            finish();
            return false;
        }
        update();
        return true;
    }
    void drawAt(const QRect &target){
        destination=target;
        update();
    }
    void setMasks(const QImage &first,const QImage &second){
        overlayOne=first;overlayTwo=second;update();
    }
    void finish(){
        hide();
        backdrop={};image={};overlayOne={};overlayTwo={};
    }
protected:
    void initializeGL() override {
        auto *gl=QOpenGLContext::currentContext()->functions();
        const auto renderer=QString::fromLatin1(reinterpret_cast<const char *>(gl->glGetString(GL_RENDERER)));
        const auto name=renderer.toLower();
        hardware=!name.isEmpty()&&!name.contains("llvmpipe")&&!name.contains("softpipe")
            &&!name.contains("software")&&!name.contains("swiftshader");
        setProperty("hardwareRenderer",hardware?renderer:QString());
        if(hardware)qInfo("UI OpenGL compositor: %s",qPrintable(renderer));
    }
    void paintGL() override {
        QPainter painter(this);
        painter.fillRect(rect(),fill);
        if(!hardware)return;
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        if(!backdrop.isNull())painter.drawPixmap(rect(),backdrop);
        if(!image.isNull())painter.drawPixmap(destination,image);
        if(!overlayOne.isNull())painter.drawImage(destination,overlayOne);
        if(!overlayTwo.isNull())painter.drawImage(destination,overlayTwo);
    }
private:
    QPixmap backdrop,image;
    QImage overlayOne,overlayTwo;
    QRect destination;
    QColor fill=Qt::black;
    bool hardware=false,failed=false;
};
