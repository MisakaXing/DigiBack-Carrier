#include "preview_assist.h"
#include <algorithm>
PreviewMasks makePreviewMasks(const QImage &source) {
    if(source.isNull())return {};
    auto im=source.scaled(1280,960,Qt::KeepAspectRatio,Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    PreviewMasks m{QImage(im.size(),QImage::Format_ARGB32_Premultiplied),QImage(im.size(),QImage::Format_ARGB32_Premultiplied)};
    m.zebra.fill(Qt::transparent);m.peaking.fill(Qt::transparent);
    for(int y=1;y<im.height()-1;++y){
        const auto *row=reinterpret_cast<const QRgb*>(im.constScanLine(y));
        const auto *up=reinterpret_cast<const QRgb*>(im.constScanLine(y-1));
        const auto *dn=reinterpret_cast<const QRgb*>(im.constScanLine(y+1));
        auto *z=reinterpret_cast<QRgb*>(m.zebra.scanLine(y));auto *p=reinterpret_cast<QRgb*>(m.peaking.scanLine(y));
        for(int x=1;x<im.width()-1;++x){
            if(std::max({qRed(row[x]),qGreen(row[x]),qBlue(row[x])})>=250)
                z[x]=((x+y)/7)%2?qRgba(255,255,255,255):qRgba(0,0,0,255);
            const int gx=-qGray(up[x-1])+qGray(up[x+1])-2*qGray(row[x-1])+2*qGray(row[x+1])-qGray(dn[x-1])+qGray(dn[x+1]);
            const int gy=-qGray(up[x-1])-2*qGray(up[x])-qGray(up[x+1])+qGray(dn[x-1])+2*qGray(dn[x])+qGray(dn[x+1]);
            if(abs(gx)+abs(gy)>240 && qGray(row[x])>12 && qGray(row[x])<245)p[x]=qRgba(0,225,255,255);
        }
    }return m;
}
