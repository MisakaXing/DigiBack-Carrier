#include "wb_calibration.h"
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QtEndian>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <stdexcept>
namespace {
void need(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
void bounds(const QByteArray &b,quint64 at,quint64 n){need(at<=quint64(b.size())&&n<=quint64(b.size())-at,"Truncated calibration field");}
quint32 u32(const QByteArray &b,quint64 at,bool le=true){bounds(b,at,4);return le?qFromLittleEndian<quint32>(b.constData()+at):qFromBigEndian<quint32>(b.constData()+at);}
quint16 u16(const QByteArray &b,quint64 at,bool le=true){bounds(b,at,2);return le?qFromLittleEndian<quint16>(b.constData()+at):qFromBigEndian<quint16>(b.constData()+at);}
float f32(const QByteArray &b,quint64 at,bool le=true){auto bits=u32(b,at,le);float value;std::memcpy(&value,&bits,4);return value;}
QString serialString(QByteArray b){auto end=b.indexOf('\0');if(end>=0)b.truncate(end);need(!b.isEmpty()&&b.size()<=128,"Invalid calibration serial");for(auto c:b)need((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-',"Invalid calibration serial encoding");return QString::fromLatin1(b);}
QByteArray readAt(QFile &f,quint64 at,quint64 n){need(n<=32*1024*1024&&at<=quint64(f.size())&&n<=quint64(f.size())-at,"Calibration file offset out of range");need(f.seek(qint64(at)),"Cannot seek calibration source");auto b=f.read(qint64(n));need(quint64(b.size())==n,"Short calibration source read");return b;}
void validScales(CameraWBScales scales){for(auto v:scales)need(std::isfinite(v)&&v>0&&v<=64,"Invalid per-body temperature calibration");}
}
QJsonObject CameraWBBodyCalibration::report()const{return {{"red_blue_scales",QJsonArray{scales[0],scales[1]}},{"source",source},{"serial",serial},{"calibration_sha256",sha256},{"serial_verified",serialVerified},{"digest_verified",digestVerified},{"as_shot_present",bool(asShot)}};}
CameraWBBodyCalibration decodeCameraWBBodyCalibration(const QByteArray &b,const QString &expectedSerial,const QString &expectedSha){
 need(b.size()>=12&&b.size()<=32*1024*1024,"Calibration blob size out of range");need(b.startsWith("IIII")||b.startsWith("MMMM"),"Unknown calibration byte order");bool le=b.startsWith("IIII");
 const quint64 dir=u32(b,8,le);bounds(b,dir,8);const quint64 count=u32(b,dir,le);need(count<=65536,"Too many calibration entries");bounds(b,dir+8,count*12);
 std::optional<CameraWBScales> v414,v41c;bool seen414=false,seen41c=false,seenSerial=false;CameraWBBodyCalibration out;
 for(quint64 i=0;i<count;++i){const auto p=dir+8+i*12;auto tag=u32(b,p,le);quint64 size=u32(b,p+4,le),at=u32(b,p+8,le);if(size==0)continue;bounds(b,at,size);
  if(tag==0x407){need(!seenSerial,"Duplicate serial calibration entry");seenSerial=true;out.serial=serialString(b.mid(qint64(at),qint64(size)));}
  if(tag==0x414){need(!seen414,"Duplicate 0x414 calibration entry");seen414=true;need(size>=4,"Truncated 0x414 calibration header");if(u16(b,at+2,le)==4){need(size>=84,"Truncated version4 temperature calibration");v414=CameraWBScales{double(f32(b,at+76,le)),double(f32(b,at+80,le))};validScales(*v414);}}
  if(tag==0x41c){need(!seen41c,"Duplicate 0x41c calibration entry");seen41c=true;need(size>=8,"Truncated 0x41c temperature calibration");v41c=CameraWBScales{double(f32(b,at,le)),double(f32(b,at+4,le))};validScales(*v41c);}
 }
 need(seenSerial,"Calibration lacks per-body serial tag 0x407");out.sha256=QString::fromLatin1(QCryptographicHash::hash(b,QCryptographicHash::Sha256).toHex());
 if(!expectedSerial.isEmpty()){need(out.serial==expectedSerial,"Calibration serial does not match frame");out.serialVerified=true;}
 if(!expectedSha.isEmpty()){need(expectedSha.size()==64&&out.sha256==expectedSha.toLower(),"Calibration digest does not match frame");out.digestVerified=true;}
 if(v414){out.scales=*v414;out.source="0x414-version4-payload+76/+80";}else if(v41c){out.scales=*v41c;out.source="0x41c-payload-f32-pair";}
 return out;
}
CameraWBBodyCalibration readCameraWBBodyCalibration(const QString &path,const QString &serial,const QString &sha){
 need(QFileInfo(path).isAbsolute(),"Calibration requires absolute path");QFile f(path);need(f.open(QIODevice::ReadOnly),"Cannot read calibration source");const auto header=readAt(f,0,std::min<quint64>(20,quint64(f.size())));
 if(header.startsWith("IIII")||header.startsWith("MMMM"))return decodeCameraWBBodyCalibration(readAt(f,0,quint64(f.size())),serial,sha);
 need(header.size()==20&&header.left(4)==QByteArray("II*\0",4)&&header.mid(8,8)=="IIIICwaR","Unsupported IIQ calibration carrier");
 const quint64 dir=8+quint64(u32(header,16));const auto count=u32(readAt(f,dir,8),0);need(count<=65536,"Too many IIQ directory entries");const auto entries=readAt(f,dir+8,quint64(count)*16);
 QByteArray blob;QString fileSerial;std::optional<std::array<float,3>> shot;
 bool hasBlob=false,hasSerial=false,hasShot=false;
 for(quint32 i=0;i<count;++i){quint64 p=quint64(i)*16;auto tag=u32(entries,p);if(tag!=0x110&&tag!=0x102&&tag!=0x107)continue;auto size=u32(entries,p+8),value=u32(entries,p+12);need(size>4,"Unexpected inline IIQ WB field");auto data=readAt(f,8+quint64(value),size);
  if(tag==0x110){need(!hasBlob,"Duplicate IIQ calibration");hasBlob=true;blob=data;}
  if(tag==0x102){need(!hasSerial,"Duplicate IIQ serial");hasSerial=true;fileSerial=serialString(data);}
  if(tag==0x107){need(!hasShot&&size==12,"Invalid IIQ shot WB");hasShot=true;std::array<float,3> g{};for(int c=0;c<3;++c){auto v=f32(data,c*4);need(std::isfinite(v)&&v>0,"Invalid IIQ as-shot WB");g[c]=std::max(1.f,v);}shot=g;}
 }
 need(hasBlob,"IIQ lacks tag0x110 calibration");if(!serial.isEmpty()&&hasSerial)need(serial==fileSerial,"IIQ serial does not match frame");
 auto out=decodeCameraWBBodyCalibration(blob,!serial.isEmpty()?serial:fileSerial,sha);out.asShot=shot;return out;
}
