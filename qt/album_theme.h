#pragma once

#include <QColor>
#include <QString>

// Album controls share the shell's neutral surfaces and contextual colors.
struct AlbumTheme {
    bool light;
    QColor ink()const{return light?"#18212b":"#f2f4f6";}
    QColor muted()const{return light?"#526173":"#aeb7c3";}
    QColor panel()const{return light?"#fcfdff":"#222224";}
    QColor track()const{return light?"#e0e5ed":"#30353d";}
    QColor border()const{return light?"#a2adba":"#626c78";}
    QColor pressed()const{return light?"#cbd6e4":"#434d59";}
    QColor accent()const{return light?"#075ba8":"#8bc6ff";}
    QColor selected()const{return light?"#d1e7fc":"#244666";}
    QColor selectedPressed()const{return light?"#b6d8f7":"#345d83";}
    QColor disabled()const{return light?"#647184":"#97a2af";}
    QColor disabledSurface()const{return light?"#edf0f4":"#272b31";}
    QColor danger()const{return light?"#a61f34":"#ff8b99";}
    QColor dangerSurface()const{return light?"#f8dfe3":"#512d37";}

    QString actionStyle(const QString &selector,bool overlay=false)const{
        return QString(
            "%1{background:%2;color:%3;border:2px solid %4;border-radius:16px;"
            "padding:4px 8px;text-align:center;font-weight:600;}"
            "%1:pressed{background:%5;}"
            "%1:checked{background:%6;color:%7;border-color:%7;}"
            "%1:checked:pressed{background:%8;}"
            "%1:disabled{background:%9;color:%10;border-color:transparent;}"
            "%1:focus{border-color:%7;}"
            "%1:checked:focus{border:3px solid %3;}"
        ).arg(selector,overlay?"transparent":track().name(),ink().name(),
              overlay?"transparent":border().name(),pressed().name(),selected().name(),
              accent().name(),selectedPressed().name(),overlay?"transparent":disabledSurface().name())
            .arg(disabled().name());
    }

    QString dialogStyle()const{
        const QString dialog="QDialog[albumDialog=true] ";
        return actionStyle(dialog+"QPushButton")
            +QString(
            "%1QWidget#dialogCard{background:%2;border-color:%3;}"
            "%1QLabel{color:%4;}"
            "%1QLabel#panelNote,%1QLabel#shareFieldName{color:%5;}"
            "%1QFrame#shareStep{background:%6;border:1px solid %3;border-radius:18px;}"
            "%1QLabel#shareStepTitle{font-size:30px;font-weight:650;}"
            "%1QLabel#shareFieldName{font-size:21px;}"
            "%1QLabel#shareFieldValue,%1QLabel#shareLink{font-size:25px;}"
            "%1QLabel#shareLink{color:%7;}"
            "%1QPushButton[dialogPrimary=true]:enabled{background:%8;color:%7;border:2px solid %7;}"
            "%1QPushButton[dialogPrimary=true]:pressed{background:%9;}"
            "%1QPushButton[dialogDanger=true]:enabled{color:%10;border:2px solid %10;}"
            "%1QPushButton[dialogDanger=true]:pressed{background:%11;}"
            "%1QPushButton[dialogPrimary=true]:focus,%1QPushButton[dialogDanger=true]:focus"
            "{border:3px solid %4;}"
            "%1QLineEdit:focus{border:2px solid %7;}"
        ).arg(dialog,panel().name(),border().name(),ink().name(),muted().name(),track().name(),
              accent().name(),selected().name(),selectedPressed().name()).arg(danger().name(),dangerSurface().name());
    }
};
