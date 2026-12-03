// A display-independent GPU worker. It uses Mesa's render node, allowing the
// parent Qt EGLFS process to retain DRM master for the physical HDMI display.
#include "egl_renderer.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
void check(bool ok,const QString &message) {
    if(!ok)throw std::runtime_error(message.toStdString());
}
struct Context {
    EGLDisplay display=EGL_NO_DISPLAY;
    EGLContext context=EGL_NO_CONTEXT;
    EGLSurface surface=EGL_NO_SURFACE;
    GLuint vertex=0,fragment=0,program=0,textures[4]={},framebuffer=0,vao=0;
    ~Context(){
        if(display!=EGL_NO_DISPLAY){
            if(context!=EGL_NO_CONTEXT && eglGetCurrentContext()==context){
                glDeleteVertexArrays(1,&vao);glDeleteFramebuffers(1,&framebuffer);
                glDeleteTextures(4,textures);glDeleteProgram(program);
                glDeleteShader(vertex);glDeleteShader(fragment);
                eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
            }
            if(surface!=EGL_NO_SURFACE)eglDestroySurface(display,surface);
            if(context!=EGL_NO_CONTEXT)eglDestroyContext(display,context);
            eglTerminate(display);
        }
    }
};
GLuint compile(GLenum type,const QByteArray &source){
    GLuint shader=glCreateShader(type);const char *text=source.constData();
    glShaderSource(shader,1,&text,nullptr);glCompileShader(shader);
    GLint ok=0;glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
    if(!ok){GLint size=0;glGetShaderiv(shader,GL_INFO_LOG_LENGTH,&size);
        std::string log(size_t(size>0?size:1),'\0');glGetShaderInfoLog(shader,size,nullptr,log.data());
        glDeleteShader(shader);throw std::runtime_error("EGL shader: "+log);
    }
    return shader;
}
}
EglRawResult renderSurfacelessEgl(const EglRawJob &j){
    Context c;
    c.display=eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,EGL_DEFAULT_DISPLAY,nullptr);
    EGLint major=0,minor=0;
    check(c.display!=EGL_NO_DISPLAY && eglInitialize(c.display,&major,&minor),"Cannot initialize surfaceless EGL");
    check(eglBindAPI(EGL_OPENGL_ES_API),"Cannot bind GLES API");
    const EGLint configAttrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig config=nullptr;EGLint count=0;
    check(eglChooseConfig(c.display,configAttrs,&config,1,&count)&&count>0,"No GLES3 pbuffer EGLConfig");
    const EGLint contextAttrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    c.context=eglCreateContext(c.display,config,EGL_NO_CONTEXT,contextAttrs);
    check(c.context!=EGL_NO_CONTEXT,"Cannot create surfaceless GLES3 context");
    const EGLint surfaceAttrs[]={EGL_WIDTH,1,EGL_HEIGHT,1,EGL_NONE};
    c.surface=eglCreatePbufferSurface(c.display,config,surfaceAttrs);
    check(c.surface!=EGL_NO_SURFACE && eglMakeCurrent(c.display,c.surface,c.surface,c.context),"Cannot activate EGL pbuffer");
    const QString renderer=QString::fromLatin1(reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
    const QString vendor=QString::fromLatin1(reinterpret_cast<const char *>(glGetString(GL_VENDOR)));
    const auto lower=renderer.toLower();
    check(!lower.contains("llvmpipe")&&!lower.contains("softpipe")&&!lower.contains("software")&&!lower.contains("swiftshader"),"Software EGL renderer rejected: "+renderer);
    GLint maxTexture=0;glGetIntegerv(GL_MAX_TEXTURE_SIZE,&maxTexture);
    check(j.width<=maxTexture&&j.height<=maxTexture&&j.outputWidth<=maxTexture&&j.outputHeight<=maxTexture,"Sensor exceeds EGL GPU texture limit");
    const QByteArray prefix="#version 300 es\nprecision highp float;\nprecision highp int;\n";
    c.vertex=compile(GL_VERTEX_SHADER,prefix+"void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0.,1.);}");
    c.fragment=compile(GL_FRAGMENT_SHADER,prefix+j.fragment.toUtf8());
    c.program=glCreateProgram();glAttachShader(c.program,c.vertex);glAttachShader(c.program,c.fragment);glLinkProgram(c.program);
    GLint linked=0;glGetProgramiv(c.program,GL_LINK_STATUS,&linked);check(linked,"Cannot link EGL render program");glUseProgram(c.program);
    glGenTextures(j.iccGrid?4:3,c.textures);glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    auto texture=[&](int unit,GLint format,int w,int h,GLenum channels,GLenum type,const void *data){
        glActiveTexture(GL_TEXTURE0+unit);glBindTexture(GL_TEXTURE_2D,c.textures[unit]);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D,0,format,w,h,0,channels,type,data);
    };
    texture(0,GL_R16UI,j.width,j.height,GL_RED_INTEGER,GL_UNSIGNED_SHORT,j.pixels.data());
    texture(1,GL_R32F,1,j.height,GL_RED,GL_FLOAT,j.black.data());
    const bool tiled=bool(j.floatTile)||bool(j.encodedTile);
    check(!tiled || (j.tileRows>0 && j.tileRows<=1024),"Invalid GPU strip height");
    check((!j.floatTile||j.linearFloat)&&(!j.encodedTile||!j.linearFloat),"GPU strip format mismatch");
    const int framebufferHeight=tiled?std::min(j.tileRows,j.outputHeight):j.outputHeight;
    texture(2,j.linearFloat?GL_RGBA32F:j.linear16?GL_RGBA16UI:GL_RGBA8,j.outputWidth,framebufferHeight,j.linear16?GL_RGBA_INTEGER:GL_RGBA,j.linearFloat?GL_FLOAT:j.linear16?GL_UNSIGNED_SHORT:GL_UNSIGNED_BYTE,nullptr);
    glGenFramebuffers(1,&c.framebuffer);glBindFramebuffer(GL_FRAMEBUFFER,c.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,c.textures[2],0);
    check(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"EGL framebuffer incomplete");
    auto uniform=[&](const char *name){return glGetUniformLocation(c.program,name);};
    glUniform1i(uniform("sensor"),0);glUniform1i(uniform("blackRows"),1);
    if(j.iccGrid){
        glActiveTexture(GL_TEXTURE3);glBindTexture(GL_TEXTURE_3D,c.textures[3]);
        glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_R,GL_CLAMP_TO_EDGE);
        glTexImage3D(GL_TEXTURE_3D,0,GL_RGBA16F,j.iccGrid,j.iccGrid,j.iccGrid,0,GL_RGBA,GL_HALF_FLOAT,j.iccData);
        check(glGetError()==GL_NO_ERROR,"EGL ICC texture upload failed");
        glUniform1i(uniform("iccLut"),3);
    }
    glUniform2i(uniform("sensorSize"),j.width,j.height);glUniform2i(uniform("cropOrigin"),j.left,j.top);
    glUniform4i(uniform("cfa"),j.cfa[0],j.cfa[1],j.cfa[2],j.cfa[3]);
    glUniform3fv(uniform("wb"),1,j.wb.data());glUniform1f(uniform("ceiling"),j.ceiling);glUniform1f(uniform("scale"),j.scale);
    float columnMajor[9];for(int r=0;r<3;++r)for(int col=0;col<3;++col)columnMajor[col*3+r]=j.matrix[r*3+col];
    glUniformMatrix3fv(uniform("colors"),1,GL_FALSE,columnMajor);
    glGenVertexArrays(1,&c.vao);glBindVertexArray(c.vao);glViewport(0,0,j.outputWidth,j.outputHeight);
    glDisable(GL_BLEND);glDisable(GL_DITHER);
    if(tiled){
        for(int top=0;top<j.outputHeight;top+=framebufferHeight){
            const int rows=std::min(framebufferHeight,j.outputHeight-top);
            glUniform2i(uniform("cropOrigin"),j.left,j.top+top);
            glViewport(0,0,j.outputWidth,rows);glDrawArrays(GL_TRIANGLES,0,3);
            glPixelStorei(GL_PACK_ALIGNMENT,1);
            if(j.encodedTile){
                QImage encoded(j.outputWidth,rows,j.linear16?QImage::Format_RGBA64:QImage::Format_RGBA8888);
                check(!encoded.isNull(),"Cannot allocate EGL GPU tone strip");
                glReadPixels(0,0,j.outputWidth,rows,j.linear16?GL_RGBA_INTEGER:GL_RGBA,
                             j.linear16?GL_UNSIGNED_SHORT:GL_UNSIGNED_BYTE,encoded.bits());
                check(glGetError()==GL_NO_ERROR,"EGL GPU tone strip readback failed");
                j.encodedTile(top,std::move(encoded));
            }else{
                std::vector<float> rgba(size_t(j.outputWidth)*rows*4);
                glReadPixels(0,0,j.outputWidth,rows,GL_RGBA,GL_FLOAT,rgba.data());
                check(glGetError()==GL_NO_ERROR,"EGL float strip readback failed");
                j.floatTile(top,rows,rgba);
            }
        }
        return {QImage(),renderer,vendor};
    }
    glDrawArrays(GL_TRIANGLES,0,3);
    if(j.linearFloat){
        std::vector<float> rgba(size_t(j.outputWidth)*j.outputHeight*4);
        glPixelStorei(GL_PACK_ALIGNMENT,1);
        glReadPixels(0,0,j.outputWidth,j.outputHeight,GL_RGBA,GL_FLOAT,rgba.data());
        check(glGetError()==GL_NO_ERROR,"EGL float GPU readback failed");
        return {QImage(),renderer,vendor,std::move(rgba)};
    }
    QImage image(j.outputWidth,j.outputHeight,j.linear16?QImage::Format_RGBA64:QImage::Format_RGBA8888);
    check(!image.isNull(),"Cannot allocate EGL readback image");glPixelStorei(GL_PACK_ALIGNMENT,1);
    glReadPixels(0,0,j.outputWidth,j.outputHeight,j.linear16?GL_RGBA_INTEGER:GL_RGBA,j.linear16?GL_UNSIGNED_SHORT:GL_UNSIGNED_BYTE,image.bits());
    check(glGetError()==GL_NO_ERROR,"EGL GPU processing/readback failed");
    return {j.linear16?image:image.convertToFormat(QImage::Format_RGB888),renderer,vendor};
}
