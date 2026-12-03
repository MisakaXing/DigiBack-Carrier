#include "../qt/wb_calibration.h"
#include <QCoreApplication>
#include <QFile>
#include <QDir>
#include <QTemporaryDir>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonArray>
#include <QtEndian>
#include <fstream>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
static void check(bool x,const char *s){if(!x)throw std::runtime_error(s);}
static QJsonDocument readJson(const QString &path){QFile f(path);check(f.open(QIODevice::ReadOnly),"Missing calibration fixture");return QJsonDocument::fromJson(f.readAll());}
static QByteArray calibration(bool le,bool v4=true){
 QByteArray b(160,'\0');b.replace(0,4,le?"IIII":"MMMM");
 auto u32=[&](int at,quint32 v){if(le)qToLittleEndian(v,b.data()+at);else qToBigEndian(v,b.data()+at);};
 auto f32=[&](int at,float v){quint32 bits;std::memcpy(&bits,&v,4);u32(at,bits);};
 u32(8,12);u32(12,3);u32(20,0x407);u32(24,9);u32(28,56);b.replace(56,9,QByteArray("CC001454\0",9));
 u32(32,0x41c);u32(36,8);u32(40,68);f32(68,.8f);f32(72,1.2f);
 u32(44,0x414);u32(48,84);u32(52,76);if(le)qToLittleEndian<quint16>(v4?4:3,b.data()+78);else qToBigEndian<quint16>(v4?4:3,b.data()+78);f32(152,1.3f);f32(156,.7f);return b;
}
int main(int argc,char **argv){QCoreApplication app(argc,argv);try{
 check(argc==2,"Supply native calibration fixture directory");
 for(bool le:{false,true}){
  const auto a=decodeCameraWBBodyCalibration(calibration(le),"CC001454");check(a.serialVerified&&a.source.startsWith("0x414")&&std::abs(a.scales[0]-1.3)<1e-6,"Version4 priority/endian mismatch");
  const auto b=decodeCameraWBBodyCalibration(calibration(le,false),"CC001454");check(b.source.startsWith("0x41c")&&std::abs(b.scales[0]-.8)<1e-6,"Legacy pair fallback mismatch");
  bool rejected=false;try{decodeCameraWBBodyCalibration(calibration(le),"CC001193");}catch(const std::exception&){rejected=true;}check(rejected,"Foreign serial accepted");
  rejected=false;try{decodeCameraWBBodyCalibration(calibration(le).left(159));}catch(const std::exception&){rejected=true;}check(rejected,"Truncated calibration accepted");
  auto inlineEntry=calibration(le);auto put=[&](int at,quint32 v){if(le)qToLittleEndian(v,inlineEntry.data()+at);else qToBigEndian(v,inlineEntry.data()+at);};
  put(32,0x402);put(36,0);put(40,0xffffffff); // Inline timestamps are not payload offsets.
  check(decodeCameraWBBodyCalibration(inlineEntry,"CC001454").source.startsWith("0x414"),"Inline calibration value treated as offset");

 }
 QTemporaryDir temp;check(temp.isValid(),"Cannot create carrier fixture directory");
 QByteArray carrier(264,'\0');carrier.replace(0,4,QByteArray("II*\0",4));carrier.replace(8,8,"IIIICwaR");
 auto put=[&](int at,quint32 value){qToLittleEndian(value,carrier.data()+at);};
 put(16,12);put(20,3);
 auto entry=[&](int at,quint32 tag,quint32 size,quint32 offset){put(at,tag);put(at+4,7);put(at+8,size);put(at+12,offset-8);};
 entry(28,0x110,160,104);entry(44,0x102,9,76);entry(60,0x107,12,88);carrier.replace(76,9,QByteArray("CC001454\0",9));
 for(int c=0;c<3;++c){float v=c==0?2.85f:c==1?1.f:1.47f;quint32 bits;std::memcpy(&bits,&v,4);put(88+c*4,bits);}carrier.replace(104,160,calibration(true));
 QFile carrierFile(temp.filePath("fixture.IIQ"));check(carrierFile.open(QIODevice::WriteOnly),"Cannot write carrier fixture");check(carrierFile.write(carrier)==carrier.size(),"Short carrier fixture write");carrierFile.close();
 auto digest=QString::fromLatin1(QCryptographicHash::hash(calibration(true),QCryptographicHash::Sha256).toHex());
 const auto body=readCameraWBBodyCalibration(carrierFile.fileName(),"CC001454",digest);
 check(body.serialVerified&&body.digestVerified&&body.asShot&&std::abs((*body.asShot)[0]-2.85f)<1e-6&&std::abs(body.scales[0]-1.3)<1e-6,"IIQ0x110/as-shot integration mismatch");
 bool badDigest=false;try{readCameraWBBodyCalibration(carrierFile.fileName(),"CC001454",QString(64,'0'));}catch(const std::exception&){badDigest=true;}check(badDigest,"Foreign calibration digest accepted");
 const QDir dir(QString::fromLocal8Bit(argv[1]));const auto cases=readJson(dir.filePath("fixture-index.json")).array();
 int converters=0,outers=0;double maxGain=0,maxK=0,maxTint=0,maxAuto=0;
 for(const auto &value:cases){auto row=value.toObject();const auto model=row["model"].toString();const auto scale=row["scales"].toArray();CameraWBScales scales{scale[0].toDouble(),scale[1].toDouble()};
  std::ifstream grid(dir.filePath(row["grid"].toString()).toStdString());check(bool(grid),"Missing native converter fixture");double k,t,r,g,b,expectedK,expectedT;
  while(grid>>k>>t>>r>>g>>b>>expectedK>>expectedT){
   std::array<float,3> native{float(r),float(g),float(b)};
   if(k>=0){const auto actual=cameraTemperatureTint(model,float(k),float(t),scales);for(int c=0;c<3;++c)maxGain=std::max(maxGain,std::abs(double(actual[c])-native[c]));}
   const auto inverse=cameraGainsToTemperatureTint(model,native,scales);maxK=std::max(maxK,std::abs(double(inverse[0])-expectedK));maxTint=std::max(maxTint,std::abs(double(inverse[1])-expectedT));++converters;
  }
  for(const auto &v:readJson(dir.filePath(row["auto"].toString())).array()){
   const auto c=v.toObject();int scene=c["scene"].toInt(),variant=c["variant"].toInt();std::vector<std::array<float,3>> pixels;
   const bool h25=model=="H25";
   for(int y=0;y<100;++y)for(int x=0;x<120;++x){std::array<float,3> p{};int level=2000+95*x+70*y+200*std::sin((x+y)*.12);
    if(scene<3){double rr=h25?(scene==1?2.22:scene==2?1.97:2.85):(scene==1?1/1.21883:scene==2?1.254695:1.268546),bb=h25?(scene==1?2.15:scene==2?2.54:1.47):(scene==1?2.032630/1.21883:scene==2?1.600265:1.1511);p={float(uint16_t(level/rr)),float(level),float(uint16_t(level/bb))};}
    if(scene==3)p={20000,2000,1000};if(scene==4)p={0,0,0};if(scene==5)p={65535,65535,65535};
    if(scene>=6)p={float(((x*(101+scene)+y*193)%137)*400),float(((x*197+y*(109+scene))%131)*470),float(((x*181+y*137)%149)*430)};pixels.push_back(p);
   }
   WhiteBalanceOptions options;options.cameraModel=model;options.calibrationScales=scales;options.referenceGains=cameraWhiteBalancePreset(model,"daylight");options.referenceGainsSpecified=true;
   if(variant){options.fNumber=variant==3?1.4f:8.f;options.exposureSeconds=variant==3?.04f:.01f;options.iso=variant==3?800:50;options.flashFired=variant==2?1:0;}
   const auto actual=estimateWhiteBalance(pixels,120,100,65535,options);auto expected=c["gains"].toArray();for(int channel=0;channel<3;++channel){auto error=std::abs(double(actual.gains[channel])-expected[channel].toDouble());if(error>maxAuto){maxAuto=error;if(error>1e-4)std::cerr<<model.toStdString()<<" scales="<<scales[0]<<","<<scales[1]<<" scene="<<scene<<" variant="<<variant<<" error="<<error<<'\n';}}++outers;
  }
 }
 std::cout<<"{\"converter_cases\":"<<converters<<",\"auto_cases\":"<<outers<<",\"max_gain_error\":"<<maxGain<<",\"max_kelvin_error\":"<<maxK<<",\"max_tint_error\":"<<maxTint<<",\"max_auto_error\":"<<maxAuto<<"}\n";
 check(converters==33560&&outers==512,"Incomplete nonunit fixtures");check(maxGain<2e-5&&maxK<.03&&maxTint<.002&&maxAuto<1e-4,"Non-unit calibration differs from original instructions");return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
