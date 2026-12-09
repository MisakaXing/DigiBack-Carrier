#pragma once

#include <QAbstractButton>
#include <QAbstractSlider>
#include <QApplication>
#include <QImage>
#include <QLabel>
#include <QOpenGLWidget>
#include <QRegion>
#include <QStyle>
#include <QVariant>
#include <QVector>
#include <utility>

namespace TouchSettings {
// One image of the shell's default settings pane. Compare the widgets that
// contribute pixels, including their relative stacking order. Hidden controls
// can change text without a Paint event, and LayoutRequest alone says nothing
// about the resulting geometry.
class SettingsMotionSnapshot {
public:
    enum class Mismatch { None, NoImage, DevicePixelRatio, PixelSize, LiveContent, WidgetTree,
                          Geometry, VisualState };

    static const char *name(Mismatch mismatch){
        switch(mismatch){
        case Mismatch::None:return "match";
        case Mismatch::NoImage:return "no-image";
        case Mismatch::DevicePixelRatio:return "dpr";
        case Mismatch::PixelSize:return "pixel-size";
        case Mismatch::LiveContent:return "live-content";
        case Mismatch::WidgetTree:return "widget-tree";
        case Mismatch::Geometry:return "geometry";
        case Mismatch::VisualState:return "visual-state";
        }
        return "unknown";
    }

    static bool fits(QSize pixels){
        return !pixels.isEmpty()&&qint64(pixels.width())*pixels.height()<=byteBudget/4;
    }

    Mismatch store(QWidget *page,QImage pixels){
        clear();
        if(pixels.isNull())return Mismatch::NoImage;
        if(!fits(pixels.size()))return Mismatch::PixelSize;
        if(!collect(page,page,state)){
            state.clear();
            return Mismatch::LiveContent;
        }
        image=std::move(pixels);
        return Mismatch::None;
    }
    Mismatch mismatch(QWidget *page,QSize region={})const{
        if(image.isNull())return Mismatch::NoImage;
        if(image.devicePixelRatio()!=page->devicePixelRatioF())return Mismatch::DevicePixelRatio;
        if(image.size()!=(region.isEmpty()?page->size():region)*page->devicePixelRatioF())return Mismatch::PixelSize;
        QVector<Node> current;
        if(!collect(page,page,current))return Mismatch::LiveContent;
        if(state.size()!=current.size())return Mismatch::WidgetTree;
        for(int i=0;i<state.size();++i){
            const auto &before=state.at(i),&now=current.at(i);
            if(before.widget!=now.widget)return Mismatch::WidgetTree;
            if(before.geometry!=now.geometry||before.mask!=now.mask)return Mismatch::Geometry;
            if(before.visuals!=now.visuals)return Mismatch::VisualState;
        }
        return Mismatch::None;
    }
    bool matches(QWidget *page)const{return mismatch(page)==Mismatch::None;}
    const QImage &pixels()const{return image;}
    void clear(){image={};state.clear();}

private:
    // At most one 8 MiB CPU image and one matching source texture. Raster
    // capture temporarily needs a second image for the straight-alpha copy.
    static constexpr qint64 byteBudget=8*1024*1024;
    struct Node {
        quintptr widget;
        QRect geometry;
        QRegion mask;
        QVariantList visuals;
    };
    static bool collect(QWidget *widget,QWidget *page,QVector<Node> &nodes){
        if(widget!=page&&(widget->isHidden()||widget->isWindow()))return true;
        if(qobject_cast<QOpenGLWidget *>(widget)||widget->property("settingsLivePaint").toBool())return false;
        Node node{reinterpret_cast<quintptr>(widget),widget==page?widget->rect():widget->geometry(),
                  widget->mask(),{widget->isEnabled(),widget->hasFocus(),widget->underMouse(),
                  widget->palette(),widget->font(),widget->styleSheet(),widget->objectName(),
                  int(widget->layoutDirection()),widget->property("moduleSelected"),
                  QVariant::fromValue(static_cast<QObject *>(widget->style()))}};
        if(widget==page)node.visuals<<page->window()->styleSheet()<<qApp->styleSheet();
        if(auto *label=qobject_cast<QLabel *>(widget)){
            node.visuals<<label->text()<<int(label->alignment())<<label->wordWrap()
                        <<label->pixmap(Qt::ReturnByValue).cacheKey();
        }else if(auto *button=qobject_cast<QAbstractButton *>(widget)){
            node.visuals<<button->text()<<button->isChecked()<<button->isDown()<<button->icon().cacheKey();
        }else if(auto *slider=qobject_cast<QAbstractSlider *>(widget)){
            node.visuals<<slider->value()<<slider->sliderPosition()<<slider->minimum()<<slider->maximum();
        }
        nodes.append(std::move(node));
        for(auto *child:widget->children())
            if(auto *w=qobject_cast<QWidget *>(child))
                if(!collect(w,page,nodes))return false;
        return true;
    }
    QImage image;
    QVector<Node> state;
};
}
