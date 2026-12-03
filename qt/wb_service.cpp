#include "wb_service.h"
#include "white_balance.h"
#include "wb_calibration.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QtEndian>
#include <cmath>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace {
void check(bool condition,const char *message){if(!condition)throw std::runtime_error(message);}
double number(const QJsonObject &o,const char *key,double fallback){
 if(!o.contains(key))return fallback;
 const auto v=o[key];check(v.isDouble()&&std::isfinite(v.toDouble()),"Expected a finite JSON number");return v.toDouble();
}
qint64 integer(const QJsonObject &o,const char *key,qint64 fallback,qint64 low,qint64 high){
 const double value=number(o,key,double(fallback));check(value>=double(low)&&value<=double(high)&&std::floor(value)==value,"Integer out of range");return qint64(value);
}
QString string(const QJsonObject &o,const char *key,const QString &fallback={}){
 if(!o.contains(key))return fallback;check(o[key].isString(),"Expected JSON string");return o[key].toString();
}
std::array<float,3> gains(const QJsonValue &value){
 check(value.isArray(),"Expected RGB gain array");const auto a=value.toArray();check(a.size()==3,"RGB gain array must contain three entries");std::array<float,3> result{};
 for(int c=0;c<3;++c){check(a[c].isDouble()&&std::isfinite(a[c].toDouble())&&a[c].toDouble()>0&&a[c].toDouble()<=64,"Invalid RGB gain");result[c]=float(a[c].toDouble());}return result;
}
QJsonArray rgb(const std::array<float,3> &v){return {v[0],v[1],v[2]};}
void outputGains(QJsonObject &out,const std::array<float,3> &v){
 const float minimum=std::min(v[0],std::min(v[1],v[2]));
 check(std::isfinite(minimum)&&minimum>0,"WB returned nonpositive or nonfinite gains");
 out["camera_rgb_gains"]=rgb(v);
 out["render_gains_min_normalized"]=rgb({v[0]/minimum,v[1]/minimum,v[2]/minimum});
}
}
QJsonObject processWhiteBalanceRequest(const QJsonObject &q){
 check(integer(q,"schema_version",1,1,1)==1,"Unsupported WB request schema");
 const auto op=string(q,"operation","resolve");
 QJsonObject out{{"schema_version",1},{"module_version","1.1.0"},{"operation",op},{"whole_image_capture_one_equivalence",false}};
 if(op=="catalog"){out["catalog"]=cameraWhiteBalanceCatalogSummary();return out;}
 CameraWBBodyCalibration body;CameraWBScales scales{1,1};
 const bool hasCalibrationFile=q.contains("calibration_file");
 check(!(hasCalibrationFile&&q.contains("per_body_red_blue_scales")),"Supply either a calibration file or explicit scales");
 if(hasCalibrationFile){body=readCameraWBBodyCalibration(string(q,"calibration_file"),string(q,"expected_serial"),string(q,"expected_calibration_sha256"));scales=body.scales;out["calibration"]=body.report();}
 if(q.contains("per_body_red_blue_scales")){const auto values=q["per_body_red_blue_scales"].toArray();check(values.size()==2,"Expected two calibration scales");for(int c=0;c<2;++c){check(values[c].isDouble()&&std::isfinite(values[c].toDouble())&&values[c].toDouble()>0&&values[c].toDouble()<=64,"Invalid explicit calibration scales");scales[c]=values[c].toDouble();}out["calibration"]=QJsonObject{{"red_blue_scales",QJsonArray{scales[0],scales[1]}},{"source","caller-explicit-scales"},{"serial_verified",false},{"digest_verified",false}};}
 if(!hasCalibrationFile&&!q.contains("per_body_red_blue_scales"))out["calibration"]=QJsonObject{{"red_blue_scales",QJsonArray{1,1}},{"source","unit-assumption-no-calibration-supplied"},{"serial_verified",false},{"digest_verified",false}};
 if(op=="calibration"){check(hasCalibrationFile,"Calibration operation requires calibration_file");if(body.asShot)out["as_shot_gains"]=rgb(*body.asShot);return out;}
 std::optional<uint32_t> id;
 if(q.contains("model_id"))id=uint32_t(integer(q,"model_id",0,0,std::numeric_limits<uint32_t>::max()));
 const auto model=resolveCameraWhiteBalanceModel(id,string(q,"model"),string(q,"file_make"),string(q,"file_model"));
 out["model"]=model.report();if(op=="resolve")return out;
 check(model.resolved,"WB model or variant unresolved; inspect resolve operation for details");
 check(model.color,"This native camera class has no chromatic preset table");
 if(op=="presets"){
  QJsonObject presets;for(const auto &name:cameraWhiteBalancePresets(model.key))presets[name]=rgb(cameraWhiteBalancePreset(model.key,name,scales));out["factory_presets"]=presets;return out;
 }
 if(op=="preset"){
  const auto name=string(q,"preset");outputGains(out,cameraWhiteBalancePreset(model.key,name,scales));return out;
 }
 if(op=="kelvin"){
  outputGains(out,cameraTemperatureTint(model.key,float(number(q,"kelvin",5000)),float(number(q,"tint",0)),scales));return out;
 }
 if(op=="temperature"){
  const auto t=cameraGainsToTemperatureTint(model.key,gains(q["camera_rgb_gains"]),scales);out["kelvin"]=t[0];out["tint"]=t[1];return out;
 }
 check(op=="auto","Unsupported WB operation");
 check(string(q,"input_domain")=="linear-camera-rgb16-before-wb","Auto WB input must explicitly be linear-camera-rgb16-before-wb");
 const int w=int(integer(q,"width",0,1,8192)),h=int(integer(q,"height",0,1,8192));
 const qint64 pixels=qint64(w)*h;check(pixels<=4500000,"WB proxy exceeds 4500000 pixels; prepare a bounded camera-domain proxy first");
 const auto path=string(q,"rgb16le_file");check(QFileInfo(path).isAbsolute(),"RGB16 proxy requires an absolute local path");
 QFile file(path);check(file.open(QIODevice::ReadOnly),"Cannot read RGB16 proxy");check(file.size()==pixels*6,"RGB16 file length differs from dimensions");
 const auto bytes=file.readAll();check(bytes.size()==pixels*6,"Short RGB16 proxy read");
 std::vector<std::array<float,3>> grid(static_cast<size_t>(pixels));
 for(qint64 i=0;i<pixels;++i)for(int c=0;c<3;++c)grid[size_t(i)][c]=qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(bytes.constData())+i*6+c*2);
 WhiteBalanceOptions options;options.cameraModel=model.key;options.method="camera-auto";options.calibrationScales=scales;
 if(body.asShot){options.referenceGains=*body.asShot;options.referenceGainsSpecified=true;}
 if(q.contains("reference_gains")){options.referenceGains=gains(q["reference_gains"]);options.referenceGainsSpecified=true;}
 options.fNumber=float(number(q,"f_number",0));options.exposureSeconds=float(number(q,"exposure_seconds",0));
 check(std::isfinite(options.fNumber)&&std::isfinite(options.exposureSeconds)&&options.fNumber>=0&&options.exposureSeconds>=0,"Exposure metadata must be finite and nonnegative");
 options.iso=int(integer(q,"iso",0,0,10000000));options.flashFired=int(integer(q,"flash_fired",-1,-1,1));
 const auto estimate=estimateWhiteBalance(grid,w,h,65535,options);
 outputGains(out,estimate.gains);out["method"]=estimate.method;out["confidence"]=estimate.confidence;out["kelvin"]=estimate.temperatureKelvin;out["tint"]=estimate.tint;out["gradient_samples"]=estimate.samples;
 out["input_domain"]="linear-camera-rgb16-before-wb";out["proxy_sha256"]=QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
 out["source_proxy_equivalence_verified"]=false;
 return out;
}
