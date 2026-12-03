#include "../qt/preview_assist.h"
#include <QGuiApplication>
#include <stdexcept>
void check(bool x){if(!x)throw std::runtime_error("preview assist regression");}
int main(int argc,char**argv){QGuiApplication a(argc,argv);QImage gray(100,100,QImage::Format_RGB32);gray.fill(qRgb(100,100,100));auto copy=gray;auto m=makePreviewMasks(gray);check(gray==copy);check(qAlpha(m.zebra.pixel(20,20))==0);check(qAlpha(m.peaking.pixel(20,20))==0);gray.fill(qRgb(255,20,20));m=makePreviewMasks(gray);check(qAlpha(m.zebra.pixel(20,20))>0);QImage edge(3000,2000,QImage::Format_RGB32);edge.fill(Qt::black);for(int y=0;y<edge.height();y++)for(int x=1500;x<edge.width();x++)edge.setPixel(x,y,qRgb(180,180,180));m=makePreviewMasks(edge);check(m.peaking.width()<=1280&&m.peaking.height()<=960);int n=0;for(int y=0;y<m.peaking.height();y++)for(int x=0;x<m.peaking.width();x++)n+=qAlpha(m.peaking.pixel(x,y))>0;check(n>0);check(makePreviewMasks({}).zebra.isNull());}
