#pragma once

#include "display_paths.h"
#include "operation_feedback.h"
#include "settings_transition.h"


#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <algorithm>

class DiagnosticHistory final : public TouchSettings::CardDialog {
    QProcess helper;
    QTimer deadline;
    QStackedWidget *pages;
    QListWidget *reports;
    QTextBrowser *detail;
    QJsonObject selected,report;
    QSet<QString> expanded;
    QLabel *status;
    QPushButton *back;
    bool listing=true;
    bool timedOut=false;

    QWidget *pressedViewport=nullptr;
    QPoint pressPosition,lastPosition;
    QElapsedTimer inputClock;
    bool dragged=false;

    // Both direct touch and X11 mouse drags must reach the scroller before
    // QTextBrowser or the item view interprets the press as a selection.
    bool eventFilter(QObject *object,QEvent *event)override{
        auto *view=qobject_cast<QWidget*>(object);
        const auto type=event->type();
        const bool touch=type==QEvent::TouchBegin||type==QEvent::TouchUpdate||
                         type==QEvent::TouchEnd||type==QEvent::TouchCancel;
        const bool mouse=type==QEvent::MouseButtonPress||type==QEvent::MouseMove||
                         type==QEvent::MouseButtonRelease||type==QEvent::MouseButtonDblClick;
        if((!touch&&!mouse)||!view||(view!=reports->viewport()&&view!=detail->viewport()))
            return CardDialog::eventFilter(object,event);
        auto *scroller=QScroller::scroller(view);
        QPoint pos=lastPosition;
        if(touch){
            auto *touchEvent=static_cast<QTouchEvent*>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
            const auto points=touchEvent->points();
            if(!points.isEmpty())pos=view->mapFromGlobal(points.first().globalPosition().toPoint());
#else
            const auto points=touchEvent->touchPoints();
            if(!points.isEmpty())pos=view->mapFromGlobal(points.first().screenPos().toPoint());
#endif
            if(type==QEvent::TouchCancel||points.size()>1){
                scroller->stop();pressedViewport=nullptr;event->accept();return true;
            }
        }else{
            auto *pointer=static_cast<QMouseEvent*>(event);
            if(type==QEvent::MouseMove?pressedViewport!=view:pointer->button()!=Qt::LeftButton)
                return CardDialog::eventFilter(object,event);
            pos=pointer->pos();
        }
        lastPosition=pos;
        if(type==QEvent::TouchBegin||type==QEvent::MouseButtonPress||type==QEvent::MouseButtonDblClick){
            if(!inputClock.isValid())inputClock.start();
            pressedViewport=view;pressPosition=pos;
            dragged=scroller->state()!=QScroller::Inactive;
            scroller->handleInput(QScroller::InputPress,pos,inputClock.elapsed());
        }else if(pressedViewport==view){
            dragged|=(pos-pressPosition).manhattanLength()>=QApplication::startDragDistance();
            if(type==QEvent::MouseMove||type==QEvent::TouchUpdate){
                if(dragged)scroller->handleInput(QScroller::InputMove,pos,inputClock.elapsed());
            }else{
                pressedViewport=nullptr;
                scroller->handleInput(QScroller::InputRelease,pos,inputClock.elapsed());
                if(!dragged&&view==reports->viewport()){
                    auto *item=reports->itemAt(pos);
                    if(item&&item==reports->itemAt(pressPosition))openReport(item);
                }else if(!dragged){
                    const auto link=detail->anchorAt(pos);
                    if(!link.isEmpty()&&link==detail->anchorAt(pressPosition))detail->anchorClicked(QUrl(link));
                }
            }
        }
        event->accept();return true;
    }

    static QString mediumLabel(const QString &medium){
        return medium=="sd"?"SD 卡":"机内存储";
    }
    static QString statusLabel(const QString &state){
        if(state=="unreadable")return "无法读取";
        return state=="pass"?"通过":state=="fail"?"重要错误":"保留";
    }
    QString color(const QString &state)const{
        const bool light=TouchSettings::lightTheme(this);
        if(state=="pass")return light?"#137345":"#50d99a";
        if(state=="fail"||state=="unreadable")return light?"#b52e42":"#ff7b88";
        return light?"#8a5c00":"#efbf62";
    }
    static QString escaped(QString text){
        return text.toHtmlEscaped().replace("\n","<br>");
    }
    QString fields(const QJsonValue &value)const{
        if(value.isNull())return "未取得";
        if(value.isObject()||value.isArray()){
            QStringList lines;
            if(value.isObject()){
                const auto obj=value.toObject();
                for(auto it=obj.begin();it!=obj.end();++it)
                    lines<<QString("<b>%1</b>　%2").arg(escaped(it.key()),fields(it.value()));
            }else for(const auto &item:value.toArray())lines<<fields(item);
            return lines.isEmpty()?QString("—"):"<blockquote>"+lines.join("<br>")+"</blockquote>";
        }
        return escaped(value.toVariant().toString());
    }
    QString disclosure(const QString &id,const QString &title,const QJsonValue &value)const{
        if(value.isUndefined())return {};
        return QString("<p><a href='entry:%1'>%2　%3</a></p>").arg(id,expanded.contains(id)?"▾":"▸",title)
            +(expanded.contains(id)?fields(value):QString());
    }
    void renderReport(){
        const auto surface=TouchSettings::lightTheme(this)?"#edf1f5":"#30353d";
        const auto date=QDateTime::fromString(report["finished_at"].toString(),Qt::ISODate).toLocalTime();
        QString html=QString("<h2>硬件自检报告</h2><p>%1　·　%2　·　系统 %3</p>")
            .arg(date.toString("yyyy-MM-dd HH:mm:ss"),mediumLabel(selected["medium"].toString()),
                 escaped(report["version"].toString("—")));
        const auto rows=report["results"].toArray();
        for(const auto &state:QStringList{"pass","skip","fail"}){
            int count=0;
            for(const auto &row:rows)if(row.toObject()["status"].toString()==state)++count;
            html+=QString("<span style='color:%1'>●　%2 %3</span>　　 ").arg(color(state),statusLabel(state)).arg(count);
        }
        const QStringList groups{"board","manual","external"},titles{"本机与系统","手动确认","外接设备"};
        for(int g=0;g<groups.size();++g){
            bool first=true;
            for(int i=0;i<rows.size();++i){
                auto item=rows.at(i).toObject();
                if(item.take("group").toString()!=groups[g])continue;
                if(first){html+="<h3>"+titles[g]+"</h3>";first=false;}
                const auto state=item.take("status").toString(),name=item.take("name").toString();
                const auto summary=item.take("detail").toString();
                html+=QString("<table width='100%' bgcolor='%1' cellspacing='0' cellpadding='12'><tr><td><b>%2</b></td>"
                    "<td align='right' style='color:%3'>●　%4</td></tr></table><p>%5</p>")
                    .arg(surface,escaped(name),color(state),statusLabel(state),escaped(DisplayPaths::text(summary)));
                if(!item.isEmpty())html+=disclosure(QString::number(i),"检测数据",item);
            }
        }
        auto metadata=report;
        metadata.remove("results");
        const auto chips=metadata.take("devices");
        if(chips.isArray())html+=disclosure("devices",QString("总线设备清单（%1）").arg(chips.toArray().size()),chips);
        html+=disclosure("meta","报告信息",metadata);
        detail->setHtml(html);
    }
    void run(const QStringList &arguments){
        if(helper.state()!=QProcess::NotRunning)return;
        back->setEnabled(false);
        if(listing)reports->setEnabled(false);
        timedOut=false;
        status->setText(listing?"正在读取诊断记录…":"正在读取报告明细…");
        const auto path=qEnvironmentVariable("PHASEONE_DIAGNOSTICS_HELPER",
            QCoreApplication::applicationDirPath()+"/../share/tools/board-diagnostics.py");
        deadline.start(15000);
        helper.start("python3",QStringList{"-B",path}+arguments);
        helper.closeWriteChannel();
    }
    void openReport(QListWidgetItem *item){
        if(!item||!reports->isEnabled()||helper.state()!=QProcess::NotRunning)return;
        const auto entry=item->data(Qt::UserRole).toJsonObject();
        selected=entry;report={};expanded.clear();
        detail->clear();
        TouchSettings::switchPage(pages,detail);
        back->show();
        listing=false;
        run({"read-report",entry["medium"].toString(),entry["name"].toString()});
    }
    void finish(bool ok){
        deadline.stop();
        back->setEnabled(true);
        if(listing)reports->setEnabled(true);
        QList<QJsonObject> entries;
        QStringList unavailable;
        QString failure;
        QString contents;
        for(const auto &line:helper.readAllStandardOutput().split('\n')){
            const auto row=QJsonDocument::fromJson(line).object();
            const auto event=row["event"].toString();
            if(event=="report-entry")entries.append(row);
            else if(event=="report-unavailable")unavailable.append(mediumLabel(row["medium"].toString()));
            else if(event=="error")failure=DisplayPaths::text(row["detail"].toString());
            else if(event=="report-detail"){
                report=row["report"].toObject();
                contents=row["text"].toString();
            }
        }
        if(!ok){
            status->setText(timedOut?"读取诊断记录超时":failure.isEmpty()?"诊断记录暂不可读取":failure);
            return;
        }
        if(!listing){
            if(report.isEmpty())detail->setPlainText(contents);else renderReport();
            status->setText(contents.isEmpty()&&report.isEmpty()?"报告没有可显示的明细":QString());
            return;
        }
        std::stable_sort(entries.begin(),entries.end(),[](const QJsonObject &a,const QJsonObject &b){
            return QDateTime::fromString(a["date"].toString(),Qt::ISODate)>QDateTime::fromString(b["date"].toString(),Qt::ISODate);
        });
        reports->clear();
        for(const auto &entry:entries){
            const auto date=QDateTime::fromString(entry["date"].toString(),Qt::ISODate);
            const auto name=entry["name"].toString();
            auto *item=new QListWidgetItem(date.toString("yyyy-MM-dd HH:mm:ss")+"  ·  "+
                mediumLabel(entry["medium"].toString())+"\n"+name,reports);
            const auto state=entry["severity"].toString("skip");
            const auto label=name.endsWith(".pdf",Qt::CaseInsensitive)?QString("历史 PDF"):statusLabel(state);
            item->setData(Qt::AccessibleTextRole,item->text()+" · "+label);
            item->setData(Qt::UserRole,entry);
            item->setSizeHint(QSize(0,112));
            auto *card=new QFrame;
            card->setObjectName("reportCard");
            card->setAttribute(Qt::WA_TransparentForMouseEvents);
            auto *line=new QHBoxLayout(card);
            line->setContentsMargins(20,8,20,8);line->setSpacing(16);
            auto *dot=new QLabel("●");
            dot->setStyleSheet("color:"+color(state)+";font-size:27px");
            line->addWidget(dot);
            auto *title=new QLabel(date.toLocalTime().toString("yyyy-MM-dd  HH:mm:ss")+"　·　"+mediumLabel(entry["medium"].toString()));
            auto *file=new QLabel(name);
            file->setTextFormat(Qt::PlainText);file->setObjectName("panelNote");
            file->setMinimumWidth(0);file->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            auto *stack=new QVBoxLayout;
            stack->setSpacing(2);stack->addWidget(title);stack->addWidget(file);
            line->addLayout(stack,1);
            auto *badge=new QLabel(label+"　›");
            badge->setStyleSheet("color:"+color(state));
            line->addWidget(badge);
            reports->setItemWidget(item,card);
        }
        const auto count=entries.isEmpty()?QString("暂无诊断报告"):QString("%1 份报告").arg(entries.size());
        status->setText(unavailable.isEmpty()?count:count+"  ·  "+unavailable.join("、")+"暂不可用");
    }
public:
    explicit DiagnosticHistory(QWidget *owner):CardDialog(owner,"诊断记录",1250,false){
        setAttribute(Qt::WA_DeleteOnClose);
        pages=new QStackedWidget;
        // A masked dialog on an uncomposited X11 display must not acquire a
        // native GL child midway through a drag. Keep both pages on the same
        // backing store, including the gaps exposed by kinetic scrolling.
        reports=new QListWidget;
        reports->setUniformItemSizes(true);
        reports->setObjectName("diagnosticReportList");
        reports->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        reports->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        reports->setWordWrap(true);
        reports->setSelectionMode(QAbstractItemView::NoSelection);
        const bool light=TouchSettings::lightTheme(owner);
        const QString canvas=light?QStringLiteral("#f7f8fa"):QStringLiteral("#222224");
        reports->setSpacing(5);
        reports->setStyleSheet(QString("QListWidget{background:%3;border:0} QListWidget::item{color:transparent} "
            "QFrame#reportCard{border-radius:16px;background:%1;border:1px solid %2}")
            .arg(light?"#f2f4f7":"#2b3037",light?"#d8dfe7":"#424a54",canvas));
        detail=new QTextBrowser;
        detail->setFrameShape(QFrame::NoFrame);
        detail->setStyleSheet(QString("QTextBrowser{background:%1;color:%2;border:none;font-size:29px}")
            .arg(canvas,light?"#20242a":"#f2f4f7"));
        detail->document()->setDocumentMargin(16);
        detail->document()->setDefaultStyleSheet(QString("a{color:%1;text-decoration:none} h3{margin-top:18px} p{margin:7px 0}").arg(light?"#0865ae":"#79bfff"));
        detail->setOpenLinks(false);
        connect(detail,&QTextBrowser::anchorClicked,this,[this](const QUrl &url){
            if(url.scheme()!="entry")return;
            const auto id=url.path();
            const int position=detail->verticalScrollBar()->value();
            if(expanded.contains(id))expanded.remove(id);else expanded.insert(id);
            renderReport();detail->verticalScrollBar()->setValue(position);
        });
        detail->setObjectName("diagnosticReportDetail");
        detail->setReadOnly(true);
        detail->setTextInteractionFlags(Qt::LinksAccessibleByMouse|Qt::LinksAccessibleByKeyboard);
        detail->setContextMenuPolicy(Qt::NoContextMenu);
        for(auto *view:{reports->viewport(),detail->viewport()}){
            QPalette vp=view->palette();
            vp.setColor(QPalette::Base,QColor(canvas));
            vp.setColor(QPalette::Window,QColor(canvas));
            view->setPalette(vp);
            view->setBackgroundRole(QPalette::Base);
            view->setAutoFillBackground(true);
            view->setAttribute(Qt::WA_AcceptTouchEvents);
            view->installEventFilter(this);
        }
        status=new QLabel;
        status->setObjectName("panelNote");
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        pages->addWidget(reports);
        pages->addWidget(detail);
        body->addWidget(status);
        body->addWidget(pages,1);
        auto *footer=new QHBoxLayout;
        back=new TouchAction("返回列表");
        auto *close=new TouchAction("关闭");
        TouchSettings::sizeAction(back,82);
        TouchSettings::sizeAction(close,82);
        back->hide();
        footer->addWidget(back,1);
        footer->addWidget(close,1);
        body->addLayout(footer);
        connect(back,&QPushButton::clicked,this,[this]{
            TouchSettings::switchPage(pages,reports);
            back->hide();
            listing=true;
            run({"list-reports"});
        });
        connect(close,&QPushButton::clicked,this,&QDialog::reject);
        connect(reports,&QListWidget::itemClicked,this,[this](QListWidgetItem *item){openReport(item);});
        connect(&helper,QOverload<int,QProcess::ExitStatus>::of(&QProcess::finished),this,
                [this](int code,QProcess::ExitStatus state){finish(code==0&&state==QProcess::NormalExit);});
        connect(&helper,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)finish(false);
        });
        deadline.setSingleShot(true);
        connect(&deadline,&QTimer::timeout,this,[this]{timedOut=true;helper.kill();});
        run({"list-reports"});
    }
    QSize sizeHint()const override{
        auto size=CardDialog::sizeHint();
        size.setHeight(qMin(810,qMax(280,parentWidget()->height()-44)));
        return size;
    }
    ~DiagnosticHistory()override{
        helper.disconnect(this);
        if(helper.state()!=QProcess::NotRunning){helper.kill();helper.waitForFinished(100);}
    }
};
