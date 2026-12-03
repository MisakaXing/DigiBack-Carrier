#pragma once

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

namespace DisplayPaths {
inline const QString internalRoot="/mnt/phaseone-internal";
inline const QString cardRoot="/mnt/phaseone-sd";
inline const QString internalLabel="/机内存储";
inline const QString cardLabel="/SD卡";

inline bool within(const QString &path,const QString &root){
    return path==root||path.startsWith(root+'/');
}

inline QString file(const QString &path){
    if(path.isEmpty())return {};
    const auto clean=QDir::cleanPath(path);
    if(within(clean,internalRoot))return internalLabel+clean.mid(internalRoot.size());
    if(within(clean,cardRoot))return cardLabel+clean.mid(cardRoot.size());
    const auto name=QFileInfo(clean).fileName();
    return name.isEmpty()?QString("文件系统"):name;
}

inline QString resolveLocation(const QString &location){
    if(within(location,internalLabel))return internalRoot+location.mid(internalLabel.size());
    if(within(location,cardLabel))return cardRoot+location.mid(cardLabel.size());
    return location;
}

inline QString text(QString message){
    static const QString edge=R"re((?=$|[/\s'"<>\[\]{}(),;:，。；：）]))re";
    static const QString start=R"re((?<![A-Za-z0-9_./%+-]))re";
    static const QRegularExpression internal(start+internalRoot+edge),card(start+cardRoot+edge);
    message.replace(internal,internalLabel);
    message.replace(card,cardLabel);
    static const QRegularExpression system(start+R"re((?<!/SD卡)(?<!/机内存储))re"+
        R"re(/(?:bin|dev|etc|home|lib|lib64|media|mnt|opt|private|proc|root|run|sbin|srv|sys|tmp|userdata|usr|var|Users|Volumes)(?=$|[/\s'"<>\[\]{}(),;:，。；：）])(?:/[^\s'"<>\[\]{}(),;:\\，。；：）]+)?)re");
    auto matches=system.globalMatch(message);
    QString translated;
    int offset=0;
    while(matches.hasNext()){
        const auto match=matches.next();
        const auto path=match.captured();
        translated+=message.mid(offset,match.capturedStart()-offset);
        const auto name=QFileInfo(path).fileName();
        const auto category=within(path,"/dev")?QString("系统设备"):QString("系统文件");
        translated+=name.isEmpty()?category:category+"（"+name+"）";
        offset=match.capturedEnd();
    }
    if(offset==0)return message;
    return translated+message.mid(offset);
}
}
