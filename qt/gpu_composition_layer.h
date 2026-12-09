#pragma once

#include "gpu_texture_upload.h"
#include <QGuiApplication>
#include <QImage>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLTextureBlitter>
#include <QPaintEvent>
#include <QPainter>
#include <QScreen>
#include <QTimer>
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
#include <QtOpenGLWidgets/QOpenGLWidget>
#else
#include <QOpenGLWidget>
#endif
#include <functional>
#include <map>
#include <memory>

// Pixel sources have stable QImage keys; position and opacity changes only
// change the blit transforms. Keep the current working set on the GPU.
class GpuCompositionLayer final : public QOpenGLWidget {
public:
    enum class Mode { Opaque, Transparent, PreparedOpaque, PreparedTransparent };
    struct Quad {
        QImage image;
        QRectF target;
        qreal opacity=1;
        QRectF source;
    };
    explicit GpuCompositionLayer(QWidget *parent,bool transparent=false)
        :GpuCompositionLayer(parent,transparent?Mode::Transparent:Mode::Opaque){}
    explicit GpuCompositionLayer(QWidget *parent,Mode mode)
        :QOpenGLWidget(parent),opaqueFrames(mode==Mode::PreparedOpaque),
         transparentScene(mode==Mode::PreparedTransparent){
        setAttribute(Qt::WA_TransparentForMouseEvents);
        if(mode==Mode::Transparent||transparentScene){
            setAttribute(Qt::WA_AlwaysStackOnTop);
            auto alphaFormat=format();
            alphaFormat.setAlphaBufferSize(8);
            setFormat(alphaFormat);
            if(transparentScene)setTextureFormat(GL_RGBA8);
        }else setAttribute(Qt::WA_OpaquePaintEvent);
        if(checkedFrames()){
            auto surfaceFormat=format();
            surfaceFormat.setSamples(0);
            setFormat(surfaceFormat);
            // Keep the previous complete texture through a repaint or late
            // upload failure. Qt 5's default invalidates it before paintGL.
            setUpdateBehavior(PartialUpdate);
        }
        hide();
    }
    ~GpuCompositionLayer() override {
        if(context())disconnect(context(),nullptr,this,nullptr);
        releaseContext();
    }
    static bool availablePlatform(){
        const auto platform=QGuiApplication::platformName();
        return (platform=="xcb"||platform=="cocoa")&&qEnvironmentVariableIntValue("PHASEONE_GPU_UI")!=0;
    }
    static bool isHardwareRenderer(const QString &renderer){
        const auto name=renderer.toLower();
        return !name.isEmpty()&&!name.contains("llvmpipe")&&!name.contains("softpipe")
            &&!name.contains("software")&&!name.contains("swiftshader")&&!name.contains("swrast");
    }
    static QImage stationaryBackground(QWidget *viewport){
        const auto dpr=viewport->devicePixelRatioF();
        QImage pixels(viewport->size()*dpr,QImage::Format_ARGB32_Premultiplied);
        pixels.setDevicePixelRatio(dpr);
        pixels.fill(viewport->palette().color(QPalette::Window));
        auto *surface=viewport;
        while(surface->parentWidget()&&!surface->testAttribute(Qt::WA_StyledBackground)&&
              !surface->autoFillBackground())surface=surface->parentWidget();
        const auto source=QRect(viewport->mapTo(surface,QPoint()),viewport->size());
        surface->render(&pixels,QPoint(),QRegion(source),QWidget::DrawWindowBackground);
        return pixels;
    }
    bool usable()const{return property("fallbackReason").isNull();}
    // Only use a context Qt has already created. Showing a dummy GL widget
    // here would turn on GL composition for the entire top-level window.
    bool prepareHiddenTexture(const QImage &pixels){
        if(!transparentScene||!usable()||!isHidden()||!isValid()||pixels.isNull())return false;
        const auto key=pixels.cacheKey();
        if(textures.count(key))return true;
        auto *previous=QOpenGLContext::currentContext();
        auto *surface=previous?previous->surface():nullptr;
        if(previous!=context())makeCurrent();
        if(QOpenGLContext::currentContext()!=context()){
            // A failed platform switch can detach the previously bound context.
            if(previous&&surface&&QOpenGLContext::currentContext()!=previous)
                previous->makeCurrent(surface);
            return false;
        }
        auto upload=uploadGpuTexture(*context()->functions(),pixels);
        if(upload.texture){
            textures.clear();
            textures.emplace(key,std::move(upload.texture));
            setProperty("textureUploads",++uploads);
        }
        if(previous!=context()){
            doneCurrent();
            if(surface)previous->makeCurrent(surface);
        }
        return textures.count(key)!=0;
    }
    bool presentOpaque(const QRect &bounds,const QColor &background,QVector<Quad> next){
        Q_ASSERT(opaqueFrames);
        auto opaque=background;
        opaque.setAlpha(255);
        return presentPrepared(bounds,opaque,std::move(next));
    }
    bool presentTransparent(const QRect &bounds,const QImage &pixels,const QRect &target){
        Q_ASSERT(transparentScene);
        if(pixels.isNull())return false;
        primaryIndex=0;
        return presentPrepared(bounds,Qt::transparent,{{pixels,target}});
    }
    bool presentPrepared(const QRect &bounds,const QColor &background,QVector<Quad> next){
        const bool exposing=isHidden()||geometry()!=bounds;
        const auto previousDraws=draws;
        if(!present(bounds,background,std::move(next)))return false;
        if(exposing&&draws==previousDraws){
            // Showing an existing Qt 5 GL widget need not deliver a paint
            // event. Prime its FBO now, without a framebuffer readback or a
            // backing-store flush (which could expose an empty texture).
            QPaintEvent paint(rect());
            QOpenGLWidget::paintEvent(&paint);
            if(draws==previousDraws)fail("no initial GL frame");
        }
        if(!usable()){finish();return false;}
        return true;
    }
    bool present(const QRect &bounds,const QColor &background,QVector<Quad> next){
        if(!usable()||!parentWidget()->isVisible()||bounds.isEmpty())return false;
        if((opaqueFrames||testAttribute(Qt::WA_AlwaysStackOnTop))&&
           parentWidget()->screen()&&parentWidget()->screen()->depth()<24){
            fail("window depth cannot support GL widget composition");
            return false;
        }
        fill=background;
        quads=std::move(next);
        if(geometry()!=bounds)setGeometry(bounds);
        if(isHidden()){
            raise();
            show();
        }
        if(!isValid())fail("no Qt OpenGL widget context");
        if(!usable()){hide();return false;}
        update();
        return true;
    }
    bool begin(const QRect &bounds,const QColor &background,const QPixmap &base,
               const QPixmap &primary,const QRect &target){
        if(!usable()||primary.isNull())return false;
        QVector<Quad> items;
        if(!base.isNull())items.append({base.toImage(),QRect(QPoint(),bounds.size())});
        primaryIndex=items.size();
        items.append({primary.toImage(),target});
        return present(bounds,background,std::move(items));
    }
    void drawAt(const QRect &target){
        if(quads.size()<=primaryIndex)return;
        for(int i=primaryIndex;i<quads.size();++i)quads[i].target=target;
        update();
    }
    void fadeTo(qreal opacity){
        if(quads.size()!=1)return;
        quads[0].opacity=opacity;
        update();
    }
    void finish(){
        hide();
        quads.clear();
        // Retain textures across gestures; the next frame prunes obsolete keys.
    }
    std::function<void()> onFallback;

protected:
    void initializeGL() override {
        connect(context(),&QOpenGLContext::aboutToBeDestroyed,this,&GpuCompositionLayer::releaseContext,Qt::DirectConnection);
        if(checkedFrames()&&!activateContext())return;
        textures.clear();
        auto *gl=context()->functions();
        const auto renderer=QString::fromLatin1(reinterpret_cast<const char *>(gl->glGetString(GL_RENDERER)));
        setProperty("renderer",renderer);
        if(!isHardwareRenderer(renderer))fail("software or unidentified GL renderer");
        else{
            // Qt 5's blitter destroys its VAO wrapper on destroy(); construct
            // a new blitter if Qt recreates this widget's context.
            blitter=std::make_unique<QOpenGLTextureBlitter>();
            if(!blitter->create())fail("GL blitter initialization failed");
        }
    }
    void paintGL() override {
        if(!usable()||quads.isEmpty())return;
        if(checkedFrames()&&(!activateContext()||!defaultFramebufferObject())){
            fail("no active GL widget framebuffer");
            return;
        }
        auto *gl=context()->functions();
        if(checkedFrames())gl->glActiveTexture(GL_TEXTURE0);
        std::map<qint64,std::unique_ptr<QOpenGLTexture>> next;
        for(const auto &quad:quads){
            const auto key=quad.image.cacheKey();
            if(quad.image.isNull()||next.count(key))continue;
            auto found=textures.find(key);
            if(found!=textures.end()){
                next.emplace(key,std::move(found->second));
                continue;
            }
            auto upload=uploadGpuTexture(*gl,quad.image);
            if(!upload.texture){
                fail(upload.failureReason,upload.error);
                return;
            }
            next.emplace(key,std::move(upload.texture));
            setProperty("textureUploads",++uploads);
        }
        textures=std::move(next);
        const qreal dpr=devicePixelRatioF();
        const QRect viewport(QPoint(),size()*dpr);
        if(checkedFrames()){
            gl->glBindFramebuffer(GL_FRAMEBUFFER,defaultFramebufferObject());
            gl->glViewport(0,0,viewport.width(),viewport.height());
            gl->glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
            gl->glDisable(GL_CULL_FACE);
            gl->glDisable(GL_STENCIL_TEST);
            gl->glBlendEquation(GL_FUNC_ADD);
            gl->glActiveTexture(GL_TEXTURE0); // Qt's blitter samples unit zero.
        }
        gl->glDisable(GL_SCISSOR_TEST);
        gl->glDisable(GL_DEPTH_TEST);
        gl->glClearColor(fill.redF()*fill.alphaF(),fill.greenF()*fill.alphaF(),
                         fill.blueF()*fill.alphaF(),fill.alphaF());
        gl->glClear(GL_COLOR_BUFFER_BIT);
        // Qt 5 composites a StacksOnTop QOpenGLWidget with straight alpha.
        // Copy the single scene quad's RGBA into the FBO without multiplying
        // its edges by alpha a second time. Opaque layers still blend quads.
        if(transparentScene)gl->glDisable(GL_BLEND);
        else{
            gl->glEnable(GL_BLEND);
            gl->glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
        }
        blitter->bind();
        for(const auto &quad:quads){
            if(quad.image.isNull()||!quad.target.intersects(rect()))continue;
            blitter->setOpacity(quad.opacity);
            const QRectF target(quad.target.topLeft()*dpr,quad.target.size()*dpr);
            const auto texture=textures.at(quad.image.cacheKey())->textureId();
            const auto transform=QOpenGLTextureBlitter::targetTransform(target,viewport);
            if(quad.source.isEmpty())blitter->blit(texture,transform,QOpenGLTextureBlitter::OriginTopLeft);
            else blitter->blit(texture,transform,QOpenGLTextureBlitter::sourceTransform(
                quad.source,quad.image.size(),QOpenGLTextureBlitter::OriginTopLeft));
        }
        blitter->release();
        gl->glDisable(GL_BLEND);
        if(checkedFrames()){
            const auto error=gl->glGetError();
            if(error!=GL_NO_ERROR){
                fail("GL composition failed",error);
                return;
            }
        }
        setProperty("drawFrames",++draws);
    }
private:
    bool checkedFrames()const{return opaqueFrames||transparentScene;}
    bool activateContext(){
        if(context()&&QOpenGLContext::currentContext()==context())return true;
        makeCurrent();
        if(context()&&QOpenGLContext::currentContext()==context())return true;
        fail("could not activate GL widget context");
        return false;
    }
    void fail(const char *reason,GLenum error=GL_NO_ERROR){
        if(!usable())return;
        setProperty("fallbackReason",QString::fromLatin1(reason));
        if(error!=GL_NO_ERROR)
            qWarning("GPU compositor fell back to raster: %s (GL error 0x%04x)",reason,unsigned(error));
        QTimer::singleShot(0,this,[this]{
            finish();
            if(onFallback)onFallback();
        });
    }
    void releaseContext(){
        if(!isValid())return;
        makeCurrent();
        if(QOpenGLContext::currentContext()==context()){
            textures.clear();
            blitter.reset();
            doneCurrent();
        }
    }
    QVector<Quad> quads;
    std::map<qint64,std::unique_ptr<QOpenGLTexture>> textures;
    std::unique_ptr<QOpenGLTextureBlitter> blitter;
    QColor fill=Qt::black;
    const bool opaqueFrames,transparentScene;
    int primaryIndex=0;
    quint64 uploads=0,draws=0;
};
