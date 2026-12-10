#define PHASEONE_REMOTE_FOLDER_FIXTURE
#include "../qt/album_share.h"
#include <cstdlib>
static void check(bool ok,const char *why){if(!ok){qCritical("%s",why);std::exit(2);}}
struct RemoteFolderUiFixture {
    static int run(bool light,bool compact){
        QWidget owner;owner.resize(compact?1280:1920,compact?720:1080);owner.setProperty("lightTheme",light);owner.show();
        QTemporaryDir tmp;check(tmp.isValid(),"scratch");
        QFile helper(tmp.filePath("fixture.py"));check(helper.open(QIODevice::WriteOnly),"helper");
        helper.write(R"PY(import json,sys,time
from pathlib import Path
r=json.load(sys.stdin); f=r.get("folder",""); cmd=sys.argv[1]
if cmd=="remote-mkdir":
    assert f=="Shoot" and r["name"]=="Day 2"
    out={"folder":"Shoot/Day 2"}
elif cmd=="remote-browse":
    out={"folder":f,"namespace_root":not f,
         "folders":[{"name":s,"path":s} for s in ["Shoot"]+["Share %d"%i for i in range(40)]] if not f else []}
elif cmd=="remote-conflicts":
    assert f=="Shoot/Day 2" and r["selected"]
    marker=Path(__file__).with_name("conflict-calls")
    n=int(marker.read_text())+1 if marker.exists() else 1
    marker.write_text(str(n))
    time.sleep(0.12)
    out={"error":"检查失败，可重试"} if n==1 else {"conflicts":[{"name":"same.jpg","token":"version"}],"can_replace":True}
else: raise ValueError(cmd)
print(json.dumps(out))
)PY");
        helper.close();qputenv("PHASEONE_SHARE_HELPER",helper.fileName().toUtf8());
        AlbumShare share(&owner);QJsonObject data{{"selected",QJsonArray{QJsonObject{{"jpeg","/fixture/same.jpg"}}}}};QString shown;int phase=0;
        QTimer poll;QObject::connect(&poll,&QTimer::timeout,&owner,[&]{
            auto *d=QApplication::activeModalWidget();if(!d||d->property("sheetLeaving").toBool())return;
            const auto page=d->property("remotePage").toString();
            auto button=[&](const char *id){return d->findChild<QPushButton*>(id);};
            if(phase==0&&page=="folders"){
                auto *list=d->findChild<QListWidget*>("remoteFolders");if(!list||list->count()<20)return;
                check(!button("remoteChooseFolder")->isEnabled()&&!button("remoteNewFolder")->isEnabled(),"server root not selectable or writable");
                const auto first=list->visualItemRect(list->item(0)).center();
                const auto second=list->visualItemRect(list->item(1)).center();
                auto mouse=[&](QEvent::Type type,QPoint pos){
                    const bool moving=type==QEvent::MouseMove;
                    QMouseEvent e(type,pos,moving?Qt::NoButton:Qt::LeftButton,
                        type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
                    QApplication::sendEvent(list->viewport(),&e);
                };
                auto tap=[&](QPoint p){mouse(QEvent::MouseButtonPress,p);mouse(QEvent::MouseButtonRelease,p);};
                mouse(QEvent::MouseButtonPress,first);mouse(QEvent::MouseMove,first+QPoint(60,0));
                mouse(QEvent::MouseButtonRelease,first);
                check(!button("remoteOpenFolder")->isEnabled()&&list->selectedItems().isEmpty(),"swipe returning to original row does not select");
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
                auto finger=[&](QEvent::Type type,QEventPoint::State state,QPoint pos){
                    QTouchEvent e(type,nullptr,Qt::NoModifier,{QEventPoint(0,state,pos,list->viewport()->mapToGlobal(pos))});
                    QApplication::sendEvent(list->viewport(),&e);
                };
                finger(QEvent::TouchBegin,QEventPoint::Pressed,first);
                finger(QEvent::TouchUpdate,QEventPoint::Updated,first+QPoint(60,0));
                finger(QEvent::TouchEnd,QEventPoint::Released,first);
                check(!button("remoteOpenFolder")->isEnabled()&&list->selectedItems().isEmpty(),"Qt touch swipe does not select");
                finger(QEvent::TouchBegin,QEventPoint::Pressed,first);
                finger(QEvent::TouchEnd,QEventPoint::Released,first);
#else
                tap(first);
#endif
                check(button("remoteOpenFolder")->isEnabled()&&list->currentRow()==0,"single tap selects without opening");
                const auto v=list->viewport();
                const QColor base(light?"#f9fbfe":"#22272f");
                const QColor selected(light?"#e7f1ff":"#203954");
                auto visible=[&]{return v->grab().toImage();};
                const QPoint roundedCorner(5,list->visualItemRect(list->item(0)).top()+2);
                const QPoint blankRowPoint(v->width()-35,first.y());
                auto pixels=visible();
                check(pixels.pixelColor(roundedCorner)==base&&pixels.pixelColor(blankRowPoint)==selected,
                      "selection is rounded and uses the accent surface without an outer rectangle");
                auto *position=list->verticalScrollBar();
                position->setValue(position->maximum());
                pixels=visible();
                check(pixels.pixelColor(blankRowPoint)==base&&!list->findChild<QWidget*>("settingsListGpu"),
                      "scrolled viewport repaints stale selected pixels without an overlay");
                position->setValue(0);
                tap(second);
                check(!button("remoteNewFolder")->isEnabled()&&list->currentRow()==1,"rapid tap on another row cannot open");
                tap(first);++phase;
                mouse(QEvent::MouseButtonDblClick,first);mouse(QEvent::MouseButtonRelease,first);
            }else if(phase==1&&page=="folders"&&button("remoteNewFolder")->isEnabled()){
                ++phase;auto *b=button("remoteNewFolder");QTimer::singleShot(0,b,[b]{b->click();});
            }else if(phase==2&&page=="mkdir"){
                auto *e=d->findChild<QLineEdit*>("remoteFolderName");
                auto *kb=d->findChild<QWidget*>("touchKeyboardDock");
                if(!e||!kb||!kb->isVisible())return;
                check(e->mapToGlobal(QPoint(0,e->height())).y()<=kb->mapToGlobal(QPoint(0,0)).y(),"keyboard occludes name field");
                e->setText("../");check(!button("remoteCreateFolder")->isEnabled(),"invalid name");
                e->setText("x:");check(!button("remoteCreateFolder")->isEnabled(),"SMB forbidden char");
                e->setText("x.");check(!button("remoteCreateFolder")->isEnabled(),"SMB trailing dot");
                e->setText("Day 2");++phase;button("remoteCreateFolder")->click();
            }else if(phase==3&&page=="folders"){
                auto *path=d->findChild<QLabel*>("remotePath");
                if(!path->text().contains("Shoot/Day 2")||!button("remoteChooseFolder")->isEnabled())return;
                check(!QFile::exists(tmp.filePath("conflict-calls")),"browsing must not trigger a same-name check");
                auto *save=button("remoteChooseFolder");
                ++phase;save->click();check(!save->isEnabled(),"pending check disables repeated clicks");save->click();
            }else if((phase==4||phase==6)&&page=="folders"){
                auto *save=button("remoteChooseFolder");if(!save->isEnabled())return;
                QFile marker(tmp.filePath("conflict-calls"));check(marker.open(QIODevice::ReadOnly),"check marker");
                check(marker.readAll()==(phase==4?"1":"2"),"only one check per click");
                ++phase;save->click();
            }else if((phase==5||phase==7)&&page=="conflicts"){
                auto *names=d->findChild<QListWidget*>("remoteConflictNames");
                check(names&&names->count()==1&&names->item(0)->text()=="same.jpg","prompt shows conflict only after check");
                if(phase==5){++phase;button("remoteConflictCancel")->click();}
                else{++phase;button("remoteConflictCopy")->click();}
            }
        });
        poll.start(30);QTimer::singleShot(12000,&owner,[&]{qCritical("stuck at %d",phase);std::exit(3);});
        check(share.pickRemoteFolder({{"id","nas"},{"name","NAS"},{"directory","/"},{"protocol","smb"}},data,shown),"selected result");
        check(phase==8&&data["folder"]=="Shoot/Day 2"&&data["conflict_policy"]=="copy"&&!data.contains("approved_conflicts"),"new folder retained and copy cannot authorize replacement");return 0;
    }
};
int main(int argc,char **argv){QApplication app(argc,argv);return RemoteFolderUiFixture::run(app.arguments().contains("light"),app.arguments().contains("compact"));}
