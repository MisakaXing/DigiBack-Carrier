#pragma once

#include <QEvent>
#include <QLayout>
#include <QStackedWidget>

namespace TouchSettings {
// Keep QStackedWidget for page visibility, focus and transitions, but do not
// expose its all-pages size hints (including its layout's height-for-width).
class CurrentPageStack final : public QWidget {
public:
    explicit CurrentPageStack(QWidget *parent=nullptr)
        :QWidget(parent),stack(new QStackedWidget(this)){
        stack->layout()->setSizeConstraint(QLayout::SetNoConstraint);
        stack->setGeometry(contentsRect());
        connect(stack,&QStackedWidget::currentChanged,this,&CurrentPageStack::pageGeometryChanged);
    }

    QStackedWidget *pages()const{return stack;}

    QSize sizeHint()const override{
        auto *item=currentItem();
        return item?item->sizeHint():QSize(0,0);
    }
    QSize minimumSizeHint()const override{
        auto *item=currentItem();
        return item?item->minimumSize():QSize(0,0);
    }
    int heightForWidth(int width)const override{
        auto *item=currentItem();
        return item&&item->hasHeightForWidth()?item->heightForWidth(width):-1;
    }

protected:
    bool event(QEvent *event)override{
        // The inner layout posts this through updateGeometry() after a live
        // page's layout changes. Let Qt propagate it to the scroll content.
        if(event->type()==QEvent::LayoutRequest)pageGeometryChanged();
        return QWidget::event(event);
    }
    void resizeEvent(QResizeEvent *)override{
        stack->setGeometry(contentsRect());
    }

private:
    QLayoutItem *currentItem()const{
        return stack->layout()->itemAt(stack->currentIndex());
    }
    void pageGeometryChanged(){
        auto *item=currentItem();
        auto policy=sizePolicy();
        const bool wraps=item&&item->hasHeightForWidth();
        if(policy.hasHeightForWidth()!=wraps){
            policy.setHeightForWidth(wraps);
            setSizePolicy(policy);
        }else{
            updateGeometry();
        }
    }

    QStackedWidget *const stack;
};
}
