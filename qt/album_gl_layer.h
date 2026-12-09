#pragma once

#include "gpu_composition_layer.h"
#include "gpu_texture_upload.h"
#include <QOpenGLTextureBlitter>
#include <QTimer>
#include <array>
#include <functional>
#include <memory>

// Qt composites this FBO below the album's regular widget controls. Only a
// newly decoded image uploads pixels; the fit, pan, pinch and slide use quads.
class AlbumGlLayer final : public QOpenGLWidget {
public:
    struct Frame {
        QImage pixels;
        QRectF destination;
        QRectF clip;
    };
    using Frames=std::array<Frame,2>;

    AlbumGlLayer(QWidget *parent,std::function<void(QPainter &)> chrome)
        :QOpenGLWidget(parent),paintChrome(std::move(chrome)){
        setObjectName("albumGlLayer");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }
    ~AlbumGlLayer()override{
        if(context())disconnect(context(),nullptr,this,nullptr);
        releaseContext();
    }
    void start(const QRect &bounds,const Frames &initial){
        if(failed)return;
        frames=initial;
        setGeometry(bounds);
        lower();
        show();
        if(!isValid())fallback("no Qt OpenGL widget context");
        else if(!hardware)fallback("renderer is software or the GL blitter is unavailable");
    }
    void draw(const Frames &next){
        frames=next;
        update();
    }
    void clear(){
        hide();
        frames={};
        if(isValid()&&(textures[0]||textures[1])){
            makeCurrent();
            if(QOpenGLContext::currentContext()==context()){
                textures={};
                keys={};
            }
            doneCurrent();
        }
    }

protected:
    void initializeGL()override{
        connect(context(),&QOpenGLContext::aboutToBeDestroyed,this,&AlbumGlLayer::releaseContext,Qt::DirectConnection);
        auto *gl=context()->functions();
        const auto string=[gl](GLenum name){return QString::fromLatin1(reinterpret_cast<const char *>(gl->glGetString(name)));};
        const auto renderer=string(GL_RENDERER);
        const auto vendor=string(GL_VENDOR);
        const auto version=string(GL_VERSION);
        hardware=GpuCompositionLayer::isHardwareRenderer(renderer)&&blitter.create();
        setProperty("renderer",renderer);
        setProperty("vendor",vendor);
        setProperty("glVersion",version);
        parentWidget()->setProperty("albumRenderBackend",hardware?"hardware-opengl":"raster");
        qInfo("Album compositor: %s; GL_RENDERER=%s; GL_VENDOR=%s; GL_VERSION=%s",
              hardware?"hardware-opengl":"raster",qPrintable(renderer),qPrintable(vendor),qPrintable(version));
    }
    void paintGL()override{
        if(!hardware||failed)return;
        auto *gl=context()->functions();
        const qreal dpr=devicePixelRatioF();
        const QRect viewport(QPoint(),size()*dpr);
        gl->glDisable(GL_SCISSOR_TEST);
        gl->glDisable(GL_DEPTH_TEST);
        gl->glDisable(GL_BLEND);
        gl->glClearColor(0,0,0,1);
        gl->glClear(GL_COLOR_BUFFER_BIT);

        // Rotate the slots when the incoming slide becomes the current frame.
        if(!frames[0].pixels.isNull()&&keys[1]==frames[0].pixels.cacheKey()){
            std::swap(keys[0],keys[1]);
            std::swap(textures[0],textures[1]);
        }
        for(size_t i=0;i<frames.size();++i){
            const auto &frame=frames[i];
            if(frame.pixels.isNull()){
                textures[i].reset();
                keys[i]=0;
                continue;
            }
            if(!textures[i]||keys[i]!=frame.pixels.cacheKey()){
                textures[i].reset();
                auto upload=uploadGpuTexture(*gl,frame.pixels);
                if(!upload.texture)return fallback(upload.failureReason,upload.error);
                textures[i]=std::move(upload.texture);
                keys[i]=frame.pixels.cacheKey();
                setProperty("textureUploads",++uploads);
            }
        }
        blitter.bind();
        gl->glEnable(GL_SCISSOR_TEST);
        for(size_t i=0;i<frames.size();++i){
            if(!textures[i])continue;
            const auto &frame=frames[i];
            const auto clip=QRect(qRound(frame.clip.x()*dpr),0,qRound(frame.clip.width()*dpr),viewport.height())
                .intersected(viewport);
            if(clip.isEmpty())continue;
            gl->glScissor(clip.x(),0,clip.width(),clip.height());
            const QRectF destination(frame.destination.topLeft()*dpr,frame.destination.size()*dpr);
            blitter.blit(textures[i]->textureId(),QOpenGLTextureBlitter::targetTransform(destination,viewport),
                         QOpenGLTextureBlitter::OriginTopLeft);
        }
        gl->glDisable(GL_SCISSOR_TEST);
        blitter.release();
        QPainter painter(this);
        paintChrome(painter);
        setProperty("drawFrames",++draws);
    }

private:
    void fallback(const char *reason,GLenum error=GL_NO_ERROR){
        if(failed)return;
        failed=true;
        setProperty("fallbackReason",QString::fromLatin1(reason));
        parentWidget()->setProperty("albumRenderBackend","raster");
        if(error!=GL_NO_ERROR)
            qWarning("Album compositor fell back to raster: %s (GL error 0x%04x)",reason,unsigned(error));
        else
            qWarning("Album compositor fell back to raster: %s",reason);
        // paintGL may be inside Qt's composition pass.
        QTimer::singleShot(0,this,[this]{clear();parentWidget()->update();});
    }
    void releaseContext(){
        if(!isValid())return;
        makeCurrent();
        if(QOpenGLContext::currentContext()==context()){
            textures={};
            keys={};
            blitter.destroy();
        }
        doneCurrent();
    }
    std::function<void(QPainter &)> paintChrome;
    Frames frames;
    std::array<std::unique_ptr<QOpenGLTexture>,2> textures;
    std::array<qint64,2> keys{};
    QOpenGLTextureBlitter blitter;
    int uploads=0;
    quint64 draws=0;
    bool hardware=false,failed=false;
};
