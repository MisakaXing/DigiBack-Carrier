#pragma once

#include <QDateTime>
#include <QFile>
#include <QStringList>
#include <QTimeZone>
#include <QtEndian>
#include <numeric>

namespace AlbumCatalog {
struct JpegExif {
    bool present=false;
    bool readable=false;
    QStringList fields;
};

class ExifDirectory {
    const QByteArray &bytes;
    bool little;

    bool contains(quint32 offset,quint64 length)const{
        return quint64(offset)+length<=quint64(bytes.size());
    }
    const char *field(quint32 ifd,quint16 tag)const{
        if(!validIfd(ifd))return nullptr;
        const auto *first=bytes.constData()+ifd+2;
        for(int i=0,count=word(first-2);i<count;++i){
            const auto *entry=first+12*i;
            if(word(entry)==tag)return entry;
        }
        return nullptr;
    }
public:
    explicit ExifDirectory(const QByteArray &tiff):bytes(tiff),little(tiff.startsWith("II")){}
    quint16 word(const char *p)const{return little?qFromLittleEndian<quint16>(p):qFromBigEndian<quint16>(p);}
    quint32 number(const char *p)const{return little?qFromLittleEndian<quint32>(p):qFromBigEndian<quint32>(p);}
    bool validIfd(quint32 offset)const{
        return offset>=8&&contains(offset,2)&&contains(offset,2+12*word(bytes.constData()+offset));
    }
    quint32 primary()const{
        if(bytes.size()<8||(!little&&!bytes.startsWith("MM"))||word(bytes.constData()+2)!=42)return 0;
        const auto offset=number(bytes.constData()+4);
        return validIfd(offset)?offset:0;
    }
    quint32 scalar(quint32 ifd,quint16 tag,quint16 type)const{
        const auto *entry=field(ifd,tag);
        if(!entry||word(entry+2)!=type||number(entry+4)!=1)return 0;
        return type==3?word(entry+8):number(entry+8);
    }
    QString text(quint32 ifd,quint16 tag)const{
        const auto *entry=field(ifd,tag);
        if(!entry||word(entry+2)!=2)return {};
        const auto count=number(entry+4);
        if(!count||count>256)return {};
        const auto offset=count<=4?quint32(entry+8-bytes.constData()):number(entry+8);
        if(!contains(offset,count))return {};
        const auto *value=bytes.constData()+offset;
        int length=0;
        while(length<int(count)&&value[length]){
            if(uchar(value[length])<32||uchar(value[length])>126)return {};
            ++length;
        }
        return length<int(count)?QString::fromLatin1(value,length).trimmed():QString();
    }
    QPair<quint32,quint32> rational(quint32 ifd,quint16 tag)const{
        const auto *entry=field(ifd,tag);
        if(!entry||word(entry+2)!=5||number(entry+4)!=1)return {};
        const auto offset=number(entry+8);
        if(offset<8||!contains(offset,8))return {};
        return {number(bytes.constData()+offset),number(bytes.constData()+offset+4)};
    }
    static QTimeZone timeZone(const QString &offset){
        if(offset.size()!=6||(offset[0]!='+'&&offset[0]!='-'))return {};
        const auto time=QTime::fromString(offset.mid(1),"HH:mm");
        if(!time.isValid()||time.hour()>14)return {};
        return QTimeZone((offset[0]=='-'?-1:1)*time.msecsSinceStartOfDay()/1000);
    }
    QDateTime date(quint32 ifd,quint16 tag)const{
        const auto value=text(ifd,tag);
        if(value.size()!=19||value[10]!=' ')return {};
        const auto date=QDate::fromString(value.left(10),"yyyy:MM:dd");
        const auto time=QTime::fromString(value.mid(11),"HH:mm:ss");
        if(!date.isValid()||!time.isValid())return {};
        // A zone-independent carrier for the recorded wall time; use the TIFF
        // offset separately when converting to local time for the index.
        return QDateTime(date,time,QTimeZone::utc());
    }
};

// Stop at SOS and bound all reads, including runs of JPEG marker fill bytes.
template<class Visitor> void visitJpegExif(const QString &path,Visitor visit){
    constexpr qint64 scanLimit=1024*1024;
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)||file.read(2)!=QByteArray::fromHex("ffd8"))return;
    while(file.pos()+2<=scanLimit){
        char prefix,marker;
        if(!file.getChar(&prefix)||uchar(prefix)!=0xff)return;
        do {
            if(file.pos()>=scanLimit||!file.getChar(&marker))return;
        }while(uchar(marker)==0xff);
        const auto code=uchar(marker);
        if(code==0xda||code==0xd9||code==0||code==0xd8)return;
        if(code==1||(code>=0xd0&&code<=0xd7))continue;
        if(file.pos()+2>scanLimit)return;
        const auto header=file.read(2);
        if(header.size()!=2)return;
        const int length=qFromBigEndian<quint16>(header.constData())-2;
        const auto end=file.pos()+length;
        if(length<0||end>scanLimit||end>file.size())return;
        if(code==0xe1){
            const auto segment=file.read(length);
            if(segment.startsWith(QByteArray("Exif\0\0",6))&&visit(segment.mid(6)))return;
        }else if(!file.seek(end))return;
    }
}

inline QDateTime exifDate(const QByteArray &tiff){
    const ExifDirectory reader(tiff);
    const auto primary=reader.primary();
    const auto exif=reader.scalar(primary,34665,4);
    for(const auto tag:{36867,36868,306}){
        const auto offset=reader.text(exif,tag==36867?36881:tag==36868?36882:36880);
        const auto value=reader.date(tag==306?primary:exif,tag);
        if(value.isValid()){
            const auto zone=ExifDirectory::timeZone(offset);
            if(zone.isValid())return QDateTime(value.date(),value.time(),zone).toLocalTime();
            return QDateTime(value.date(),value.time());
        }
    }
    return {};
}

inline QDateTime jpegDate(const QString &path){
    QDateTime date;
    visitJpegExif(path,[&](const QByteArray &tiff){date=exifDate(tiff);return date.isValid();});
    return date;
}

inline JpegExif jpegExif(const QString &path){
    JpegExif result;
    visitJpegExif(path,[&](const QByteArray &tiff){
        result.present=true;
        const ExifDirectory reader(tiff);
        const auto primary=reader.primary();
        if(!primary)return false;
        result.readable=true;
        const auto exif=reader.scalar(primary,34665,4);
        const auto append=[&](const QString &label,const QString &value){
            if(!value.isEmpty())result.fields<<label+"  "+value;
        };
        append("制造商",reader.text(primary,271));
        append("型号",reader.text(primary,272));
        const auto captured=reader.date(exif,36867);
        if(captured.isValid()){
            auto value=captured.toString("yyyy-MM-dd HH:mm:ss");
            const auto offset=reader.text(exif,36881);
            if(ExifDirectory::timeZone(offset).isValid())value+=" "+offset;
            append("拍摄时间",value);
        }
        const auto digitized=reader.date(exif,36868);
        if(digitized.isValid()){
            auto value=digitized.toString("yyyy-MM-dd HH:mm:ss");
            const auto offset=reader.text(exif,36882);
            if(ExifDirectory::timeZone(offset).isValid())value+=" "+offset;
            append(reader.text(primary,305)=="DigiBack Carrier"?"收图时间":"数字化时间",value);
        }
        auto iso=reader.scalar(exif,34855,3);
        if(!iso||iso==65535)iso=reader.scalar(exif,34867,4);
        if(iso)append("ISO",QString::number(iso));
        const auto exposure=reader.rational(exif,33434);
        if(exposure.first&&exposure.second){
            const auto divisor=std::gcd(exposure.first,exposure.second);
            const auto n=exposure.first/divisor,d=exposure.second/divisor;
            append("曝光时间",(d==1?QString::number(n):QString("%1/%2").arg(n).arg(d))+" s");
        }
        const auto measurement=[&](quint16 tag){
            const auto value=reader.rational(exif,tag);
            return value.first&&value.second?QString::number(double(value.first)/value.second,'g',6):QString();
        };
        const auto aperture=measurement(33437),focal=measurement(37386);
        if(!aperture.isEmpty())append("光圈","f/"+aperture);
        if(!focal.isEmpty())append("焦距",focal+" mm");
        const auto orientation=reader.scalar(primary,274,3);
        if(orientation>=1&&orientation<=8)append("方向",QString::number(orientation));
        return !result.fields.isEmpty();
    });
    return result;
}
}
