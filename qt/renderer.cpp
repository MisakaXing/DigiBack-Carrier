#include "renderer.h"
#include "jpeg_capture_exif.h"
#include "white_balance.h"
#include "wb_calibration.h"
#include "source_calibration.h"
#include "camera_spatial_calibration.h"
#include "c1_pipeline.h"
#include "c1_v9_math.h"
#ifdef PHASEONE_NATIVE_EGL
#include "egl_renderer.h"
#endif
#include <QCoreApplication>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QCryptographicHash>
#if QT_VERSION >= QT_VERSION_CHECK(5,14,0)
#include <QColorSpace>
#endif
#include <QImage>
#include <QTransform>
#include <QOpenGLContext>
#include <QOffscreenSurface>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include <QSurfaceFormat>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <numeric>
#include <vector>
namespace {
void require(bool v, const QString &m) { if (!v) throw std::runtime_error(m.toStdString()); }
float median(std::vector<float> v) { const auto n=v.size()/2; std::nth_element(v.begin(),v.begin()+n,v.end()); const float hi=v[n]; if(v.size()%2) return hi; return (hi+*std::max_element(v.begin(),v.begin()+n))/2; }
// CaptureCore H25 0x022000ce, current-edge branch (+0x24=1, +0x25=0).
// See src/black_calibration.rs for the independently verified matched-dark path.
std::vector<float> h25CurrentEdgeRows(const std::vector<quint16> &sensor,int width,int height) {
    constexpr int activeLeft=26,activeTop=21,activeHeight=5456;
    constexpr int edgeStart=activeLeft-14,edgeWidth=6,windowRows=99;
    const auto edgeSum=[&](int row) {
        const auto p=sensor.begin()+size_t(row)*width+edgeStart;
        return std::accumulate(p,p+edgeWidth,0);
    };
    std::array<int,windowRows> ring{};
    for(int i=0;i<windowRows;++i)ring[i]=edgeSum(activeTop-1+i);
    int sum=std::accumulate(ring.begin(),ring.end(),0);
    int slot=0;
    std::vector<float> rows(height,0);
    constexpr int bottom=activeTop+activeHeight;
    for(int y=activeTop;y<bottom;++y){
        if(y>49&&y+51<bottom){
            const int incoming=edgeSum(y+49);
            sum+=incoming-ring[slot];
            ring[slot]=incoming;
            slot=(slot+1)%windowRows;
        }
        rows[y]=sum/(windowRows*edgeWidth);
    }
    return rows;
}
QJsonArray arr(const std::array<float,3> &a) { return QJsonArray{a[0],a[1],a[2]}; }
const float romm[9]={2.034193f,-.727420f,-.306766f,-.228811f,1.231729f,-.002922f,-.008565f,-.153273f,1.161839f};
QString shaderBody(bool linear16 = false,bool linearFloat = false) { QString body=QString::fromLatin1(R"GLSL(
uniform highp usampler2D sensor;
uniform highp sampler2D blackRows;
uniform ivec2 sensorSize;
uniform ivec2 cropOrigin;
uniform ivec4 cfa;
uniform vec3 wb;
uniform mat3 colors;
uniform float ceiling;
uniform float scale;
out vec4 result;
float sampleAt(ivec2 p) {
  p=clamp(p,ivec2(0),sensorSize-ivec2(1));
  return max(0.0,float(texelFetch(sensor,p,0).r)-texelFetch(blackRows,ivec2(0,p.y),0).r);
}
int channel(ivec2 p) { return cfa[(p.y&1)*2+(p.x&1)]; }
void main() {
  ivec2 p=cropOrigin+ivec2(gl_FragCoord.xy);
  float center=sampleAt(p);
  float h=(sampleAt(p+ivec2(-1,0))+sampleAt(p+ivec2(1,0)))*.5;
  float v=(sampleAt(p+ivec2(0,-1))+sampleAt(p+ivec2(0,1)))*.5;
  float d=(sampleAt(p+ivec2(-1,-1))+sampleAt(p+ivec2(1,-1))+sampleAt(p+ivec2(-1,1))+sampleAt(p+ivec2(1,1)))*.25;
  int c=channel(p);
  vec3 rgb;
  if(c==1) rgb=channel(p+ivec2(1,0))==0?vec3(h,center,v):vec3(v,center,h);
  else rgb=c==0?vec3(center,(h+v)*.5,d):vec3(d,(h+v)*.5,center);
  rgb=clamp((colors*min(rgb*wb,vec3(ceiling)))/scale,0.0,1.0);
  vec3 lo=12.92*rgb;
  vec3 hi=1.055*pow(rgb,vec3(1.0/2.4))-.055;
  result=vec4(mix(hi,lo,lessThanEqual(rgb,vec3(.0031308))),1.0);
}
)GLSL");
 if(linearFloat){
   body.replace("  rgb=clamp((colors*min(rgb*wb,vec3(ceiling)))/scale,0.0,1.0);","  rgb=(colors*(rgb*wb))/scale;");
   const auto start=body.indexOf("  vec3 lo=12.92*rgb;");
   const auto end=body.indexOf("\n}",start);
   body.replace(start,end-start,"  result=vec4(rgb,1.0);");
 }else if(linear16){
   body.replace("out vec4 result;","out highp uvec4 result;");
   const auto start=body.indexOf("  vec3 lo=12.92*rgb;");
   const auto end=body.indexOf("\n}",start);
   body.replace(start,end-start,"  result=uvec4(round(rgb*65535.0),65535u);");
 }
 return body;
}

QString glslFloat(float value) {
    auto text = QString::number(value, 'g', 9);
    if (!text.contains('.') && !text.contains('e')) text += ".0";
    return text;
}

QString gpuToneShader(const C1PipelineOptions &options, bool piecewise, int iccSize) {
    const bool p25=options.cameraModel=="P25";
    std::vector<C1V9FilmSegment> segments;
    if(p25){const auto curve=c1V9P25FilmSegments();segments.assign(curve.begin(),curve.end());}
    else{const auto curve=c1V9FilmSegments();segments.assign(curve.begin(),curve.end());}
    QString tone = QString::fromLatin1(R"GLSL(
float exposeV9(float v) {
    const float g = %1;
    if (g <= 1.0 || v < 0.5 / g) return v * g;
    float t = 0.5 / g, a = 2.0 * g - 1.0, d = v - t;
    return 0.5 + (0.5 * a * d) / (1.0 - t + (a - 1.0) * d);
}
)GLSL").arg(glslFloat(c1ExposureGain(options)));
    if (options.film) {
        tone += "float filmV9(float v) {\n";
        tone += "if(v < 0.0) return v * " + glslFloat(segments.front().linear) + ";\n";
        tone += "if(v > 1.0) return 1.0 + (v - 1.0) * " + glslFloat(p25?c1V9P25FilmEndSlope():c1V9FilmEndSlope()) + ";\n";
        for (int i = int(segments.size()) - 1; i >= 0; --i) {
            const auto &s = segments[i];
            const auto polynomial = QString("float d = v - %1; return ((%2 * d + %3) * d + %4) * d + %5;\n")
                .arg(glslFloat(s.start), glslFloat(s.cubic), glslFloat(s.quadratic),
                     glslFloat(s.linear), glslFloat(s.value));
            if (i) tone += "if(v >= " + glslFloat(s.start) + ") {" + polynomial + "}\n";
            else tone += polynomial;
        }
        tone += "}\n";
    }
    tone += "float encodeV9(float v) {\n    v = exposeV9(v);\n";
    if (options.film) tone += "    v = filmV9(v);\n";
    tone += piecewise
        ? "    v = v > 0.01947 ? 1.075 * sqrt(v) + (1.0 - 1.075) : max(0.0, 3.8521 * v);\n"
        : "    v = pow(max(v, 0.0), 1.0 / 1.8);\n";
    tone += "    return floor(clamp(v, 0.0, 1.0) * 65535.0 + 0.5);\n}\n";

    auto shader = shaderBody(false, true);
    if (iccSize) {
        tone += "uniform highp sampler3D iccLut;\n";
        shader.replace("result=vec4(rgb,1.0);", QString(
            "vec3 encoded = vec3(encodeV9(rgb.r),encodeV9(rgb.g),encodeV9(rgb.b));"
            "vec3 uv = (encoded * (%1 / 65535.0) + 0.5) / %2;"
            "result = vec4(texture(iccLut, uv).rgb, 1.0);").arg(glslFloat(iccSize-1),glslFloat(iccSize)));
    } else {
        shader.replace("out vec4 result;", "out highp uvec4 result;");
        shader.replace("result=vec4(rgb,1.0);",
                       "result=uvec4(encodeV9(rgb.r),encodeV9(rgb.g),encodeV9(rgb.b),65535.0);");
    }
    shader.replace("void main() {", tone + "void main() {");
    return shader;
}
}
QJsonObject renderRaw(const QString &metaPath, const QString &outputPath, const QJsonObject &options) {
 QElapsedTimer timer;timer.start();
 QFile file(metaPath);require(file.open(QIODevice::ReadOnly),"Cannot read meta: "+file.errorString());
 QJsonParseError parse;const auto document=QJsonDocument::fromJson(file.readAll(),&parse);
 require(parse.error==QJsonParseError::NoError && document.isObject(),"Invalid metadata JSON");
 const auto meta=document.object();const int w=meta["raw_width"].toInt(),h=meta["raw_height"].toInt();
 const bool p25=meta["model_id"].toInt()==0x52&&meta["model"].toString().compare("P25",Qt::CaseInsensitive)==0;
 require(w>2 && h>2 && w<=32768 && h<=32768 && qint64(w)*h<=200000000,"Invalid sensor dimensions");
 const auto crop=meta["crop"].toArray();require(crop.size()==4,"crop must contain x,y,width,height");
 const int x=crop[0].toInt(),y=crop[1].toInt(),ow=crop[2].toInt(),oh=crop[3].toInt();
 require(x>=1 && y>=1 && ow>0 && oh>0 && qint64(x)+ow<w && qint64(y)+oh<h,"Crop requires one-pixel sensor margin");
 const QString cfaText=meta["cfa"].toString().toUpper();
 require(QStringList{"GBRG","RGGB","BGGR","GRBG"}.contains(cfaText),"Unsupported CFA");
 std::array<int,4> cfa{};for(int i=0;i<4;++i)cfa[i]=cfaText[i]=='R'?0:cfaText[i]=='G'?1:2;
 const QString rawName=meta["raw_file"].toString();require(!rawName.isEmpty(),"Missing raw_file");
 QFile raw(QFileInfo(metaPath).dir().filePath(rawName));require(raw.open(QIODevice::ReadOnly),"Cannot read raw sensor file");
 require(raw.size()==qint64(w)*h*2,"Raw size does not match metadata");
 auto bytes=raw.readAll();require(bytes.size()==qint64(w)*h*2,"Short read of raw sensor file: "+raw.errorString());std::vector<quint16> pixels(size_t(w)*h);
 qFromLittleEndian<quint16>(bytes.constData(),qint64(w)*h,pixels.data());
 const auto rawDigest=QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());bytes.clear();bytes.squeeze();
 const bool h25Edge=options["h25_current_edge_black"].toBool() &&
     !meta["factory_black_corrected"].toBool() && meta["model_id"].toInt()==0x50 &&
     w==4134 && h==5488 && cfaText=="GBRG" &&
     meta["factory_active_area"].toArray()==QJsonArray{26,21,4096,5456};
 std::vector<float> h25Rows;
 if(h25Edge){
  h25Rows=h25CurrentEdgeRows(pixels,w,h);
  for(int row=21;row<5477;++row){
   auto *slice=pixels.data()+size_t(row)*w+26;
   const int floor=int(h25Rows[row]);
   for(int col=0;col<4096;++col)slice[col]=quint16(std::max(0,int(slice[col])-floor));
  }
 }
 QJsonObject defectReport{{"applied",false}};
 QJsonArray defectRecords;std::vector<bool> defectColumns(w,false);
 // Per-body defect coordinates recovered from original IIQ, before any WB or demosaic.
 // Independent same-CFA interpolation; not claimed identical to Capture One's kernel.
 const QString serial=meta["serial"].toString();
 // A failed/current identity check must not silently select an old profile by
 // serial alone. Legacy saved metadata without this field keeps its fallback.
 const bool calibrationUnavailable=meta.contains("calibration_available")&&!meta["calibration_available"].toBool();
 QString calibrationPath=meta["calibration_profile"].toString();
 if(calibrationUnavailable){calibrationPath.clear();defectReport["reason"]="current-camera-calibration-unavailable";defectReport["calibration_status"]=meta["calibration_status"];defectReport["calibration_error"]=meta["calibration_error"];}
 if(!calibrationPath.isEmpty()&&QDir::isRelativePath(calibrationPath))calibrationPath=QFileInfo(metaPath).dir().filePath(calibrationPath);
 if(!calibrationUnavailable&&calibrationPath.isEmpty()&&!serial.isEmpty()&&serial!="."&&serial!=".."&&!serial.contains('/')&&!serial.contains('\\')){
  const QString cache=qEnvironmentVariable("PHASEONE_CALIBRATION_DIR",QDir::current().filePath("profiles/calibration"));
  const QString candidate=QDir(cache).filePath(serial+".json");
  if(QFileInfo::exists(candidate))calibrationPath=candidate;
 }
 if(!calibrationUnavailable&&calibrationPath.isEmpty()&&serial=="CC001454"&&QFile::exists(":/c1/h25-CC001454-defects.json"))calibrationPath=":/c1/h25-CC001454-defects.json";
 if(!calibrationPath.isEmpty() && options["factory_defects"].toBool(true) && !meta["factory_defects_corrected"].toBool(false)) {
  QFile profile(calibrationPath);require(profile.open(QIODevice::ReadOnly),"Cannot read camera defect profile: "+calibrationPath);
  QJsonParseError profileError;const auto profileDocument=QJsonDocument::fromJson(profile.readAll(),&profileError);
  require(profileError.error==QJsonParseError::NoError&&profileDocument.isObject(),"Invalid calibration profile JSON");
  const auto p=profileDocument.object();
  require(!serial.isEmpty()&&p["serial"]==meta["serial"] && p["raw_width"].toInt()==w && p["raw_height"].toInt()==h && p["cfa"].toString()==cfaText,"Camera defect profile identity/geometry mismatch");
  require(!p.contains("model_id")||p["model_id"]==meta["model_id"],"Calibration model ID mismatch");
  require(meta["calibration_sha256"].toString().isEmpty()||meta["calibration_sha256"]==p["calibration_sha256"],"Calibration version SHA mismatch");
  const auto records=p["defects"].toArray();defectRecords=records;auto &badColumns=defectColumns;
  for(const auto &v:records){const auto r=v.toArray();require(r.size()==4,"Invalid defect record");const int col=r[0].toInt(),row=r[1].toInt(),type=r[2].toInt();require(col>=0&&col<w&&row>=0&&row<h,"Out-of-range defect coordinate");if(type==131||type==137)badColumns[col]=true;}
  const auto original=pixels;int columns=0,spots=0;
  for(int col=0;col<w;++col)if(badColumns[col]){
   ++columns;int left=col-2,right=col+2;while(left>=0&&badColumns[left])left-=2;while(right<w&&badColumns[right])right+=2;
   require(left>=0||right<w,"No same-CFA neighbor for defective column");
   for(int row=0;row<h;++row){const auto at=size_t(row)*w;double value=left<0?original[at+right]:right>=w?original[at+left]:(double(original[at+left])*(right-col)+double(original[at+right])*(col-left))/(right-left);pixels[at+col]=quint16(std::lround(value));}
  }
  defectReport=QJsonObject{{"applied",true},{"profile",calibrationPath},{"unhandled_defect_types",p["unhandled_defect_types"]},{"serial",p["serial"]},{"columns",columns},{"pixels",spots},{"calibration_sha256",p["calibration_sha256"]},{"method","factory coordinates; independent same-CFA interpolation"}};
 }
 std::vector<float> black(h,0);QStringList warnings;
 const auto p25Black=meta["p25_file_black_level"];
 const bool p25FileBlack=p25&&meta["iiq_encoding"].isDouble()&&p25Black.isDouble();
 const auto p25RowBlack=meta["p25_row_black_offsets"].toArray();
 const bool p25RowBlackApplied=p25FileBlack&&!p25RowBlack.isEmpty();
 if(p25FileBlack){
  const int level=p25Black.toInt(-1);
  require(level>=0&&level<65532,"Invalid P25 file black level");
  std::fill(black.begin(),black.end(),float(level));
  if(p25RowBlackApplied){
   require(p25RowBlack.size()==h,"Invalid P25 row black table size");
   for(int row=0;row<h;++row){
    const int offset=p25RowBlack[row].toInt(65536);
    require(offset>=-32768&&offset<=32767,"Invalid P25 row black offset");
    black[row]-=float(offset);
   }
  }
 }
 const bool correct=meta["black_correction"].toBool() && meta["live_bb01"].toBool() && w==3120 && h==2060;
 if(meta["black_correction"].toBool() && !correct)warnings << "Optical-black subtraction skipped: requires explicit live_bb01 and 3120x2060 raw sensor data";
 if(correct) {
   std::vector<float> edge(h);for(int row=0;row<h;++row){std::vector<float> a;for(int col=2;col<18;++col)a.push_back(pixels[size_t(row)*w+col]);edge[row]=median(a);}
   for(int row=0;row<h;++row){std::vector<float>a;for(int t=std::max(row%2,row-16);t<std::min(h,row+17);t+=2)a.push_back(edge[t]);black[row]=std::round(median(a));}
 }
 auto at=[&](int xx,int yy){return std::clamp(float(pixels[size_t(yy)*w+xx])-black[yy],0.f,65535.f);};
 const float nominalWhite=float(meta["white_level"].toDouble(65532));
 require(std::isfinite(nominalWhite)&&nominalWhite>0&&nominalWhite<=65535,"Invalid white_level");
 const std::vector<float> reportedBlack=h25Edge?std::move(h25Rows):black;
 const float white=std::max(1.f,nominalWhite-*std::max_element(reportedBlack.begin()+y,reportedBlack.begin()+y+oh));
 LightPhaseSourceCalibrationResult sourceCalibration;
 const bool sourceProfile=meta["serial"].toString()=="BB010542";
 if(sourceProfile){
  std::vector<uint16_t> corrected(pixels.size());
  for(int yy=0;yy<h;++yy)for(int xx=0;xx<w;++xx)
   corrected[size_t(yy)*w+xx]=uint16_t(std::max(0.f,float(pixels[size_t(yy)*w+xx])-black[yy]));
  const bool enabled=options["source_calibration"].toBool(true)&&!meta["factory_source_calibrated"].toBool(false)&&!calibrationUnavailable;
  if(enabled)require(cfaText=="GBRG","BB010542 factory calibration requires the original full-sensor GBRG orientation");
  sourceCalibration=applyLightPhaseSourceCalibration(corrected,w,h,
      {meta["serial"].toString(),meta["calibration_sha256"].toString().toLatin1(),enabled});
  if(sourceCalibration.applied){pixels=std::move(sourceCalibration.pixels);std::fill(black.begin(),black.end(),0.f);}
 }
 auto spatialOptions=options;
 if(h25Edge)spatialOptions["spatial_input_black_corrected"]=true;
 const auto factorySha=meta["calibration_sha256"].toString();
 if(h25Edge&&meta["calibration_available"].toBool()&&factorySha.size()==64&&
    std::all_of(factorySha.begin(),factorySha.end(),[](QChar c){
     return (c>=QLatin1Char('0')&&c<=QLatin1Char('9'))||(c>=QLatin1Char('a')&&c<=QLatin1Char('f'));
    })&&!options.contains("spatial_calibration_profile")&&!meta.contains("spatial_calibration_profile")){
  const QDir calibrationRoot(qEnvironmentVariable("PHASEONE_SPATIAL_CALIBRATION_DIR",
      QCoreApplication::applicationDirPath()+"/../share/calibration"));
  const auto profile=calibrationRoot.filePath(factorySha+"/manifest.json");
  if(QFileInfo::exists(profile))spatialOptions["spatial_calibration_profile"]=profile;
 }
 const auto spatialCalibration=applyCameraSpatialCalibration(pixels,w,h,meta,spatialOptions);
 if(!defectRecords.isEmpty()){
  const auto beforeSpots=pixels;int spots=0;
  for(const auto &v:defectRecords){const auto r=v.toArray();const int col=r[0].toInt(),row=r[1].toInt();if(r[2].toInt()!=129||defectColumns[col])continue;std::vector<float> values;
   for(int dy=-2;dy<=2;dy+=2)for(int dx=-2;dx<=2;dx+=2){const int xx=col+dx,yy=row+dy;if((dx||dy)&&xx>=0&&xx<w&&yy>=0&&yy<h&&!defectColumns[xx])values.push_back(beforeSpots[size_t(yy)*w+xx]);}
   if(!values.empty()){pixels[size_t(row)*w+col]=quint16(std::lround(median(values)));++spots;}
  }
  defectReport["pixels"]=spots;defectReport["order"]=h25Edge?"black, column repair, spatial gain, spot repair, WB":"column repair, black/source gain, spatial gain, spot repair, WB";
 }
 const auto matrix=meta["color_matrix"].toArray();require(matrix.size()==9,"Missing 3x3 camera-to-ROMM color_matrix");
 float m[9];for(int i=0;i<9;++i){m[i]=float(matrix[i].toDouble(NAN));require(std::isfinite(m[i]),"Nonfinite color matrix");}
 float combined[9]={};for(int r=0;r<3;++r)for(int c=0;c<3;++c)for(int k=0;k<3;++k)combined[r*3+c]+=romm[r*3+k]*m[k*3+c];
 // Area-average complete Bayer quads before illuminant estimation, avoiding
 // the aliasing and scene bias of regularly skipping all intervening pixels.
 std::vector<std::array<float,3>> samples;std::vector<float>signal;
 const int stride=std::max(2,((std::max(ow,oh)/512)+1)&~1);
 const int sx=x+(x&1),sy=y+(y&1);
 int gw=(x+ow-sx)/stride,gh=(y+oh-sy)/stride;
 require(gw>0&&gh>0,"Crop too small for sampling");
 for(int gy=0;gy<gh;++gy)for(int gx=0;gx<gw;++gx){
  std::array<float,3>rgb{};std::array<int,3>n{};
  for(int j=0;j<stride;++j)for(int i=0;i<stride;++i){const int xx=sx+gx*stride+i,yy=sy+gy*stride+j,c=cfa[(yy&1)*2+(xx&1)];rgb[c]+=at(xx,yy);++n[c];}
  for(int c=0;c<3;++c)rgb[c]/=n[c];samples.push_back(rgb);signal.push_back(*std::max_element(rgb.begin(),rgb.end()));
 }
 std::sort(signal.begin(),signal.end());const float p99=signal[std::min(signal.size()-1,size_t(signal.size()*.99))];
 QString wbMode=options["wb_mode"].toString(p25?"shot":"auto");
 const auto manual=options["wb_gains"].toArray();const auto neutral=options["neutral_box"].toArray();
 const auto presets=lightPhaseWhiteBalancePresets();
 require(wbMode=="auto"||wbMode=="shot"||wbMode=="locked"||wbMode=="custom-temperature"||presets.contains(wbMode),"Unknown white-balance mode: "+wbMode);
 // Factory camera presets are model-specific. Unidentified synthetic fixtures
 // can still exercise the generic GI/gray methods and manual neutral picker.
 const bool lightPhase=meta["model"].toString().compare("LightPhase",Qt::CaseInsensitive)==0||meta["serial"].toString()=="BB010542";
 const bool h25=meta["model_id"].toInt()==0x50||meta["model"].toString()=="H 25";
 std::optional<uint32_t> wbId;
 if(meta.contains("model_id")&&meta["provider"].toString()!="leaf-sbp2")wbId=uint32_t(meta["model_id"].toInt());
 const QString fileMake=meta["file_make"].toString(meta["make"].toString());
 const QString fileModel=meta["file_model"].toString(meta.contains("make")?meta["model"].toString():QString());
 const auto wbResolution=resolveCameraWhiteBalanceModel(wbId,lightPhase?"LightPhase":h25?"H25":meta["model"].toString(),fileMake,fileModel);
 const bool nativeWb=wbResolution.resolved&&wbResolution.color;
 const QString wbModel=nativeWb?wbResolution.key:"generic";
 CameraWBBodyCalibration wbBody;
 wbBody.source="unit-assumption-no-calibration-supplied";
 QString wbBodyPath=meta["calibration_fullblob"].toString();
 if(nativeWb&&!calibrationUnavailable&&!wbBodyPath.isEmpty()){
  require(!serial.isEmpty(),"Per-body WB calibration requires frame serial");
  if(QDir::isRelativePath(wbBodyPath))wbBodyPath=QFileInfo(metaPath).dir().filePath(wbBodyPath);
  wbBody=readCameraWBBodyCalibration(wbBodyPath,serial,meta["calibration_sha256"].toString());
 }


 const bool p25IccAvailable=p25&&QFile::exists(":/c1/PhaseOneP25-Product Flash.icm")&&QFile::exists(":/c1/sRGB Color Space Profile.icm");
 QString pipeline=options["color_pipeline"].toString(qEnvironmentVariable("PHASEONE_COLOR_PIPELINE",p25IccAvailable?"c1-p25-v9":"generic"));
 require(pipeline=="generic"||pipeline=="c1-lightphase"||pipeline=="c1-lightphase-v9"||pipeline=="c1-p25-v9","Unknown color pipeline: "+pipeline);
 
 const bool p25V9=pipeline=="c1-p25-v9";
 const bool c1V9=pipeline=="c1-lightphase-v9"||p25V9;
 const bool c1Color=pipeline!="generic";
 const bool gpuTone=c1V9&&options["c1_curve_on_gpu"].toBool(qEnvironmentVariableIntValue("PHASEONE_C1_GPU_CURVE")!=0);
 const bool piecewiseGamma=options["c1_v9_piecewise_gamma"].toBool(true);
 require(!c1Color||(p25V9?p25:!p25&&(lightPhase||h25)),"Requested ICC/film pipeline does not match the RAW model");
 C1PipelineOptions c1Options;
 c1Options.cameraModel=p25?"P25":h25?"H25":"LightPhase";
 if(p25)c1Options.sensorRangeGain=1.065f;
 else if(h25)c1Options.sensorRangeGain=1.f;
 c1Options.profile=options["c1_profile"].toString("Product Flash");
 const QString c1Curve=options["c1_film_curve"].toString("auto");
 require(QStringList{"auto","film-standard","none"}.contains(c1Curve),"C1 curve must be auto, film-standard or none (diagnostic bypass)");
 c1Options.film=c1Curve!="none";
 c1Options.exposureEv=float(options["exposure_ev"].toDouble(0));
 c1Options.softwareGain=float(meta["software_gain"].toDouble(1));
 c1Options.renderingIntent=options["c1_intent"].toInt(0);
 c1Options.blackPointCompensation=options["c1_black_point_compensation"].toBool(false);
 const bool validatedIccProfile=(lightPhase&&c1Options.profile=="Product Flash")
     ||(h25&&c1Options.profile=="Outdoor Daylight");
 const bool gpuIcc=gpuTone&&options["c1_icc_on_gpu"].toBool(validatedIccProfile&&
     c1Options.renderingIntent==0&&!c1Options.blackPointCompensation&&
     qEnvironmentVariableIntValue("PHASEONE_C1_GPU_ICC")!=0);
 QString effectiveWbMethod=options["wb_method"].toString("grayness-index");
 
 const bool cameraSpecific=(wbMode!="auto"&&wbMode!="shot"&&wbMode!="locked")||effectiveWbMethod=="camera-auto";
 require(!cameraSpecific||nativeWb||(!manual.isEmpty()||!neutral.isEmpty()),"Factory WB model/variant unavailable: "+wbResolution.reason);
 std::array<float,3> shot=lightPhase?lightPhaseWhiteBalancePreset("daylight"):std::array<float,3>{1,1,1};bool hasShot=false;
 auto daylight=meta["factory_daylight_wb"].toArray();if(h25&&daylight.size()!=3){QFile profile(":/c1/H25-profile.json");require(profile.open(QIODevice::ReadOnly),"Cannot read bundled H25 WB reference");daylight=QJsonDocument::fromJson(profile.readAll()).object()["factory_daylight_wb"].toArray();}
 if(!nativeWb&&daylight.size()==3){for(int c=0;c<3;++c){shot[c]=float(daylight[c].toDouble());require(std::isfinite(shot[c])&&shot[c]>0&&shot[c]<=32,"Invalid model daylight prior");}const float green=shot[1];for(auto &v:shot)v/=green;}
 if(nativeWb&&cameraWhiteBalancePresets(wbModel).contains("daylight"))shot=cameraWhiteBalancePreset(wbModel,"daylight",wbBody.scales);
 auto shotArray=meta["as_shot_wb"].toArray();
 if(shotArray.size()==3){hasShot=true;for(int c=0;c<3;++c){shot[c]=float(shotArray[c].toDouble(NAN));require(std::isfinite(shot[c])&&shot[c]>0&&shot[c]<=32,"Invalid as_shot_wb metadata");}const float green=shot[1];for(auto &v:shot)v/=green;}
 WhiteBalanceOptions wbOptions;wbOptions.calibrationScales=wbBody.scales;wbOptions.cameraModel=wbModel;wbOptions.method=effectiveWbMethod;wbOptions.strength=float(options["wb_auto_strength"].toDouble(1));wbOptions.temperatureBias=float(options["wb_temperature_bias"].toDouble(0));wbOptions.referenceGains=shot;wbOptions.referenceGainsSpecified=true;
 // Only explicit metadata enables the original exposure/flash priors.
 // A mechanical lens aperture is unavailable over this FireWire protocol.
 wbOptions.fNumber=float(meta["f_number"].toDouble(0));
 wbOptions.exposureSeconds=float(meta["exposure_seconds"].toDouble(meta["camera_status"].toObject()["exposure_seconds"].toDouble(0)));
 wbOptions.iso=meta["iso"].toInt(0);
 if(meta["flash_fired"].isBool())wbOptions.flashFired=meta["flash_fired"].toBool()?1:0;
 else if(meta["flash_fired"].isDouble()&&(meta["flash_fired"].toInt(-1)==0||meta["flash_fired"].toInt(-1)==1))wbOptions.flashFired=meta["flash_fired"].toInt();
 require(std::isfinite(wbOptions.strength)&&wbOptions.strength>=0&&wbOptions.strength<=1,"Automatic WB strength must be between 0 and 1");
 require(std::isfinite(wbOptions.temperatureBias)&&std::abs(wbOptions.temperatureBias)<=1000,"Automatic WB temperature bias must be between -1000 and 1000 K");
 // Original AWB consumes a complete area-resampled RGB16 camera proxy.
 // Keep the generic GI path independent of this original scalar resampler.
 const auto nativeProxy=lightPhaseNativeProxyGeometry(w,h,meta["serial"].toString());
 if(nativeWb&&wbMode=="auto"&&wbOptions.method=="camera-auto"){
  const int px=nativeProxy.recognized?nativeProxy.sensorRoi[0]:sx;
  const int py=nativeProxy.recognized?nativeProxy.sensorRoi[1]:sy;
  const int cw=nativeProxy.recognized?nativeProxy.sensorRoi[2]/2:(x+ow-sx)/2;
  const int ch=nativeProxy.recognized?nativeProxy.sensorRoi[3]/2:(y+oh-sy)/2;
  if(nativeProxy.recognized){gw=nativeProxy.width;gh=nativeProxy.height;}
  std::vector<std::array<float,3>> cells;cells.reserve(size_t(cw)*ch);
  for(int cy=0;cy<ch;++cy)for(int cx=0;cx<cw;++cx){
   std::array<float,3> rgb{};
   for(int j=0;j<2;++j)for(int i=0;i<2;++i){const int xx=px+2*cx+i,yy=py+2*cy+j;rgb[cfa[(yy&1)*2+(xx&1)]]+=at(xx,yy);}
   rgb[1]=std::floor(rgb[1]*.5f);cells.push_back(rgb);
  }
  samples=lightPhaseAreaProxy(cells,cw,ch,gw,gh);
 }
 WhiteBalanceEstimate estimate;
 if(wbMode=="auto"){
  const bool legacyGeneric=options.contains("wb_method")&&!options.contains("wb_mode")&&!options.contains("wb_auto_strength")&&wbOptions.method!="camera-auto";
  if(!lightPhase&&(!manual.isEmpty()||!neutral.isEmpty()))estimate=estimateWhiteBalance(samples,gw,gh,white,QString("grayness-index"));
  else if(legacyGeneric)estimate=estimateWhiteBalance(samples,gw,gh,white,wbOptions.method);
  else estimate=estimateWhiteBalance(samples,gw,gh,white,wbOptions);
  if(h25&&wbOptions.method=="camera-auto")estimate.method+="-h25-model";
 }
 else if(wbMode=="shot"){
  estimate.gains=shot;estimate.method=hasShot?"as-shot-camera-rgb":"shot-fallback-daylight";
  if(!hasShot)warnings<<"This RAW has no as-shot WB metadata; factory daylight preset used";
 }else if(wbMode=="locked"){
  require(manual.size()==3,"Locked white balance requires the previous image RGB gains");
  estimate.gains=shot;estimate.method="locked-camera-rgb";
 }else if(wbMode=="custom-temperature"){
  const float kelvin=float(options["wb_temperature"].toDouble(5000)),tint=float(options["wb_tint"].toDouble(0));
  require(std::isfinite(kelvin)&&kelvin>=800&&kelvin<=14000,"Custom temperature must be between 800 and 14000 K");
  require(std::isfinite(tint)&&std::abs(tint)<=100,"Custom tint must be between -100 and 100");
  estimate.gains=cameraTemperatureTint(wbOptions.cameraModel,kelvin,tint,wbBody.scales);estimate.method=h25?"h25-native-kelvin-tint":lightPhase?"lightphase-custom-temperature-tint":"camera-native-kelvin-tint";
 }else if(nativeWb&&!cameraWhiteBalancePresets(wbModel).contains(wbMode)){
  estimate.gains=cameraDerivedWhiteBalancePreset(wbModel,wbMode,wbBody.scales);estimate.method=(h25?"h25-derived-kelvin-":"camera-derived-kelvin-")+wbMode;
 }else{estimate.gains=cameraWhiteBalancePreset(wbOptions.cameraModel,wbMode,wbBody.scales);estimate.method=(h25?"h25-native-preset-":lightPhase?"lightphase-factory-":"camera-native-preset-")+wbMode;}
 if(wbMode!="auto")estimate.confidence=hasShot||wbMode!="shot"?1:0;
 auto wb=estimate.gains;QString wbMethod=estimate.method;int count=estimate.samples;
 require(manual.isEmpty()||neutral.isEmpty(),"Choose manual gains or a neutral box, not both");
 if(!manual.isEmpty()){
  require(manual.size()==3,"Manual WB requires R,G,B gains");for(int c=0;c<3;++c){wb[c]=float(manual[c].toDouble(NAN));require(std::isfinite(wb[c])&&wb[c]>0&&wb[c]<=32,"Invalid manual WB gain");}
  const float g=wb[1];for(auto &v:wb)v/=g;wbMethod=wbMode=="locked"?"locked-camera-rgb":"manual-camera-rgb";count=0;estimate.confidence=1;
 }else if(!neutral.isEmpty()){
  require(neutral.size()==4,"Neutral box requires x,y,width,height");
  const int nx=neutral[0].toInt(),ny=neutral[1].toInt(),nw=neutral[2].toInt(),nh=neutral[3].toInt();
  require(nx>=x&&ny>=y&&nw>=2&&nh>=2&&qint64(nx)+nw<=x+ow&&qint64(ny)+nh<=y+oh,"Neutral box outside active sensor");
  std::array<double,3>sums{};count=0;
  for(int yy=ny+(ny&1);yy+1<ny+nh;yy+=2)for(int xx=nx+(nx&1);xx+1<nx+nw;xx+=2){std::array<float,3>rgb{};for(int j=0;j<2;++j)for(int i=0;i<2;++i)rgb[cfa[j*2+i]]+=at(xx+i,yy+j);rgb[1]*=.5f;
   if(*std::min_element(rgb.begin(),rgb.end())>=64&&*std::max_element(rgb.begin(),rgb.end())<white*.95f&&rgb[1]>=256){for(int c=0;c<3;++c)sums[c]+=rgb[c];++count;}}
  require(count>=32,"Neutral box has too few usable pixels (dark or clipped)");wb={float(sums[1]/sums[0]),1,float(sums[1]/sums[2])};wbMethod="neutral-box-camera-rgb";estimate.confidence=1;
 }
 if(wbMode=="auto"&&wbOptions.method=="camera-auto"&&estimate.confidence<.3f)warnings<<"画面缺少可靠的中性色；可比较灰像素自动，或锁定白平衡保留现场光色";
 if(wbMethod=="unity-insufficient-signal")warnings<<"Insufficient signal: unity white balance used";
 if(p99<256)warnings << "Low signal: dark scene or missed exposure; exposure is not confirmed";
 const float ceiling=white**std::min_element(wb.begin(),wb.end());
 std::vector<float>peaks;for(auto rgb:samples){for(int i=0;i<3;++i)rgb[i]=std::min(ceiling,rgb[i]*wb[i]);float peak=0;for(int r=0;r<3;++r){float v=0;for(int c=0;c<3;++c)v+=combined[r*3+c]*rgb[c];peak=std::max(peak,v);}peaks.push_back(peak);}
 std::sort(peaks.begin(),peaks.end());const float scale=c1Color?65535.f:std::max(white/8,peaks[std::min(peaks.size()-1,size_t(peaks.size()*.99))]);
 // The original 16u -> float conversion preserves sensor ADU. The native
 // main LUT is indexed in that same 0..65535 domain; stretching the
 // black-subtracted white back to 65535 would introduce an extra exposure gain.
 const float softwareGain=float(meta["software_gain"].toDouble(1));
 require(std::isfinite(softwareGain)&&softwareGain>=1&&softwareGain<=16,"Invalid software ISO gain");
 float genericMatrix[9];for(int i=0;i<9;++i)genericMatrix[i]=combined[i]*softwareGain;
 const float *renderMatrix=c1Color?m:genericMatrix;
 QImage image;QString renderer,vendor;bool es=false;
 QJsonObject colorReport;
 std::array<float,3> linearLow{INFINITY,INFINITY,INFINITY},linearHigh{-INFINITY,-INFINITY,-INFINITY};
 const int tileRows=std::min(256,oh);
 const auto iccLut=gpuIcc?c1SampleIcc(c1Options,options["c1_icc_lut_grid"].toInt(129)):C1IccLut{};
 if(gpuIcc)colorReport=iccLut.report;
 const auto fragment=gpuTone?gpuToneShader(c1Options,piecewiseGamma,iccLut.size):shaderBody(c1Color&&!c1V9,c1V9);
 const auto prepareNs=timer.nsecsElapsed();
 qint64 postprocessNs=0;
 auto copyTile=[&](int top,const QImage &tile){
  require(tile.format()==QImage::Format_RGB888 && tile.width()==ow,"Unexpected developed strip format");
  for(int row=0;row<tile.height();++row)std::memcpy(image.scanLine(top+row),tile.constScanLine(row),size_t(ow)*3);
 };
 auto consumeFloatTile=[&](int top,int rows,const std::vector<float> &rgba){
  const auto start=timer.nsecsElapsed();
  for(size_t i=0;i<rgba.size();i+=4)for(int c=0;c<3;++c){linearLow[c]=std::min(linearLow[c],rgba[i+c]);linearHigh[c]=std::max(linearHigh[c],rgba[i+c]);}
  copyTile(top,c1DevelopRommFloat(rgba,ow,rows,c1Options,piecewiseGamma,&colorReport));
  postprocessNs+=timer.nsecsElapsed()-start;
 };
 auto consumeEncodedTile=[&](int top,QImage tile){
  const auto start=timer.nsecsElapsed();
  if(gpuIcc)copyTile(top,tile.convertToFormat(QImage::Format_RGB888));
  else copyTile(top,c1DevelopEncodedV9(std::move(tile),c1Options,piecewiseGamma,true,&colorReport));
  postprocessNs+=timer.nsecsElapsed()-start;
 };
 if(c1V9){
  image=QImage(ow,oh,QImage::Format_RGB888);require(!image.isNull(),"Cannot allocate final RGB image");
 }
#ifdef PHASEONE_NATIVE_EGL
 if(qEnvironmentVariableIntValue("PHASEONE_HEADLESS_EGL")){
  EglRawJob job{w,h,x,y,ow,oh,pixels,black,cfa,wb,renderMatrix,ceiling,scale,fragment,
                c1Color&&(!c1V9||gpuTone)&&!gpuIcc,c1V9&&!gpuTone};
  if(c1V9){
   job.tileRows=tileRows;
   if(gpuTone)job.encodedTile=consumeEncodedTile;
   else job.floatTile=consumeFloatTile;
  }
  job.iccGrid=iccLut.size;job.iccData=iccLut.rgba.data();
  auto result=renderSurfacelessEgl(job);
  if(!c1V9)image=std::move(result.image);
  renderer=result.renderer;vendor=result.vendor;es=true;
 }else
#endif
 {
 QSurfaceFormat format;
#if defined(Q_OS_MACOS)
 format.setRenderableType(QSurfaceFormat::OpenGL);format.setVersion(3,3);format.setProfile(QSurfaceFormat::CoreProfile);
#else
 format.setRenderableType(QSurfaceFormat::OpenGLES);format.setVersion(3,0);
#endif
 QOpenGLContext context;context.setFormat(format);
 if(!context.create()) {format.setRenderableType(QSurfaceFormat::OpenGL);format.setVersion(3,3);format.setProfile(QSurfaceFormat::CoreProfile);context.setFormat(format);require(context.create(),"Cannot create OpenGL 3.3 / GLES3 GPU context");}
 QOffscreenSurface surface;surface.setFormat(context.format());surface.create();require(surface.isValid() && context.makeCurrent(&surface),"Cannot activate GPU offscreen surface");
 auto *gl=context.extraFunctions();gl->initializeOpenGLFunctions();renderer=QString::fromLatin1(reinterpret_cast<const char *>(gl->glGetString(GL_RENDERER)));
 vendor=QString::fromLatin1(reinterpret_cast<const char *>(gl->glGetString(GL_VENDOR)));
 const auto lower=renderer.toLower();require(!lower.contains("llvmpipe")&&!lower.contains("softpipe")&&!lower.contains("software")&&!lower.contains("swiftshader"),"Software OpenGL renderer rejected: "+renderer);
 GLint maxTexture=0;gl->glGetIntegerv(GL_MAX_TEXTURE_SIZE,&maxTexture);require(w<=maxTexture&&h<=maxTexture&&ow<=maxTexture&&oh<=maxTexture,"Sensor exceeds GPU texture limit");
 es=context.isOpenGLES();const QString prefix=es?"#version 300 es\nprecision highp float;\nprecision highp int;\n":"#version 330 core\n";
 QOpenGLShaderProgram program;
 if(!program.addShaderFromSourceCode(QOpenGLShader::Vertex,prefix+"void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0.,1.);}"))require(false,program.log());
 if(!program.addShaderFromSourceCode(QOpenGLShader::Fragment,prefix+fragment))require(false,program.log());if(!program.link())require(false,program.log());if(!program.bind())require(false,program.log());
 GLuint textures[3]={};gl->glGenTextures(gpuIcc?3:2,textures);
 gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D,textures[0]);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);gl->glPixelStorei(GL_UNPACK_ALIGNMENT,1);gl->glTexImage2D(GL_TEXTURE_2D,0,GL_R16UI,w,h,0,GL_RED_INTEGER,GL_UNSIGNED_SHORT,pixels.data());
 gl->glActiveTexture(GL_TEXTURE1);gl->glBindTexture(GL_TEXTURE_2D,textures[1]);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);gl->glTexImage2D(GL_TEXTURE_2D,0,GL_R32F,1,h,0,GL_RED,GL_FLOAT,black.data());
 if(gpuIcc){
  gl->glActiveTexture(GL_TEXTURE2);gl->glBindTexture(GL_TEXTURE_3D,textures[2]);
  gl->glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
  gl->glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  gl->glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
  gl->glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
  gl->glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_R,GL_CLAMP_TO_EDGE);
  gl->glTexImage3D(GL_TEXTURE_3D,0,GL_RGBA16F,iccLut.size,iccLut.size,iccLut.size,0,GL_RGBA,GL_HALF_FLOAT,iccLut.rgba.data());
  require(gl->glGetError()==GL_NO_ERROR,"GPU ICC texture upload failed");
  program.setUniformValue("iccLut",2);
 }
 program.setUniformValue("sensor",0);program.setUniformValue("blackRows",1);
 gl->glUniform2i(program.uniformLocation("sensorSize"),w,h);gl->glUniform2i(program.uniformLocation("cropOrigin"),x,y);gl->glUniform4i(program.uniformLocation("cfa"),cfa[0],cfa[1],cfa[2],cfa[3]);
 program.setUniformValue("wb",wb[0],wb[1],wb[2]);program.setUniformValue("ceiling",ceiling);program.setUniformValue("scale",scale);
 float columnMajor[9];for(int r=0;r<3;++r)for(int c=0;c<3;++c)columnMajor[c*3+r]=renderMatrix[r*3+c];gl->glUniformMatrix3fv(program.uniformLocation("colors"),1,GL_FALSE,columnMajor);
 const int framebufferHeight=c1V9?tileRows:oh;
 QOpenGLFramebufferObjectFormat fbFormat;fbFormat.setInternalTextureFormat(GL_RGBA8);QOpenGLFramebufferObject framebuffer(ow,framebufferHeight,fbFormat);require(framebuffer.isValid()&&framebuffer.bind(),"Cannot allocate GPU framebuffer");
 if(c1Color&&!gpuIcc){
  // Qt's FBO constructor passes GL_RGBA for its initial allocation; reallocate
  // the attachment with the required integer external format before drawing.
  gl->glBindTexture(GL_TEXTURE_2D,framebuffer.texture());
  gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);gl->glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
  const bool floats=c1V9&&!gpuTone;
  gl->glTexImage2D(GL_TEXTURE_2D,0,floats?GL_RGBA32F:GL_RGBA16UI,ow,framebufferHeight,0,
                   floats?GL_RGBA:GL_RGBA_INTEGER,floats?GL_FLOAT:GL_UNSIGNED_SHORT,nullptr);
  require(gl->glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"GPU 16-bit integer framebuffer incomplete");
 }
 gl->glActiveTexture(GL_TEXTURE0);gl->glBindTexture(GL_TEXTURE_2D,textures[0]);gl->glActiveTexture(GL_TEXTURE1);gl->glBindTexture(GL_TEXTURE_2D,textures[1]);
 GLuint vao=0;gl->glGenVertexArrays(1,&vao);gl->glBindVertexArray(vao);gl->glViewport(0,0,ow,framebufferHeight);gl->glDisable(GL_BLEND);gl->glDisable(GL_DITHER);
 if(!c1V9){gl->glDrawArrays(GL_TRIANGLES,0,3);gl->glFinish();const auto error=gl->glGetError();require(error==GL_NO_ERROR,QString("GPU error %1").arg(error));}
 // Fragment row zero is the sensor top row; unflipped GL readback preserves that convention.
 if(c1V9){
  for(int top=0;top<oh;top+=tileRows){
   const int rows=std::min(tileRows,oh-top);
   gl->glUniform2i(program.uniformLocation("cropOrigin"),x,y+top);
   gl->glViewport(0,0,ow,rows);gl->glDrawArrays(GL_TRIANGLES,0,3);
   gl->glPixelStorei(GL_PACK_ALIGNMENT,1);
   if(gpuTone){
    QImage encoded(ow,rows,gpuIcc?QImage::Format_RGBA8888:QImage::Format_RGBA64);require(!encoded.isNull(),"Cannot allocate GPU tone strip");
    gl->glReadPixels(0,0,ow,rows,gpuIcc?GL_RGBA:GL_RGBA_INTEGER,gpuIcc?GL_UNSIGNED_BYTE:GL_UNSIGNED_SHORT,encoded.bits());
    require(gl->glGetError()==GL_NO_ERROR,"GPU tone strip readback failed");
    consumeEncodedTile(top,std::move(encoded));
   }else{
    std::vector<float> rgba(size_t(ow)*rows*4);
    gl->glReadPixels(0,0,ow,rows,GL_RGBA,GL_FLOAT,rgba.data());
    require(gl->glGetError()==GL_NO_ERROR,"GPU float32 strip readback failed");
    consumeFloatTile(top,rows,rgba);
   }
  }
 }else if(c1Color){
  image=QImage(ow,oh,QImage::Format_RGBA64);require(!image.isNull(),"Cannot allocate linear 16-bit GPU image");
  gl->glPixelStorei(GL_PACK_ALIGNMENT,1);gl->glReadPixels(0,0,ow,oh,GL_RGBA_INTEGER,GL_UNSIGNED_SHORT,image.bits());
  require(gl->glGetError()==GL_NO_ERROR,"GPU linear 16-bit readback failed");
 }else image=framebuffer.toImage(false).convertToFormat(QImage::Format_RGB888);require(!image.isNull() && image.size()==QSize(ow,oh),"GPU image readback failed");
 gl->glDeleteVertexArrays(1,&vao);gl->glDeleteTextures(gpuIcc?3:2,textures);
 }
 const auto gpuNs=timer.nsecsElapsed()-prepareNs-postprocessNs;
 std::vector<quint16>().swap(pixels);
 if(c1Color&&!c1V9){
  const auto start=timer.nsecsElapsed();
  image=c1DevelopRomm16(image,c1Options,&colorReport);
  postprocessNs+=timer.nsecsElapsed()-start;
 }
 #if QT_VERSION >= QT_VERSION_CHECK(5,14,0)
 image.setColorSpace(QColorSpace::SRgb);
#endif
 const int outputRotation=meta["display_rotation_clockwise_degrees"].toInt(0);
 require(outputRotation==0||outputRotation==90||outputRotation==180||outputRotation==270,"Unsupported display rotation");
 if(outputRotation)image=image.transformed(QTransform().rotate(outputRotation));
 const bool factoryVerified=wbBody.serialVerified&&wbBody.digestVerified;
 const QString blackMethod=p25RowBlackApplied?"P25 IIQ file black level with signed row table (tags 0x21d, 0x21f)":
     p25FileBlack?"P25 IIQ file black level (tag 0x21d)":h25Edge?"h25-capturecore-current-edge":
     correct?"smoothed-optical-edge-estimate":"off";
 const QJsonObject jpegCalibration{{"serial",serial},{"sha256",factoryVerified?factorySha:QString()},
    {"factory_verified",factoryVerified},{"calibration_id",meta["calibration_identity"].toObject()["calibration_id"]},
    {"defect_columns",defectReport["columns"].toInt()},{"defect_pixels",defectReport["pixels"].toInt()},
    {"spatial_gain_applied",spatialCalibration["applied"].toBool()||sourceCalibration.applied},
    {"white_balance_red_blue_scales",QJsonArray{wbBody.scales[0],wbBody.scales[1]}},
    {"black_method",blackMethod}};
 const bool previewOnly=options["embedded_preview_only"].toBool();
 if(previewOnly)image=image.scaled(545,409,Qt::KeepAspectRatio,Qt::SmoothTransformation);
 if(factoryVerified)
  image.setText("Phase One Calibration",QString::fromUtf8(QJsonDocument(jpegCalibration).toJson(QJsonDocument::Compact)));
 require(QDir().mkpath(QFileInfo(outputPath).absolutePath()),"Cannot create JPEG directory");
 const auto jpegStart=timer.nsecsElapsed();
 const bool comparisonPng=options["validation_encoding"].toString()=="png";
 if(comparisonPng)require(image.save(outputPath,"PNG",100),"PNG encode failed");
 else if(previewOnly&&QFileInfo(outputPath).fileName()==".embedded-input.jpg")
  require(image.save(outputPath,"JPEG",95),"Embedded preview encode failed (Qt CPU encoder)");
 else {
  QString error;
  const bool saved=JpegCaptureExif::save(image,outputPath,meta,error);
  require(saved,"JPEG save failed: "+error);
 }
 const auto jpegNs=timer.nsecsElapsed()-jpegStart;
 QJsonArray warn;for(const auto &s:warnings)warn.append(s);
 const auto temperatureTint=nativeWb?cameraGainsToTemperatureTint(wbOptions.cameraModel,wb,wbBody.scales):std::array<float,2>{0,0};
 QJsonObject report{{"cfa",cfaText},{"crop",crop},{"raw_dimensions",QJsonArray{w,h}},{"input_meta",QFileInfo(metaPath).absoluteFilePath()},{"raw_sha256",rawDigest},{"source_note",meta["note"].toString()},{"black_first_middle_last",QJsonArray{reportedBlack[y],reportedBlack[y+oh/2],reportedBlack[y+oh-1]}},{"event","render_complete"},{"dimensions",QJsonArray{image.width(),image.height()}},{"output",QFileInfo(outputPath).absoluteFilePath()},{"wb",arr(wb)},{"wb_method",wbMethod},{"wb_mode",wbMode},{"wb_options",options},{"wb_confidence",estimate.confidence},{"wb_temperature_kelvin",temperatureTint[0]},{"wb_tint",temperatureTint[1]},{"wb_reference_source",hasShot?"metadata-as-shot":"factory-daylight"},{"wb_calibration",lightPhase?"LightPhase native Kelvin/tint and V2012 math validated against isolated original x64; original proxy cache/source calibration not bit-identical":h25?"H25 model-specific native preset/Kelvin and Auto mathematics; source proxy and full spatial calibration remain unmatched":nativeWb?"Original model constants and shared Kelvin/Auto math; this model whole-image pipeline remains unverified":"generic WB"},{"neutral_box",neutral},{"wb_samples",double(count)},{"renderer",renderer},{"vendor",vendor},{"gpu",true},{"graphics_api",es?"OpenGL ES":"OpenGL"},{"elapsed_ms",double(timer.elapsed())},{"signal_p99",p99},{"signal_status",p99<256?"low-signal":"scene-signal-present"},{"black_method",h25Edge?"h25-capturecore-current-edge":correct?"smoothed-optical-edge-estimate":"off"},{"derived_white_level",white},{"auto_brightness",white/scale},{"jpeg_encoder","Qt CPU, quality 95"},{"warnings",warn},{"limitations","Camera-aware white balance; bilinear demosaic and estimated row black. Full factory matched-dark/ICC/film pipeline not reproduced"}};
 report["embedded_preview_only"]=previewOnly;
 report["output_encoding"]=comparisonPng?"PNG comparison":"JPEG";
 report["wb_model"]=wbResolution.report();
 report["wb_body_calibration"]=wbBody.report();
 report["factory_calibration"]=jpegCalibration;
 report["black_method"]=blackMethod;
 if(p25){
  report["p25_native_pipeline"]=QJsonObject{{"raw_domain","P25 decoded sensor mosaic"},
    {"original_curve",!c1Options.film?QString():c1Curve=="auto"?"PhaseOneP25-Auto.fcrv":"PhaseOneP25-Film Standard.fcrv"},
    {"icc_group","PhaseOneP25"},{"signed_row_black_applied",p25RowBlackApplied},
    {"full_factory_calibration_reproduced",false},{"native_output_equivalence_verified",false}};
 }
 report["wb_proxy"]=QJsonObject{{"dimensions",QJsonArray{gw,gh}},{"source_domain","linear camera RGB16 before WB/matrix"},{"resampling",lightPhase&&wbMode=="auto"&&wbOptions.method=="camera-auto"?"recovered scalar 16.16 CFA-cell area weights, +1 denominator, integer truncation":"complete Bayer-block channel area average"},{"original_cache_equivalence",false}};
 report["source_calibration"]=sourceCalibration.report;
 report["factory_defects"]=defectReport;
 report["spatial_calibration"]=spatialCalibration;
 if(nativeProxy.recognized&&wbMode=="auto"&&wbOptions.method=="camera-auto"){
  auto proxyReport=report["wb_proxy"].toObject();proxyReport["sensor_roi"]=QJsonArray{nativeProxy.sensorRoi[0],nativeProxy.sensorRoi[1],nativeProxy.sensorRoi[2],nativeProxy.sensorRoi[3]};proxyReport["roi_cfa"]=nativeProxy.roiCfa;proxyReport["preview_setting_default"]=2560;report["wb_proxy"]=proxyReport;
 }
 report["color_pipeline"]=pipeline;
 report["software_gain"]=softwareGain;
 report["display_rotation_clockwise_degrees"]=outputRotation;
 if(c1V9){
  if(!gpuTone){
   report["gpu_linear_min"]=arr(linearLow);report["gpu_linear_max"]=arr(linearHigh);
   report["gpu_float_tile_rows"]=tileRows;
  }
  report["gpu_intermediate_format"]=gpuIcc?"RGBA8":gpuTone?"RGBA16UI":"RGBA32F";
  report["gpu_readback_bytes"]=double(qint64(ow)*oh*(gpuIcc?4:gpuTone?8:16));
  report["gpu_tile_rows"]=tileRows;
  report["c1_curve_on_gpu"]=gpuTone;
  report["c1_icc_on_gpu"]=gpuIcc;
 }
 report["stage_ms"]=QJsonObject{{"prepare",prepareNs/1e6},{"gpu_and_readback",gpuNs/1e6},
                              {"cpu_postprocess",postprocessNs/1e6},{"jpeg_encode_and_write",jpegNs/1e6}};
 report["gpu_raw_scale"]=scale;
 report["pre_lut_adu_gain"]=c1Color?65535.f/scale:1.f;
 if(c1Color){report["color_processing"]=colorReport;report["auto_brightness"]=1;report["limitations"]=colorReport["limitations"];}
 QFile reportFile(outputPath+".json");require(reportFile.open(QIODevice::WriteOnly),"Cannot write rendering report");reportFile.write(QJsonDocument(report).toJson());
 return report;
}
QJsonObject runSelfTest(const QString &directory) {
 require(QDir().mkpath(directory),"Cannot create self-test directory");
 // Check the native H25 window before any GL work; only columns 12..17
 // contribute and a new scanline enters at absolute row y+49.
 {
  constexpr int w=4134,h=5488;
  std::vector<quint16> sensor(size_t(w)*h,28000);
  for(int y=0;y<h;++y)std::fill_n(sensor.begin()+size_t(y)*w+12,6,800+y);
  const auto rows=h25CurrentEdgeRows(sensor,w,h);
  require(rows[20]==0&&rows[21]==869&&rows[49]==869&&rows[50]==869&&rows[51]==870&&
          rows[477]==1277&&rows[5477]==0,"Self-test H25 native optical black window failed");
 }
 // Constant balanced frames check WB, common highlight ceiling, dimensions and odd crop parity.
 float inverse[9];const float *a=romm;const float det=a[0]*(a[4]*a[8]-a[5]*a[7])-a[1]*(a[3]*a[8]-a[5]*a[6])+a[2]*(a[3]*a[7]-a[4]*a[6]);
 inverse[0]=(a[4]*a[8]-a[5]*a[7])/det;inverse[1]=(a[2]*a[7]-a[1]*a[8])/det;inverse[2]=(a[1]*a[5]-a[2]*a[4])/det;
 inverse[3]=(a[5]*a[6]-a[3]*a[8])/det;inverse[4]=(a[0]*a[8]-a[2]*a[6])/det;inverse[5]=(a[2]*a[3]-a[0]*a[5])/det;
 inverse[6]=(a[3]*a[7]-a[4]*a[6])/det;inverse[7]=(a[1]*a[6]-a[0]*a[7])/det;inverse[8]=(a[0]*a[4]-a[1]*a[3])/det;
 QJsonArray matrix;for(float v:inverse)matrix.append(v);QJsonArray reports;
 for(int test=0;test<5;++test){const int w=test==3?3120:320,h=test==3?2060:240;QByteArray data(w*h*2,0);
  for(int yy=0;yy<h;++yy)for(int xx=0;xx<w;++xx){const int channel=((xx+yy)%2==0)?1:(yy%2==0?2:0);quint16 value;
   if(test<2 || test>=3){const float gain[3]={.5f,1.f,.25f};value=quint16((test==4?8:12000)*gain[channel]);if(test==1 && xx>125&&xx<195&&yy>85&&yy<155)value=65532; if(test==3){const int bias=100+yy/16; value=xx<22?bias:value+bias;}}
   else {const bool left=xx<160,top=yy<120;const int wanted=top?(left?0:1):(left?2:-1);value=wanted<0?1000:(channel==wanted?12000:1000);}
   qToLittleEndian(value,reinterpret_cast<uchar *>(data.data()+2*(yy*w+xx)));}
  const auto base=QDir(directory).filePath(QString("case%1").arg(test));QFile raw(base+".bin");require(raw.open(QIODevice::WriteOnly),"Cannot write fixture");raw.write(data);raw.close();
  const QJsonArray testCrop=test==3?QJsonArray{22,6,3072,2047}:QJsonArray{3,5,314,230};
  QJsonObject meta{{"raw_width",w},{"raw_height",h},{"crop",testCrop},{"cfa","GBRG"},{"raw_file",QFileInfo(base+".bin").fileName()},{"white_level",65532},{"black_correction",test==3},{"live_bb01",test==3},{"color_matrix",matrix}};
  QFile mf(base+".json");require(mf.open(QIODevice::WriteOnly),"Cannot write fixture meta");mf.write(QJsonDocument(meta).toJson());mf.close();
  auto report=renderRaw(base+".json",base+".jpg",{{"wb_method","grayness-index"}});QImage image(base+".jpg");require(image.size()==(test==3?QSize(3072,2047):QSize(314,230)),"Self-test full-resolution dimensions failed");
  if(test<2){const auto p=image.pixelColor(test==0?40:150,test==0?40:110);require(std::max({p.red(),p.green(),p.blue()})-std::min({p.red(),p.green(),p.blue()})<=3,"Self-test gray/highlight neutrality failed");if(test==0){auto gains=report["wb"].toArray();require(std::abs(gains[0].toDouble()-2)<.01 && std::abs(gains[2].toDouble()-4)<.01,"Self-test AWB gains failed");}}
  else if(test==2){const auto r=image.pixelColor(30,30),g=image.pixelColor(270,30),b=image.pixelColor(30,190);require(r.red()>r.green()+40 && g.green()>g.red()+40 && b.blue()>b.red()+40,"Self-test GBRG/crop/orientation geometry failed");}
  if(test==3){require(report["black_method"].toString()=="smoothed-optical-edge-estimate","Self-test optical black failed");auto gains=report["wb"].toArray();require(std::abs(gains[0].toDouble()-2)<.01 && std::abs(gains[2].toDouble()-4)<.01,"Self-test black correction / full-frame AWB failed");}
  if(test==4)require(report["signal_status"].toString()=="low-signal" && report["wb_method"].toString()=="unity-insufficient-signal" && report["auto_brightness"].toDouble()<=8.0001,"Self-test low signal failed");
  reports.append(report);
 }
 // A green-dominated scene with a textured neutral strip. Whole-frame means
 // cannot recover the known light here; neutral selection must ignore the cast.
 {
  const int w=320,h=240;QByteArray bytes(w*h*2,0);
  for(int yy=0;yy<h;++yy)for(int xx=0;xx<w;++xx){const int c=((xx+yy)%2==0)?1:(yy%2==0?2:0);const int qx=xx/2,qy=yy/2;const float light[3]={.5f,1,.25f};
   const float shade=6000+float((qx*13+qy*19)%80)*120;
   const float reflectance=xx<100?1.f:(c==1?1.f:(c==0?.15f+.1f*std::sin(qx*.2f):.2f+.1f*std::cos(qy*.17f)));
   qToLittleEndian(quint16(shade*reflectance*light[c]),reinterpret_cast<uchar *>(bytes.data()+2*(yy*w+xx)));}
  const auto base=QDir(directory).filePath("neutral-green-scene");QFile raw(base+".bin");require(raw.open(QIODevice::WriteOnly),"Cannot write WB fixture");raw.write(bytes);raw.close();
  QJsonObject meta{{"raw_width",w},{"raw_height",h},{"crop",QJsonArray{2,2,316,236}},{"cfa","GBRG"},{"raw_file",QFileInfo(base+".bin").fileName()},{"color_matrix",matrix}};
  QFile mf(base+".json");require(mf.open(QIODevice::WriteOnly),"Cannot write WB fixture metadata");mf.write(QJsonDocument(meta).toJson());mf.close();
  for(int mode=0;mode<3;++mode){QJsonObject options{{"wb_method","grayness-index"}};if(mode==1)options["neutral_box"]=QJsonArray{20,20,60,160};if(mode==2)options["wb_gains"]=QJsonArray{2,1,4};
   const auto out=base+QString("-%1.jpg").arg(mode);const auto report=renderRaw(base+".json",out,options);auto gains=report["wb"].toArray();require(std::abs(gains[0].toDouble()-2)<.06&&std::abs(gains[2].toDouble()-4)<.12,"WB regression: green scene biased neutral estimate");
   QImage image(out);const auto neutral=image.pixelColor(40,100);require(std::max({neutral.red(),neutral.green(),neutral.blue()})-std::min({neutral.red(),neutral.green(),neutral.blue()})<=5,"WB regression: neutral patch not neutral");reports.append(report);
  }
  bool rejected=false;try{renderRaw(base+".json",base+"-invalid.jpg",QJsonObject{{"wb_method","grayness-index"},{"neutral_box",QJsonArray{-1,0,50,50}}});}catch(const std::exception &){rejected=true;}require(rejected,"WB regression: invalid neutral box accepted");
 }
 return QJsonObject{{"event","self_test_passed"},{"checks",QJsonArray{"full-resolution","gray-world-gains","highlight-neutrality","GBRG-odd-crop","image-orientation","BB01-3072x2047-optical-black","low-signal-unity-WB-brightness-bound","green-dominated-grayness-index","neutral-box","manual-camera-gains","invalid-neutral-box-rejected"}},{"renders",reports}};
}
