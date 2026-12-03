#pragma once

#include "photo_output.h"
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QHash>
#include <QSet>
#include <atomic>
#include <algorithm>

namespace AlbumCatalog {
struct Photo {
    QString jpeg;
    QString raw;
    QDateTime date;
    QString displayPath() const {return jpeg.isEmpty()?raw:jpeg;}
    QString displayName() const {
        auto stem=QFileInfo(raw.isEmpty()?jpeg:raw).completeBaseName();
        if(!raw.isEmpty()&&stem=="capture"&&!jpeg.isEmpty())stem=QFileInfo(jpeg).completeBaseName();
        return stem=="developed"||stem=="capture"?QFileInfo(displayPath()).dir().dirName():stem;
    }
    QJsonObject selection() const {return {{"jpeg",jpeg},{"raw",raw}};}
};

inline QList<Photo> scan(const QString &root,const std::atomic<bool> &cancelled){
    QStringList roots{root};
    const QFileInfo base(root);
    const auto legacy=QDir(base.absolutePath()).filePath("photos");
    if(base.fileName()=="photo"&&QFileInfo(legacy).isDir())roots<<legacy;
    QList<Photo> photos;
    for(const auto &folder:roots){
        QHash<QString,QHash<QString,Photo>> byDirectory;
        QDirIterator files(folder,QDir::Files|QDir::NoSymLinks,QDirIterator::Subdirectories);
        while(files.hasNext()){
            if(cancelled.load())return {};
            files.next();
            const auto file=files.fileInfo();
            const auto suffix=file.suffix().toLower();
            if(suffix!="jpg"&&suffix!="jpeg"&&suffix!="iiq")continue;
            auto &photo=byDirectory[file.absolutePath()][file.completeBaseName().toCaseFolded()];
            if(suffix=="iiq")photo.raw=file.absoluteFilePath();
            else if(photo.jpeg.isEmpty()||suffix=="jpg")photo.jpeg=file.absoluteFilePath();
            photo.date=qMax(photo.date,file.lastModified());
        }
        for(auto directory=byDirectory.begin();directory!=byDirectory.end();++directory){
            auto &pairs=directory.value();
            // A legacy frame directory can have precisely one unmatched RAW
            // and one unmatched developed preview under older fixed names.
            if(folder==legacy&&QFileInfo::exists(QDir(directory.key()).filePath("meta.json"))){
                QString raw,jpeg;
                int raws=0,previews=0;
                for(auto item=pairs.cbegin();item!=pairs.cend();++item){
                    if(!item->raw.isEmpty()&&item->jpeg.isEmpty()){raw=item.key();++raws;}
                    if(item->raw.isEmpty()&&!item->jpeg.isEmpty()){jpeg=item.key();++previews;}
                }
                if(raws==1&&previews==1){
                    pairs[raw].jpeg=pairs[jpeg].jpeg;
                    pairs[raw].date=qMax(pairs[raw].date,pairs[jpeg].date);
                    pairs.remove(jpeg);
                }
            }
            for(auto &photo:pairs){
                if(cancelled.load())return {};
                if(!photo.raw.isEmpty()){
                    const auto captured=PhotoOutput::captureTime(photo.raw);
                    if(captured.isValid())photo.date=captured;
                }
                photos.append(std::move(photo));
            }
        }
    }
    std::sort(photos.begin(),photos.end(),[](const Photo &a,const Photo &b){
        return a.date==b.date?a.displayPath()<b.displayPath():a.date>b.date;
    });
    return photos;
}
}
