#include "camera_spatial_calibration.h"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QtEndian>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace {
void require(bool condition,const char *message){if(!condition)throw std::runtime_error(message);}
QByteArray sha(const QByteArray &bytes){return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex();}
bool hashText(const QByteArray &value){if(value.size()!=64)return false;for(char c:value)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;return true;}
QByteArray readBounded(const QString &path,qint64 limit){QFile f(path);require(f.open(QIODevice::ReadOnly),"Cannot read spatial calibration profile/cache");require(f.size()>0&&f.size()<=limit,"Spatial calibration file exceeds supported bounds");const auto bytes=f.readAll();require(bytes.size()==f.size(),"Short spatial calibration read");return bytes;}
QJsonArray geometry(int width,int height){return QJsonArray{width,height};}
}

QJsonObject applyCameraSpatialCalibration(std::vector<uint16_t> &pixels,int width,int height,
                                         const QJsonObject &meta,const QJsonObject &options){
 QJsonObject report{{"applied",false},{"stage","camera-static-spatial-gain"}};
 const QString profile=options.value("spatial_calibration_profile").toString(meta.value("spatial_calibration_profile").toString());
 if(profile.isEmpty()){report["reason"]="not-configured";return report;}
 if(!options.value("spatial_calibration").toBool(true)){report["reason"]="disabled";return report;}
 if(meta.value("factory_spatial_calibrated").toBool(false)||meta.value("factory_source_calibrated").toBool(false)){report["reason"]="already-calibrated";return report;}
 if(!meta.value("factory_black_corrected").toBool(false)&&!options.value("spatial_input_black_corrected").toBool(false)){
  report["reason"]="requires-explicit-black-corrected-input";return report;
 }
 require(width>0&&height>0&&qint64(width)*height<=200000000,"Invalid spatial calibration sensor dimensions");
 require(pixels.size()==size_t(width)*size_t(height),"Spatial calibration sensor buffer length mismatch");
 QJsonParseError error;const auto doc=QJsonDocument::fromJson(readBounded(profile,1024*1024),&error);
 require(error.error==QJsonParseError::NoError&&doc.isObject(),"Invalid spatial calibration manifest JSON");
 const auto p=doc.object();require(p.value("schema_version").toInt()==1,"Unsupported spatial calibration manifest version");
 require(!p.value("serial").toString().isEmpty()&&p.value("serial")==meta.value("serial"),"Spatial calibration serial mismatch");
 require(p.value("model_id").isDouble()&&p.value("model_id")==meta.value("model_id"),"Spatial calibration model mismatch");
 const auto blobSha=p.value("calibration_sha256").toString().toLatin1();
 require(hashText(blobSha)&&p.value("calibration_sha256")==meta.value("calibration_sha256"),"Spatial calibration blob identity mismatch");
 require(p.value("raw_dimensions").toArray()==geometry(width,height),"Spatial calibration full sensor geometry mismatch");
 require(!p.value("cfa").toString().isEmpty()&&p.value("cfa").toString()==meta.value("cfa").toString().toUpper(),"Spatial calibration CFA mismatch");
 const auto active=p.value("active").toArray();require(active.size()==4&&active==meta.value("factory_active_area").toArray(),"Spatial calibration native active area mismatch");
 for(const auto &v:active)require(v.isDouble()&&v.toDouble()==v.toInt(-1),"Noninteger spatial calibration active area");
 const int left=active[0].toInt(),top=active[1].toInt(),cw=active[2].toInt(),ch=active[3].toInt();
 require(left>=0&&top>=0&&cw>0&&ch>0&&qint64(left)+cw<=width&&qint64(top)+ch<=height,"Spatial calibration active area exceeds sensor");
 const qint64 decodedBytes=qint64(cw)*ch*2;
 require(decodedBytes>0&&decodedBytes<=128*1024*1024&&p.value("expected_decoded_bytes").toDouble()==decodedBytes,"Spatial calibration cache geometry mismatch");
 require(p.value("encoding").toString()=="zlib-i16le-rowdelta2"&&p.value("q13_identity").toInt()==8192,"Unsupported spatial calibration encoding/scale");
 require(p.value("requires_black_corrected_input").toBool(false),"Spatial calibration manifest must declare input black domain");
 const QString cacheName=p.value("cache_file").toString();
 require(!cacheName.isEmpty()&&QFileInfo(cacheName).fileName()==cacheName&&!QFileInfo(cacheName).isAbsolute(),"Spatial calibration cache must be a manifest-local filename");
 const QByteArray compressedSha=p.value("compressed_sha256").toString().toLatin1(),cacheSha=p.value("cache_sha256").toString().toLatin1();
 require(hashText(compressedSha)&&hashText(cacheSha),"Invalid spatial calibration cache digest");
 const auto compressed=readBounded(QFileInfo(profile).dir().filePath(cacheName),32*1024*1024);
 require(sha(compressed)==compressedSha,"Spatial calibration compressed cache digest mismatch");
 // Qt's qUncompress accepts qCompress framing: BE32 output length + zlib stream.
 // The external format stores only zlib, so prepend its checked geometry length.
 QByteArray framed(4,0);qToBigEndian<quint32>(quint32(decodedBytes),framed.data());framed.append(compressed);
 const auto deltas=qUncompress(framed);require(deltas.size()==decodedBytes,"Spatial calibration decompression length mismatch");
 std::vector<uint16_t> gains(size_t(cw)*size_t(ch));
 for(int row=0;row<ch;++row)for(int col=0;col<cw;++col){const size_t i=size_t(row)*cw+col;
  const auto word=qFromLittleEndian<quint16>(deltas.constData()+i*2);
  const int value=row<2?int(word):int(gains[i-size_t(cw)*2])+(word>=32768?int(word)-65536:int(word));
  require(value>=0&&value<=65535,"Spatial calibration row-delta reconstruction overflow");gains[i]=uint16_t(value);
 }
 QByteArray canonical(int(decodedBytes),0);qToLittleEndian<quint16>(gains.data(),gains.size(),canonical.data());
 require(sha(canonical)==cacheSha,"Spatial calibration reconstructed cache digest mismatch");
 // All input and cache validation completed; no failure below may expose a
 // partially calibrated image. Product fits in uint32_t, including rounding.
 quint64 clipped=0;for(int row=0;row<ch;++row)for(int col=0;col<cw;++col){
  const size_t at=size_t(row+top)*width+col+left,i=size_t(row)*cw+col;
  const quint32 value=(quint32(pixels[at])*gains[i]+4096u)>>13;
  if(value>65535u)++clipped;pixels[at]=uint16_t(std::min(value,65535u));
 }
 report["applied"]=true;report["serial"]=p.value("serial");report["calibration_sha256"]=QString::fromLatin1(blobSha);
 report["cache_sha256"]=QString::fromLatin1(cacheSha);report["native_active_area"]=active;report["samples"]=double(gains.size());
 report["clipped_samples"]=double(clipped);report["method"]="controlled-native-static-cache; integer ApplyCalibration";
 report["runtime_equivalence"]=false;report["execution_profile"]=p.value("execution_profile");
 report["profile"]=QFileInfo(profile).absoluteFilePath();report["black_domain"]="explicitly-declared-corrected";
 return report;
}
