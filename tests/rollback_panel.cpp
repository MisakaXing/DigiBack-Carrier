#include "../qt/operation_feedback.h"
#include "../qt/settings_widgets.h"
#include "../qt/software_update.h"
#include <QtTest/QTest>
#include <QtCore/QTemporaryDir>
static bool waitFor(std::function<bool()> done){QElapsedTimer t;t.start();while(!done()&&t.elapsed()<5000){QTest::qWait(12);}return done();}
int main(int argc,char **argv){
 QApplication app(argc,argv);QTemporaryDir d;QString helper=d.filePath("entry.py");QFile f(helper);
 if(!f.open(QIODevice::WriteOnly))return 1;
 f.write("import sys,json,pathlib\np=pathlib.Path(__file__).with_suffix('.used')\nif sys.argv[1]=='rollback-info':print(json.dumps(dict(active='old' if p.exists() else 'new',previous=None if p.exists() else 'old')))\nelif sys.argv[1:]==['apply-rollback','new','old']:p.write_text('ok')\nelse:sys.exit(1)\n");f.close();
 int locks=0;RollbackPanel w([&]{++locks;return true;},[&]{--locks;},nullptr,helper);w.show();w.refresh();
 auto *l=w.findChild<QLabel*>("rollbackStatus");auto *b=w.findChild<QPushButton*>("rollbackAction");
 if(!waitFor([&]{return b->isVisible()&&l->text().contains("old");}))return 2;
 b->click();auto *dlg=w.findChild<QDialog*>();if(!dlg)return 3;
 auto button=[&](const QString &s){for(auto *x:dlg->findChildren<QPushButton*>())if(x->text()==s)return x;return (QPushButton*)nullptr;};
 if(!button("取消"))return 4;button("取消")->click();QTest::qWait(40);if(locks||QFile::exists(d.filePath("entry.used")))return 5;
 b->click();dlg=w.findChild<QDialog*>();if(!dlg||!button("确认回滚"))return 6;button("确认回滚")->click();
 if(!waitFor([&]{return l->text()=="无回滚包可用"&&!b->isVisible()&&locks==0;}))return 7;
 RollbackPanel revisit([]{return false;},[]{},nullptr,helper);revisit.show();revisit.refresh();
 if(!waitFor([&]{return revisit.findChild<QLabel*>("rollbackStatus")->text()=="无回滚包可用"&&!revisit.findChild<QPushButton*>("rollbackAction")->isVisible();}))return 8;
 QFile::rename(helper,helper+".removed");revisit.refresh();
 if(!waitFor([&]{return revisit.findChild<QLabel*>("rollbackStatus")->text().contains("无法核验")&&!revisit.findChild<QPushButton*>("rollbackAction")->isVisible();}))return 9;
 return 0;
}
