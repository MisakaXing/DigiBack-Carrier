#define PHASEONE_REMOTE_FOLDER_FIXTURE
#include "../qt/album_share.h"
#include <cstdlib>
static void check(bool ok,const char *why){if(!ok){qCritical("%s",why);std::exit(2);}}
struct RemoteFolderUiFixture {
    static int run(bool light,bool compact){
        QWidget owner;owner.resize(compact?1280:1920,compact?720:1080);owner.setProperty("lightTheme",light);owner.show();
        QTemporaryDir tmp;check(tmp.isValid(),"scratch");
        QFile helper(tmp.filePath("fixture.py"));check(helper.open(QIODevice::WriteOnly),"helper");
        helper.write(R"PY(import json,sys
r=json.load(sys.stdin); f=r.get("folder",""); cmd=sys.argv[1]
if cmd=="remote-mkdir":
    assert f=="Shoot" and r["name"]=="Day 2"
    out={"folder":"Shoot/Day 2"}
elif cmd=="remote-browse":
    out={"folder":f,"namespace_root":not f,
         "folders":[{"name":s,"path":s} for s in ["Shoot"]+["Share %d"%i for i in range(40)]] if not f else []}
else: raise ValueError(cmd)
print(json.dumps(out))
)PY");
        helper.close();qputenv("PHASEONE_SHARE_HELPER",helper.fileName().toUtf8());
        AlbumShare share(&owner);QJsonObject data;QString shown;int phase=0;
        QTimer poll;QObject::connect(&poll,&QTimer::timeout,&owner,[&]{
            auto *d=QApplication::activeModalWidget();if(!d||d->property("sheetLeaving").toBool())return;
            const auto page=d->property("remotePage").toString();
            auto button=[&](const char *id){return d->findChild<QPushButton*>(id);};
            if(phase==0&&page=="folders"){
                auto *list=d->findChild<QListWidget*>("remoteFolders");if(!list||list->count()<20)return;
                check(!button("remoteChooseFolder")->isEnabled()&&!button("remoteNewFolder")->isEnabled(),"server root not selectable or writable");
                auto *v=list->verticalScrollBar();v->setValue(v->maximum());v->setValue(0);
                // Even if a late synthetic itemClicked is delivered by the platform, no navigation occurs.
                emit list->itemClicked(list->item(1));check(!button("remoteChooseFolder")->isEnabled(),"scroll release must not change directory");
                emit list->itemClicked(list->item(0));check(button("remoteOpenFolder")->isEnabled(),"folder selection");
                ++phase;button("remoteOpenFolder")->click();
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
                ++phase;button("remoteChooseFolder")->click();
            }
        });
        poll.start(30);QTimer::singleShot(12000,&owner,[&]{qCritical("stuck at %d",phase);std::exit(3);});
        check(share.pickRemoteFolder({{"id","nas"},{"name","NAS"},{"directory","/"},{"protocol","smb"}},data,shown),"selected result");
        check(phase==4&&data["folder"]=="Shoot/Day 2","new folder kept selected");return 0;
    }
};
int main(int argc,char **argv){QApplication app(argc,argv);return RemoteFolderUiFixture::run(app.arguments().contains("light"),app.arguments().contains("compact"));}
