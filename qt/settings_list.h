#pragma once

#include "gpu_composition_layer.h"
#include <QtWidgets>

// A simple vertical, read-only settings list. The native view still owns
// layout, QScroller, selection and hit testing. Cache the delegate's pixels
// per visible row, rather than snapshotting its scrolling viewport.
class SettingsList : public QListWidget {
public:
    explicit SettingsList(QWidget *parent=nullptr,bool staticRowWidgets=false)
        :QListWidget(parent),staticRowWidgets(staticRowWidgets){
        idle.setSingleShot(true);
        connect(&idle,&QTimer::timeout,this,[this]{finishGpuScroll();});
        const auto invalidate=[this]{finishGpuScroll();};
        invalidationWatches={
            connect(model(),&QAbstractItemModel::dataChanged,this,invalidate),
            connect(model(),&QAbstractItemModel::rowsAboutToBeRemoved,this,invalidate),
            connect(model(),&QAbstractItemModel::rowsInserted,this,invalidate),
            connect(model(),&QAbstractItemModel::modelAboutToBeReset,this,invalidate),
            connect(model(),&QAbstractItemModel::layoutAboutToBeChanged,this,invalidate),
            connect(selectionModel(),&QItemSelectionModel::selectionChanged,this,invalidate),
            connect(selectionModel(),&QItemSelectionModel::currentChanged,this,invalidate)
        };
    }
    ~SettingsList() override{
        // The model can emit during QWidget child teardown.
        for(const auto &watch:invalidationWatches)disconnect(watch);
        idle.stop();
        if(gpu)gpu->onFallback={};
    }
    void finishGpuScroll(){
        idle.stop();
        rows.clear();
        background={};
        if(gpu&&!gpu->isHidden()){
            gpu->finish();
            viewport()->update();
        }
    }
protected:
    void scrollContentsBy(int dx,int dy)override{
        QListWidget::scrollContentsBy(dx,dy);
        if(!dx&&dy&&drawGpuScroll())idle.start(140);
        else finishGpuScroll();
    }
    void paintEvent(QPaintEvent *event)override{
        if(!gpu||!gpu->isVisible()||!gpu->usable())QListWidget::paintEvent(event);
    }
    bool viewportEvent(QEvent *event)override{
        switch(event->type()){
        case QEvent::Resize:
        case QEvent::Hide:
        case QEvent::TouchBegin:
        case QEvent::MouseButtonPress:
        case QEvent::HoverMove:
        case QEvent::HoverLeave:
            finishGpuScroll();
            break;
        default:break;
        }
        return QListWidget::viewportEvent(event);
    }
    void changeEvent(QEvent *event)override{
        finishGpuScroll();
        QListWidget::changeEvent(event);
    }
    void focusInEvent(QFocusEvent *event)override{finishGpuScroll();QListWidget::focusInEvent(event);}
    void focusOutEvent(QFocusEvent *event)override{finishGpuScroll();QListWidget::focusOutEvent(event);}
private:
    QPointer<GpuCompositionLayer> gpu;
    QTimer idle;
    QVector<QMetaObject::Connection> invalidationWatches;
    QImage background;
    QCache<int,QImage> rows{64};
    const bool staticRowWidgets;

    bool drawGpuScroll(){
        if(!GpuCompositionLayer::availablePlatform()||!viewport()->isVisible()||count()==0)return false;
        if(!gpu){
            gpu=new GpuCompositionLayer(viewport());
            gpu->setObjectName("settingsListGpu");
            gpu->onFallback=[this]{finishGpuScroll();};
        }
        if(!gpu->usable())return false;
        if(flow()!=TopToBottom||viewMode()!=ListMode||isWrapping()||alternatingRowColors()||
           verticalScrollMode()!=ScrollPerPixel||state()!=NoState){
            gpu->setProperty("scrollFallbackReason","native list layout or interaction");
            return false;
        }
        const auto bounds=viewport()->rect();
        const auto dpr=viewport()->devicePixelRatioF();
        if(background.isNull())background=GpuCompositionLayer::stationaryBackground(viewport());
        QVector<GpuCompositionLayer::Quad> quads{{background,bounds}};
        const auto rowRect=[this](int row){return visualRect(model()->index(row,modelColumn(),rootIndex()));};
        int first=0,end=count();
        while(first<end){
            const int mid=first+(end-first)/2;
            const auto rect=rowRect(mid);
            if(!rect.isValid())return false;
            if(rect.bottom()<0)first=mid+1;
            else end=mid;
        }
        const auto hover=viewport()->underMouse()?indexAt(viewport()->mapFromGlobal(QCursor::pos())):QModelIndex();
        QStyleOptionViewItem option;
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        initViewItemOption(&option);
#else
        option=viewOptions();
#endif
        for(int row=first;row<count();++row){
            const auto index=model()->index(row,modelColumn(),rootIndex());
            const auto rect=rowRect(row);
            if(rect.top()>bounds.bottom())break;
            auto *rowWidget=itemWidget(item(row));
            if(!rect.isValid()||(rowWidget&&!staticRowWidgets)||(!rowWidget&&isPersistentEditorOpen(item(row))))return false;
            const bool selected=selectionModel()->isSelected(index);
            const bool focused=hasFocus()&&index==currentIndex();
            const bool hovered=index==hover;
            const int key=row*2+hovered;
            auto *cached=rows.object(key);
            if(!cached){
                auto pixels=std::make_unique<QImage>(rect.size()*dpr,QImage::Format_ARGB32_Premultiplied);
                if(pixels->isNull())return false;
                pixels->setDevicePixelRatio(dpr);
                pixels->fill(Qt::transparent);
                auto styleOption=option;
                styleOption.rect=QRect(QPoint(),rect.size());
                styleOption.state.setFlag(QStyle::State_Selected,selected);
                styleOption.state.setFlag(QStyle::State_HasFocus,focused);
                styleOption.state.setFlag(QStyle::State_MouseOver,hovered);
                if(!index.flags().testFlag(Qt::ItemIsEnabled)){
                    styleOption.state.setFlag(QStyle::State_Enabled,false);
                    styleOption.palette.setCurrentColorGroup(QPalette::Disabled);
                }
                if(rowWidget)rowWidget->render(pixels.get(),QPoint(),QRegion(),QWidget::DrawChildren);
                else{
                    QPainter painter(pixels.get());
                    itemDelegate(index)->paint(&painter,styleOption,index);
                }
                cached=pixels.release();
                rows.insert(key,cached);
            }
            quads.append({*cached,rect});
        }
        gpu->setProperty("scrollFallbackReason",QVariant());
        return gpu->present(bounds,viewport()->palette().color(QPalette::Window),std::move(quads));
    }
};
