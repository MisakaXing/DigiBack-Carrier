#pragma once

#include <QImage>
#include <QOpenGLFunctions>
#include <QOpenGLTexture>
#include <memory>
#include <utility>

struct GpuTextureUpload {
    std::unique_ptr<QOpenGLTexture> texture;
    const char *failureReason;
    GLenum error;
};

// The caller must have the layer's context current.
inline GpuTextureUpload uploadGpuTexture(QOpenGLFunctions &gl,const QImage &image){
    if(image.isNull()||image.width()<=0||image.height()<=0)
        return {nullptr,"invalid texture size",GL_NO_ERROR};

    // Discard stale errors without looping indefinitely on a broken context.
    GLenum error=GL_NO_ERROR;
    for(int i=0;i<16;++i){
        error=gl.glGetError();
        if(error==GL_NO_ERROR)break;
    }
    if(error!=GL_NO_ERROR)return {nullptr,"could not clear prior GL errors",error};

    GLint maxSize=0;
    gl.glGetIntegerv(GL_MAX_TEXTURE_SIZE,&maxSize);
    error=gl.glGetError();
    if(error!=GL_NO_ERROR||maxSize<=0)
        return {nullptr,"could not query GL_MAX_TEXTURE_SIZE",error};
    if(image.width()>maxSize||image.height()>maxSize)
        return {nullptr,"texture exceeds GL_MAX_TEXTURE_SIZE",GL_NO_ERROR};

    // Use straight alpha for GL_SRC_ALPHA blending. An image wrapping external
    // RGBA pixels may already have this format but still have padded scanlines.
    auto rgba=image.convertToFormat(QImage::Format_RGBA8888);
    const auto rowBytes=qint64(image.width())*4;
    if(!rgba.isNull()&&rgba.bytesPerLine()!=rowBytes)rgba=rgba.copy();
    if(rgba.isNull()||rgba.bytesPerLine()!=rowBytes)
        return {nullptr,"texture upload failed",GL_NO_ERROR};

    auto texture=std::make_unique<QOpenGLTexture>(QOpenGLTexture::Target2D);
    texture->setSize(rgba.width(),rgba.height());
    texture->setMipLevels(1);
    texture->setFormat(QOpenGLTexture::RGBA8_UNorm);
    texture->allocateStorage(QOpenGLTexture::RGBA,QOpenGLTexture::UInt8);
    error=gl.glGetError();
    if(error!=GL_NO_ERROR||!texture->isCreated()||!texture->isStorageAllocated())
        return {nullptr,"texture storage allocation failed",error};

    texture->setData(QOpenGLTexture::RGBA,QOpenGLTexture::UInt8,rgba.constBits());
    error=gl.glGetError();
    if(error!=GL_NO_ERROR)return {nullptr,"texture upload failed",error};

    texture->setMinMagFilters(QOpenGLTexture::Linear,QOpenGLTexture::Linear);
    texture->setWrapMode(QOpenGLTexture::ClampToEdge);
    return {std::move(texture),nullptr,GL_NO_ERROR};
}
