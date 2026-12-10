#define PHASEONE_ALBUM_SHARE_FIXTURE
#include "../qt/album_share.h"
#include "../qt/album_photo.h"
#include <cstdlib>
static void check(bool ok,const char *why){if(!ok){qCritical("%s",why);std::exit(2);}}
struct AlbumShareFixture {
    static int run(bool light,bool compact){
        QWidget owner;owner.resize(compact?1280:1920,compact?720:1080);owner.setProperty("lightTheme",light);owner.show();
        AlbumShare share(&owner);
        QTimer::singleShot(60,&owner,[&]{
            auto *d=QApplication::activeModalWidget();check(d,"share chooser");
            QStringList labels;QList<QPushButton*> actions;
            for(auto *b:d->findChildren<QPushButton*>())if(b->isVisible()){actions<<b;labels<<b->text();}
            check(labels.contains("发送到智能设备")&&labels.contains("发送到远程存储")&&labels.contains("移动到 SD 卡")&&labels.contains("取消"),"share actions");
            auto *source=d->findChild<QLabel*>("shareSourceText");check(source&&source->text()=="机内存储","source");
            auto *raw=d->findChild<QCheckBox*>();check(raw&&raw->text()=="包含 RAW","RAW remains separate");
            for(auto *b:actions)if(b->text()=="取消"){
                check(b->height()>=60&&d->rect().contains(QRect(b->mapTo(d,QPoint{}),b->size())),"cancel footer fits");b->click();return;
            }
            check(false,"missing cancel");
        });
        share.choose({QJsonObject{{"jpeg","/fixture/a.jpg"},{"raw","/fixture/a.IIQ"}}},"internal",{});
        share.operation=new TouchSettings::OperationDialog(&owner,"fixture",{}, {},{},false);
        QJsonArray rows;
        for(int i=0;i<21;++i)rows.append(QString(21,i%2?'1':'0'));
        share.ready({{"wifi_qr",rows},{"qr",rows},{"ssid","DigiBack_Fixture"},{"password","Fixture password"},{"url","http://digiback.local/"},{"ip_url","http://10.42.0.1/"}});
        check(bool(share.download),"smart sharing QR dialog");
        {
            auto *d=share.download.data();QCoreApplication::processEvents();
            const auto has=[&](const QString &value){for(auto *l:d->findChildren<QLabel*>())if(l->text()==value&&l->isVisible())
                return d->rect().contains(QRect(l->mapTo(d,QPoint{}),l->size()));return false;};
            check(has("DigiBack_Fixture")&&has("Fixture password")&&has("http://digiback.local/")&&has("http://10.42.0.1/"),"SSID/password/exact URL/backup fit");
            for(const char *id:{"shareWifiQr","shareDownloadQr"}){
                auto *qr=d->findChild<QLabel*>(id);check(qr&&!qr->pixmap(Qt::ReturnByValue).isNull(),"both QR matrices render");
            }
            for(auto *b:d->findChildren<QPushButton*>())if(b->text()=="结束共享")
                check(b->height()>=60&&d->rect().contains(QRect(b->mapTo(d,QPoint{}),b->size())),"end footer fits");
            d->hide();
        }
        AlbumPhoto photo(&owner);photo.resize(owner.size());photo.show();
        photo.frame.entry.jpeg="/fixture/long-file-name-example.jpg";photo.frame.image.pixels=QImage(200,160,QImage::Format_RGB32);
        photo.frame.image.pixels.fill(Qt::white);photo.frame.image.sourceSize={8000,6000};
        auto &exif=photo.frame.image.exif;exif.present=true;exif.readable=true;
        exif.fields=QStringList{"制造商  Phase One","型号  H25","收图时间  2026-12-10 14:27","ISO  100","曝光时间  1/125 s","光圈  f/8","焦距  80 mm","方向  8"};
        photo.updateInfo();photo.showDetails(true,false);QCoreApplication::processEvents();
        auto *info=photo.findChild<QLabel*>("albumPhotoInfo");
        check(info&&info->text().contains("拍摄时间  没有记录")&&info->text().contains("收图时间  2026")&&info->text().contains("方向  8")&&info->text().contains("8000 × 6000"),"exact EXIF and separate missing capture");
        auto *button=photo.findChild<QPushButton*>("albumDetailsClose");check(button&&button->isVisible(),"close details");
        check(button->parentWidget()->rect().contains(QRect(button->mapTo(button->parentWidget(),QPoint{}),button->size())),"pinned close fits");
        check(photo.scroll->verticalScrollBar()->maximum()>0||photo.scroll->viewport()->height()>=info->heightForWidth(info->width()),"overflow is scrollable");
        return 0;
    }
};
int main(int argc,char **argv){QApplication app(argc,argv);return AlbumShareFixture::run(app.arguments().contains("light"),app.arguments().contains("compact"));}
