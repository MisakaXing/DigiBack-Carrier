#pragma once

#include <QImage>
#include <QWidget>

namespace SettingsPixels {
inline constexpr int tileHeight=256;

inline QRect tileRect(const QRect &visible,const QRect &content,int index){
    return QRect(visible.left(),index*tileHeight,visible.width(),tileHeight).intersected(content);
}

inline QImage image(const QSize &size,qreal dpr,const QColor &fill){
    QImage pixels(size*dpr,QImage::Format_ARGB32_Premultiplied);
    pixels.setDevicePixelRatio(dpr);
    pixels.fill(fill);
    return pixels;
}

// Render only the ancestors' own paint, in order. DrawWindowBackground would
// force a palette fill even on transparent scroll-area viewports and frames.
inline QImage background(QWidget *widget,const QRect &region){
    auto fill=widget->window()->palette().color(QPalette::Window);
    fill.setAlpha(255);
    auto pixels=image(region.size(),widget->devicePixelRatioF(),fill);
    if(pixels.isNull())return {};
    QList<QWidget *> ancestors;
    for(auto *surface=widget;surface;surface=surface->parentWidget()){
        ancestors.prepend(surface);
        if(surface->isWindow())break;
    }
    for(auto *surface:ancestors){
        const QRect source(widget->mapTo(surface,region.topLeft()),region.size());
        surface->render(&pixels,QPoint(),QRegion(source),QWidget::IgnoreMask);
    }
    return pixels;
}

inline QImage tile(QWidget *content,const QRect &source,qreal dpr){
    auto pixels=image(source.size(),dpr,Qt::transparent);
    if(!pixels.isNull()){
        // Qt maps the source region's top-left to targetOffset. Using -source.y()
        // would translate it twice and leave every nonzero tile empty.
        content->render(&pixels,QPoint(),QRegion(source),QWidget::DrawChildren|QWidget::IgnoreMask);
    }
    return pixels;
}
}
