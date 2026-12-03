#include "../qt/camera_spatial_calibration.h"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QTemporaryDir>
#include <QtEndian>
#include <iostream>
#include <stdexcept>
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
static QByteArray digest(const std::vector<uint16_t> &pixels){QByteArray bytes(int(pixels.size()*2),0);qToLittleEndian<quint16>(pixels.data(),pixels.size(),bytes.data());return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex();}
int main(int argc,char **argv){try{
 check(argc==2,"Supply per-body spatial manifest path");QFile f(argv[1]);check(f.open(QIODevice::ReadOnly),"Cannot read manifest");const auto p=QJsonDocument::fromJson(f.readAll()).object();
 QJsonObject meta{{"serial",p["serial"]},{"model_id",p["model_id"]},{"cfa",p["cfa"]},{"calibration_sha256",p["calibration_sha256"]},{"factory_active_area",p["active"]}};
 QJsonObject options{{"spatial_calibration_profile",QFileInfo(argv[1]).absoluteFilePath()}};
 std::vector<uint16_t> pixels(4134*5488);
 for(int y=0;y<5488;++y)for(int x=0;x<4134;++x)pixels[size_t(y)*4134+x]=uint16_t((uint32_t(x)*4099+uint32_t(y)*7919)%65536);
 const auto sourceSha=digest(pixels);
 auto report=applyCameraSpatialCalibration(pixels,4134,5488,meta,{});check(!report["applied"].toBool(),"Missing profile unexpectedly applied");
 report=applyCameraSpatialCalibration(pixels,4134,5488,meta,options);check(!report["applied"].toBool()&&report["reason"].toString()=="requires-explicit-black-corrected-input","Black domain guard failed");check(digest(pixels)==sourceSha,"Black-domain rejection modified input");
 options["spatial_input_black_corrected"]=true;
 for(const QString &field:QStringList{"serial","calibration_sha256","factory_active_area","cfa","model_id"}){
  auto bad=meta;if(field=="factory_active_area")bad[field]=QJsonArray{26,22,4096,5455};else if(field=="model_id")bad[field]=66;else bad[field]="mismatch";
  bool rejected=false;try{applyCameraSpatialCalibration(pixels,4134,5488,bad,options);}catch(const std::exception &){rejected=true;}check(rejected,"Mismatched identity/geometry accepted");check(digest(pixels)==sourceSha,"Rejected profile partially modified input");
 }
 // Corrupt compressed/reconstructed identities must fail before any write.
 QTemporaryDir temp;check(temp.isValid(),"Cannot create temporary profile directory");
 const QString cacheSource=QFileInfo(argv[1]).dir().filePath(p["cache_file"].toString());
 check(QFile::copy(cacheSource,temp.filePath("cache.bin")),"Cannot stage digest-rejection test");
 for(const QString &hash:QStringList{"compressed_sha256","cache_sha256"}){
  auto bad=p;bad["cache_file"]="cache.bin";bad[hash]=QString(64,'0');QFile out(temp.filePath("manifest.json"));check(out.open(QIODevice::WriteOnly),"Cannot stage malformed manifest");out.write(QJsonDocument(bad).toJson());out.close();
  auto o=options;o["spatial_calibration_profile"]=temp.filePath("manifest.json");bool rejected=false;
  try{applyCameraSpatialCalibration(pixels,4134,5488,meta,o);}catch(const std::exception &){rejected=true;}
  check(rejected&&digest(pixels)==sourceSha,"Cache digest failure changed pixels or was accepted");
 }
 // Native fullrange output digest was recorded by original x64 ApplyCalibration.
 report=applyCameraSpatialCalibration(pixels,4134,5488,meta,options);
 check(report["applied"].toBool(),"Matching native profile did not apply");check(digest(pixels)=="081be9e562d3286ec97b97796d3460267544cd99bb5bbb89ca253e7b441b0ddc","Original native fullrange output mismatch");
 const auto after=digest(pixels);meta["factory_spatial_calibrated"]=true;
 report=applyCameraSpatialCalibration(pixels,4134,5488,meta,options);check(!report["applied"].toBool()&&digest(pixels)==after,"Already-calibrated input was applied twice");
 std::cout<<"{\"native_fullsensor_samples\":22687392,\"native_apply_digest_match\":true,\"identity_and_black_domain_guards\":true,\"passed\":true}\n";return 0;
 }catch(const std::exception &e){std::cerr<<e.what()<<"\n";return 1;}}
