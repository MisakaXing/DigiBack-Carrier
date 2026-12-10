#pragma once
#include "settings_transition.h"
#include "touch_action.h"
#include <QtWidgets>

// Shared row and section styles for the touch settings pane.
namespace TouchSettings {
inline void sizeAction(QPushButton *button, int height=108) {
    button->setMinimumHeight(qMax(height,button->minimumHeight()));
    button->setProperty("touchSettingsAction",true);
}

class TouchKeyboardDock final : public QWidget {
    enum class Layer { Letters, Uppercase, Numbers, Symbols };
    QPointer<QDialog> dialog;
    QPointer<QScrollArea> scroll;
    QList<QPointer<QLineEdit>> editors;
    QPointer<QLineEdit> active;
    QList<QPushButton*> keys;
    QPushButton *layerButton=nullptr,*pageButton=nullptr,*shift=nullptr,*erase=nullptr,
        *space=nullptr,*dot=nullptr,*slash=nullptr,*next=nullptr;
    QHBoxLayout *keyRows[3]={};
    QHBoxLayout *tools=nullptr;
    Layer layer=Layer::Letters;
    bool movingFocus=false, numeric=false;

    // The native dialog and the field viewport never resize during a frame.
    // Only this non-native child moves; the dock clips its keys automatically.
    QWidget *surface=nullptr;
    QVariantAnimation slide;
    qreal reveal=1;
    bool slideEnabled=true,closing=false;
    // Only rasterize keycaps, never the surrounding form or entered credentials.
    QLabel *motionKeys=nullptr;
    void finishSlide(){
        if(motionKeys){motionKeys->hide();motionKeys->clear();}
        if(closing){hide();if(visibilityDriver)visibilityDriver(false);}
        // Show real buttons only after the closing dock is no longer visible.
        surface->show();
    }
    std::function<void(bool)> visibilityDriver;
    void placeSurface(){
        if(!surface)return;
        if(surface->geometry()!=rect())surface->setGeometry(rect());
        if(motionKeys&&motionKeys->isVisible()){
            motionKeys->move(0,qRound((1-reveal)*height()));
        }
    }
    void animateTo(qreal end){
        slide.stop();
        if(!slideEnabled||qAbs(reveal-end)<0.001){
            reveal=end;placeSurface();finishSlide();return;
        }
        if(motionKeys->isHidden()){
            surface->setGeometry(rect());
            if(surface->layout())surface->layout()->activate();
            const auto pixels=surface->grab();
            if(pixels.isNull()){reveal=end;finishSlide();return;}
            motionKeys->setPixmap(pixels);motionKeys->resize(size());
            motionKeys->move(0,qRound((1-reveal)*height()));
            motionKeys->show();motionKeys->raise();surface->hide();
        }
        const qreal start=reveal;
        QSignalBlocker configuring(&slide);
        slide.setStartValue(start);slide.setEndValue(end);
        slide.setDuration(qMax(1,qRound((TouchMotion::reduced()?(end>0?90:75):(end>0?135:115))*qAbs(end-start))));
        slide.setEasingCurve(QEasingCurve::InOutQuad);
        slide.setCurrentTime(0);configuring.unblock();slide.start();
    }
    bool usable(QLineEdit *editor) const {
        return editor&&editor->isEnabled()&&!editor->isReadOnly()&&editor->isVisibleTo(dialog);
    }
    bool visibilityQueued=false;
    void keepVisible(){
        if(visibilityQueued)return;
        visibilityQueued=true;
        // Let the layout reserve dock space before locating the editor.
        QTimer::singleShot(0,this,[this]{
            visibilityQueued=false;
            if(!isVisible()||!scroll||!usable(active)||!scroll->widget())return;
            auto *viewport=scroll->viewport();
            auto *bar=scroll->verticalScrollBar();
            const int top=active->mapTo(scroll->widget(),QPoint()).y()-bar->value();
            const int bottom=top+active->height();
            const int margin=qMin(10,qMax(0,(viewport->height()-active->height())/2));
            if(top<margin)bar->setValue(bar->value()+top-margin);
            else if(bottom>viewport->height()-margin)
                bar->setValue(bar->value()+bottom-(viewport->height()-margin));
        });
    }
    void repaintKeys(){
        tools->removeWidget(erase);
        for(auto *row:keyRows)while(auto *item=row->takeAt(0))delete item;
        // Every letter row is explicitly bounded; numbers never flow into it.
        const QString digits="1234567890";
        const bool letters=!numeric&&(layer==Layer::Letters||layer==Layer::Uppercase);
        const bool upper=layer==Layer::Uppercase;
        const QStringList rows=numeric?QStringList{digits}:
            letters?(upper?QStringList{"QWERTYUIOP","ASDFGHJKL","ZXCVBNM"}:
                           QStringList{"qwertyuiop","asdfghjkl","zxcvbnm"}):
            layer==Layer::Numbers?QStringList{digits,"@#$%&-+()",R"sym(*!?'":/;_.)sym"}:
                                  QStringList{R"sym(~`^=|<>{})sym",R"sym([]\,:;"')sym",R"sym(?_-+*#$%&)sym"};
        int used=0;
        for(int r=0;r<rows.size();++r){
            auto *row=keyRows[r];
            const bool bookends=letters&&r==2;
            if(bookends)row->addWidget(shift,3);
            else if(r>0&&rows[r].size()<10)row->addStretch(10-rows[r].size());
            for(const auto c:rows[r]){
                auto *key=keys.at(used++);key->setText(QString(c));key->setProperty("keyboardRow",r);
                row->addWidget(key,2);key->show();
            }
            if(bookends)row->addWidget(erase,3);
            else if(r>0&&rows[r].size()<10)row->addStretch(10-rows[r].size());
        }
        for(int i=used;i<keys.size();++i)keys.at(i)->hide();
        shift->setVisible(letters);shift->setText(upper?"⬆":"⇧");
        shift->setProperty("shiftEngaged",upper);
        shift->setAccessibleName(upper?"切换小写":"切换大写");
        if(!letters)tools->insertWidget(tools->indexOf(next),erase,1);
        layerButton->setVisible(!numeric);space->setVisible(!numeric);
        dot->setVisible(letters);slash->setVisible(letters);
        pageButton->setVisible(!numeric&&!letters);
        layerButton->setText(letters?"123":"ABC");
        pageButton->setText(layer==Layer::Symbols?"123":"#+=");
        if(scroll)keepVisible();
    }
    QLineEdit *nextEditor() const {
        bool seen=false;
        for(const auto &entry:editors){
            if(seen&&usable(entry))return entry;
            if(entry==active)seen=true;
        }
        return nullptr;
    }
public:
    TouchKeyboardDock(QDialog *owner,QScrollArea *formScroll,const QList<QLineEdit*> &fields)
        :QWidget(owner),dialog(owner),scroll(formScroll){
        setObjectName("touchKeyboardDock");setAttribute(Qt::WA_StyledBackground);
        setStyleSheet("QPushButton { text-align:center; padding:2px 4px; }");
        const bool compact=owner->parentWidget()&&owner->parentWidget()->height()<820;
        surface=new QWidget(this);
        surface->setObjectName("touchKeyboardSurface");
        surface->setFocusPolicy(Qt::NoFocus);
        motionKeys=new QLabel(this);motionKeys->setObjectName("keyboardMotionKeys");
        motionKeys->setAlignment(Qt::AlignLeft|Qt::AlignTop);
        motionKeys->setAttribute(Qt::WA_TransparentForMouseEvents);
        motionKeys->setFocusPolicy(Qt::NoFocus);motionKeys->hide();
        connect(&slide,&QVariantAnimation::valueChanged,this,[this](const QVariant &v){
            reveal=v.toReal();placeSurface();
        });
        connect(&slide,&QVariantAnimation::finished,this,[this]{finishSlide();});
        auto *layout=new QVBoxLayout(surface);
        layout->setContentsMargins(18,6,18,6);layout->setSpacing(5);
        auto make=[&](const QString &title,const char *id)->QPushButton*{
            auto *b=new TouchAction(title,surface);b->setObjectName(id);
            b->setFocusPolicy(Qt::NoFocus);b->setAutoDefault(false);
            sizeAction(b,compact?52:74);return b;
        };
        for(auto &row:keyRows){row=new QHBoxLayout;row->setSpacing(5);layout->addLayout(row);}
        for(int i=0;i<32;++i){
            auto *key=make({},"touchKeyboardKey");keys<<key;
            connect(key,&QPushButton::clicked,this,[this,key]{if(usable(active))active->insert(key->text());});
        }
        tools=new QHBoxLayout;layout->addLayout(tools);
        layerButton=make("123","touchKeyboardLayer");pageButton=make("#+=","touchKeyboardPage");shift=make("⇧","touchKeyboardShift");
        space=make("空格","touchKeyboardSpace");erase=make("⌫","touchKeyboardBackspace");erase->setAccessibleName("退格");
        dot=make(".","touchKeyboardPeriod");slash=make("/","touchKeyboardSlash");
        next=make("下一项","touchKeyboardNext");auto *done=make("完成","touchKeyboardDone");
        for(auto *key:{layerButton,pageButton,dot,slash,space,next,done})tools->addWidget(key,key==space?4:1);
        layerButton->setAccessibleName("字母或数字键盘");
        pageButton->setAccessibleName("切换数字和符号页");
        connect(layerButton,&QPushButton::clicked,this,[this]{
            layer=(layer==Layer::Letters||layer==Layer::Uppercase)?Layer::Numbers:Layer::Letters;repaintKeys();
        });
        connect(pageButton,&QPushButton::clicked,this,[this]{layer=layer==Layer::Symbols?Layer::Numbers:Layer::Symbols;repaintKeys();});
        connect(shift,&QPushButton::clicked,this,[this]{layer=layer==Layer::Uppercase?Layer::Letters:Layer::Uppercase;repaintKeys();});
        connect(space,&QPushButton::clicked,this,[this]{if(usable(active))active->insert(" ");});
        connect(dot,&QPushButton::clicked,this,[this]{if(usable(active))active->insert(".");});
        connect(slash,&QPushButton::clicked,this,[this]{if(usable(active))active->insert("/");});
        connect(erase,&QPushButton::clicked,this,[this]{if(usable(active))active->backspace();});
        connect(done,&QPushButton::clicked,this,[this]{dismiss();});
        connect(next,&QPushButton::clicked,this,[this]{
            if(auto *editor=nextEditor())openFor(editor);else dismiss();
        });
        for(auto *editor:fields){editors<<editor;editor->installEventFilter(this);}
        if(scroll)scroll->viewport()->installEventFilter(this);
        hide();
    }
    QSize sizeHint() const override {return surface?surface->sizeHint():QSize();}
    QSize minimumSizeHint() const override {return surface?surface->minimumSizeHint():QSize();}
    void setVisibilityDriver(std::function<void(bool)> apply){visibilityDriver=std::move(apply);}
    void setSlideEnabled(bool enabled){slideEnabled=enabled;}
    void dismiss(){
        if(isHidden()||closing)return;
        closing=true;
        animateTo(0);
        if(active&&active->hasFocus())active->clearFocus();
        active.clear();
    }
    void openFor(QLineEdit *editor){
        if(movingFocus||!usable(editor))return;
        const QScopedValueRollback<bool> guard(movingFocus,true);
        const bool fieldChanged=active!=editor;
        active=editor;
        const bool mode=editor->property("touchKeyboardMode").toString()=="numeric";
        if(mode!=numeric){numeric=mode;layer=Layer::Letters;}
        repaintKeys();next->setVisible(nextEditor()!=nullptr);updateGeometry();
        if(!editor->hasFocus())editor->setFocus(Qt::OtherFocusReason);
        const bool opening=isHidden();
        const bool reversing=closing;
        closing=false;
        if(opening){reveal=slideEnabled?0:1;placeSurface();}
        show();
        if(visibilityDriver&&opening)visibilityDriver(true);
        if(opening&&!visibilityDriver&&dialog&&dialog->parentWidget()){
            const auto newHeight=qMin(dialog->maximumHeight(),
                qMin(dialog->parentWidget()->height()-44,dialog->height()+sizeHint().height()));
            if(newHeight>dialog->height()){
                dialog->resize(dialog->width(),newHeight);
                auto *parent=dialog->parentWidget();
                dialog->move(parent->mapToGlobal(QPoint((parent->width()-dialog->width())/2,
                                                        (parent->height()-dialog->height())/2)));
            }
        }
        if(dialog&&dialog->layout()&&opening)dialog->layout()->activate();
        if(fieldChanged&&!motionKeys->isHidden()){
            // Retarget the visual layer on alpha/numeric or next-field changes.
            surface->show();if(surface->layout())surface->layout()->activate();
            const auto latest=surface->grab();if(!latest.isNull())motionKeys->setPixmap(latest);
            surface->hide();
        }
        if(opening||reversing)animateTo(1);
        keepVisible();
    }
protected:
    void resizeEvent(QResizeEvent *event) override {QWidget::resizeEvent(event);placeSurface();}
    bool eventFilter(QObject *target,QEvent *event) override {
        if(scroll&&target==scroll->viewport()){
            if(event->type()==QEvent::Resize)keepVisible();
            return QWidget::eventFilter(target,event);
        }
        const bool tapped=event->type()==QEvent::MouseButtonRelease;
        if(tapped
           ||(event->type()==QEvent::FocusIn&&static_cast<QFocusEvent*>(event)->reason()!=Qt::ActiveWindowFocusReason)){
            auto *editor=qobject_cast<QLineEdit*>(target);
            QTimer::singleShot(0,this,[this,tapped,editor=QPointer<QLineEdit>(editor)]{if(editor&&(tapped||editor->hasFocus()))openFor(editor);});
        }
        return QWidget::eventFilter(target,event);
    }
};
inline TouchKeyboardDock *dockKeyboard(QDialog *dialog,QVBoxLayout *layout,QScrollArea *formScroll,
                                       const QList<QLineEdit*> &fields) {
    auto *dock=new TouchKeyboardDock(dialog,formScroll,fields);layout->addWidget(dock);return dock;
}

inline QWidget *pickerStack(const QString &name,QWidget *control) {
    auto *w=new QWidget;
    auto *layout=new QVBoxLayout(w);
    layout->setContentsMargins(24,16,24,16);
    layout->setSpacing(10);
    auto *label=new QLabel(name);
    label->setObjectName("pickerLabel");
    layout->addWidget(label);
    layout->addWidget(control);
    return w;
}

// SettingsScroll handles native touch on an entire settingsRow. Dialogs and
// mouse users reach this fallback only outside the actual switch surface.
class SwitchTapRow final : public QWidget {
    QPointer<QCheckBox> control;
    QPoint origin;
    bool armed=false;
public:
    explicit SwitchTapRow(QCheckBox *button):control(button){}
protected:
    void mousePressEvent(QMouseEvent *e) override {
        armed=e->button()==Qt::LeftButton && control && control->isEnabled();
        origin=e->pos();
        if(armed)e->accept();else QWidget::mousePressEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if((e->pos()-origin).manhattanLength()>=QApplication::startDragDistance())armed=false;
        QWidget::mouseMoveEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        const bool tap=armed && e->button()==Qt::LeftButton && rect().contains(e->pos())
            && (e->pos()-origin).manhattanLength()<QApplication::startDragDistance();
        armed=false;
        if(tap && control && control->isEnabled()){control->click();e->accept();}
        else QWidget::mouseReleaseEvent(e);
    }
};
inline QWidget *row(const QString &name, QWidget *control) {
    auto *toggle=qobject_cast<QCheckBox*>(control);
    QWidget *w=toggle?static_cast<QWidget*>(new SwitchTapRow(toggle)):new QWidget;
    w->setObjectName("settingsRow");
    auto *layout = new QHBoxLayout(w);
    layout->setContentsMargins(26, toggle?0:7, toggle?8:22, toggle?0:7);
    auto *label=new QLabel(name,w);
    if(toggle)label->setAttribute(Qt::WA_TransparentForMouseEvents);
    layout->addWidget(label,1);
    layout->addWidget(control);
    w->setMinimumHeight(100);
    return w;
}

inline QWidget *section(const QString &heading, QList<QWidget*> rows) {
    auto *section = new QWidget;
    auto *layout = new QVBoxLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *label = new QLabel(heading);
    label->setObjectName("settingsSection");
    layout->addWidget(label);
    auto *group = new QFrame;
    group->setObjectName("settingsGroup");
    auto *items = new QVBoxLayout(group);
    items->setContentsMargins(6, 5, 6, 5);
    items->setSpacing(0);
    for (auto *item : rows) {
        if(auto *button=qobject_cast<QPushButton*>(item))sizeAction(button);
        if (items->count()) {
            auto *divider = new QFrame;
            divider->setFixedHeight(1);
            divider->setObjectName("settingsDivider");
            items->addWidget(divider);
        }
        items->addWidget(item);
    }
    layout->addWidget(group);
    return section;
}

class Switch final : public QCheckBox {
public:
    // Request switches emit clicked while leaving their state to reflect().
    enum class Interaction { Toggle, Request };

    bool motionInProgress()const{return slide.state()==QAbstractAnimation::Running;}

    void reflect(bool on) {
        if(isChecked()!=on||slide.state()==QAbstractAnimation::Running)
            SettingsScroll::notifyContentChange(this);
        // A readback is authoritative, even if it repeats the model's value
        // while an earlier animation is still at the opposite endpoint.
        const QSignalBlocker blockSource(source), blockSwitch(this);
        slide.stop();
        source->setChecked(on);
        setChecked(on);
        position=on?1.:0.;
        update();
    }
    explicit Switch(QCheckBox *source,Interaction interaction=Interaction::Toggle)
        :source(source),interaction(interaction){
        setAccessibleName(source->text());
        setFocusPolicy(Qt::StrongFocus);
        setFixedSize(122, 100);
        setChecked(source->isChecked());
        connect(this,&QCheckBox::toggled,source,&QCheckBox::setChecked);
        connect(source,&QCheckBox::toggled,this,&QCheckBox::setChecked);
        slide.setDuration(135);
        slide.setEasingCurve(QEasingCurve::OutCubic);
        position = isChecked() ? 1 : 0;
        connect(&slide,&QVariantAnimation::valueChanged,this,[this](QVariant v){position=v.toReal();update();});
        connect(this,&QCheckBox::toggled,this,[this](bool){
            const bool on=isChecked(); // A model callback may already have reverted a tentative user toggle.
            slide.stop();slide.setDuration(TouchMotion::duration(135,50));
            slide.setStartValue(position);slide.setEndValue(on?1.:0.);slide.start();
        });
    }
protected:
    void nextCheckState() override {
        if(interaction==Interaction::Toggle)QCheckBox::nextCheckState();
    }
    bool hitButton(const QPoint &p) const override {return rect().contains(p);}
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.translate((width()-94)/2,(height()-62)/2);
        p.setRenderHint(QPainter::Antialiasing);
        if(window()->property("albumDialog").toBool()){
            const AlbumTheme theme{lightTheme(this)};
            p.setPen(hasFocus()?QPen(theme.accent(),3):QPen(theme.border()));
            p.setBrush(!isEnabled()?theme.disabledSurface():isChecked()?
                       (isDown()?theme.selectedPressed():theme.selected()):
                       (isDown()?theme.pressed():theme.track()));
            p.drawRoundedRect(QRectF(3,6,88,50),25,25);
            p.setPen(Qt::NoPen);
            p.setBrush(!isEnabled()?theme.disabled():isChecked()?theme.accent():theme.muted());
            p.drawEllipse(QRectF(8+38*position,11,40,40));
            return;
        }
        p.setPen(hasFocus()?QPen(QColor("#84baff"),2):QPen(Qt::NoPen));
        p.setBrush(!isEnabled()?QColor(isChecked()?"#537761":"#646871"):
                   isChecked()?QColor("#248944"):QColor("#55555a"));
        p.drawRoundedRect(QRectF(3,6,88,50),25,25);
        p.setPen(Qt::NoPen);p.setBrush(isEnabled()?Qt::white:QColor("#bbc0c9"));
        p.drawEllipse(QRectF(8+38*position,11,40,40));
    }
private:
    QCheckBox *source;
    Interaction interaction;
    QVariantAnimation slide;
    qreal position;
};
}
