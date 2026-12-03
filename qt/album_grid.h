#pragma once

#include "album_catalog.h"
#include "operation_feedback.h"
#include <QAbstractListModel>
#include <QListView>
#include <QStyledItemDelegate>

class AlbumGridModel final : public QAbstractListModel {
public:
    struct Month {QDate date;int row;};
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex &parent={})const override{return parent.isValid()?0:gridSlots.size();}
    int photoCount()const{return photos.size();}
    const QVector<Month> &months()const{return sectionMonths;}
    const AlbumCatalog::Photo *photo(int row)const{
        if(row<0||row>=gridSlots.size()||gridSlots[row]<0)return nullptr;
        return &photos.at(gridSlots[row]);
    }
    int neighbor(int row,int delta)const{
        if(!photo(row))return -1;
        return rowsForPhotos.value(gridSlots[row]+delta,-1);
    }
    int monthIndex(int row)const{
        const auto after=std::upper_bound(sectionMonths.cbegin(),sectionMonths.cend(),row,
            [](int position,const Month &month){return position<month.row;});
        return int(after-sectionMonths.cbegin())-1;
    }
    QVariant data(const QModelIndex &index,int role)const override{
        const auto *entry=photo(index.row());
        if(!entry)return {};
        if(role==Qt::DisplayRole||role==Qt::AccessibleTextRole)return entry->displayName();
        if(role==Qt::UserRole)return entry->displayPath();
        if(role==Qt::UserRole+1)return entry->selection();
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex &index)const override{
        return photo(index.row())?QAbstractListModel::flags(index):Qt::NoItemFlags;
    }
    void setPhotos(QList<AlbumCatalog::Photo> entries){
        beginResetModel();
        photos=std::move(entries);
        layoutSlots();
        endResetModel();
    }
    void setColumns(int count){
        if(columns==count)return;
        beginResetModel();
        columns=count;
        layoutSlots();
        endResetModel();
    }
private:
    int columns=4;
    QList<AlbumCatalog::Photo> photos;
    QVector<int> gridSlots,rowsForPhotos;
    QVector<Month> sectionMonths;
    void finishRow(){
        while(gridSlots.size()%columns)gridSlots.append(-1);
    }
    void layoutSlots(){
        gridSlots.clear();rowsForPhotos.clear();sectionMonths.clear();
        gridSlots.reserve(photos.size());rowsForPhotos.reserve(photos.size());
        for(int i=0;i<photos.size();++i){
            const auto day=photos.at(i).date.date();
            const QDate month(day.year(),day.month(),1);
            if(sectionMonths.isEmpty()||sectionMonths.back().date!=month){
                finishRow();
                sectionMonths.append({month,int(gridSlots.size())});
            }
            rowsForPhotos.append(gridSlots.size());
            gridSlots.append(i);
        }
        // Provide enough scroll range to position even a single-row oldest
        // month at the top of the two-row viewport.
        if(sectionMonths.size()>1&&gridSlots.size()-sectionMonths.back().row<=columns){
            finishRow();
            for(int i=0;i<columns;++i)gridSlots.append(-1);
        }
    }
};

class AlbumTile final : public QStyledItemDelegate {
public:
    using Pixmap=std::function<const QPixmap *(const QString &)>;
    using Selection=std::function<std::pair<bool,bool>(const QString &)>;
    AlbumTile(QListView *view,Pixmap pixmap,Selection selection)
        :QStyledItemDelegate(view),view(view),pixmap(std::move(pixmap)),selection(std::move(selection)){}
    QSize sizeHint(const QStyleOptionViewItem &,const QModelIndex &)const override{return view->gridSize();}
    void paint(QPainter *painter,const QStyleOptionViewItem &option,const QModelIndex &index)const override{
        const auto path=index.data(Qt::UserRole).toString();
        if(path.isEmpty())return;
        const QRectF cell=option.rect.adjusted(4,4,-4,-4);
        if(cell.isEmpty())return;
        const auto [selecting,checked]=selection(path);
        const auto *image=pixmap(path);
        const bool loaded=image&&!image->isNull();
        const auto size=loaded?QSizeF(image->size()).scaled(cell.size(),Qt::KeepAspectRatio):
                               QSizeF(4,3).scaled(cell.size(),Qt::KeepAspectRatio);
        QRectF frame(QPointF(),size);
        frame.moveCenter(cell.center());
        QPainterPath mask;mask.addRoundedRect(frame,13,13);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        painter->setClipPath(mask);
        if(loaded)painter->drawPixmap(frame,*image,QRectF(image->rect()));
        else painter->fillRect(frame,TouchSettings::lightTheme(view)?QColor("#e0e5ed"):QColor("#22272e"));
        const QRectF caption(frame.left(),frame.bottom()-qMin(46.,frame.height()),frame.width(),qMin(46.,frame.height()));
        QLinearGradient shade(caption.topLeft(),caption.bottomLeft());
        shade.setColorAt(0,QColor(0,0,0,0));shade.setColorAt(1,QColor(0,0,0,210));
        painter->fillRect(caption,shade);
        painter->setPen(Qt::white);
        auto font=painter->font();font.setPixelSize(qBound(14,int(frame.width()/17),22));painter->setFont(font);
        const auto name=QFontMetrics(font).elidedText(index.data().toString(),Qt::ElideMiddle,int(frame.width())-24);
        painter->drawText(caption.adjusted(12,2,-12,-5),Qt::AlignHCenter|Qt::AlignBottom,name);
        painter->setClipping(false);
        if(checked){painter->setPen(QPen(QColor("#168dff"),4));painter->drawPath(mask);}
        if(selecting){
            const QPointF center=frame.topRight()+QPointF(-27,27);
            painter->setPen(QPen(Qt::white,2));
            painter->setBrush(checked?QColor("#007aff"):QColor(12,18,27,155));
            painter->drawEllipse(center,16,16);
            if(checked){
                painter->setPen(QPen(Qt::white,2.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
                painter->drawPolyline(QPolygonF({center+QPointF(-6,0),center+QPointF(-2,4),center+QPointF(8,-5)}));
            }
        }
        painter->restore();
    }
private:
    QListView *view;
    Pixmap pixmap;
    Selection selection;
};

class AlbumTimeline final : public QWidget {
public:
    std::function<void(int,int)> preview;
    std::function<void(int)> jumped;
    explicit AlbumTimeline(QWidget *parent=nullptr):QWidget(parent){
        setObjectName("galleryTimeline");
        setAccessibleName("按年月跳转");
        setAttribute(Qt::WA_AcceptTouchEvents);
        setFixedWidth(84);
        hide();
    }
    void setMonths(const QVector<AlbumGridModel::Month> &months){
        dates.clear();
        for(const auto &month:months)dates.append(month.date);
        dragging=false;current=0;
        setVisible(dates.size()>1);
        update();
    }
    void reflect(int month){
        if(dragging||current==month||month<0||month>=dates.size())return;
        current=month;update();
    }
protected:
    void paintEvent(QPaintEvent *)override{
        if(dates.size()<2)return;
        const bool light=TouchSettings::lightTheme(this);
        QPainter painter(this);painter.setRenderHint(QPainter::Antialiasing);
        const int x=width()/2;
        painter.setPen(QPen(light?QColor("#c2cbd7"):QColor("#363e49"),5,Qt::SolidLine,Qt::RoundCap));
        painter.drawLine(x,trackTop(),x,trackBottom());
        const auto ink=light?QColor("#465569"):QColor("#dce3eb");
        const int stride=qMax(1,int(dates.size())/qMax(2,(trackBottom()-trackTop())/34));
        painter.setPen(QPen(ink,2));
        for(int i=stride;i<dates.size()-1;i+=stride)painter.drawLine(x-6,yFor(i),x+6,yFor(i));
        auto font=painter.font();font.setPixelSize(19);painter.setFont(font);
        painter.drawText(QRect(0,0,width(),trackTop()-20),Qt::AlignCenter,QString::number(dates.first().year()));
        if(dates.first().year()!=dates.last().year())
            painter.drawText(QRect(0,trackBottom()+20,width(),height()-trackBottom()-20),
                             Qt::AlignCenter,QString::number(dates.last().year()));
        const QPointF center(x,yFor(current));
        painter.setPen(Qt::NoPen);painter.setBrush(dragging?QColor("#1494ff"):QColor("#0879e8"));
        painter.drawEllipse(center,21,21);
        painter.setPen(QPen(Qt::white,2.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        for(int direction:{-1,1}){
            painter.drawPolyline(QPolygonF({center+QPointF(-6,4*direction),center+QPointF(0,10*direction),
                                          center+QPointF(6,4*direction)}));
        }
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
    bool dragging=false;
    int current=0,previous=0;
    int trackTop()const{return qMin(54,height()/4);}
    int trackBottom()const{return qMax(trackTop()+1,height()-trackTop());}
    int yFor(int index)const{return trackTop()+qRound((trackBottom()-trackTop())*index/qreal(dates.size()-1));}
    void begin(int y){
        if(dates.size()<2)return;
        previous=current;dragging=true;trackAt(y);
    }
    void trackAt(int y){
        if(!dragging)return;
        const qreal fraction=qBound(0.,(y-trackTop())/qreal(trackBottom()-trackTop()),1.);
        current=qRound(fraction*(dates.size()-1));
        if(preview)preview(current,yFor(current));
        update();
    }
    void finish(bool commit){
        if(!dragging)return;
        dragging=false;
        if(preview)preview(-1,0);
        if(commit&&jumped)jumped(current);
        if(!commit)current=previous;
        update();
    }
};
