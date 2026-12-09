#pragma once
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QImage>
#include <QImageReader>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtEndian>

namespace PhotoOutput {
inline quint16 tiff16(const char *data){return qFromLittleEndian<quint16>(data);}
inline quint32 tiff32(const char *data){return qFromLittleEndian<quint32>(data);}

inline QByteArray directory(QFile &file,quint32 offset){
    if(offset<8||!file.seek(offset))return {};
    const auto header=file.read(2);
    if(header.size()!=2)return {};
    const auto count=tiff16(header.constData());
    if(count>256)return {};
    auto entries=file.read(12*count);
    return entries.size()==12*count?entries:QByteArray();
}

inline const char *field(const QByteArray &entries,quint16 tag){
    for(int offset=0;offset<entries.size();offset+=12){
        const auto entry=entries.constData()+offset;
        if(tiff16(entry)==tag)return entry;
    }
    return nullptr;
}

inline quint32 scalar(const QByteArray &entries,quint16 tag){
    const auto entry=field(entries,tag);
    if(!entry||tiff32(entry+4)!=1)return 0;
    const auto type=tiff16(entry+2);
    if(type==3)return tiff16(entry+8);
    return type==4?tiff32(entry+8):0;
}

inline QByteArray primaryDirectory(QFile &file){
    if(!file.open(QIODevice::ReadOnly))return {};
    const auto header=file.read(8);
    if(header.size()!=8||header.left(4)!=QByteArray("II*\0",4))return {};
    return directory(file,tiff32(header.constData()+4));
}

inline QDateTime captureTime(const QString &path){
    QFile file(path);
    const auto primary=primaryDirectory(file);
    const auto exif=directory(file,scalar(primary,34665));
    const auto entry=field(exif,36867);
    if(!entry||tiff16(entry+2)!=2||tiff32(entry+4)!=20||!file.seek(tiff32(entry+8)))return {};
    const auto date=file.read(20);
    if(date.size()!=20||date.back()!=0)return {};
    return QDateTime::fromString(QString::fromLatin1(date.constData(),19),"yyyy:MM:dd HH:mm:ss");
}

inline QString stem(const QJsonObject &meta) {
    const auto registers = meta["camera_status"].toObject()["registers"].toObject();
    const QJsonValue count = registers.value("image_counter");
    if (!count.isDouble() || count.toDouble() < 0 || count.toDouble() > 4294967295.) return {};
    auto field = [](QString value) {
        return value.trimmed().replace(QRegularExpression("[^A-Za-z0-9_-]+"), "-").left(40);
    };
    const auto model = field(meta["model"].toString().remove(' '));
    const auto serial = field(meta["serial"].toString());
    if (model.isEmpty() || serial.isEmpty()) return {};
    return model + "-" + serial + "-" + QString::number(count.toVariant().toULongLong());
}

// Read the uncompressed RGB thumbnail published in the first TIFF directory
// by our IIQ writer. The RAW payload is never loaded by the album.
inline QImage embedded(const QString &path,bool frameOnly=false) {
    QFile file(path);
    const auto primary=primaryDirectory(file);
    const auto w=scalar(primary,256),h=scalar(primary,257);
    const auto offset=scalar(primary,273),bytes=scalar(primary,279);
    if (!w || !h || w > 1024 || h > 1024 || scalar(primary,259) != 1 ||
        scalar(primary,262) != 2 || scalar(primary,277) != 3 || scalar(primary,284) != 1 ||
        bytes != w*h*3 || offset < 8 || quint64(offset)+bytes > quint64(file.size()) ||
        !file.seek(offset)) return {};
    const auto pixels = file.read(bytes);
    if (pixels.size() != int(bytes)) return {};
    const QImage canvas(reinterpret_cast<const uchar *>(pixels.constData()),w,h,3*w,QImage::Format_RGB888);
    if(!frameOnly)return canvas.copy();
    QRect frame=canvas.rect();
    // The IIQ preview canvas is 545 × 409 across sensor models. Its EXIF
    // records the active frame rather than the dimensions of the canvas.
    if(w==545&&h==409){
        const auto exif=directory(file,scalar(primary,34665));
        const auto fw=scalar(exif,40962),fh=scalar(exif,40963);
        if(fw&&fh&&fw<=65535&&fh<=65535){
            const auto fitted=QSize(int(fw),int(fh)).scaled(canvas.size(),Qt::KeepAspectRatio);
            if(fitted.width()>0&&fitted.height()>0)
                frame=QRect((canvas.width()-fitted.width())/2,(canvas.height()-fitted.height())/2,
                            fitted.width(),fitted.height());
        }
    }
    const auto image=canvas.copy(frame);
    switch(scalar(primary,274)){
    case 2:return image.mirrored(true,false);
    case 3:return image.mirrored(true,true);
    case 4:return image.mirrored(false,true);
    case 5:return image.mirrored(false,true).transformed(QTransform().rotate(90));
    case 6:return image.transformed(QTransform().rotate(90));
    case 7:return image.mirrored(true,false).transformed(QTransform().rotate(90));
    case 8:return image.transformed(QTransform().rotate(-90));
    default:return image;
    }
}

inline QImage read(const QString &path, QSize limit) {
    if (QFileInfo(path).suffix().compare("IIQ", Qt::CaseInsensitive) == 0)
        return embedded(path);
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const auto size = reader.size();
    if (limit.isValid() && (size.width() > limit.width() || size.height() > limit.height()))
        reader.setScaledSize(size.scaled(limit, Qt::KeepAspectRatio));
    return reader.read();
}

inline QImage albumImage(const QString &jpeg,const QString &raw,QSize limit){
    if(!jpeg.isEmpty()){
        auto image=read(jpeg,limit);
        if(!image.isNull())return image;
    }
    auto image=embedded(raw,true);
    if(image.width()>limit.width()||image.height()>limit.height())
        image=image.scaled(limit,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    return image;
}
}
