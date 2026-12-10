#include "../qt/diagnostic_history.h"
#include "../qt/board_self_test.h"
#include <QTemporaryDir>
#include <QFile>
#include <QCoreApplication>

static void check(bool ok,const char *message){if(!ok)qFatal("%s",message);}
static bool poll(std::function<bool()> done){
    for(int i=0;i<180&&!done();++i){QEventLoop loop;QTimer::singleShot(15,&loop,&QEventLoop::quit);loop.exec();}
    return done();
}

int main(int argc,char **argv){
    QApplication app(argc,argv);
    const auto args=app.arguments();
    const bool light=args.contains("light"),compact=args.contains("compact");
    QWidget owner;owner.setProperty("lightTheme",light);
    owner.resize(compact?1280:1920,compact?720:1080);owner.show();
    QTemporaryDir tmp;
    QFile script(tmp.filePath("diag.py"));
    check(script.open(QIODevice::WriteOnly),"temp fixture helper");
    script.write(R"PY(import sys,json
if sys.argv[1]=='list-reports':
 print(json.dumps(dict(event='report-entry',date='2026-12-10T12:00:00',medium='internal',name='report.json',severity='fail')))
 print(json.dumps(dict(event='report-entry',date='2026-12-09T12:00:00',medium='sd',name='older.pdf',severity='skip')))
 print(json.dumps(dict(event='report-unavailable',medium='sd')))
else:
 if sys.argv[-1].endswith('.pdf'):
  print(json.dumps(dict(event='report-detail', text='PDF legacy fallback')))
 else:
  print(json.dumps(dict(event='report-detail',report=dict(finished_at='2026-12-10T12:00:00',version='R61-demo', serial='fixture-serial',devices=[dict(chip='bridge-fixture')],results=[
   dict(group='board',status='fail',name='无线网卡',detail='无线不可用',raw_data='fixture-private-reading'),
   dict(group='manual',status='pass',name='纯色色卡',detail='确认显示正常'),
   dict(group='external',status='skip',name='后背型号',detail='用户跳过')
  ]))))
)PY");
    script.close();
    qputenv("PHASEONE_DIAGNOSTICS_HELPER",script.fileName().toUtf8());
    QPointer<DiagnosticHistory> history=new DiagnosticHistory(&owner);history->open();
    auto *list=history->findChild<QListWidget*>("diagnosticReportList");
    auto *doc=history->findChild<QTextBrowser*>("diagnosticReportDetail");
    check(poll([&]{return list&&list->count()==2;}),"both volumes listed");
    emit list->itemClicked(list->item(0));
    check(poll([&]{return doc->toPlainText().contains("R61-demo");}),"report opened");
    check(list->isVisible()&&doc->isVisible(),"reports and document displayed on landscape");
    check(!doc->viewport()->testAttribute(Qt::WA_NativeWindow)&&!list->viewport()->testAttribute(Qt::WA_NativeWindow),
          "scrollers remain on the common backing store");
    const auto out=qEnvironmentVariable("PHASEONE_DIAGNOSTIC_CAPTURE");
    if(!out.isEmpty())history->grab().save(out+"/history.png");
    for(auto *viewport:{doc->viewport(),list->viewport()}){
        const auto image=viewport->grab().toImage();
        check(!image.isNull()&&image.pixelColor(image.width()-8,image.height()-8).alpha()==255,
              "opaque pixels at exposed edge of scroller");
    }
    for(const auto text:{"硬件自检报告","本机与系统","手动确认","外接设备","无线不可用","纯色色卡","后背型号","检测数据","报告信息","总线设备清单","通过","跳过","失败"})
        check(doc->toPlainText().contains(QString::fromUtf8(text)),text);
    doc->anchorClicked(QUrl("entry:0"));doc->anchorClicked(QUrl("entry:devices"));doc->anchorClicked(QUrl("entry:meta"));
    for(const auto text:{"fixture-private-reading","bridge-fixture","fixture-serial"})
        check(doc->toPlainText().contains(text),text);
    doc->anchorClicked(QUrl("entry:group-board"));
    check(!doc->toPlainText().contains("fixture-private-reading"),"group can collapse");
    doc->anchorClicked(QUrl("entry:group-board"));
    check(doc->toPlainText().contains("fixture-private-reading"),"group reopens without losing disclosures");
    emit list->itemClicked(list->item(1));
    check(poll([&]{return doc->toPlainText().contains("PDF legacy fallback");}),"old PDF displays fallback");
    auto findButton=[](QWidget *widget,const char *label){
        for(auto *b:widget->findChildren<QPushButton*>())if(b->text()==QString::fromUtf8(label))return b;
        return static_cast<QPushButton*>(nullptr);
    };
    auto *back=findButton(history,"返回列表");
    check(back&&back->isVisible(),"return remains available");back->click();
    check(poll([&]{return list->count()==2&&list->isEnabled()&&!back->isVisible();}),"return refreshes history");
    history->reject();
    check(poll([&]{return history.isNull();}),"close leaves without active helper");

    DisplayPatterns colors(&owner);colors.resize(owner.size());colors.open();
    auto *exit=colors.findChild<QPushButton*>("displayPatternExit");
    auto *step=colors.findChild<QLabel*>("displayPatternStep");
    check(exit&&step&&exit->height()>=88,"minimum touch target");
    const QList<QColor> expected{Qt::red,Qt::green,Qt::blue,Qt::white,Qt::black,QColor("#808080")};
    check(poll([&]{return exit->geometry().right()>colors.width()*3/4&&exit->geometry().bottom()>colors.height()*3/4;}),"exit stays at lower right");
    for(int i=0;i<expected.size();++i){
        auto image=colors.grab().toImage();
        if(!out.isEmpty()&&i==3)image.save(out+"/card.png");
        check(image.pixelColor(colors.width()/2,colors.height()/2)==expected[i],"pure canvas sequence");
        check(step->text().startsWith(QString::number(i+1)+" / 6"),"correct stage");
        QKeyEvent event(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier);
        QApplication::sendEvent(&colors,&event);
    }
    check(colors.result()==QDialog::Accepted,"sequence completes");
    DisplayPatterns early(&owner);early.show();early.findChild<QPushButton*>("displayPatternExit")->click();
    check(early.result()==QDialog::Rejected,"exit remains non-confirming");
}
