#pragma once

#include "album_catalog.h"
#include "album_gl_layer.h"
#include "album_theme.h"
#include "operation_feedback.h"
#include "touch_action.h"
#include "touch_motion.h"
#include <QtWidgets>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

class AlbumPhoto final : public QWidget {
#ifdef PHASEONE_ALBUM_SHARE_FIXTURE
    friend struct AlbumShareFixture;
#endif
public:
    using Decoder=std::function<AlbumCatalog::Image(const AlbumCatalog::Photo &,QSize)>;
    std::function<void(int)> adjacent;
    std::function<void()> back;

    explicit AlbumPhoto(QWidget *parent,Decoder decoder=AlbumCatalog::decode)
        :QWidget(parent),decode(std::move(decoder)){
        setAttribute(Qt::WA_AcceptTouchEvents);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setFocusPolicy(Qt::StrongFocus);
        navigation=new TouchAction("相册",this);
        navigation->setObjectName("albumBack");
        details=new TouchAction("详情",this);
        details->setObjectName("albumDetails");
        details->setToolTip("详情 (I)");
        retry=new TouchAction("照片无法读取 · 重试",this);
        retry->setObjectName("albumRetry");
        // The photo owns the complete touch sequence, even when the first
        // finger lands on chrome. Mouse and keyboard still use QPushButton.
        for(auto *button:{navigation,details,retry})button->setAttribute(Qt::WA_AcceptTouchEvents,false);
        setProperty("albumRenderBackend","raster");
        sheet=new QWidget(this);
        sheet->setObjectName("albumDetailsSheet");
        closeDetails=new TouchAction("关闭",sheet);
        closeDetails->setObjectName("albumDetailsClose");
        closeDetails->setToolTip("关闭 (Esc)");

        title=new QLabel("照片详情",sheet);
        title->setObjectName("albumDetailsTitle");
        title->setMinimumWidth(0);
        auto *heading=new QHBoxLayout;
        heading->setSpacing(8);
        heading->addWidget(title,1);

        auto *layout=new QVBoxLayout(sheet);
        layout->setContentsMargins(20,0,20,20);
        layout->addLayout(heading);
        scroll=new SettingsScroll(sheet,SettingsScroll::Input::Native);
        info=new InfoLabel;
        info->setObjectName("albumPhotoInfo");
        info->setTextFormat(Qt::PlainText);
        info->setAlignment(Qt::AlignTop|Qt::AlignLeft);
        info->setWordWrap(true);
        info->setMinimumWidth(0);
        QSizePolicy infoSize(QSizePolicy::Ignored,QSizePolicy::Preferred);
        infoSize.setHeightForWidth(true);
        info->setSizePolicy(infoSize);
        info->setContentsMargins(0,14,0,14);
        scroll->setWidget(info);
        layout->addWidget(scroll,1);
        layout->addWidget(closeDetails);
        QScroller::grabGesture(scroll->viewport(),QScroller::TouchGesture);

        connect(navigation,&QPushButton::clicked,this,[this]{if(back)back();});
        connect(details,&QPushButton::clicked,this,[this]{showDetails(!sheetTarget);});
        connect(closeDetails,&QPushButton::clicked,this,[this]{showDetails(false);});
        connect(retry,&QPushButton::clicked,this,[this]{retryTarget();});
        slide.setStartValue(0.);
        slide.setEndValue(1.);
        slide.setEasingCurve(QEasingCurve::OutCubic);
        connect(&slide,&QVariantAnimation::valueChanged,this,[this]{refreshVisual();});
        connect(&slide,&QVariantAnimation::finished,this,[this]{
            present(std::exchange(incoming,{}));
            if(targetDisplayed())upgradeThumbnail();
            startDecode();
        });
        for(auto *a:{&sheetMotion,&chromeMotion}){
            a->setEasingCurve(QEasingCurve::OutCubic);
            connect(a,&QVariantAnimation::valueChanged,this,[this,a](const QVariant &v){
                if(a==&sheetMotion)sheetFraction=v.toReal();else chromeFraction=v.toReal();
                placeOverlays(); refreshVisual();
            });
        }
        connect(&sheetMotion,&QVariantAnimation::finished,this,[this]{if(!sheetTarget)sheet->hide();});
        connect(&chromeMotion,&QVariantAnimation::finished,this,[this]{if(!controls){navigation->hide();details->hide();}});
        showControls(false,false);
        sheet->hide();
        retry->hide();
        applyTheme();
        updateInfo();
    }

    void applyTheme(){
        const AlbumTheme theme{TouchSettings::lightTheme(this)};
        const auto chrome=theme.actionStyle("QPushButton",true);
        for(auto *button:{navigation,details,closeDetails})button->setStyleSheet(chrome);
        navigation->setIcon(chromeIcon(Icon::Back,theme));
        details->setIcon(chromeIcon(Icon::Info,theme));
        closeDetails->setStyleSheet(QStringLiteral("QPushButton{background:%1;border:0;border-radius:18px;color:white;font-weight:650;}"
                                                   "QPushButton:pressed{background:%2;}").arg(theme.light?"#0865c4":"#0868cf","#0755a4"));
        retry->setStyleSheet(theme.actionStyle("QPushButton")+
            QString("QPushButton:enabled{color:%1;}").arg(theme.danger().name()));
        sheet->setStyleSheet(QString("QWidget#albumDetailsSheet{background:%1;border:1px solid %2;border-radius:24px;}").arg(theme.panel().name(),theme.light?"#c9d6e6":"#435161"));
        title->setStyleSheet(QString("color:%1;background:transparent;font-weight:650;").arg(theme.ink().name()));
        const auto panel=theme.panel();
        scroll->setStyleSheet(QString("QScrollArea{background:%1;}").arg(panel.name()));
        scroll->viewport()->setStyleSheet(QString("background:%1;").arg(panel.name()));
        scroll->viewport()->setAutoFillBackground(true);
        info->update();
        refreshVisual();
    }

    // direction is attached to this request, not inferred from the frame that
    // happens to be on screen when its worker finishes.
    void open(const AlbumCatalog::Photo &entry,const AlbumCatalog::Image *thumbnail=nullptr,int direction=0){
        ++generation;
        target=entry;
        pending.reset();
        failed.reset();
        retry->hide();
        if(!direction){
            showDetails(false,false);
            showControls(false,false);
            cancelPointer();
            resetZoom();
        }
        if(sliding()){
            // Finish the visible motion before admitting another frame.
            queue(direction);
        }else if(targetDisplayed()){
            upgradeThumbnail();
        }else if(thumbnail&&!thumbnail->pixels.isNull()){
            ready({entry,*thumbnail,true},direction);
        }else{
            queue(direction);
        }
        update();
    }
    void clear(){
        ++generation;
        pending.reset();
        slide.stop();
        target={};
        frame=incoming={};
        cancelPointer();
        resetZoom();
        failed.reset();
        showDetails(false,false);
        showControls(false,false);
        retry->hide();
        updateInfo();
        refreshVisual();
    }
    QString displayedId()const{return frame.entry.id();}
    QString targetId()const{return target.id();}
    QString displayedKey()const{return frame.image.pixels.isNull()?QString():frame.entry.key();}
    QString targetKey()const{return target.id().isEmpty()?QString():target.key();}
    void escape(){
        if(sheet->isVisible())showDetails(false);
        else if(back)back();
    }

protected:
    void resizeEvent(QResizeEvent *)override{
        const qreal dpr=devicePixelRatioF();
        const int hit=qMin(qRound(144/dpr),qMax(1,height()/3));
        const int w=qMin(qRound(224/dpr),width()/2);
        navigation->setGeometry(0,0,w,hit);
        details->setGeometry(width()-w,0,w,hit);
        const int sheetWidth=qMin(520,width()-qMax(36,width()/8));
        sheet->setGeometry(width()-qMax(0,sheetWidth),0,qMax(0,sheetWidth),height());
        placeOverlays();
        closeDetails->setMinimumHeight(height()<850?66:78);
        closeDetails->setMaximumHeight(height()<850?66:78);
        const int retryWidth=qMin(460,width());
        retry->setGeometry((width()-retryWidth)/2,height()-hit,retryWidth,hit);

        const int margin=sheetWidth>=320?20:12;
        sheet->layout()->setContentsMargins(margin,margin,margin,margin);
        const int contentWidth=sheetWidth-2*margin;
        const qreal chromeScale=qMin(1./dpr,qMin(w/116.,hit/54.));
        const int icon=qMax(1,qRound(30*chromeScale));
        for(auto *control:{navigation,details,closeDetails}){
            setTextPixels(control,34*chromeScale);
            control->setIconSize(QSize(icon,icon));
        }
        setTextPixels(title,40*qMin(1./dpr,qMin(contentWidth/168.,hit/54.)));
        setTextPixels(info,33*qMin(1./dpr,contentWidth/320.));
        setTextPixels(retry,29*qMin(1./dpr,qMin(retryWidth/336.,hit/48.)));
        clampOffset();
        refreshVisual();
    }
    void paintEvent(QPaintEvent *)override{
        if(glLayer&&glLayer->isVisible())return;
        QPainter painter(this);
        painter.fillRect(rect(),Qt::black);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        for(const auto &photo:visualFrames()){
            if(photo.pixels.isNull())continue;
            painter.setClipRect(photo.clip);
            painter.drawImage(photo.destination,photo.pixels);
        }
        painter.setClipping(false);
        if(frame.image.pixels.isNull()&&!target.id().isEmpty()&&!failed){
            painter.setPen(Qt::white);
            painter.drawText(rect(),Qt::AlignCenter,"正在读取照片…");
        }
        paintChrome(painter);
    }
    void paintChrome(QPainter &painter)const{
        if(chromeFraction>0){
            auto shade=AlbumTheme{TouchSettings::lightTheme(this)}.panel();
            QLinearGradient scrim(0,0,0,navigation->height()+12);
            shade.setAlpha(qRound(245*chromeFraction));scrim.setColorAt(0,shade);
            shade.setAlpha(qRound(225*chromeFraction));scrim.setColorAt(.58,shade);
            shade.setAlpha(0);scrim.setColorAt(1,shade);
            painter.fillRect(QRect(0,0,width(),navigation->height()+12),scrim);
        }
        if(sheetFraction>0)painter.fillRect(rect(),QColor(0,0,0,qRound(76*sheetFraction)));
    }
    bool event(QEvent *event)override{
        const auto type=event->type();
        if(type!=QEvent::TouchBegin&&type!=QEvent::TouchUpdate&&
           type!=QEvent::TouchEnd&&type!=QEvent::TouchCancel)return QWidget::event(event);
        event->accept();
        touchStamp.start();
        if(type==QEvent::TouchCancel){cancelPointer();return true;}
        const auto *touchEvent=static_cast<QTouchEvent *>(event);
        const auto origin=mapToGlobal(QPoint());
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
        const auto &points=touchEvent->points();
        const auto local=[origin](const QEventPoint &point){return point.globalPosition()-origin;};
        constexpr auto released=QEventPoint::Released;
#else
        const auto &points=touchEvent->touchPoints();
        const auto local=[origin](const QTouchEvent::TouchPoint &point){return point.screenPos()-origin;};
        constexpr auto released=Qt::TouchPointReleased;
#endif
        if(type==QEvent::TouchBegin){
            cancelPointer(false);
            touching=!points.isEmpty();
            if(touching)begin(local(points.first()),true);
        }
        if(!touching)return true;
        if(points.size()>1){
            if(!pinched){
                pinched=true;
                disarmButton();
                lastTap.invalidate();
            }
            pointer=Pointer::Ignored;
        }
        int active=0,remainingId=-1;
        QPointF positions[2];
        QPointF position=points.isEmpty()?last:local(points.first());
        for(const auto &point:points){
            if(point.state()==released)continue;
            position=local(point);
            remainingId=point.id();
            if(active<2)positions[active]=position;
            ++active;
        }
        if(type==QEvent::TouchEnd){
            touching=false;
            if(pinched){
                cancelPointer();
                requestZoomDetail();
            }else if(!points.isEmpty())end(position);
            else cancelPointer();
        }else if(pinched){
            if(active==2&&!sheet->isVisible()&&!sliding()&&!frame.image.pixels.isNull()){
                if(points.size()!=2)pinchSpan=0;
                const auto center=(positions[0]+positions[1])/2;
                const qreal span=QLineF(positions[0],positions[1]).length();
                if(span>=2){
                    const auto next=pinchSpan>0?pinchZoom*span/pinchSpan:zoom;
                    if(pinchSpan>0)zoomAt(next,pinchCenter,center);
                    if(pinchSpan==0||next<1.||next>maxZoom){
                        pinchSpan=span;
                        pinchZoom=zoom;
                    }
                    pinchCenter=center;
                }else pinchSpan=0;
            }else if(active==1&&pinchSpan==0&&panId==remainingId&&zoom>1&&!sheet->isVisible()&&!sliding()){
                pan(position-last);
            }
            if(active!=2)pinchSpan=0;
            panId=active==1?remainingId:-1;
            last=position;
        }else if(type==QEvent::TouchUpdate&&active==1){
            movePointer(position);
        }
        return true;
    }
    void mousePressEvent(QMouseEvent *event)override{
        if(event->button()!=Qt::LeftButton||touching||
           (event->source()!=Qt::MouseEventNotSynthesized&&touchStamp.isValid()&&touchStamp.elapsed()<800))return;
        mouseDown=true;
        begin(event->pos(),false);
    }
    void mouseMoveEvent(QMouseEvent *event)override{if(mouseDown)movePointer(event->pos());}
    void mouseReleaseEvent(QMouseEvent *event)override{
        if(event->button()!=Qt::LeftButton||!mouseDown)return;
        mouseDown=false;
        end(event->pos());
    }
    void keyPressEvent(QKeyEvent *event)override{
        switch(event->key()){
        case Qt::Key_Left:
        case Qt::Key_Right:{
            const int direction=event->key()==Qt::Key_Right?1:-1;
            if(event->modifiers()==Qt::NoModifier&&adjacent)adjacent(direction);
            break;
        }
        case Qt::Key_Space:tap();break;
        case Qt::Key_I:showDetails(!sheetTarget);break;
        case Qt::Key_Escape:escape();break;
        case Qt::Key_R:retryTarget();break;
        default:QWidget::keyPressEvent(event);return;
        }
        event->accept();
    }

private:
    class InfoLabel final : public QLabel {
    public:
        int heightForWidth(int width)const override{
            const auto margins=contentsMargins();
            const int textWidth=qMax(1,width-margins.left()-margins.right());
            return int(std::ceil(layoutText(textWidth)))+margins.top()+margins.bottom();
        }
    protected:
        void paintEvent(QPaintEvent *)override{
            QPainter painter(this);
            const AlbumTheme theme{TouchSettings::lightTheme(this)};
            painter.fillRect(rect(),theme.panel());
            painter.setPen(theme.ink());
            painter.translate(contentsRect().topLeft());
            layoutText(qMax(1,contentsRect().width()),&painter);
        }
    private:
        qreal layoutText(int width,QPainter *painter=nullptr)const{
            QTextOption options;
            options.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            const AlbumTheme theme{TouchSettings::lightTheme(this)};
            const QColor card(theme.light?"#edf2f7":"#303a47"),rule(theme.light?"#c9d6e6":"#435161");
            const int spacing=5;
            qreal y=0;
            const auto paragraphs=text().split('\n');
            auto render=[&](const QString &value,const QFont &f,int available,qreal x,qreal top,bool right,bool draw){
                QTextLayout layout(value,f,this);layout.setTextOption(options);layout.beginLayout();
                qreal h=0;
                for(auto line=layout.createLine();line.isValid();line=layout.createLine()){
                    line.setLineWidth(qMax(1,available));
                    line.setPosition(QPointF(x+(right?qMax(qreal(0),available-line.naturalTextWidth()):0),top+h));
                    h+=line.height()+spacing;
                }
                layout.endLayout();if(draw)layout.draw(painter,QPointF());return h;
            };
            for(int i=0;i<paragraphs.size();++i){
                const auto &paragraph=paragraphs.at(i);
                if(paragraph.isEmpty()){y+=spacing;continue;}
                const int boundary=i>=3?paragraph.indexOf("  "):-1;
                auto f=font();
                if(i==0){f.setPixelSize(qMax(24,font().pixelSize()+8));f.setWeight(QFont::DemiBold);}
                if(boundary<0){
                    if(painter)painter->setPen(theme.ink());
                    y+=render(paragraph,f,width,0,y,false,painter!=nullptr);
                    continue;
                }
                const QString label=paragraph.left(boundary),value=paragraph.mid(boundary+2);
                const int inset=13,labelWidth=qMax(62,(width-3*inset)*38/100);
                const int valueWidth=qMax(1,width-labelWidth-3*inset);
                auto strong=f;strong.setWeight(QFont::DemiBold);
                const qreal h=qMax(render(label,f,labelWidth,0,0,false,false),render(value,strong,valueWidth,0,0,true,false))+16;
                if(painter){
                    painter->fillRect(QRectF(0,y,width,h),card);
                    painter->setPen(rule);painter->drawLine(QPointF(inset,y+h-1),QPointF(width-inset,y+h-1));
                    painter->setPen(theme.ink());
                    render(label,f,labelWidth,inset,y+8,false,true);
                    render(value,strong,valueWidth,labelWidth+2*inset,y+8,true,true);
                }
                y+=h;
            }
            return y;
        }
    };

    static void setTextPixels(QWidget *widget,qreal pixels){
        auto font=widget->font();
        font.setPixelSize(qMax(1,qRound(pixels)));
        widget->setFont(font);
    }

    enum class Icon {Back,Info,Close};
    enum class Pointer {Idle,Tap,Pan,Horizontal,Ignored};
    struct Frame {
        AlbumCatalog::Photo entry;
        AlbumCatalog::Image image;
        bool thumbnail=false;
    };
    struct Request {
        AlbumCatalog::Photo entry;
        QSize limit;
        quint64 generation;
        int direction;
        bool upgrade;
        bool detail=false;
    };
    Decoder decode;
    AlbumCatalog::Photo target;
    Frame frame,incoming;
    std::optional<Request> pending,failed;
    QVariantAnimation slide,sheetMotion,chromeMotion;
    qreal sheetFraction=0,chromeFraction=0;
    bool sheetTarget=false;
    quint64 generation=0;
    int workers=0,slideDirection=0;
    bool controls=false,mouseDown=false,touching=false;
    bool pinched=false,detailRequested=false,controlsBeforeTap=false;
    static constexpr qreal maxZoom=8.;
    Pointer pointer=Pointer::Idle;
    qreal zoom=1,pinchSpan=0,pinchZoom=1;
    QPointF press,last,offset,pinchCenter,tapPosition;
    QElapsedTimer touchStamp,lastTap;
    int panId=-1;
    QPushButton *touchButton=nullptr;
    AlbumGlLayer *glLayer=nullptr;
    QPushButton *navigation,*details,*closeDetails,*retry;
    QWidget *sheet;
    QScrollArea *scroll;
    QLabel *title,*info;

    static QIcon chromeIcon(Icon icon,const AlbumTheme &theme){
        QIcon result;
        result.addPixmap(chromePixmap(icon,theme.ink()),QIcon::Normal);
        result.addPixmap(chromePixmap(icon,theme.disabled()),QIcon::Disabled);
        return result;
    }
    static QPixmap chromePixmap(Icon icon,const QColor &ink){
        QPixmap pixels(60,60);
        pixels.setDevicePixelRatio(2);
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(ink,2.4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        if(icon==Icon::Back){
            painter.drawPolyline(QPolygonF({{18,6},{9,15},{18,24}}));
        }else if(icon==Icon::Info){
            painter.drawEllipse(QPointF(15,15),11,11);
            painter.drawPoint(QPointF(15,10));
            painter.drawLine(QPointF(15,14),QPointF(15,21));
        }else{
            painter.drawLine(8,8,22,22);
            painter.drawLine(22,8,8,22);
        }
        painter.end();
        return pixels;
    }
    bool sliding()const{return !incoming.image.pixels.isNull();}
    bool targetDisplayed()const{return !frame.image.pixels.isNull()&&frame.entry.key()==target.key();}
    QSize viewportPixels()const{return (size()*devicePixelRatioF()).expandedTo(QSize(1,1));}
    void queue(int direction,bool upgrade=false){
        pending=Request{target,viewportPixels(),generation,direction,upgrade};
        startDecode();
    }
    void upgradeThumbnail(){
        if(!frame.thumbnail)return;
        const auto expected=AlbumCatalog::scaledSize(frame.image.sourceSize,viewportPixels());
        if(frame.image.pixels.width()<expected.width()||frame.image.pixels.height()<expected.height())
            queue(0,true);
        else frame.thumbnail=false;
    }
    void startDecode(){
        if(!pending||sliding()||workers>=2)return;
        const auto job=*pending;
        pending.reset();
        if(!job.upgrade&&targetDisplayed()){
            upgradeThumbnail();
            return;
        }
        ++workers;
        auto result=std::make_shared<AlbumCatalog::Image>();
        auto *worker=QThread::create([job,result,decoder=decode]{*result=decoder(job.entry,job.limit);});
        connect(worker,&QThread::finished,this,[this,job,result]{
            --workers;
            if(job.generation==generation){
                if(job.upgrade){
                    const auto expected=AlbumCatalog::scaledSize(result->sourceSize,job.limit);
                    if(targetDisplayed()&&!result->pixels.isNull()&&result->pixels.size()==expected&&
                       (frame.image.embedded||(!result->embedded&&result->sourceSize==frame.image.sourceSize))){
                        present({job.entry,std::move(*result)});
                        if(!job.detail)requestZoomDetail();
                    }else if(!job.detail)showRetry(job);
                }else if(!result->pixels.isNull()){
                    ready({job.entry,std::move(*result)},job.direction);
                }else{
                    showRetry(job);
                }
            }
            // Drop stale worker pixels before dispatching another job.
            *result={};
            startDecode();
        });
        connect(worker,&QThread::finished,worker,&QObject::deleteLater);
        worker->start();
    }
    void ready(Frame next,int direction){
        if(!frame.image.pixels.isNull()&&direction){
            cancelPointer();
            incoming=std::move(next);
            slideDirection=direction<0?-1:1;
            slide.setDuration(TouchMotion::duration(230,70));
            slide.start();
            refreshVisual();
        }else{
            present(std::move(next));
            upgradeThumbnail();
        }
    }
    void present(Frame next){
        const bool changed=displayedKey()!=next.entry.key();
        frame=std::move(next);
        retry->hide();
        updateInfo();
        if(changed){
            resetZoom();
            detailRequested=false;
            scroll->verticalScrollBar()->setValue(0);
        }
        refreshVisual();
    }
    void showRetry(const Request &job){
        failed=job;
        retry->setText(job.upgrade?"清晰预览加载失败 · 重试":"照片无法读取 · 重试");
        retry->show();
        if(!sheet->isVisible())retry->raise();
        refreshVisual();
    }
    void retryTarget(){
        if(!failed)return;
        const auto job=*failed;
        failed.reset();
        retry->hide();
        queue(job.direction,job.upgrade);
    }
    void updateInfo(){
        const auto &image=frame.image;
        details->setEnabled(!image.pixels.isNull());
        if(image.pixels.isNull()){info->clear();return;}
        const auto &path=image.embedded?frame.entry.raw:frame.entry.jpeg;
        const auto dimensions=QString("%1 × %2").arg(image.sourceSize.width()).arg(image.sourceSize.height());
        QStringList lines{QFileInfo(path).fileName(), image.embedded?"内嵌预览："+dimensions:dimensions,QString()};
        if(image.embedded){
            lines<<"图像来源：IIQ 内嵌预览"<<"无 JPEG EXIF";
        }else{
            lines<<"图像来源：JPEG";
            if(!image.exif.present)lines<<"无 JPEG EXIF";
            else if(!image.exif.readable)lines<<"JPEG EXIF 无法读取";
            else if(image.exif.fields.isEmpty())lines<<"JPEG EXIF 无可显示字段";
            else {
                lines<<"元数据来源：JPEG EXIF";
                auto metadata=image.exif.fields;
                const auto hasTag=[&](const QString &label){
                    return std::any_of(metadata.cbegin(),metadata.cend(),[&](const QString &row){return row.startsWith(label+"  ");});
                };
                if(!hasTag("拍摄时间"))metadata<<"拍摄时间  没有记录";
                lines<<metadata;
            }
        }
        info->setText(lines.join('\n'));
    }
    void placeOverlays(){
        sheet->move(width()-qRound(sheet->width()*sheetFraction),0);
        const int y=qRound((chromeFraction-1)*qMin(14,navigation->height()/4));
        navigation->move(0,y);details->move(width()-details->width(),y);
    }
    bool animateOverlay(QVariantAnimation &motion,qreal at,bool show,bool animate){
        motion.stop();
        if(!animate||!isVisible()||frame.image.pixels.isNull()||qFuzzyIsNull(at-int(show)))return false;
        {
            QSignalBlocker quiet(&motion);
            motion.setDuration(qMax(35,qRound(TouchMotion::duration(125,68)*qAbs(qreal(show)-at))));
            motion.setStartValue(at);
            motion.setEndValue(qreal(show));
            motion.setCurrentTime(0);
        }
        motion.start();
        return true;
    }
    void showDetails(bool show,bool animate=true){
        const bool next=show&&!frame.image.pixels.isNull();
        if(animate&&sheetTarget==next&&sheetMotion.state()==QAbstractAnimation::Running)return;
        sheetTarget=next;
        if(next){sheet->show();sheet->raise();}
        if(!animateOverlay(sheetMotion,sheetFraction,next,animate)){
            sheetFraction=next;sheet->setVisible(next);placeOverlays();
        }
        setFocus();refreshVisual();
    }
    void showControls(bool show,bool animate=true){
        if(animate&&controls==show&&chromeMotion.state()==QAbstractAnimation::Running)return;
        if(!show&&(navigation->hasFocus()||details->hasFocus()))setFocus();
        controls=show;
        if(show){navigation->show();details->show();}
        if(!animateOverlay(chromeMotion,chromeFraction,show,animate)){
            chromeFraction=show;navigation->setVisible(show);details->setVisible(show);placeOverlays();
        }
        refreshVisual();
    }
    QSizeF fitted(const Frame &photo)const{
        return QSizeF(photo.image.sourceSize.isEmpty()?photo.image.pixels.size():photo.image.sourceSize)
            .scaled(size(),Qt::KeepAspectRatio);
    }
    AlbumGlLayer::Frame visualFrame(const Frame &photo,qreal x,qreal scale,QPointF pan)const{
        if(photo.image.pixels.isNull())return {};
        const auto dimensions=fitted(photo)*scale;
        QRectF destination(QPointF(),dimensions);
        destination.moveCenter(QRectF(rect()).center()+QPointF(x,0)+pan);
        return {photo.image.pixels,destination,QRectF(rect()).translated(x,0)};
    }
    AlbumGlLayer::Frames visualFrames()const{
        if(!sliding())return {visualFrame(frame,0,zoom,offset),{}};
        const qreal dpr=devicePixelRatioF();
        const qreal shift=-slideDirection*std::round(width()*dpr*slide.currentValue().toReal())/dpr;
        return {visualFrame(frame,shift,zoom,offset),visualFrame(incoming,shift+slideDirection*width(),1,{})};
    }
    void refreshVisual(){
        if(!isVisible()||frame.image.pixels.isNull()){
            if(glLayer&&!glLayer->isHidden())glLayer->clear();
        }else if(glLayer||GpuCompositionLayer::availablePlatform()){
            if(!glLayer)glLayer=new AlbumGlLayer(this,[this](QPainter &p){paintChrome(p);});
            if(glLayer->isVisible()){
                glLayer->setGeometry(rect());
                glLayer->draw(visualFrames());
            }else glLayer->start(rect(),visualFrames());
        }
        update();
    }
    void resetZoom(){
        zoom=1;
        offset={};
        lastTap.invalidate();
    }
    void clampOffset(){
        if(frame.image.pixels.isNull())return;
        const auto scaled=fitted(frame)*zoom;
        const auto x=qMax(0.,(scaled.width()-width())/2);
        const auto y=qMax(0.,(scaled.height()-height())/2);
        offset={qBound(-x,offset.x(),x),qBound(-y,offset.y(),y)};
    }
    void pan(QPointF delta){
        offset+=delta;
        clampOffset();
        refreshVisual();
    }
    void zoomAt(qreal next,QPointF previous,QPointF anchor){
        const auto center=QRectF(rect()).center();
        const auto bounded=next<1.015?1.:qMin(maxZoom,next);
        offset=anchor-center-(previous-center-offset)*(bounded/zoom);
        zoom=bounded;
        clampOffset();
        refreshVisual();
    }
    void requestZoomDetail(){
        if(zoom<=1||detailRequested||frame.thumbnail||!targetDisplayed()||pending)return;
        detailRequested=true;
        const auto limit=(viewportPixels()*2).boundedTo({2560,2560});
        const auto expected=AlbumCatalog::scaledSize(frame.image.sourceSize,limit);
        if(expected.width()<=frame.image.pixels.width()&&expected.height()<=frame.image.pixels.height())return;
        pending=Request{target,limit,generation,0,true,true};
        startDecode();
    }
    void tap(){
        if(sheet->isVisible())showDetails(false);
        else showControls(!controls);
    }
    void disarmButton(){
        if(touchButton)touchButton->setDown(false);
        touchButton=nullptr;
    }
    void cancelPointer(bool clearTap=true){
        disarmButton();
        pointer=Pointer::Idle;
        mouseDown=touching=pinched=false;
        pinchSpan=0;
        panId=-1;
        if(clearTap)lastTap.invalidate();
    }
    void begin(QPointF point,bool touchInput){
        press=last=point;
        pointer=sliding()?Pointer::Ignored:Pointer::Tap;
        if(!touchInput||sheet->isVisible())return;
        for(auto *button:{navigation,details,retry}){
            if(button->isVisible()&&button->geometry().contains(point.toPoint())){
                pointer=Pointer::Ignored;
                lastTap.invalidate();
                if(button->isEnabled()){touchButton=button;button->setDown(true);}
                break;
            }
        }
    }
    void movePointer(QPointF point){
        const auto delta=point-press;
        if(touchButton&&(delta.manhattanLength()>QApplication::startDragDistance()*2||
                         !touchButton->geometry().contains(point.toPoint())))disarmButton();
        if(pointer==Pointer::Tap&&delta.manhattanLength()>QApplication::startDragDistance()){
            lastTap.invalidate();
            if(sheet->isVisible())pointer=Pointer::Ignored;
            else if(zoom>1)pointer=Pointer::Pan;
            else pointer=qAbs(delta.x())>qAbs(delta.y())?Pointer::Horizontal:Pointer::Ignored;
        }
        if(pointer==Pointer::Pan)pan(point-last);
        last=point;
    }
    void end(QPointF point){
        movePointer(point);
        const auto gesture=pointer;
        pointer=Pointer::Idle;
        if(touchButton){
            auto *button=touchButton;
            disarmButton();
            if(button->isVisible()&&button->isEnabled())button->click();
        }else if(gesture==Pointer::Tap){
            if(zoom>1&&!sheet->isVisible()){
                resetZoom();
                refreshVisual();
            }else if(!sheet->isVisible()&&!frame.image.pixels.isNull()&&
                     !navigation->geometry().contains(point.toPoint())&&!details->geometry().contains(point.toPoint())){
                if(lastTap.isValid()&&lastTap.elapsed()<=QApplication::doubleClickInterval()&&
                   (tapPosition-point).manhattanLength()<=QApplication::startDragDistance()*2){
                    lastTap.invalidate();
                    showControls(controlsBeforeTap);
                    zoomAt(2.5,point,point);
                    requestZoomDetail();
                }else{
                    controlsBeforeTap=controls;
                    tapPosition=point;
                    lastTap.start();
                    tap();
                }
            }else{
                lastTap.invalidate();
                tap();
            }
        }
        else if(gesture==Pointer::Horizontal&&qAbs(point.x()-press.x())*devicePixelRatioF()>=64&&adjacent)
            adjacent(point.x()<press.x()?1:-1);
    }
};
