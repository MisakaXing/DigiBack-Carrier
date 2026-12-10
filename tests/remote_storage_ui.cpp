#include "../qt/album_share.h"
#include <QApplication>
#include <QFile>
#include <QMouseEvent>
#include <QTemporaryDir>

static void require(bool condition,const char *label){
    if(!condition){qCritical("%s",label);std::exit(1);}
}

static QPushButton *button(QWidget *w,const QString &name){
    if(!w)return nullptr;
    for(auto *b:w->findChildren<QPushButton*>())
        if (b->isVisible()&&(b->objectName()==name||b->text()==name))return b;
    return nullptr;
}

int main(int argc,char **argv){
    QApplication app(argc,argv);
    TouchMotion::setReduced(qEnvironmentVariableIsSet("PHASEONE_TEST_SAVING"));
    auto tap=[](QWidget *target,const QPointF &point){
        QMouseEvent press(QEvent::MouseButtonPress,point,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease,point,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(target,&press);QApplication::sendEvent(target,&release);
    };
    QTemporaryDir scratch;
    require(scratch.isValid(),"temporary fixture directory");
    QFile helper(scratch.filePath("helper.py"));
    require(helper.open(QIODevice::WriteOnly),"helper fixture");
    helper.write(R"PY(import json, sys, time, os
from pathlib import Path
root = Path(__file__).parent
data = json.load(sys.stdin)
cmd = sys.argv[1]
servers = [dict(id="offline", name="断线目标", protocol="ftps", directory="/", supported=True),
           dict(id="nas", name="工作室", protocol="webdav", directory="/photos", supported=True)]
servers.append(dict(id="slow", name="慢目标", protocol="sftp", directory="/", supported=True))
servers.append(dict(id="denied", name="权限目标", protocol="webdav", directory="/", supported=True))
protocols = [dict(id="webdav", supported=True), dict(id="sftp", supported=False), dict(id="smb", supported=True),
             dict(id="ftps", supported=True), dict(id="ftp", supported=True)]
if os.getenv("PHASEONE_TEST_SMB_FORM") and (root/"saved").exists():
    servers=[dict(json.loads((root/"saved").read_text()),id="nas",supported=True)]
if cmd == "remote-list":
    result = dict(servers=servers if (root/"saved").exists() else [], protocols=protocols)
elif cmd == "remote-save":
    (root/"saved").write_text(json.dumps(data))
    result = dict(servers=servers, protocols=protocols, saved_id="nas")
elif cmd == "remote-probe":
    sid = data["server"]
    with (root/"attempts").open("a") as log:
        log.write(sid + "\n")
    if sid=="slow":
        time.sleep(3)
        result = dict(status="red", message="连接超时")
    elif sid=="offline":
        result = dict(status="red", message="主机不可达")
    elif sid=="denied":
        attempts = root/"denied"
        count = int(attempts.read_text()) if attempts.exists() else 0
        attempts.write_text(str(count+1))
        result = dict(status="yellow", message="没有写权限")
    else:
        result = dict(status="green", message="可读写")
elif cmd == "remote-browse":
    if data["server"] == "offline":
        result = dict(error="远程存储响应超时")
    elif not data["folder"]:
        result = dict(folder="", folders=[dict(name="客户交付", path="客户交付")])
    elif data["folder"] == "客户交付":
        result = dict(folder="客户交付", folders=[])
    else:
        raise AssertionError(data)
elif cmd == "remote-conflicts":
    if os.getenv("PHASEONE_TEST_CONFLICT"):
        require_untouched = not (root/"sent").exists()
        assert require_untouched
        with (root/"conflict-checks").open("a") as log:
            log.write(data["folder"] + "\n")
        result = dict(conflicts=[dict(name="客户的超长照片文件名"*14+".IIQ",token="a"*64),
                                 dict(name="portrait.jpg",token="b"*64)],
                      can_replace=True, replace_reason="后台声明可以替换")
    else:
        result = dict(conflicts=[], can_replace=False)
elif cmd == "remote-send":
    (root/"sent").write_text(json.dumps(data))
    for n in (0,512,1024):
        print(json.dumps(dict(event="transfer",sent_bytes=n,total_bytes=1024,bytes_per_second=512)),flush=True)
        time.sleep(0.25)
    result = (dict(error="远程目录没有写权限", files=1, folder=data["folder"]) if (root/"fail").exists()
              else dict(files=2, folder=data["folder"]))
else:
    raise AssertionError(cmd)
print(json.dumps(result))
)PY");
    helper.close();
    const bool conflictRun=qEnvironmentVariableIsSet("PHASEONE_TEST_CONFLICT");
    if(conflictRun){
        QFile saved(scratch.filePath("saved"));
        require(saved.open(QIODevice::WriteOnly),"preseed existing remote profile");
        saved.write("{}");
    }
    const bool cancelRun=qEnvironmentVariableIsSet("PHASEONE_TEST_REMOTE_CANCEL");
    const bool fail=qEnvironmentVariableIsSet("PHASEONE_TEST_REMOTE_FAILURE");
    if(fail){QFile marker(scratch.filePath("fail"));require(marker.open(QIODevice::WriteOnly),"failure fixture");}
    qputenv("PHASEONE_SHARE_HELPER",helper.fileName().toUtf8());
    struct OwnerBackdrop final:QWidget {
        void paintEvent(QPaintEvent *)override{QPainter p(this);p.fillRect(rect(),QColor("#194c75"));}
    } owner;
    const bool compact=qEnvironmentVariableIsSet("PHASEONE_TEST_COMPACT");
    owner.resize(compact?1280:1920,compact?720:1080);
    owner.setWindowFlag(Qt::FramelessWindowHint);
    // The actual shell, unlike a bare QWidget fixture, sets an inherited
    // content-height rule for every QLineEdit.
    owner.setStyleSheet("QComboBox,QSpinBox,QLineEdit{background:#282d32;border:1px solid #444c54;padding:10px;min-height:40px;}");
    owner.move(0,0);
    if(qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT")){
        QPalette p=owner.palette();p.setColor(QPalette::Window,Qt::white);p.setColor(QPalette::WindowText,Qt::black);owner.setPalette(p);
        if(!qEnvironmentVariableIsSet("PHASEONE_TEST_THEME_FALLBACK"))owner.setProperty("lightTheme",true);
    }
    if(!qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT"))owner.setProperty("lightTheme",false);
    owner.show();
    // Production modal: sample actual geometry across both directions. A cast,
    // timer completion, or visible destination alone would miss a hard cut.
    if(!conflictRun){
        TouchSettings::CardDialog card(&owner,"Entry / return",560,false);
        QSet<int> entering,leaving; int completed=0;
        QObject::connect(&card,&QDialog::finished,[&]{++completed;});
        QTimer sample;
        QObject::connect(&sample,&QTimer::timeout,[&]{
            (card.property("sheetLeaving").toBool()?leaving:entering).insert(card.y());
        });
        sample.start(4);
        QTimer::singleShot(200,&card,[&]{card.accept();card.reject();});
        require(card.exec()==QDialog::Accepted&&completed==1,"rapid accept/reject keeps first result once");
        require(entering.size()>=3&&leaving.size()>=3,"card entry and exit each render intermediate positions");
    }
    AlbumShare sharing(&owner);
    int protocolPass=0;bool pickerOpened=false;
    int conflictVisits=0;bool cancelledConflict=false;
    int step=0;bool retried=false,askedKeyboard=false;int editorPhase=0;QElapsedTimer fast, focusWindow;
    int closedPanelY=-1, closedDockBottom=-1;
    QTimer driver;
    QObject::connect(&driver,&QTimer::timeout,&owner,[&]{
        auto *d=QApplication::activeModalWidget();
        if(!d||d->property("sheetLeaving").toBool())return;
        const auto page=d->property("remotePage").toString();
        if(page=="servers"||page=="manage"||page=="folders"){
            require(d->width()==(compact?1240:1428),"main remote panel has approved width");
            require(d->height()==(compact?676:968),"main remote panel has approved height");
        }
        auto press=[&](const QString &id){auto *b=button(d,id);if(!b||!b->isEnabled())return false;++step;QTimer::singleShot(0,b,[b]{b->click();});return true;};
        auto text=[&]{QString result;for(auto *l:d->findChildren<QLabel*>())if(l->isVisible())result+=l->text()+"\n";return result;};
        // Drive the real chooser entered from Add, not a standalone wheel.
        if(step==3&&page=="protocol"){
            auto *wheel=d->findChild<QWidget*>("remoteProtocolWheel");
            auto *choices=d->findChild<QComboBox*>("remoteProtocolChoices");
            require(wheel&&choices&&wheel->isVisible()&&!choices->isVisible(),"uses touch wheel, not combo popup");
            require(d->property("lightTheme").toBool()==qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT"),"wheel agrees with owner theme");
            auto down=[&]{QKeyEvent key(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);QApplication::sendEvent(wheel,&key);};
            if(protocolPass==0||protocolPass==1){
                require(choices->currentData()=="webdav","wheel starts at current protocol");
                down();
                require(choices->currentData()=="smb","wheel skips unavailable protocol");
                if(protocolPass==0){
                    auto *b=button(d,"remoteProtocolCancel");++protocolPass;pickerOpened=false;b->click();return;
                }
            }else if(protocolPass==2){
                require(choices->currentData()=="smb","reopen starts at confirmed selection");
                QPoint center=wheel->rect().center();
                QMouseEvent p(QEvent::MouseButtonPress,center,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                QApplication::sendEvent(wheel,&p);
                QPoint end=center+QPoint(0,wheel->height()*2/3);
                QMouseEvent m(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
                QMouseEvent r(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
                QApplication::sendEvent(wheel,&m);QApplication::sendEvent(wheel,&r);
                require(choices->currentData()=="webdav","drag commits a draft selection");
            }
            auto *b=button(d,"remoteProtocolApply");require(b&&b->isEnabled(),"protocol selection can confirm");
            ++protocolPass;pickerOpened=false;b->click();return;
        }
        if(step==0&&d->windowTitle().startsWith("共享 ")){
            for(auto *c:d->findChildren<QCheckBox*>())if(c->text()=="包含 RAW")c->setChecked(true);
            if(press("发送到远程存储")&&conflictRun)step=4;
        }else if(step==1&&page=="servers"&&text().contains("设置")){
            press("remoteManage");
        }else if(step==2&&page=="manage"){
            press("remoteManage");
        }else if(step==3&&page=="editor"){
            auto *name=d->findChild<QLineEdit*>("name");
            auto *host=d->findChild<QLineEdit*>("host");
            if(!name||!host)return;
            if(protocolPass<3){
                if(pickerOpened)return;
                auto *b=button(d,"remoteProtocol");if(!b||!b->isEnabled())return;
                auto *port=d->findChild<QLineEdit*>("port");
                if(protocolPass==0)port->setText("8443");
                if(protocolPass==1)require(port->text()=="8443"&&b->text().contains("WebDAV"),"cancel preserves custom port");
                if(protocolPass==2)require(port->text()=="445"&&!d->findChild<QLineEdit*>("share")&&d->findChild<QPushButton*>("remoteFieldLabel_directory")->text().contains("选填"),"SMB selection updates port and shared-folder field");
                if(protocolPass==2&&qEnvironmentVariableIsSet("PHASEONE_TEST_SMB_FORM")){
                    auto *dir=d->findChild<QLineEdit*>("directory");auto *save=button(d,"remoteSave");
                    name->setText("Studio");host->setText("localhost");port->clear();require(dir->text()=="/","SMB default namespace root");
                    require(save->isEnabled(),"SMB namespace root accepted");
                    dir->setText("/Photos/../escape");require(!save->isEnabled(),"parent traversal rejected");
                    dir->setText("/Photos/2026");require(save->isEnabled(),"blank port and credentials allow saving SMB");
                    ++step;QTimer::singleShot(0,save,[save]{save->click();});return;
                }
                pickerOpened=true;QTimer::singleShot(0,b,[b]{b->click();});return;
            }
            require(d->findChild<QLineEdit*>("port")->text()=="443"&&!d->findChild<QLineEdit*>("share"),"restores webdav defaults after switch");
            if(!askedKeyboard){
                askedKeyboard=true;focusWindow.start();
                auto *panel=d->findChild<QWidget*>("remoteEditorPanel");
                require(panel&&panel->width()*100<=owner.width()*86&&panel->width()*100>=owner.width()*80,"closed editor leaves visible side margins");
                closedPanelY=panel->y();closedDockBottom=d->height();
                require(d->mask().boundingRect().height()<=owner.height()-100,"visible closed card not near full-screen");
                const auto capture=qEnvironmentVariable("PHASEONE_TEST_REMOTE_CAPTURE");
                if(!capture.isEmpty())d->grab().save(capture+"/editor-closed.png");
                auto *label=button(d,"remoteFieldLabel_name");
                require(label&&!d->findChild<QPushButton*>("remoteAdvanced"),"name title tappable; no advanced toggle");
                tap(label,label->rect().center());
                return;
            }
            auto *dock=d->findChild<QWidget*>("touchKeyboardDock");
            auto *motionKeys=dock?dock->findChild<QLabel*>("keyboardMotionKeys"):nullptr;
            if(motionKeys&&motionKeys->isVisible())return;
            if(editorPhase==4){
                const int y=d->findChild<QWidget*>("remoteEditorPanel")->y();
                require(!dock->isVisible()&&y==closedPanelY&&d->mask().boundingRect().height()<=owner.height()-100,
                        "Done closes the dock and restores the card after the closing slide");
                name->setText("工作室");host->setText("127.0.0.1");
                require(!button(d,"remoteSave")->isEnabled(),"new non-ASCII name rejected");
                name->setText("Studio");host->setText("127.0.0.1");
                auto *save=button(d,"remoteSave");
                require(save&&save->height()>=80,"Save retains a large visible hit target");
                press("remoteSave");return;
            }
            require(dock&&dock->isVisible(),"keyboard is visible on the next UI turn");
            auto *surface=dock->findChild<QWidget*>("touchKeyboardSurface");
            require(surface,"remote editor has a live keyboard surface");
            if(editorPhase==0){
                auto *panel=d->findChild<QWidget*>("remoteEditorPanel");
                const QPoint keyPixel(dock->width()/2,dock->y()+4);
                require(panel->y()==12&&dock->geometry().bottom()<closedDockBottom
                            &&d->mask().contains(keyPixel),
                        "card and keyboard move directly to final visible geometry");
            }
            auto *port=d->findChild<QLineEdit*>("port");
            auto *directory=d->findChild<QLineEdit*>("directory");
            auto *scroll=d->findChild<QScrollArea*>();
            require(scroll&&port&&directory&&directory->isVisible(),"mount directory is on the main form");
            if(!compact)require(scroll->verticalScrollBar()->maximum()==0,"1080p keyboard-open editor fits without vertical scrolling");
            require(directory->text()=="/","mount directory defaults to root");
            for(auto *field:d->findChildren<QLineEdit*>())
                if(field->isVisible())require(field->height()>=(compact?72:96),
                                              "all visible edit fields override the inherited shell minimum");
            auto *current=editorPhase==0?name:editorPhase==1?host:editorPhase==2?port:directory;
            if(!current->hasFocus())return;
            const auto visible=QRect(scroll->viewport()->mapToGlobal(QPoint()),scroll->viewport()->size());
            const auto fieldRect=QRect(current->mapToGlobal(QPoint()),current->size());
            if(!visible.contains(fieldRect)){
                if(focusWindow.elapsed()<500)return;
                qCritical()<<"field"<<current->objectName()<<"viewport"<<visible<<"editor"<<fieldRect;
                require(false,"focused editor is fully inside actual scroll viewport");
            }
            auto *panel=d->findChild<QWidget*>("remoteEditorPanel");
            auto *footer=d->findChild<QWidget*>("remoteEditorFooter");
            require(panel&&footer&&panel->width()==footer->width(),"form and Save footer have the same bounded width");
            if(dock->width()<owner.width()-20&&focusWindow.elapsed()<500)return;
            qInfo()<<"open geometry"<<d->size()<<panel->size()<<dock->size()<<owner.size();
            require(panel->width()*100<=owner.width()*86&&panel->width()*100>=owner.width()*80&&dock->width()>=owner.width()-20,"only keyboard spans display width");
            require(qAbs(panel->mapToGlobal(panel->rect().center()).x()-owner.mapToGlobal(owner.rect().center()).x())<4,
                    "form stays horizontally centered");
            require(footer->mapToGlobal(QPoint(0,footer->height())).y()<=dock->mapToGlobal(QPoint()).y(),
                    "Save footer is fully above the dock");
            if(editorPhase==0){
                const auto frame=[&](QWidget *w){return QRect(w->mapTo(d,QPoint()),w->size());};
                const auto dockRect=frame(dock),cardRect=frame(panel);
                const auto screenshot=d->grab().toImage();
                const auto expected=qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT")?QColor("#f9fbfe"):QColor("#22272f");
                require(screenshot.pixelColor(cardRect.left()+12,cardRect.top()+40)==expected,
                        "editor title backing is opaque and matches the rest of the theme");
                require(!d->testAttribute(Qt::WA_TranslucentBackground),"editor uses a native opaque backing surface");
                if(QGuiApplication::platformName()=="xcb"){
                    QGuiApplication::sync();
                    auto *screen=QGuiApplication::primaryScreen();
                    const auto root=screen->grabWindow(0).toImage();
                    const QPoint outside=d->mapToGlobal(QPoint(4,cardRect.center().y()));
                    const QPoint inside=d->mapToGlobal(QPoint(cardRect.left()+12,cardRect.top()+40));
                    require(root.valid(outside)&&root.valid(inside),"samples inside native desktop");
                    require(root.pixelColor(outside).rgb()==QColor("#194c75").rgb(),
                            "native window shape exposes the underlying owner");
                    require(root.pixelColor(inside).rgb()==expected.rgb(),"native title panel paints opaque pixels without a compositor");
                }

                require(!d->mask().contains(QPoint(4,cardRect.center().y())),"X11 window mask excludes gap beside card");
                for(const auto &letter:{QString("q"),QString("p")}){
                    QPushButton *hit=nullptr;
                    for(auto *key:dock->findChildren<QPushButton*>("touchKeyboardKey"))
                        if(key->isVisible()&&key->text()==letter)hit=key;
                    require(hit,"edge key is present");
                    const QPoint where=hit->mapTo(d,hit->rect().center());
                    require(dockRect.contains(where)&&!cardRect.contains(where)&&d->mask().contains(where)
                        &&d->childAt(where)==hit,"left/right keys render and hit-test beyond the card");
                    tap(hit,hit->rect().center());
                }
                require(name->text()=="qp","edge touches enter text into active field");
            }
            const auto capture=qEnvironmentVariable("PHASEONE_TEST_REMOTE_CAPTURE");
            if(!capture.isEmpty())d->grab().save(capture+
                (editorPhase==0?"/editor.png":editorPhase==1?"/editor-host.png":editorPhase==2?"/editor-port.png":"/editor-directory.png"));
            if(editorPhase==0){
                ++editorPhase;focusWindow.restart();button(d,"touchKeyboardNext")->click();return;
            }
            if(editorPhase==1){
                ++editorPhase;focusWindow.restart();button(d,"touchKeyboardNext")->click();return;
            }
            if(editorPhase==2){
                ++editorPhase;focusWindow.restart();button(d,"touchKeyboardNext")->click();return;
            }
            ++editorPhase;button(d,"touchKeyboardDone")->click();return;
        }else if(qEnvironmentVariableIsSet("PHASEONE_TEST_SMB_FORM")&&step>=4){
            if(step==4&&page=="manage"){
                auto *list=d->findChild<QListWidget*>("remoteServers");if(!list||list->count()!=1)return;
                QFile f(scratch.filePath("saved"));require(f.open(QIODevice::ReadOnly),"SMB profile saved");
                const auto j=QJsonDocument::fromJson(f.readAll()).object();
                require(j["share"]=="Photos"&&j["directory"]=="/2026"&&j["port"]==445&&j["user"]==""&&j["password"]=="","exact guest SMB save RPC");
                list->setCurrentRow(0);press("remoteEdit");
            }else if(step==5&&page=="editor"){
                auto *dir=d->findChild<QLineEdit*>("directory");
                require(dir&&dir->text()=="/Photos/2026"&&!d->findChild<QLineEdit*>("share"),"existing split SMB profile reopens as one path");
                dir->setText("/Photos");press("remoteSave");
            }else if(step==6&&page=="manage"){
                QFile f(scratch.filePath("saved"));require(f.open(QIODevice::ReadOnly),"SMB edit saved");
                const auto j=QJsonDocument::fromJson(f.readAll()).object();
                require(j["share"]=="Photos"&&j["directory"]=="/"&&!j.contains("password"),"same-endpoint edit retains stored secret by omission");
                std::exit(0);
            }
        }else if(step==4&&page=="manage"){
            auto *list=d->findChild<QListWidget*>("remoteServers");
            if(!list||list->count()!=4||!list->item(1)->data(Qt::UserRole+4).toString().contains("可用"))return;
            QFile log(scratch.filePath("attempts"));
            require(log.open(QIODevice::ReadOnly)&&log.readAll()=="nas\n","only newly saved profile auto-probed in Settings");
            require(button(d,"remoteTest")&&button(d,"remoteTest")->isEnabled(),"manual Test visible in Settings");
            auto *back=button(d,"remoteBack");require(back,"return to chooser");
            QTimer::singleShot(0,back,[back]{back->click();});
        }else if(step==4&&page=="servers"){
            auto *list=d->findChild<QListWidget*>("remoteServers");
            if(!list||list->count()!=4)return;
            if(!fast.isValid())fast.start();
            if(!list->item(0)->data(Qt::UserRole+4).toString().contains("不可用")||!list->item(1)->data(Qt::UserRole+4).toString().contains("可用")||
               !list->item(3)->data(Qt::UserRole+4).toString().contains("读写异常"))return;
            require(list->item(2)->data(Qt::UserRole+4).toString().contains("检查中"),"slow probe does not gate other rows");
            require(list->itemWidget(list->item(0))->findChild<QLabel*>("remoteItemStatus")->text().startsWith("●")&&
                    list->itemWidget(list->item(1))->findChild<QLabel*>("remoteItemStatus")->text().startsWith("●")&&
                    list->itemWidget(list->item(3))->findChild<QLabel*>("remoteItemStatus")->text().startsWith("●"),
                    "three status indicators present");
            if(!retried){
                retried=true;list->setCurrentRow(3);
                auto *test=button(d,"remoteTest");require(test&&test->isEnabled(),"manual Test visible in chooser");test->click();
                emit list->itemClicked(list->item(3));
                require(text().contains("验证"),"yellow row tap retries without navigation");return;
            }
            require(fast.elapsed()<2600,"slow probe must not delay taps");
            const auto capture=qEnvironmentVariable("PHASEONE_TEST_REMOTE_CAPTURE");
            tap(list->viewport(),list->visualItemRect(list->item(1)).center());
            require(list->currentRow()==1,"touching green row selects it without auto-browsing");
            require(button(d,"remoteTest")->isEnabled(),"green row remains testable");
            require(button(d,"remoteBrowse")->text()=="打开远程存储","server chooser action uses the remote-storage label");
            require(button(d,"remoteBrowse")->isEnabled(),"green selection enables primary folder action");
            const bool light=qEnvironmentVariableIsSet("PHASEONE_TEST_LIGHT");
            const QColor surface(light?"#f9fbfe":"#22272f");
            const auto pixels=d->grab().toImage();
            require(pixels.pixelColor(d->width()/2,0)==surface&&
                    pixels.pixelColor(0,d->height()/2)==surface,
                    "server chooser has no rectangular shell outline");
            require(!d->mask().contains(QPoint(0,0))&&d->mask().contains(QPoint(d->width()/2,0)),
                    "opaque native chooser retains rounded corners");
            auto *selected=list->itemWidget(list->currentItem());
            const QPoint edge=selected->mapTo(d,QPoint(0,selected->height()/2));
            require(pixels.pixelColor(edge)==QColor(light?"#074f9e":"#82c2ff")&&
                    pixels.pixelColor(selected->mapTo(d,QPoint(0,0)))==surface,
                    "rounded selected row retains accent, square corner matches surrounding surface");
            if(!capture.isEmpty())d->grab().save(capture+"/servers.png");
            press("remoteBrowse");
        }else if(step==5&&page=="folders"){
            auto *list=d->findChild<QListWidget*>("remoteFolders");
            if(!list||list->count()!=1||!list->item(0)->text().contains("客户交付"))return;
            ++step;QTimer::singleShot(0,list,[list,d]{emit list->itemClicked(list->item(0));d->findChild<QPushButton*>("remoteOpenFolder")->click();});
        }else if(step==6&&page=="folders"){
            auto *path=d->findChild<QLabel*>("remotePath");
            auto *save=d->findChild<QPushButton*>("remoteChooseFolder");
            if(path&&path->text().contains("/photos/客户交付")&&save&&save->isEnabled()){
                const auto capture=qEnvironmentVariable("PHASEONE_TEST_REMOTE_CAPTURE");
                if(!capture.isEmpty())d->grab().save(capture+"/folders.png");
                press("remoteChooseFolder");}
        }else if(conflictRun&&step==7&&page=="conflicts"){
            if(conflictVisits==1&&!cancelledConflict)return;
            require(!QFile::exists(scratch.filePath("sent")),"preflight/cancel must not write");
            const auto visible=d->findChildren<QPushButton*>();
            int count=0;
            for(auto *b:visible)if(b->isVisible())++count;
            auto *cancel=button(d,"remoteConflictCancel"),*copy=button(d,"remoteConflictCopy");
            require(count==2&&cancel&&copy&&!button(d,"remoteConflictReplace"),"backend can_replace never exposes Replace");
            require(cancel->parentWidget()==copy->parentWidget(),"both actions in one card surface");
            for(auto *b:{copy,cancel}){
                auto bounds=QRect(b->mapTo(d,QPoint()),b->size());
                require(d->rect().contains(bounds)&&b->visibleRegion().contains(b->rect()),
                        "long basename does not obscure either action");
            }
            auto *nameList=d->findChild<QListWidget*>("remoteConflictNames");
            require(nameList&&nameList->textElideMode()==Qt::ElideMiddle&&nameList->count()==2,"long names elide inside bounded list");
            require(text().contains("原文件不变"),"clear promise that originals remain untouched");
            ++conflictVisits;
            if(conflictVisits==1){cancel->click();return;}
            const auto shot=qEnvironmentVariable("PHASEONE_TEST_CONFLICT_RENDER");
            if(!shot.isEmpty())require(d->grab().save(shot),"conflict screenshot saved");
            step=8;copy->click();step=7;
        }else if(conflictRun&&step==7&&page=="folders"&&conflictVisits==1&&!cancelledConflict){
            auto *save=button(d,"remoteChooseFolder");
            if(!save||!save->isEnabled())return;
            require(!QFile::exists(scratch.filePath("sent")),"cancel returns to folder without upload");
            cancelledConflict=true;save->click();
        }else if(step==7&&button(d,"开始发送")){
            require(text().contains("客户交付"),"confirmation names the selected folder");
            press("开始发送");
        }
    });
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog,&QTimer::timeout,&owner,[&]{qCritical("UI timed out at step %d",step);std::exit(2);});
    watchdog.start(18000);
    driver.start(30);
    sharing.choose(QJsonArray{QJsonObject{{"jpeg","/fixture/preview.jpg"},{"raw","/fixture/source.IIQ"}}},"internal",{});
    QFile sent(scratch.filePath("sent"));
    auto completed=[&]{return button(QApplication::activeModalWidget(),"完成")!=nullptr;};
    bool sawPrepare=false,sawHalf=false,didCancel=false;
    while((sharing.busy()||step<8||!sent.exists()||!completed())&&watchdog.isActive()){
        if(auto *dialog=QApplication::activeModalWidget()){
            const auto *m=dialog->findChild<QWidget*>("operationMark");
            if(m&&(m->property("operationState").toInt()==TouchSettings::StatusMark::Loading||
                   m->property("operationState").toInt()==TouchSettings::StatusMark::Transfer)&&!didCancel){
                auto *target=dialog->findChild<QLabel*>("transferDestination");
                require(target&&target->isVisible()&&target->text().contains("客户交付"),"destination persists through preparation and progress");
                auto *cancel=button(dialog,"取消发送");
                require(cancel&&cancel->isEnabled(),"cancel is immediately available");
                auto bounds=QRect(cancel->mapTo(dialog,QPoint()),cancel->size());
                require(dialog->rect().contains(bounds)&&cancel->visibleRegion().contains(cancel->rect()),
                        "cancel is fully within visible dialog without scrolling");
                require(cancel->parentWidget()==m->parentWidget(),
                        "cancel lives within the same card as progress");
            }
            for(const auto *label:dialog->findChildren<QLabel*>()){
                const auto text=label->text();
                sawPrepare|=m&&m->property("operationState")==int(TouchSettings::StatusMark::Loading)&&text=="准备发送中";
                sawHalf|=m&&m->property("operationState")==int(TouchSettings::StatusMark::Transfer)&&text.contains("50%")&&text.contains("512 B / 1.0 KiB")&&text.contains("512 B/s");
            }
        }
        if(cancelRun&&sawHalf&&!didCancel){
            auto *cancel=button(QApplication::activeModalWidget(),"取消发送");
            require(cancel,"cancel is present halfway through send");
            tap(cancel,cancel->rect().center());didCancel=true;
        }
        QEventLoop loop;
        QTimer::singleShot(25,&loop,&QEventLoop::quit);
        loop.exec();
    }
    require(sawPrepare&&sawHalf,"prepare spinner and measured 50% transmission are shown before outcome");
    QFile attempts(scratch.filePath("denied"));
    require(attempts.open(QIODevice::ReadOnly)&&attempts.readAll()=="2","one user retry; no duplicate probe");
    require(step==8&&sent.open(QIODevice::ReadOnly),"share sent only after confirmation");
    const auto result=QJsonDocument::fromJson(sent.readAll()).object();
    require(result.value("server")=="nas"&&result.value("folder")=="客户交付","RPC carries exact profile and folder");
    if(conflictRun){
        QFile checks(scratch.filePath("conflict-checks"));
        require(conflictVisits==2&&cancelledConflict&&checks.open(QIODevice::ReadOnly)&&
                checks.readAll().count('\n')==2,"save click checks twice across cancel/retry");
        require(result["conflict_policy"]=="copy"&&!result.contains("approved_conflicts"),
                "copy sent without replacement token or approval");
    }
    require(result.value("raw").toBool()&&result.value("selected").toArray().size()==1,"original file selection and RAW retained");
    auto *outcome=QApplication::activeModalWidget();
    auto *mark=outcome?outcome->findChild<QWidget*>("operationMark"):nullptr;
    require(mark&&mark->property("operationState").toInt()==((fail||cancelRun)?TouchSettings::StatusMark::Failure:TouchSettings::StatusMark::Success),
            "partial failure returned with exit code zero must not display success");
    if(qEnvironmentVariableIsSet("SEND_RENDER")){QEventLoop settled;QTimer::singleShot(320,&settled,&QEventLoop::quit);settled.exec();auto *done=button(outcome,"完成");qInfo()<<"completion parents"<<done->parentWidget()->objectName()<<done->parentWidget()->parentWidget()->objectName()<<done->geometry()<<outcome->size();outcome->grab().save(qEnvironmentVariable("SEND_RENDER"));}
    auto *inlineStatus=outcome->findChild<QLabel*>("transferStatus");
    auto *done=button(outcome,"完成");
    require(done&&mark&&done->parentWidget()==mark->parentWidget()&&
            qAbs(mark->mapTo(outcome,mark->rect().center()).x()-outcome->width()/2)<=1,
            "completion button and centrally placed checkmark occupy the same surface");
    require(outcome->rect().contains(QRect(done->mapTo(outcome,QPoint()),done->size()))&&
            done->visibleRegion().contains(done->rect()),"the entire completion button is visible");
    require(inlineStatus&&inlineStatus->isVisible()&&outcome->findChild<QLabel*>("transferDestination")->isVisible(),
            "target and outcome remain on the same visible card");
    require(!button(outcome,"查看详情"),"no separate details affordance for a remote send");
    if(cancelRun)
        require(didCancel&&inlineStatus->text().contains("已取消发送"),"inline cancellation receipt");
    else if(fail)
        require(inlineStatus->text().contains("远程目录没有写权限")&&inlineStatus->text().contains("已发送 1 个文件"),
                "inline partial error preserves the server reason and partial receipt");
    return 0;
}
