#pragma once
// Add an album preview to a COPY of our Enhanced IIQ envelope. Original
// maker-note offsets are relative to byte 8; raw bytes and directory offsets
// must never move. Only the outer TIFF root pointer changes in the copy.
#include "photo_output.h"
#include "jpeg_capture_exif.h"
#include <QMap>
#include <QSaveFile>
#include <QTimeZone>
#include <limits>

namespace EnhancedPreview {
inline QByteArray u16(quint16 n) {
    QByteArray b(2, 0); qToLittleEndian(n, b.data()); return b;
}
inline QByteArray u32(quint32 n) {
    QByteArray b(4, 0); qToLittleEndian(n, b.data()); return b;
}
using Entries = QMap<quint16,QByteArray>;
inline QByteArray entry(quint16 tag,quint16 type,quint32 count,quint32 value) {
    return u16(tag)+u16(type)+u32(count)+u32(value);
}
inline bool readDir(QFile &f,quint32 ofs,Entries &table,quint32 &next) {
    if (ofs<8||qint64(ofs)+2>f.size()||!f.seek(ofs))return false;
    auto n=f.read(2); if(n.size()!=2)return false;
    const auto size=PhotoOutput::tiff16(n.constData()); if(size>256)return false;
    auto b=f.read(qint64(size)*12+4); if(b.size()!=size*12+4)return false;
    for(int i=0;i<size;++i){
        auto e=b.mid(i*12,12);const auto key=PhotoOutput::tiff16(e.constData());
        if(table.contains(key))return false;
        table[key]=e;
    }
    next=PhotoOutput::tiff32(b.constData()+size*12);
    return true;
}
inline bool writeDir(QSaveFile &f,const Entries &table,quint32 next) {
    QByteArray a=u16(quint16(table.size()));
    for(const auto &e:table)a+=e;
    a+=u32(next);return f.write(a)==a.size();
}
inline bool withThumbnail(const QString &source,const QString &dst,const QImage &image,
                          const QJsonObject &meta,QString &error) {
    const auto fail=[&](const QString &msg){error=msg;return false;};
    QFile f(source);
    if(!f.open(QIODevice::ReadOnly))return fail(f.errorString());
    const auto header=f.read(20);
    // This path only edits envelopes actually produced by our own writer.
    if(header.size()!=20||header.left(4)!=QByteArray("II*\0",4)||header.mid(8,8)!="IIIICwaR")
        return fail("Cannot add an album thumbnail to this IIQ envelope");
    if(f.size()>qint64(std::numeric_limits<quint32>::max())-8*1024*1024)
        return fail("IIQ exceeds classic TIFF offset range");
    Entries root,exif;quint32 rootNext=0,exifNext=0;
    if(!readDir(f,PhotoOutput::tiff32(header.constData()+4),root,rootNext))
        return fail("Invalid IIQ outer TIFF directory");
    const auto ptr=root.value(34665);
    if(ptr.size()!=12||PhotoOutput::tiff16(ptr.constData()+2)!=4||
        PhotoOutput::tiff32(ptr.constData()+4)!=1||
        !readDir(f,PhotoOutput::tiff32(ptr.constData()+8),exif,exifNext))
        return fail("Invalid IIQ EXIF pointer");
    // Preserve the original sensor encoding, maker note and all its payloads.
    const auto maker=exif.value(37500);
    if(maker.size()!=12||PhotoOutput::tiff16(maker.constData()+2)!=7||
       PhotoOutput::tiff32(maker.constData()+8)!=8)return fail("Unexpected Phase One maker note");
    QSaveFile out(dst); if(!out.open(QIODevice::WriteOnly))return fail(out.errorString());
    if(!f.seek(0))return fail("Cannot reread original IIQ");
    while(!f.atEnd()){
        const auto buf=f.read(256*1024);
        if(buf.isEmpty()||out.write(buf)!=buf.size())return fail("Cannot copy original IIQ (storage full?)");
    }
    const auto add=[&](const QByteArray &b){if(out.pos()%2&&out.write("\0",1)!=1)return quint32(0);
        const auto offset=quint32(out.pos());return out.write(b)==b.size()?offset:quint32(0);};
    const auto thumb=image.scaled(QSize(640,640),Qt::KeepAspectRatio,Qt::SmoothTransformation)
                          .convertToFormat(QImage::Format_RGB888);
    if(thumb.isNull())return fail("Cannot scale IIQ thumbnail");
    QByteArray rgb;rgb.reserve(thumb.width()*thumb.height()*3);
    for(int y=0;y<thumb.height();++y)rgb.append(reinterpret_cast<const char*>(thumb.constScanLine(y)),thumb.width()*3);
    const auto pixels=add(rgb),bits=add(u16(8)+u16(8)+u16(8));
    if(!pixels||!bits)return fail("Cannot append thumbnail to IIQ");
    root[254]=entry(254,4,1,1);root[256]=entry(256,4,1,thumb.width());root[257]=entry(257,4,1,thumb.height());
    root[258]=entry(258,3,3,bits);root[259]=entry(259,3,1,1);root[262]=entry(262,3,1,2);
    root[273]=entry(273,4,1,pixels);root[274]=entry(274,3,1,1);root[277]=entry(277,3,1,3);
    root[278]=entry(278,4,1,thumb.height());root[279]=entry(279,4,1,rgb.size());root[284]=entry(284,3,1,1);
    // Our wire envelope identifies the model inside the vendor area; ordinary
    // EXIF readers (including the album detail sheet) also need TIFF Tag 271/272.
    for (const auto &spec : {qMakePair(quint16(271),QStringLiteral("file_make")),
                             qMakePair(quint16(272),QStringLiteral("file_model"))}) {
        const auto s=JpegCaptureExif::Detail::identityText(meta[spec.second]);
        if(s.isEmpty())continue;
        auto bytes=s+'\0';
        if(bytes.size()<=4){root[spec.first]=u16(spec.first)+u16(2)+u32(bytes.size())+bytes.leftJustified(4,'\0');}
        else{const auto off=add(bytes);if(!off)return fail("Cannot append IIQ camera identity");
             root[spec.first]=entry(spec.first,2,bytes.size(),off);}
    }
    const auto ms=meta["captured_at_unix_ms"].toVariant().toLongLong();
    if(ms>0){
        const QTimeZone zone(meta["captured_at_timezone"].toString().toUtf8());
        const auto dt=QDateTime::fromMSecsSinceEpoch(ms,zone.isValid()?zone:QTimeZone::utc());
        const auto east=dt.offsetFromUtc();const auto mins=std::abs(east)/60;
        const auto offset=QByteArray(east<0?"-":"+")+QByteArray::number(mins/60).rightJustified(2,'0')+":"+QByteArray::number(mins%60).rightJustified(2,'0')+'\0';
        const auto date=dt.toString("yyyy:MM:dd HH:mm:ss").toLatin1()+'\0';
        const auto timePtr=add(date),offsetPtr=add(offset);
        if(!timePtr||!offsetPtr||date.size()!=20)return fail("Cannot store IIQ receipt timestamp");
        exif[36867]=entry(36867,2,20,timePtr);exif[36881]=entry(36881,2,7,offsetPtr);
        auto sub=dt.toString("zzz").toLatin1()+'\0';
        exif[37521]=u16(37521)+u16(2)+u32(4)+sub;
    }
    if(out.pos()%2&&out.write("\0",1)!=1)return fail(out.errorString());
    const auto exifPtr=quint32(out.pos());if(!writeDir(out,exif,exifNext))return fail(out.errorString());
    root[34665]=entry(34665,4,1,exifPtr);
    const auto rootPtr=quint32(out.pos());if(!writeDir(out,root,rootNext))return fail(out.errorString());
    if(!out.seek(4)||out.write(u32(rootPtr))!=4||!out.commit())return fail(out.errorString());
    return true;
}
}
