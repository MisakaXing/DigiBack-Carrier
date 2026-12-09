#pragma once

#include "album_theme.h"

#include "album_catalog.h"
#include "gpu_composition_layer.h"
#include "operation_feedback.h"
#include <QAbstractListModel>
#include <QListView>
#include <array>
#include <cmath>

class AlbumGridModel final : public QAbstractListModel {
public:
    struct Month {QDate date;int row;};
    struct Row {int y,height,first,last;QDate day;};
    struct Anchor {QString id,path;QDateTime date;int offset=0;bool valid=false;};
    static constexpr int dayTitleHeight=44,captionHeight=28;
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex &parent={})const override{return parent.isValid()?0:items.size();}
    int photoCount()const{return photos.size();}
    QSize layoutViewport()const{return layoutSize;}
    const QVector<Month> &months()const{return sectionMonths;}
    const QVector<Row> &rows()const{return lines;}
    const AlbumCatalog::Photo *photo(int item)const{
        if(item<0||item>=items.size()||items[item].photo<0)return nullptr;
        return &photos.at(items[item].photo);
    }
    int itemForId(const QString &id)const{return byId.value(id,-1);}
    int lineFor(int item)const{return items.value(item).line;}
    QRect hitRect(int item)const{return items.value(item).hit;}
    QRectF frame(int item)const{return items.value(item).frame;}
    int neighbor(int item,int delta)const{
        if(!photo(item))return -1;
        return itemsForPhotos.value(items[item].photo+delta,-1);
    }
    int lineAt(int y)const{
        const auto it=std::upper_bound(lines.cbegin(),lines.cend(),y,[](int position,const Row &row){return position<row.y;});
        return qMax(0,int(it-lines.cbegin())-1);
    }
    int firstPhotoAt(int line)const{
        if(line<0||line>=lines.size())return -1;
        const auto &row=lines[line];
        return photo(row.first)?row.first:(line+1<lines.size()?lines[line+1].first:-1);
    }
    Anchor anchor(int y,int preferred=-1)const{
        const int item=photo(preferred)?preferred:firstPhotoAt(lineAt(y));
        if(const auto *entry=photo(item))
            return {entry->id(),entry->displayPath(),entry->date,y-hitRect(item).top(),true};
        return {};
    }
    int resolve(const Anchor &anchor)const{
        if(!anchor.valid||photos.isEmpty())return -1;
        const auto item=itemForId(anchor.id);
        if(item>=0)return item;
        // Preserve identity if only one half of a pair changed.
        const auto paired=byPath.value(anchor.path,-1);
        if(paired>=0)return paired;
        const auto next=std::lower_bound(photos.cbegin(),photos.cend(),anchor,
            [](const AlbumCatalog::Photo &photo,const Anchor &key){
                return photo.date==key.date?photo.displayPath()<key.path:photo.date>key.date;
            });
        return itemsForPhotos[qMin(int(next-photos.cbegin()),int(photos.size())-1)];
    }
    int monthIndex(int row)const{
        const auto after=std::upper_bound(sectionMonths.cbegin(),sectionMonths.cend(),row,
            [](int position,const Month &month){return position<month.row;});
        return int(after-sectionMonths.cbegin())-1;
    }
    QVariant data(const QModelIndex &index,int role)const override{
        const auto *entry=photo(index.row());
        if(!index.isValid())return {};
        if(!entry){
            const auto day=lines.at(items.at(index.row()).line).day;
            if(role==Qt::DisplayRole||role==Qt::AccessibleTextRole)
                return day.isValid()?day.toString("yyyy年M月d日"):QString("日期未知");
            return {};
        }
        if(role==Qt::DisplayRole||role==Qt::AccessibleTextRole)return entry->displayName();
        if(role==Qt::UserRole)return entry->displayPath();
        if(role==Qt::UserRole+1)return entry->selection();
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex &index)const override{
        return photo(index.row())?QAbstractListModel::flags(index):Qt::NoItemFlags;
    }
    void setPhotos(QList<AlbumCatalog::Photo> entries,QSize viewport){
        beginResetModel();
        photos=std::move(entries);
        layoutRows(viewport);
        endResetModel();
    }
    void resize(QSize viewport){
        if(viewport==layoutSize)return;
        layoutRows(viewport);
    }
private:
    struct Item {int photo=-1,line=-1;QRect hit;QRectF frame;};
    QList<AlbumCatalog::Photo> photos;
    QSize layoutSize;
    QVector<Item> items;
    QVector<Row> lines;
    QVector<int> itemsForPhotos;
    QVector<Month> sectionMonths;
    QHash<QString,int> byId,byPath;
    static qreal aspect(const AlbumCatalog::Photo &photo){
        const auto size=photo.dimensions;
        return size.isEmpty()?4./3:size.width()/qreal(size.height());
    }
    void layoutRows(QSize viewport){
        layoutSize=viewport;
        items.clear();lines.clear();itemsForPhotos.clear();sectionMonths.clear();byId.clear();byPath.clear();
        const int width=qMax(1,viewport.width()),gap=8;
        const int minimumHit=qMin(96,width);
        const int target=qBound(140,qRound(viewport.height()/2.25),400);
        int y=0;
        const auto tileWidth=[&](int i,qreal height){return qMax(qreal(minimumHit),aspect(photos[i])*height);};
        const auto append=[&](int first,int end,bool justify){
            const auto total=[&](qreal height){
                qreal used=(end-first-1)*gap;
                for(int i=first;i<end;++i)used+=tileWidth(i,height);
                return used;
            };
            qreal height=target;
            if(justify||total(height)>width){
                qreal low=0,high=target;
                for(int i=0;i<18;++i){
                    const auto mid=(low+high)/2;
                    if(total(mid)>width)high=mid;else low=mid;
                }
                height=low;
            }
            const int imageArea=qMax(96,int(std::ceil(height)));
            const int rowHeight=imageArea+captionHeight;
            qreal x=0;
            const int line=lines.size(),start=items.size();
            for(int i=first;i<end;++i){
                const auto tile=tileWidth(i,height);
                const qreal imageHeight=qMax<qreal>(.001,height);
                const auto imageWidth=aspect(photos[i])*imageHeight;
                const auto frame=QRectF(x+(tile-imageWidth)/2,y+(imageArea-imageHeight)/2,imageWidth,imageHeight);
                const auto item=items.size();
                const QRect hit(qRound(x),y,qMax(1,qRound(x+tile)-qRound(x)),rowHeight);
                items.append({i,line,hit,frame});
                itemsForPhotos.append(item);
                byId.insert(photos[i].id(),item);
                byPath.insert(photos[i].displayPath(),item);
                x+=tile+gap;
            }
            lines.append({y,rowHeight+gap,start,int(items.size())-1,{}});
            y+=rowHeight+gap;
        };
        for(int i=0;i<photos.size();){
            const auto day=photos[i].date.date();
            const QDate month(day.year(),day.month(),1);
            const int header=items.size();
            if(sectionMonths.isEmpty()||sectionMonths.back().date!=month)
                sectionMonths.append({month,header});
            items.append({-1,int(lines.size()),QRect(0,y,width,dayTitleHeight),{}});
            lines.append({y,dayTitleHeight,header,header,day});
            y+=dayTitleHeight;
            int first=i;
            qreal used=0;
            while(i<photos.size()&&photos[i].date.date()==day){
                const auto tile=tileWidth(i,target);
                if(aspect(photos[i])>=3.3||tile>=width){
                    if(i>first)append(first,i,false);
                    append(i,i+1,false);
                    first=++i;
                    used=0;
                    continue;
                }
                // Never squeeze touch targets to fit another image.
                if(i>first&&(i-first+1)*minimumHit+(i-first)*gap>width){
                    append(first,i,false);
                    first=i;
                    used=0;
                }
                used+=(i>first?gap:0)+tile;
                ++i;
                if(used>=width){
                    append(first,i,true);
                    first=i;
                    used=0;
                }
            }
            if(i>first)append(first,i,false);
        }
    }
};

// Keep one accessible model index per photo, but paint and hit-test only the
// intersecting rows. No per-photo widgets or icon-mode flow layout.
class AlbumGridView final : public QListView {
public:
    using Thumbnail=std::function<const AlbumCatalog::Image *(const QString &)>;
    using Selection=std::function<std::pair<bool,bool>(const QString &)>;
    Thumbnail thumbnail=[](const QString &)->const AlbumCatalog::Image *{return nullptr;};
    Selection selection=[](const QString &){return std::make_pair(false,false);};
    explicit AlbumGridView(AlbumGridModel *model,QWidget *parent):QListView(parent),grid(model){
        setModel(model);
        setSelectionMode(NoSelection);
        setVerticalScrollMode(ScrollPerPixel);
        gpuIdle.setSingleShot(true);
        connect(&gpuIdle,&QTimer::timeout,this,&AlbumGridView::finishGpuScroll);
        connect(model,&QAbstractItemModel::modelReset,this,[this]{invalidateTiles();});
        connect(selectionModel(),&QItemSelectionModel::currentChanged,this,
                [this](const QModelIndex &now,const QModelIndex &previous){
            if(!hasFocus())return;
            if(previous.isValid())invalidateTiles(grid->hitRect(previous.row()),false);
            if(now.isValid())invalidateTiles(grid->hitRect(now.row()));
        });
    }
    void finishGpuScroll(){
        gpuIdle.stop();
        if(gpu&&!gpu->isHidden()){gpu->finish();viewport()->update();}
    }
    void invalidateTiles(const QRect &content={},bool repaint=true){
        if(content.isEmpty())tiles.clear();
        else for(int i=content.top()/tileHeight;i<=content.bottom()/tileHeight;++i)tiles.remove(i);
        if(!repaint||(!content.isEmpty()&&!content.intersects(viewport()->rect().translated(0,verticalOffset()))))return;
        if(gpu&&gpu->isVisible()){
            if(!drawGpuScroll()){finishGpuScroll();viewport()->update();}
        }
        else viewport()->update();
    }
    QRect visualRect(const QModelIndex &index)const override{
        return index.isValid()?grid->hitRect(index.row()).translated(0,-verticalOffset()):QRect();
    }
    QModelIndex indexAt(const QPoint &point)const override{
        if(!viewport()->rect().contains(point)||grid->rows().isEmpty())return {};
        const QPoint position=point+QPoint(0,verticalOffset());
        const auto &line=grid->rows()[grid->lineAt(position.y())];
        for(int i=line.first;i<=line.last;++i)
            if(grid->photo(i)&&grid->hitRect(i).contains(position))return grid->index(i);
        return {};
    }
    void scrollTo(const QModelIndex &index,ScrollHint hint=EnsureVisible)override{
        if(!index.isValid())return;
        const auto item=grid->hitRect(index.row());
        auto *bar=verticalScrollBar();
        const int height=viewport()->height(),top=bar->value();
        if(hint==PositionAtTop)bar->setValue(item.top());
        else if(hint==PositionAtCenter)bar->setValue(item.center().y()-height/2);
        else if(hint==PositionAtBottom)bar->setValue(item.bottom()-height+1);
        else if(item.top()<top)bar->setValue(item.top());
        else if(item.bottom()>=top+height)bar->setValue(item.bottom()-height+1);
    }
    void doItemsLayout()override{updateGeometries();invalidateTiles();}
    void restore(const AlbumGridModel::Anchor &anchor){
        const int item=grid->resolve(anchor);
        anchorTail=0;
        if(item>=0){
            const QRect rect=grid->hitRect(item);
            const int offset=qBound(-AlbumGridModel::dayTitleHeight,anchor.offset,qMax(0,rect.height()-1));
            // A taller viewport can otherwise clamp a valid anchor near EOF.
            anchorTail=qMax(0,rect.top()+offset);
        }
        doItemsLayout();
        verticalScrollBar()->setValue(anchorTail);
    }
protected:
    bool viewportEvent(QEvent *event)override{
        if(event->type()==QEvent::Resize||event->type()==QEvent::Hide){
            finishGpuScroll();
            tiles.clear();
        }
        if(event->type()==QEvent::ScrollPrepare){
            auto *prepare=static_cast<QScrollPrepareEvent *>(event);
            prepare->setViewportSize(viewport()->size());
            prepare->setContentPosRange(QRectF(0,0,0,verticalScrollBar()->maximum()));
            prepare->setContentPos(QPointF(0,verticalOffset()));
            prepare->accept();
            return true;
        }
        if(event->type()==QEvent::Scroll){
            verticalScrollBar()->setValue(qRound(static_cast<QScrollEvent *>(event)->contentPos().y()));
            return true;
        }
        return QListView::viewportEvent(event);
    }
    int verticalOffset()const override{return verticalScrollBar()->value();}
    int horizontalOffset()const override{return 0;}
    void scrollContentsBy(int,int)override{
        if(GpuCompositionLayer::availablePlatform()&&viewport()->isVisible()&&drawGpuScroll())
            gpuIdle.start(150);
        else {finishGpuScroll();viewport()->update();}
    }
    void updateGeometries()override{
        // Qt can call this before the resize timer has captured the old
        // anchor. Keep the old range until the rows use the new viewport.
        if(grid->layoutViewport()!=viewport()->size())return;
        const auto &rows=grid->rows();
        const int height=viewport()->height();
        int end=rows.isEmpty()?0:qMax(0,rows.last().y+rows.last().height-height);
        if(grid->months().size()>1)end=qMax(end,grid->hitRect(grid->months().last().row).top());
        verticalScrollBar()->setPageStep(height);
        verticalScrollBar()->setSingleStep(48);
        verticalScrollBar()->setRange(0,qMax(end,anchorTail));
        horizontalScrollBar()->setRange(0,0);
    }
    QModelIndex moveCursor(CursorAction action,Qt::KeyboardModifiers)override{
        const int item=currentIndex().row();
        const int first=grid->firstPhotoAt(0);
        if(!grid->photo(item)||action==MoveHome)return grid->index(first);
        if(action==MoveEnd)return grid->index(grid->rows().last().last);
        if(action==MoveRight||action==MoveNext||action==MoveLeft||action==MovePrevious){
            const int adjacent=grid->neighbor(item,action==MoveRight||action==MoveNext?1:-1);
            return adjacent>=0?grid->index(adjacent):currentIndex();
        }
        const auto rect=grid->hitRect(item);
        const bool down=action==MoveDown||action==MovePageDown;
        const int step=action==MovePageDown||action==MovePageUp?viewport()->height():rect.height()+8;
        int line=grid->lineAt(down?rect.top()+step:rect.top()-(action==MoveUp?1:step));
        if(!grid->photo(grid->rows()[line].first))line+=down?1:-1;
        if(line<0||line>=grid->rows().size())return currentIndex();
        const auto &row=grid->rows()[line];
        int best=row.first;
        for(int i=row.first+1;i<=row.last;++i)
            if(qAbs(grid->hitRect(i).center().x()-rect.center().x())<
               qAbs(grid->hitRect(best).center().x()-rect.center().x()))best=i;
        return grid->index(best);
    }
    void keyPressEvent(QKeyEvent *event)override{
        if(event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter||event->key()==Qt::Key_Space){
            if(grid->photo(currentIndex().row()))emit clicked(currentIndex());
            return;
        }
        QListView::keyPressEvent(event);
        viewport()->update();
    }
    void paintEvent(QPaintEvent *event)override{
        if(gpu&&gpu->isVisible()&&gpu->usable())return;
        QPainter painter(viewport());
        painter.setClipRegion(event->region());
        painter.fillRect(event->rect(),pageSurface());
        const int scroll=verticalOffset();
        painter.translate(0,-scroll);
        paintRows(painter,event->rect().translated(0,scroll));
    }
    void focusInEvent(QFocusEvent *event)override{QListView::focusInEvent(event);invalidateTiles();}
    void focusOutEvent(QFocusEvent *event)override{QListView::focusOutEvent(event);invalidateTiles();}
private:
    static constexpr int tileHeight=256;
    AlbumGridModel *grid;
    int anchorTail=0;
    QCache<int,QImage> tiles;
    GpuCompositionLayer *gpu=nullptr;
    QTimer gpuIdle;

    QColor pageSurface()const{
        // galleryGrid is transparent; its viewport palette is not the underlying page.
        return QColor(TouchSettings::lightTheme(this) ? "#edf0f5" : "#06080a");
    }
    bool drawGpuScroll(){
        if(!gpu){
            gpu=new GpuCompositionLayer(viewport(),GpuCompositionLayer::Mode::PreparedOpaque);
            gpu->setObjectName("galleryGridGpu");
            gpu->onFallback=[this]{finishGpuScroll();viewport()->update();};
        }
        if(!gpu->usable()||grid->layoutViewport()!=viewport()->size())return false;
        const auto bounds=viewport()->rect();
        const auto dpr=viewport()->devicePixelRatioF();
        const int scroll=verticalOffset();
        const int first=scroll/tileHeight,last=(scroll+bounds.bottom())/tileHeight;
        tiles.setMaxCost(last-first+5);
        const QColor background=pageSurface();
        QVector<GpuCompositionLayer::Quad> quads;
        for(int i=first;i<=last;++i){
            const QRect strip(0,i*tileHeight,bounds.width(),tileHeight);
            auto *tile=tiles.object(i);
            if(!tile){
                auto pixels=std::make_unique<QImage>(strip.size()*dpr,QImage::Format_RGB32);
                pixels->setDevicePixelRatio(dpr);
                pixels->fill(background);
                QPainter painter(pixels.get());
                painter.setFont(viewport()->font());
                painter.translate(0,-strip.y());
                paintRows(painter,strip);
                painter.end();
                tile=pixels.release();
                tiles.insert(i,tile);
            }
            quads.append({*tile,strip.translated(0,-scroll)});
        }
        return gpu->presentOpaque(bounds,background,std::move(quads));
    }
    void paintRows(QPainter &painter,const QRect &dirty)const{
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const AlbumTheme theme{TouchSettings::lightTheme(this)};
        auto dayFont=painter.font();
        dayFont.setPixelSize(qMax(1,qRound(32/viewport()->devicePixelRatioF())));
        dayFont.setBold(true);
        const QFontMetrics dayMetrics(dayFont,viewport());
        const auto &rows=grid->rows();
        for(int line=grid->lineAt(dirty.top());line<rows.size()&&rows[line].y<=dirty.bottom();++line){
            const auto &row=rows[line];
            if(!grid->photo(row.first)){
                painter.setFont(dayFont);
                painter.setPen(theme.ink());
                const auto heading=grid->hitRect(row.first).adjusted(4,0,-4,0);
                const auto date=grid->index(row.first).data().toString();
                painter.drawText(heading,Qt::AlignVCenter,
                                 dayMetrics.elidedText(date,Qt::ElideRight,heading.width()));
                continue;
            }
            for(int item=row.first;item<=row.last;++item)paintTile(painter,item,theme);
        }
    }
    void paintTile(QPainter &painter,int item,const AlbumTheme &theme)const{
        const auto &entry=*grid->photo(item);
        const auto [selecting,checked]=selection(entry.id());
        const auto hit=grid->hitRect(item);
        auto frame=grid->frame(item);
        const auto *image=thumbnail(entry.key());
        const bool loaded=image&&!image->pixels.isNull();
        painter.save();
        if(loaded){
            // Fallback sources can have a different frame. Preserve all of
            // their pixels too; the indexed geometry remains the hit target.
            if(image->sourceSize!=entry.dimensions&&!image->sourceSize.isEmpty()){
                const auto center=frame.center();
                frame.setSize(QSizeF(image->sourceSize).scaled(frame.size(),Qt::KeepAspectRatio));
                frame.moveCenter(center);
            }
            painter.drawImage(frame,image->pixels);
        }else painter.fillRect(frame,theme.track());
        const int captionHeight=AlbumGridModel::captionHeight;
        const QRect caption(hit.left()+6,hit.bottom()+1-captionHeight,hit.width()-12,captionHeight);
        painter.setPen(theme.ink());
        auto font=painter.font();
        font.setPixelSize(qMax(1,qRound(qBound(16,hit.width()/13,24)/viewport()->devicePixelRatioF())));
        font.setBold(false);
        while(font.pixelSize()>1&&QFontMetrics(font,viewport()).height()>caption.height())
            font.setPixelSize(font.pixelSize()-1);
        painter.setFont(font);
        const auto name=QFontMetrics(font,viewport()).elidedText(entry.displayName(),Qt::ElideMiddle,caption.width());
        painter.drawText(caption,Qt::AlignCenter,name);
        if(checked||(hasFocus()&&currentIndex().row()==item)){
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(theme.accent(),checked?4:2));
            painter.drawRect(hit.adjusted(2,2,-2,-2));
        }
        if(selecting&&hit.width()>=48&&hit.height()>=46){
            const QPointF center=hit.topRight()+QPointF(-24,24);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(QPen(checked?theme.accent():theme.muted(),2));
            painter.setBrush(checked?theme.selected():theme.panel());
            painter.drawEllipse(center,16,16);
            if(checked){
                painter.setPen(QPen(theme.accent(),2.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
                painter.drawPolyline(QPolygonF({center+QPointF(-6,0),center+QPointF(-2,4),center+QPointF(8,-5)}));
            }
        }
        painter.restore();
    }
};

class AlbumTimeline final : public QWidget {
public:
    std::function<void(int,int)> preview;
    std::function<void(int)> jumped;
    explicit AlbumTimeline(QWidget *parent=nullptr):QWidget(parent){
        setObjectName("galleryTimeline");
        setAccessibleName("按年月跳转");
        setAttribute(Qt::WA_AcceptTouchEvents);
        setFocusPolicy(Qt::StrongFocus);
        setFixedWidth(84);
        gpuIdle.setSingleShot(true);
        connect(&gpuIdle,&QTimer::timeout,this,&AlbumTimeline::finishGpuScroll);
        hide();
    }
    void setMonths(const QVector<AlbumGridModel::Month> &months){
        dates.clear();
        for(const auto &month:months)dates.append(month.date);
        dragging=false;current=0;
        setVisible(dates.size()>1);
        invalidateGpu();
    }
    void reflect(int month){
        if(dragging||current==month||month<0||month>=dates.size())return;
        current=month;updateVisual();
    }
    bool isDragging()const{return dragging;}
    void finishGpuScroll(){
        gpuIdle.stop();
        if(gpu&&!gpu->isHidden()){gpu->finish();update();}
    }
    void invalidateGpu(){track={};thumbs={};finishGpuScroll();update();}
protected:
    void paintEvent(QPaintEvent *)override{
        if(dates.size()<2||(gpu&&gpu->isVisible()&&gpu->usable()))return;
        QPainter painter(this);
        paintTrack(painter);
        painter.translate(width()/2,yFor(current));
        paintThumb(painter,dragging);
    }
    void resizeEvent(QResizeEvent *event)override{QWidget::resizeEvent(event);invalidateGpu();}
    void hideEvent(QHideEvent *event)override{QWidget::hideEvent(event);finishGpuScroll();}
    void focusInEvent(QFocusEvent *event)override{QWidget::focusInEvent(event);invalidateGpu();}
    void focusOutEvent(QFocusEvent *event)override{QWidget::focusOutEvent(event);invalidateGpu();}
private:
    void paintTrack(QPainter &painter)const{
        const AlbumTheme theme{TouchSettings::lightTheme(this)};
        painter.setRenderHint(QPainter::Antialiasing);
        const int x=width()/2;
        if(hasFocus()){
            painter.setPen(QPen(theme.accent(),2));
            painter.drawRoundedRect(rect().adjusted(2,2,-3,-3),16,16);
        }
        painter.setPen(QPen(theme.border(),5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        painter.drawLine(x,trackTop(),x,trackBottom());
        const int stride=qMax(1,int(dates.size())/qMax(2,(trackBottom()-trackTop())/34));
        painter.setPen(QPen(theme.muted(),2));
        for(int i=stride;i<dates.size()-1;i+=stride)painter.drawLine(x-6,yFor(i),x+6,yFor(i));
        auto font=painter.font();font.setPixelSize(19);painter.setFont(font);
        painter.drawText(QRect(0,0,width(),trackTop()-20),Qt::AlignCenter,QString::number(dates.first().year()));
        if(dates.first().year()!=dates.last().year())
            painter.drawText(QRect(0,trackBottom()+20,width(),height()-trackBottom()-20),
                             Qt::AlignCenter,QString::number(dates.last().year()));
    }
    void paintThumb(QPainter &painter,bool pressed)const{
        const AlbumTheme theme{TouchSettings::lightTheme(this)};
        const qreal scale=qMin(1.,trackTop()/42.);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(scale,scale);
        painter.setPen(QPen(theme.accent(),1.5));
        painter.setBrush(pressed?theme.selectedPressed():theme.selected());
        painter.drawEllipse(QPointF(),21,21);
        painter.setPen(QPen(theme.accent(),2.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        for(int direction:{-1,1}){
            painter.drawPolyline(QPolygonF({QPointF(-6,4*direction),QPointF(0,10*direction),
                                           QPointF(6,4*direction)}));
        }
    }
    void updateVisual(){
        if(!GpuCompositionLayer::availablePlatform()||!isVisible()||dates.size()<2){update();return;}
        if(!gpu){
            gpu=new GpuCompositionLayer(this,GpuCompositionLayer::Mode::PreparedOpaque);
            gpu->setObjectName("galleryTimelineGpu");
            gpu->onFallback=[this]{update();};
        }
        if(!gpu->usable()){update();return;}
        const auto dpr=devicePixelRatioF();
        if(track.isNull()||track.devicePixelRatio()!=dpr){
            track=GpuCompositionLayer::stationaryBackground(this);
            QPainter painter(&track);
            painter.setFont(font());
            paintTrack(painter);
        }
        auto &thumb=thumbs[dragging?1:0];
        constexpr int radius=24;
        const QSize thumbSize(radius*2,radius*2);
        if(thumb.isNull()||thumb.devicePixelRatio()!=dpr){
            thumb=QImage(thumbSize*dpr,QImage::Format_ARGB32_Premultiplied);
            thumb.setDevicePixelRatio(dpr);
            thumb.fill(Qt::transparent);
            QPainter painter(&thumb);
            painter.translate(radius,radius);
            paintThumb(painter,dragging);
        }
        const QRect target(QPoint(width()/2-radius,yFor(current)-radius),thumbSize);
        if(gpu->presentOpaque(rect(),palette().color(QPalette::Window),{{track,rect()},{thumb,target}}))
            gpuIdle.start(140);
        else update();
    }
protected:
    void keyPressEvent(QKeyEvent *event)override{
        const int key=event->key();
        if(dates.size()<2||(key!=Qt::Key_Up&&key!=Qt::Key_Down)){
            QWidget::keyPressEvent(event);
            return;
        }
        current=qBound(0,current+(key==Qt::Key_Up?-1:1),int(dates.size())-1);
        if(jumped)jumped(current);
        updateVisual();
        event->accept();
    }
    bool event(QEvent *event)override{
        const auto type=event->type();
        if(type==QEvent::TouchBegin||type==QEvent::TouchUpdate||type==QEvent::TouchEnd||type==QEvent::TouchCancel){
            const auto points=static_cast<QTouchEvent *>(event)->touchPoints();
            const int y=points.isEmpty()?0:mapFromGlobal(points.first().screenPos().toPoint()).y();
            if(type==QEvent::TouchCancel||points.size()>1)finish(false);
            else if(type==QEvent::TouchBegin&&!points.isEmpty())begin(y);
            else{
                if(!points.isEmpty())trackAt(y);
                if(type==QEvent::TouchEnd)finish(true);
            }
            event->accept();return true;
        }
        return QWidget::event(event);
    }
    void mousePressEvent(QMouseEvent *event)override{if(event->button()==Qt::LeftButton)begin(event->pos().y());}
    void mouseMoveEvent(QMouseEvent *event)override{trackAt(event->pos().y());}
    void mouseReleaseEvent(QMouseEvent *event)override{
        if(event->button()==Qt::LeftButton){trackAt(event->pos().y());finish(true);}
    }
private:
    QVector<QDate> dates;
    GpuCompositionLayer *gpu=nullptr;
    QTimer gpuIdle;
    QImage track;
    std::array<QImage,2> thumbs;
    bool dragging=false;
    int current=0,previous=0;
    int trackTop()const{return qMin(54,height()/4);}
    int trackBottom()const{return qMax(trackTop()+1,height()-trackTop());}
    int yFor(int index)const{return trackTop()+qRound((trackBottom()-trackTop())*index/qreal(dates.size()-1));}
    void begin(int y){
        if(dates.size()<2)return;
        previous=current;dragging=true;trackAt(y,true);
    }
    void trackAt(int y,bool force=false){
        if(!dragging)return;
        const qreal fraction=qBound(0.,(y-trackTop())/qreal(trackBottom()-trackTop()),1.);
        const int next=qRound(fraction*(dates.size()-1));
        if(!force&&next==current&&gpuIdle.isActive()&&gpu&&gpu->isVisible()){
            gpuIdle.start(140);
            return;
        }
        current=next;
        if(preview)preview(current,yFor(current));
        updateVisual();
    }
    void finish(bool commit){
        if(!dragging)return;
        dragging=false;
        if(preview)preview(-1,0);
        if(commit&&jumped)jumped(current);
        if(!commit)current=previous;
        updateVisual();
    }
};
