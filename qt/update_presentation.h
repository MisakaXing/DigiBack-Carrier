#pragma once
#include "operation_feedback.h"
namespace UpdateUI {
enum Icon { Chip, SD, Undo };
class Glyph final:public QWidget{
    Icon icon;bool caution;
public:
    Glyph(Icon kind,bool amber=false,int side=72):icon(kind),caution(amber){setFixedSize(side,side);setAttribute(Qt::WA_TransparentForMouseEvents);}
protected:
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.scale(width()/64.,height()/64.);
        bool light=TouchSettings::lightTheme(this);
        QColor ink=caution?(light?"#965500":"#ffb955"):(icon==SD?"#ffffff":light?"#075bb0":"#72baff");
        p.setPen(QPen(caution?ink:QColor(icon==SD?"#0878ec":light?"#d3deed":"#343d49"),1.3));
        p.setBrush(caution?Qt::NoBrush:QBrush(QColor(icon==SD?"#0878ec":light?"#edf3fa":"#252c35")));
        if(caution)p.drawEllipse(QRectF(4,4,56,56));else p.drawRoundedRect(QRectF(1,1,62,62),16,16);
        p.setBrush(Qt::NoBrush);p.setPen(QPen(ink,2.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        if(icon==Chip){
            p.drawRoundedRect(QRectF(22,22,20,20),2,2);p.drawRect(QRectF(28,28,8,8));
            for(int i:{26,32,38}){p.drawLine(i,18,i,21);p.drawLine(i,43,i,46);p.drawLine(18,i,21,i);p.drawLine(43,i,46,i);}
        }else if(icon==SD){
            QPainterPath a;a.moveTo(22,44);a.lineTo(22,26);a.lineTo(29,20);a.lineTo(42,20);a.lineTo(42,44);a.closeSubpath();p.drawPath(a);
            for(int i:{30,34,38})p.drawLine(i,21,i,27);
        }else{
            QPainterPath a;a.moveTo(28,22);a.lineTo(20,30);a.lineTo(28,38);a.moveTo(21,30);a.lineTo(35,30);a.cubicTo(47,30,47,44,36,44);a.lineTo(30,44);p.drawPath(a);
        }
    }
};
inline QLabel *label(const QString &text,const char *name){
    auto *l=new QLabel(text);l->setTextFormat(Qt::PlainText);l->setWordWrap(true);
    l->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);l->setMinimumWidth(0);l->setObjectName(name);return l;
}
inline QString rollbackStyle(bool light){
    return QStringLiteral(
        "QDialog#rollbackSheet[albumDialog=true] QWidget#dialogCard{background:%1;border:1px solid %2;border-radius:32px;}"
        "QFrame#rollbackCurrentCard{background:%3;border:1px solid %2;border-radius:24px;}"
        "QFrame#rollbackTargetCard{background:%4;border:1px solid %5;border-radius:24px;}"
        "QLabel#rollbackHeading{font-size:48px;font-weight:650;color:%6;}"
        "QLabel#rollbackFromVersion,QLabel#rollbackToVersion{font-size:46px;font-weight:650;color:%6;}"
        "QLabel#rollbackCaption,QLabel#rollbackTargetCaption,QDialog#rollbackSheet QLabel#updateSheetBody,QLabel#rollbackWarning{font-size:32px;color:%6;}"
        "QLabel#rollbackArrow{font-size:36px;color:%7;}"
        "QLabel#rollbackCaption{color:%7;}QLabel#rollbackTargetCaption{color:%5;}QLabel#rollbackWarning{color:%8;}"
        "QDialog#rollbackSheet QPushButton#cancelRollback,QDialog#rollbackSheet QPushButton#confirmRollback{font-size:34px;font-weight:650;border-radius:24px;}"
        "QDialog#rollbackSheet QPushButton#confirmRollback:enabled{background:%9;color:white;}"
        "QDialog#rollbackSheet QPushButton#confirmRollback:pressed{background:#0556ad;}"
        "QDialog#rollbackSheet[rollbackCompact=true] QLabel#rollbackHeading{font-size:42px;}"
        "QDialog#rollbackSheet[rollbackCompact=true] QLabel#rollbackFromVersion,QDialog#rollbackSheet[rollbackCompact=true] QLabel#rollbackToVersion{font-size:38px;}"
        "QDialog#rollbackSheet[rollbackCompact=true] QLabel#rollbackCaption,QDialog#rollbackSheet[rollbackCompact=true] QLabel#rollbackTargetCaption{font-size:28px;}"
        "QDialog#rollbackSheet[rollbackCompact=true] QLabel#updateSheetBody,QDialog#rollbackSheet[rollbackCompact=true] QLabel#rollbackWarning{font-size:29px;}"
        "QDialog#rollbackSheet[rollbackCompact=true] QPushButton#cancelRollback,QDialog#rollbackSheet[rollbackCompact=true] QPushButton#confirmRollback{font-size:31px;}"
    ).arg(light?"#f9fbfe":"#22272f",light?"#c9d6e6":"#435161",light?"#edf2f7":"#303a47",
          light?"#e7f1ff":"#203954",light?"#074f9e":"#82c2ff",light?"#18212b":"#f2f4f6",
          light?"#48586d":"#c3cdd9",light?"#764800":"#ffca82",light?"#0865c4":"#0868cf");
}
inline QString style(bool light){
    const AlbumTheme t{light};
    return QStringLiteral(
        "QFrame#updateCardBase,QWidget#updateRollbackCard{background:%1;border:1px solid %2;border-radius:24px;}"
        "QFrame#updateSdSurface{background:%3;border:1px solid %4;border-radius:24px;}"
        "QLabel#updateTitle,QLabel#updateDialogTitle{font-size:34px;font-weight:650;color:%5;}"
        "QLabel#updateActiveVersion{font-size:44px;font-weight:650;color:%5;}"
        "QLabel#updateNote,QLabel#rollbackStatus,QLabel#updateFeedback{color:%6;font-size:24px;}"
        "QLabel#updateTarget{font-size:33px;font-weight:650;color:%5;}"
        "QLabel#updateWarning{font-size:25px;color:%7;}"
        "QLabel#updateVerified{font-size:25px;color:%8;}"
        "QPushButton#updateScan:enabled,QPushButton#updateInstall:enabled,QPushButton#confirmRollback:enabled{background:%9;color:white;border:2px solid transparent;border-radius:18px;text-align:center;}"
        "QPushButton#updateScan:pressed,QPushButton#updateInstall:pressed,QPushButton#confirmRollback:pressed{background:#0556ad;}"
        "QPushButton#updateScan:focus,QPushButton#updateInstall:focus,QPushButton#confirmRollback:focus{border:2px solid %5;}"
        "QPushButton#updateBack{background:transparent;color:%4;border:0;text-align:left;padding-left:8px;}"
        "QPushButton#updateBack:enabled{color:%9;}"
        "QPushButton#rollbackAction,QPushButton#rollbackRetry{text-align:center;}"
    ).arg(light?"#ffffff":"#1e2228",light?"#cfd9e6":"#343d48",light?"#ecf4ff":"#142235",
          light?"#aecff7":"#264769",t.ink().name(),t.muted().name(),light?"#965500":"#ffb955",
          light?"#147343":"#4ed99a",light?"#0667ca":"#0876e9")+rollbackStyle(light);
}
inline QFrame *row(Icon icon,const QString &title,QLabel *value,QWidget *action=nullptr,const char *name="updateCardBase"){
    auto *f=new QFrame;f->setObjectName(name);f->setMinimumHeight(icon==Chip?126:150);
    auto *h=new QHBoxLayout(f);h->setSpacing(18);h->setContentsMargins(22,16,22,16);
    h->addWidget(new Glyph(icon));auto *v=new QVBoxLayout;v->setSpacing(3);
    v->addWidget(label(title,icon==Chip?"updateNote":"updateTitle"));v->addWidget(value);h->addLayout(v,1);
    if(action)h->addWidget(action);return f;
}
inline void cta(QPushButton *b){TouchSettings::sizeAction(b,94);b->setMinimumWidth(195);b->setAutoDefault(false);}
}
