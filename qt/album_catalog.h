#pragma once

#include "album_exif.h"
#include "photo_output.h"
#include <QDir>
#include <QDirIterator>
#include <QHash>
#include <algorithm>
#include <atomic>
#include <queue>
#include <sys/stat.h>

namespace AlbumCatalog {
inline QSize scaledSize(QSize size,QSize limit){
    if(!limit.isValid()||(size.width()<=limit.width()&&size.height()<=limit.height()))return size;
    return size.scaled(limit,Qt::KeepAspectRatio).expandedTo(QSize(1,1));
}

inline QSize jpegSize(QImageReader &reader){
    auto size=reader.size();
    if(reader.transformation()&QImageIOHandler::TransformationRotate90)size.transpose();
    return size;
}

inline QSize embeddedSize(const QString &path){
    QFile file(path);
    using namespace PhotoOutput;
    const auto primary=primaryDirectory(file);
    const auto w=scalar(primary,256),h=scalar(primary,257);
    if(!w||!h||w>1024||h>1024)return {};
    QSize size(w,h);
    if(w==545&&h==409){
        const auto exif=directory(file,scalar(primary,34665));
        const auto fw=scalar(exif,40962),fh=scalar(exif,40963);
        if(fw&&fh&&fw<=65535&&fh<=65535){
            const auto frame=QSize(fw,fh).scaled(size,Qt::KeepAspectRatio);
            if(!frame.isEmpty())size=frame;
        }
    }
    const auto orientation=scalar(primary,274);
    if(orientation>=5&&orientation<=8)size.transpose();
    return size;
}

inline QByteArray mountId(QIODevice &mountinfo,QByteArray path){
    // mountinfo escapes these four bytes, including literal backslashes.
    path.replace("\\","\\134").replace(" ","\\040").replace("\t","\\011").replace("\n","\\012");
    struct Mount {QByteArray id,parent,point;};
    QList<Mount> matches;
    for(auto line=mountinfo.readLine();!line.isEmpty();line=mountinfo.readLine()){
        const auto fields=line.split(' ');
        if(fields.size()<6)continue;
        const auto &mount=fields[4];
        if(mount=="/"||path==mount||path.startsWith(mount+'/'))
            matches.append({fields[0],fields[1],mount});
    }
    // Follow the visible branch: an overmount can hide a mount deeper in
    // the path, and the parent of the process root need not be listed.
    const Mount *current=nullptr;
    for(const auto &mount:matches){
        if(current&&mount.point.size()>=current->point.size())continue;
        if(std::none_of(matches.cbegin(),matches.cend(),[&](const Mount &other){
            return other.id==mount.parent&&other.id!=mount.id;
        }))current=&mount;
    }
    while(current){
        const Mount *child=nullptr;
        for(const auto &mount:matches)
            if(mount.parent==current->id&&mount.id!=current->id&&
               (!child||mount.point.size()<child->point.size()))child=&mount;
        if(!child)return current->id;
        current=child;
    }
    return {};
}

inline QString volumeStamp(const QString &root){
    const QFileInfo info(root);
    const auto canonical=info.canonicalFilePath();
    struct stat statInfo{};
    if(canonical.isEmpty()||!info.isDir()||!info.isReadable()||
       ::stat(QFile::encodeName(canonical).constData(),&statInfo)!=0)return {};
    auto stamp=canonical+QChar::Null+QString::number(qulonglong(statInfo.st_dev))+':'+QString::number(qulonglong(statInfo.st_ino));
#ifdef Q_OS_LINUX
    QFile mountinfo("/proc/self/mountinfo");
    if(mountinfo.open(QIODevice::ReadOnly)){
        const auto id=mountId(mountinfo,QFile::encodeName(canonical));
        if(!id.isEmpty()&&mountinfo.error()==QFileDevice::NoError)stamp+=':'+QString::fromLatin1(id);
    }
#endif
    return stamp;
}

struct Version {
    QString path;
    qint64 mtime=0,size=0;
    static Version of(const QFileInfo &info){
        if(!info.isFile()||info.isSymLink())return {};
        const auto canonical=info.canonicalFilePath();
        if(canonical.isEmpty())return {};
        return {canonical,info.lastModified().toMSecsSinceEpoch(),info.size()};
    }
    QString key()const{return path+QChar::Null+QString::number(mtime)+':'+QString::number(size);}
};

struct Photo {
    QString jpeg,raw,root,stamp,volume;
    Version jpegVersion,rawVersion;
    QDateTime date;
    QSize dimensions;
    QString displayPath()const{return jpeg.isEmpty()?raw:jpeg;}
    QString id()const{return rawVersion.path.isEmpty()?jpegVersion.path:rawVersion.path;}
    QString key()const{return volume+QChar::Null+stamp+QChar::Null+jpegVersion.key()+QChar::Null+rawVersion.key();}
    QString displayName()const{
        auto stem=QFileInfo(raw.isEmpty()?jpeg:raw).completeBaseName();
        if(!raw.isEmpty()&&stem=="capture"&&!jpeg.isEmpty())stem=QFileInfo(jpeg).completeBaseName();
        return stem=="developed"||stem=="capture"?QFileInfo(displayPath()).dir().dirName():stem;
    }
    QJsonObject selection()const{return {{"jpeg",jpeg},{"raw",raw}};}
    bool current()const{
        return volumeStamp(root)==stamp&&!stamp.isEmpty()&&
               Version::of(QFileInfo(jpeg)).key()==jpegVersion.key()&&
               Version::of(QFileInfo(raw)).key()==rawVersion.key();
    }
};

struct Image {
    QImage pixels;
    QSize sourceSize;
    bool embedded=false;
    JpegExif exif;
};

inline Image decode(const Photo &photo,QSize limit){
    if(!photo.current())return {};
    Image result;
    if(!photo.jpeg.isEmpty()){
        QImageReader reader(photo.jpeg);
        reader.setAutoTransform(true);
        result.sourceSize=jpegSize(reader);
        if(!result.sourceSize.isEmpty()){
            const bool rotated=reader.transformation().testFlag(QImageIOHandler::TransformationRotate90);
            const auto scaled=scaledSize(result.sourceSize,limit);
            if(scaled!=result.sourceSize)reader.setScaledSize(rotated?scaled.transposed():scaled);
            result.pixels=reader.read();
        }
    }
    if(result.pixels.isNull()&&!photo.raw.isEmpty()){
        result.embedded=true;
        result.pixels=PhotoOutput::embedded(photo.raw,true);
        result.sourceSize=result.pixels.size();
    }
    if(!result.pixels.isNull()){
        if(!result.embedded)result.exif=jpegExif(photo.jpeg);
        const auto scaled=scaledSize(result.pixels.size(),limit);
        if(scaled!=result.pixels.size())result.pixels=result.pixels.scaled(scaled,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
    }
    return photo.current()?result:Image{};
}

inline bool newer(const Photo &a,const Photo &b){
    return a.date==b.date?a.displayPath()<b.displayPath():a.date>b.date;
}

struct Snapshot {
    QString stamp;
    QList<Photo> photos;
    bool truncated=false;
};

inline Snapshot scan(const QString &root,const std::atomic<bool> &cancelled,const Snapshot &known={},
                     const QString &volume={},const QString &expectedStamp={}){
    Snapshot result;
    result.stamp=volumeStamp(root);
    if(result.stamp.isEmpty()||(!expectedStamp.isEmpty()&&expectedStamp!=result.stamp)||cancelled.load())return {};
    QHash<QString,const Photo *> previous;
    if(known.stamp==result.stamp)
        for(const auto &photo:known.photos)previous.insert(photo.key(),&photo);

    // Keep only the newest entries in memory; still inspect the entire volume
    // so capture timestamps (not directory order or mtime) determine the cutoff.
    constexpr int indexLimit=20000;
    std::priority_queue<Photo,std::vector<Photo>,decltype(&newer)> newest(&newer);
    const QFileInfo base(root);
    const auto legacy=QDir(base.absolutePath()).filePath("photos");
    QStringList roots{root};
    if(base.fileName()=="photo"&&QFileInfo(legacy).isDir()&&!QFileInfo(legacy).isSymLink())roots<<legacy;
    for(const auto &folder:roots){
        QDirIterator directories(folder,QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks,QDirIterator::Subdirectories);
        QString directory=folder;
        do {
            QHash<QString,Photo> pairs;
            QDirIterator files(directory,QDir::Files|QDir::NoSymLinks);
            while(files.hasNext()){
                if(cancelled.load())return {};
                files.next();
                const auto file=files.fileInfo();
                const auto suffix=file.suffix().toLower();
                if(suffix!="jpg"&&suffix!="jpeg"&&suffix!="iiq")continue;
                auto &photo=pairs[file.completeBaseName().toCaseFolded()];
                if(suffix=="iiq"){
                    if(photo.raw.isEmpty()||file.absoluteFilePath()<photo.raw)photo.raw=file.absoluteFilePath();
                }else {
                    const bool savedJpg=QFileInfo(photo.jpeg).suffix().compare("jpg",Qt::CaseInsensitive)==0;
                    if(photo.jpeg.isEmpty()||(!savedJpg&&suffix=="jpg")||
                       (savedJpg==(suffix=="jpg")&&file.absoluteFilePath()<photo.jpeg))
                        photo.jpeg=file.absoluteFilePath();
                }
            }
            // Older sessions used separate fixed names for their one RAW and
            // developed JPEG. Only coalesce unambiguous pairs.
            if(folder==legacy&&QFileInfo::exists(QDir(directory).filePath("meta.json"))){
                QString raw,jpeg;
                int raws=0,previews=0;
                for(auto item=pairs.cbegin();item!=pairs.cend();++item){
                    if(!item->raw.isEmpty()&&item->jpeg.isEmpty()){raw=item.key();++raws;}
                    if(item->raw.isEmpty()&&!item->jpeg.isEmpty()){jpeg=item.key();++previews;}
                }
                if(raws==1&&previews==1){
                    pairs[raw].jpeg=pairs[jpeg].jpeg;
                    pairs.remove(jpeg);
                }
            }
            for(auto &photo:pairs){
                if(cancelled.load())return {};
                photo.root=root;
                photo.stamp=result.stamp;
                photo.volume=volume;
                photo.jpegVersion=Version::of(QFileInfo(photo.jpeg));
                photo.rawVersion=Version::of(QFileInfo(photo.raw));
                if(photo.id().isEmpty())continue;
                if(photo.jpegVersion.path.isEmpty())photo.jpeg.clear();
                if(photo.rawVersion.path.isEmpty())photo.raw.clear();
                if(const auto *cached=previous.value(photo.key())){
                    photo.date=cached->date;
                    photo.dimensions=cached->dimensions;
                }else{
                    photo.date=qMax(QFileInfo(photo.jpeg).lastModified(),QFileInfo(photo.raw).lastModified());
                    QDateTime captured;
                    if(!photo.raw.isEmpty())captured=PhotoOutput::captureTime(photo.raw);
                    if(!captured.isValid()&&!photo.jpeg.isEmpty())captured=jpegDate(photo.jpeg);
                    if(captured.isValid())photo.date=captured.toLocalTime();
                    QImageReader reader(photo.jpeg);
                    if(!photo.jpeg.isEmpty())photo.dimensions=jpegSize(reader);
                    if(photo.dimensions.isEmpty()&&!photo.raw.isEmpty())photo.dimensions=embeddedSize(photo.raw);
                }
                if(newest.size()==indexLimit){
                    result.truncated=true;
                    if(!newer(photo,newest.top()))continue;
                    newest.pop();
                }
                newest.push(std::move(photo));
            }
            directory=directories.hasNext()?directories.next():QString();
        }while(!directory.isEmpty());
    }
    if(cancelled.load()||volumeStamp(root)!=result.stamp)return {};
    result.photos.reserve(newest.size());
    while(!newest.empty()){
        result.photos.append(newest.top());
        newest.pop();
    }
    std::reverse(result.photos.begin(),result.photos.end());
    return result;
}
}
