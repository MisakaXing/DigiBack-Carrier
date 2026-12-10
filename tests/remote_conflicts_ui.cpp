#define PHASEONE_REMOTE_FOLDER_FIXTURE
#include "../qt/album_share.h"
#include <cstdlib>
static void check(bool ok,const char *why){if(!ok){qCritical("%s",why);std::exit(2);}}
struct RemoteFolderUiFixture {
    static void run(bool light,bool compact,bool replace){
        QWidget owner;owner.resize(compact?1280:1920,compact?720:1080);owner.setProperty("lightTheme",light);owner.show();
        QTemporaryDir tmp;check(tmp.isValid(),"scratch");
        QFile helper(tmp.filePath("fixture.py"));check(helper.open(QIODevice::WriteOnly),"helper");
        helper.write(R"PY(import json,sys,os,time
r=json.load(sys.stdin); cmd=sys.argv[1]
if cmd=="remote-conflicts":
    assert r["server"]=="nas" and r["folder"]=="" and r["selected"][0]["jpeg"]=="/fixture/a.jpg"
    time.sleep(.28)
    replace=os.environ.get("FIXTURE_REPLACE")=="1"
    conflict={"name":"a.jpg"}
    if replace: conflict["token"]="test-etag"
    out={"conflicts":[conflict],"can_replace":replace,"replace_reason":"此连接不能安全替换"}
elif cmd=="remote-browse":
    out={"folder":r["folder"],"namespace_root":False,"folders":[]}
else: raise ValueError(cmd)
print(json.dumps(out))
)PY");
        helper.close();
        qputenv("PHASEONE_SHARE_HELPER",helper.fileName().toUtf8());
        qputenv("FIXTURE_REPLACE",replace?"1":"0");
        AlbumShare share(&owner);QString shown;int phase=0;bool sawChecking[2]={false,false};
        QJsonObject data{{"selected",QJsonArray{QJsonObject{{"jpeg","/fixture/a.jpg"}}}},{"medium","internal"}};
        QTimer poll;QObject::connect(&poll,&QTimer::timeout,&owner,[&]{
            auto *d=QApplication::activeModalWidget();if(!d||d->property("sheetLeaving").toBool())return;
            const auto page=d->property("remotePage").toString();
            auto button=[&](const char *id){return d->findChild<QPushButton*>(id);};
            if((phase==0||phase==2)&&page=="folders"){
                auto *store=button("remoteChooseFolder");if(!store)return;
                if(phase==2&&!store->isEnabled())return; // Nested conflict sheet still closing.
                for(const auto *l:d->findChildren<QLabel*>())
                    check(l->text()!="正在检查同名文件…","browsing must not check conflicts before Save");
                if(!store->isEnabled())return;
                ++phase;
                QTimer::singleShot(0,store,[store]{store->click();});
            }else if((phase==1||phase==3)&&page=="folders"){
                if(auto *store=button("remoteChooseFolder");store&&!store->isEnabled()){
                    for(const auto *l:d->findChildren<QLabel*>())
                        if(l->text()=="正在检查同名文件…")sawChecking[(phase-1)/2]=true;
                }
            }else if((phase==1||phase==3)&&page=="conflicts"){
                check(sawChecking[(phase-1)/2],"only a Save click starts a visible check");
                auto *no=button("remoteConflictCancel"),*overwrite=button("remoteConflictReplace"),*copy=button("remoteConflictCopy");
                check(no&&overwrite&&copy&&overwrite->isEnabled()==replace,"replacement availability");
                for(auto *b:{no,overwrite,copy}){
                    check(b->isVisible()&&d->rect().contains(QRect(b->mapTo(d,QPoint()),b->size())),"visible pinned conflict actions");
                }
                ++phase;
                (phase==2?no:replace?overwrite:copy)->click();
            }
        });
        poll.start(20);QTimer::singleShot(10000,&owner,[&]{qCritical("stuck at %d",phase);std::exit(3);});
        check(share.pickRemoteFolder({{"id","nas"},{"name","NAS"},{"directory","/"},{"protocol","webdav"}},data,shown),"selected result");
        check(sawChecking[0]&&sawChecking[1]&&phase==4&&data["conflict_policy"]==QString(replace?"replace":"copy"),"save rechecks after cancel and preserves final policy");
        check(data["approved_conflicts"].toArray().first().toObject()["name"]==QString("a.jpg"),"approved exact conflict");
    }
};
int main(int argc,char **argv){
    QApplication app(argc,argv);
    const bool light=app.arguments().contains("light"), compact=app.arguments().contains("compact");
    RemoteFolderUiFixture::run(light,compact,false);RemoteFolderUiFixture::run(light,compact,true);return 0;
}
