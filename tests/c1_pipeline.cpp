#include "../qt/c1_pipeline.h"
#include <QCoreApplication>
#include <QFile>
#include <QTextStream>
#include <QJsonDocument>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
int main(int argc,char **argv){
 QCoreApplication app(argc,argv);
 assert(argc==2);
 C1PipelineOptions options;
 const auto lut=c1LightPhaseChannelLut(options);
 QFile native(argv[1]);assert(native.open(QIODevice::ReadOnly));QTextStream input(&native);
 int count=0,maxError=0;while(!input.atEnd()){int index,value;input>>index>>value;if(input.status()!=QTextStream::Ok)break;assert(index==count);maxError=std::max(maxError,std::abs(int(lut[index])-value));++count;}
 assert(count==65536);assert(maxError<=2);
 // The recovered highlight gain curve fixes white instead of multiplying
 // the entire range into saturation. It joins continuously at half/gain.
 for(float gain:{1.f,1.119f,2.f,8.f}){
  assert(std::abs(c1ExposureCurve(1,gain)-1)<2e-6f);
  const float knee=.5f/gain;
  assert(std::abs(c1ExposureCurve(knee-1e-6f,gain)-c1ExposureCurve(knee+1e-6f,gain))<2e-5f);
 }
 QImage raw(65,2,QImage::Format_RGBA64);
 for(int y=0;y<2;++y){auto *p=reinterpret_cast<quint16*>(raw.scanLine(y));for(int x=0;x<65;++x){for(int c=0;c<3;++c)p[4*x+c]=quint16(x*65535/64);p[4*x+3]=65535;}}
 QJsonObject report;const QImage result=c1DevelopRomm16(raw,options,&report);assert(result.size()==raw.size());assert(result.format()==QImage::Format_RGB888);
 assert(report["input_profile_sha256"].toString()=="4ada6b0e348cf4ddf6fcfe121dfd315483a5a3d5e30e253086bd22f780ff6af9");
 assert(report["icc_flags"].toInt()==0x440);assert(report["icc_input_format"].toInt()==0x4001a);assert(report["icc_rendering_intent_value"].toInt()==0);assert(!report["icc_black_point_compensation"].toBool());
 C1PipelineOptions bpc=options;bpc.blackPointCompensation=true;bpc.renderingIntent=1;QJsonObject bpcReport;assert(!c1DevelopRomm16(raw,bpc,&bpcReport).isNull());assert(bpcReport["icc_flags"].toInt()==0x2440);assert(bpcReport["icc_rendering_intent_value"].toInt()==1);
 assert(result.pixelColor(0,0).lightness()<5);assert(result.pixelColor(64,0).lightness()>250);
 for(int x=1;x<65;++x)assert(result.pixelColor(x,0).lightness()+1>=result.pixelColor(x-1,0).lightness());
 // Each H25 scene profile must use the H25 ICC through both shared engines.
 for(const QString &profile:QStringList{"Product Flash","Outdoor Daylight","Portrait Natural","Product Tungsten","Generic","Generic - Easy Gray"}){
  C1PipelineOptions h25;h25.cameraModel="H25";h25.profile=profile;h25.sensorRangeGain=1;
  QJsonObject legacy;assert(!c1DevelopRomm16(raw,h25,&legacy).isNull());
  assert(legacy["input_profile"].toString()=="PhaseOneH25-"+profile+".icm");
  assert(legacy["input_profile_sha256"]!=report["input_profile_sha256"]);
  std::vector<float> rgba(size_t(raw.width())*raw.height()*4,.2f);
  rgba[0]=-.01f;rgba[4]=1.1f;QJsonObject v9;
  assert(c1DevelopRommFloat(rgba,raw.width(),raw.height(),h25,true,&v9).size()==raw.size());
  assert(v9["name"]=="c1-h25-v9-float"&&v9["camera_model"]=="H25");
  assert(v9["input_profile"]==legacy["input_profile"]);
  // GPU strips must preserve the same pixelwise exposure/film/gamma/ICC
  // output, including negative samples, highlights, and a final short strip.
  constexpr int width=65,height=7;
  std::vector<float> gradient(size_t(width)*height*4);
  for(size_t i=0;i<gradient.size();++i)gradient[i]=float(int(i%179)-13)/140.f;
  const auto whole=c1DevelopRommFloat(gradient,width,height,h25,true,nullptr);
  QImage strips(width,height,QImage::Format_RGB888);
  for(int y=0;y<height;y+=3){
   const int rows=std::min(3,height-y);
   const auto begin=gradient.begin()+size_t(y)*width*4;
   const std::vector<float> data(begin,begin+size_t(rows)*width*4);
   const auto tile=c1DevelopRommFloat(data,width,rows,h25,true,nullptr);
   for(int row=0;row<rows;++row)std::memcpy(strips.scanLine(y+row),tile.constScanLine(row),width*3);
  }
  assert(strips==whole);
 }
 C1PipelineOptions p25;
 p25.cameraModel="P25";
 p25.sensorRangeGain=1.065f;
 const std::vector<float> p25Pixels(size_t(raw.width())*raw.height()*4,.2f);
 for(const QString &profile:QStringList{"Product Flash","Outdoor Daylight","Portrait Natural","Product Tungsten","Generic","Generic - Easy Gray"}){
  p25.profile=profile;
  QJsonObject p25Report;
  assert(c1DevelopRommFloat(p25Pixels,raw.width(),raw.height(),p25,true,&p25Report).size()==raw.size());
  assert(p25Report["input_profile"]=="PhaseOneP25-"+profile+".icm");
  assert(p25Report["name"]=="c1-p25-v9-float");
  if(profile=="Product Flash")assert(p25Report["input_profile_sha256"]=="cc54026c5c3408e347d54146d4c272d9dbd47668205a6ffd8c8f1ca7851ffbb2");
 }
 std::cout<<QJsonDocument(QJsonObject{{"native_lut_samples",count},{"max_u16_error",maxError},{"profile",report["input_profile"]},{"lcms_version",report["icc_engine_version"]},{"status","passed"}}).toJson(QJsonDocument::Compact).constData()<<'\n';
}
