#pragma once
#include "touch_motion.h"
#include <QtWidgets>

// Shared row and section styles for the touch settings pane.
namespace TouchSettings {
class TouchKeyboardFocus final : public QObject {
public:
    TouchKeyboardFocus(const QList<QLineEdit*> &fields,QLineEdit *initial,QObject *parent)
        :QObject(parent),field(initial){
        for(auto *editor:fields)editor->installEventFilter(this);
    }
    QPointer<QLineEdit> field;
protected:
    bool eventFilter(QObject *target,QEvent *event) override {
        if(event->type()==QEvent::FocusIn||event->type()==QEvent::MouseButtonPress)
            field=static_cast<QLineEdit*>(target);
        return false;
    }
};

inline void sizeAction(QPushButton *button, int height=108) {
    button->setMinimumHeight(qMax(height,button->minimumHeight()));
    button->setProperty("touchSettingsAction",true);
}

inline QHBoxLayout *touchKeyboard(QDialog *dialog,QVBoxLayout *layout,const QList<QLineEdit*> &fields,QLineEdit *initial) {
    const auto keyButton=[](const QString &text){
        auto *key=new QPushButton(text);
        sizeAction(key,68);
        key->setFocusPolicy(Qt::NoFocus);
        return key;
    };
    auto *keyboard=new QGridLayout;
    keyboard->setSpacing(6);
    layout->addLayout(keyboard);
    QList<QPushButton*> keys;
    auto *symbols=new QCheckBox("符号");
    auto *shift=new QCheckBox("大写");
    const QString letters="1234567890qwertyuiopasdfghjkl-zxcvbnm_.@";
    const QString punctuation="1234567890!#$%&*()+={}[]:;/?<>~'\"-_,.\\@^";
    auto *focus=new TouchKeyboardFocus(fields,initial,dialog);
    const auto active=[focus]{return focus->field.data();};
    for(int i=0;i<40;++i){
        auto *key=keyButton(QString(letters.at(i)));
        key->setFocusPolicy(Qt::NoFocus);
        keyboard->addWidget(key,i/10,i%10);
        keys<<key;
        QObject::connect(key,&QPushButton::clicked,dialog,[active,key]{active()->insert(key->text());});
    }
    const auto repaintKeys=[keys,symbols,shift,letters,punctuation]{for(int i=0;i<keys.size();++i){
        const auto &alphabet=symbols->isChecked()?punctuation:letters;
        const auto ch=i<alphabet.size()?alphabet.at(i):QChar(' ');
        keys.at(i)->setText(QString(shift->isChecked()?ch.toUpper():ch));
    }};
    QObject::connect(shift,&QCheckBox::toggled,dialog,repaintKeys);
    QObject::connect(symbols,&QCheckBox::toggled,dialog,repaintKeys);
    auto *controls=new QHBoxLayout;
    shift->setFocusPolicy(Qt::NoFocus);symbols->setFocusPolicy(Qt::NoFocus);
    controls->addWidget(shift);
    controls->addWidget(symbols);
    auto *space=keyButton("空格"),*back=keyButton("⌫");
    for(auto *button:{space,back}){button->setFocusPolicy(Qt::NoFocus);controls->addWidget(button);}
    QObject::connect(space,&QPushButton::clicked,dialog,[active]{active()->insert(" ");});
    QObject::connect(back,&QPushButton::clicked,dialog,[active]{active()->backspace();});
    return controls;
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

inline QWidget *row(const QString &name, QWidget *control) {
    auto *w = new QWidget;
    w->setObjectName("settingsRow");
    auto *layout = new QHBoxLayout(w);
    layout->setContentsMargins(26, 7, 22, 7);
    layout->addWidget(new QLabel(name, w), 1);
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

inline void switchPage(QStackedWidget *stack,QWidget *page) {
    if(stack->currentWidget()==page)return;
    if(auto *old=stack->findChild<QLabel*>("settingsTransition",Qt::FindDirectChildrenOnly)){
        old->hide();
        old->setObjectName({});
        old->deleteLater();
    }
    if(TouchMotion::reduced()){stack->setCurrentWidget(page);return;}
    auto *previous=stack->currentWidget();
    const auto snapshot=previous&&previous->isVisible()?previous->grab():QPixmap();
    stack->setCurrentWidget(page);
    if(snapshot.isNull())return;

    auto *cover=new QLabel(stack);
    cover->setObjectName("settingsTransition");
    cover->setAttribute(Qt::WA_TransparentForMouseEvents);
    cover->setGeometry(page->geometry());
    cover->setPixmap(snapshot);
    auto *effect=new QGraphicsOpacityEffect(cover);
    effect->setOpacity(1);
    cover->setGraphicsEffect(effect);
    cover->raise();
    cover->show();
    auto *fade=new QPropertyAnimation(effect,"opacity",cover);
    fade->setStartValue(1.);
    fade->setEndValue(0.);
    fade->setEasingCurve(QEasingCurve::OutCubic);
    fade->setDuration(160);
    QObject::connect(fade,&QPropertyAnimation::finished,cover,[cover]{
        cover->hide();
        cover->setObjectName({});
        cover->deleteLater();
    });
    fade->start();
}

class Switch final : public QCheckBox {
public:
    void reflect(bool on) {
        const QSignalBlocker block(source);
        source->setChecked(on);
        setChecked(on);
    }
    explicit Switch(QCheckBox *source) : source(source) {
        setAccessibleName(source->text());
        setFocusPolicy(Qt::StrongFocus);
        setFixedSize(94, 62);
        setChecked(source->isChecked());
        connect(this,&QCheckBox::toggled,source,&QCheckBox::setChecked);
        connect(source,&QCheckBox::toggled,this,&QCheckBox::setChecked);
        slide.setDuration(135);
        slide.setEasingCurve(QEasingCurve::OutCubic);
        position = isChecked() ? 1 : 0;
        connect(&slide,&QVariantAnimation::valueChanged,this,[this](QVariant v){position=v.toReal();update();});
        connect(this,&QCheckBox::toggled,this,[this](bool on){
            slide.stop();slide.setDuration(TouchMotion::duration(135,50));
            slide.setStartValue(position);slide.setEndValue(on?1.:0.);slide.start();
        });
    }
protected:
    bool hitButton(const QPoint &p) const override {return rect().contains(p);}
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(hasFocus()?QPen(QColor("#84baff"),2):QPen(Qt::NoPen));
        p.setBrush(!isEnabled()?QColor(isChecked()?"#537761":"#646871"):
                   isChecked()?QColor("#248944"):QColor("#55555a"));
        p.drawRoundedRect(QRectF(3,6,88,50),25,25);
        p.setPen(Qt::NoPen);p.setBrush(isEnabled()?Qt::white:QColor("#bbc0c9"));
        p.drawEllipse(QRectF(8+38*position,11,40,40));
    }
private:
    QCheckBox *source;
    QVariantAnimation slide;
    qreal position;
};
}
