#include "c1_pipeline.h"
#include "c1_v9_math.h"
#include <QFile>
#include <QLibrary>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
void require(bool ok, const QString &message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
// Original Auto fallback and Film Standard points, uint32 / UINT32_MAX.
// CSpline flags=90 has zero second derivative at these two endpoints.
constexpr double x[8] = {0,64585974./4294967295.,592038098./4294967295.,1076432906./4294967295.,1668471004./4294967295.,2152865812./4294967295.,3229298718./4294967295.,1};
constexpr double y[8] = {0,157286399./4294967295.,1776114294./4294967295.,2917133175./4294967295.,3659871880./4294967295.,3972037423./4294967295.,4219616991./4294967295.,1};
std::array<double,8> secondDerivatives() {
    std::array<double,8> m{},u{};
    for (int i=1;i<7;++i) {
        const double s=(x[i]-x[i-1])/(x[i+1]-x[i-1]);
        const double p=s*m[i-1]+2;
        m[i]=(s-1)/p;
        const double d=(y[i+1]-y[i])/(x[i+1]-x[i])-(y[i]-y[i-1])/(x[i]-x[i-1]);
        u[i]=(6*d/(x[i+1]-x[i-1])-s*u[i-1])/p;
    }
    for(int i=6;i>=0;--i)m[i]=m[i]*m[i+1]+u[i];
    return m;
}
struct Lcms {
    QLibrary library;
    using Handle = void *;
    Handle (*openMemory)(const void *,quint32) = nullptr;
    Handle (*createMultiprofileTransform)(Handle *,quint32,quint32,quint32,quint32,quint32) = nullptr;
    void (*transform)(Handle,const void *,void *,quint32) = nullptr;
    int (*closeProfile)(Handle) = nullptr;
    void (*deleteTransform)(Handle) = nullptr;
    quint32 (*encodedVersion)() = nullptr;
    Lcms() {
        QStringList candidates;
        const QString explicitLibrary=qEnvironmentVariable("PHASEONE_LCMS_LIBRARY");
        if(!explicitLibrary.isEmpty())candidates<<explicitLibrary;
#if defined(Q_OS_MACOS)
        candidates<<"/opt/homebrew/lib/liblcms2.dylib"<<"lcms2";
#else
        candidates<<"liblcms2.so.2"<<"lcms2";
#endif
        for(const auto &candidate:candidates){library.setFileName(candidate);if(library.load())break;}
        require(library.isLoaded(),"C1 color conversion requires LittleCMS 2 (liblcms2-2): "+library.errorString());
#define RESOLVE(member, symbol) member=reinterpret_cast<decltype(member)>(library.resolve(symbol)); require(member,"LittleCMS missing " symbol)
        RESOLVE(openMemory,"cmsOpenProfileFromMem");
        RESOLVE(createMultiprofileTransform,"cmsCreateMultiprofileTransform");RESOLVE(transform,"cmsDoTransform");
        RESOLVE(closeProfile,"cmsCloseProfile");RESOLVE(deleteTransform,"cmsDeleteTransform");RESOLVE(encodedVersion,"cmsGetEncodedCMMversion");
#undef RESOLVE
    }
};
}
float c1ExposureCurve(float v,float gain) {
    if(gain<=1)return v*gain;
    const float t=.5f/gain;
    if(v<t)return v*gain;
    const float a=2*gain-1,q=1-t,d=v-t;
    return .5f+(.5f*a*d)/(q+(a-1)*d);
}
float c1Gamma1dot8(float v) {
    if(v<=0)return 0;
    if(v<=.01947f)return 3.852099895477295f*v;
    if(v>1)return 1;
    return 1.0750000476837158f*std::sqrt(v)-.07500004768371582f;
}
float c1LightPhaseFilm(float v) {
    static const auto m=secondDerivatives();
    v=std::clamp(v,0.f,1.f);
    const int i=std::clamp(int(std::upper_bound(x,x+8,double(v))-x)-1,0,6);
    const double h=x[i+1]-x[i],a=(x[i+1]-v)/h,b=(v-x[i])/h;
    return float(a*y[i]+b*y[i+1]+((a*a*a-a)*m[i]+(b*b*b-b)*m[i+1])*h*h/6);
}
float c1ExposureGain(const C1PipelineOptions &o) {
    require(std::isfinite(o.exposureEv)&&std::abs(o.exposureEv)<=8,"C1 exposure must be within -8..8 EV");
    require(std::isfinite(o.sensorRangeGain)&&o.sensorRangeGain>0&&o.sensorRangeGain<=16,"Invalid C1 sensor gain");
    require(std::isfinite(o.softwareGain)&&o.softwareGain>0&&o.softwareGain<=32,"Invalid C1 software gain");
    return o.sensorRangeGain*o.softwareGain*std::exp2(o.exposureEv);
}
std::vector<quint16> c1LightPhaseChannelLut(const C1PipelineOptions &o) {
    const float gain=c1ExposureGain(o);
    std::vector<quint16> lut(65536);
    for(int i=0;i<65536;++i){
        float v=c1ExposureCurve(float(i)/65535.f,gain);
        if(o.film)v=c1LightPhaseFilm(v);
        v=c1Gamma1dot8(v);
        lut[i]=quint16(std::clamp(std::lround(double(v)*65535),0L,65535L));
    }
    return lut;
}
namespace {
struct CameraIcc {
    static constexpr quint32 rgb16=(4u<<16)|(3u<<3)|2u;
    Lcms cms;
    Lcms::Handle input=nullptr,output=nullptr,transform=nullptr;
    QString name;
    QByteArray profileBytes,outputBytes;
    quint32 flags=0;
    ~CameraIcc(){
        if(transform)cms.deleteTransform(transform);
        if(input)cms.closeProfile(input);
        if(output)cms.closeProfile(output);
    }
    void initialize(const C1PipelineOptions &o){
    const bool extended=o.cameraModel=="H25"||o.cameraModel=="P25";
    require(extended||o.cameraModel=="LightPhase","Unknown C1 camera model");
    QStringList choices={"Product Flash","Outdoor Daylight","Portrait Natural","Product Tungsten"};if(extended)choices<<"Generic"<<"Generic - Easy Gray";
    require(choices.contains(o.profile),"Unknown "+o.cameraModel+" input profile: "+o.profile);
    name="PhaseOne"+o.cameraModel+"-"+o.profile+".icm";
    QFile profileFile(":/c1/"+name);require(profileFile.open(QIODevice::ReadOnly),"Missing bundled C1 input profile "+name);
    profileBytes=profileFile.readAll();
    input=cms.openMemory(profileBytes.constData(),quint32(profileBytes.size()));
    QFile outputFile(":/c1/sRGB Color Space Profile.icm");require(outputFile.open(QIODevice::ReadOnly),"Missing bundled original C1 sRGB output profile");
    outputBytes=outputFile.readAll();
    output=cms.openMemory(outputBytes.constData(),quint32(outputBytes.size()));
    require(input&&output,"Cannot load "+o.cameraModel+"/sRGB ICC profile");
    // Original POColorTransform constructs an RGB16 -> RGB16 two-profile
    // transform with NOCACHE|HIGHRESPRECALC (0x440). The original intent
    // bit 0x400 adds BLACKPOINTCOMPENSATION (0x2000). NoOptimize is different.
    require(o.renderingIntent>=0&&o.renderingIntent<=3,"ICC rendering intent must be 0..3");
    flags=0x440u|(o.blackPointCompensation?0x2000u:0u);
    Lcms::Handle profiles[2]={input,output};
    transform=cms.createMultiprofileTransform(profiles,2,rgb16,rgb16,quint32(o.renderingIntent),flags);
    require(transform,"Cannot create original "+o.cameraModel+" ICC to sRGB transform");
    }
    void convert(quint16 *data,quint32 count){cms.transform(transform,data,data,count);}
};
}

C1IccLut c1SampleIcc(const C1PipelineOptions &o,int size) {
    require(size>=17&&size<=129,"ICC 3D LUT grid must be between 17 and 129");
    CameraIcc icc;
    icc.initialize(o);
    const auto pixels=size_t(size)*size*size;
    std::vector<quint16> line(size_t(size)*3);
    std::vector<quint16> samples(size);
    for(int i=0;i<size;++i)samples[i]=quint16(std::lround(i*65535.0/(size-1)));
    C1IccLut lut;
    lut.size=size;
    lut.rgba.resize(pixels*4);
    // GL's texture order is R (x) fastest, followed by G and B.
    for(int b=0;b<size;++b)for(int g=0;g<size;++g){
        for(int r=0;r<size;++r){
            line[3*r]=samples[r];
            line[3*r+1]=samples[g];
            line[3*r+2]=samples[b];
        }
        icc.convert(line.data(),quint32(size));
        auto *dest=lut.rgba.data()+(size_t(b)*size+g)*size*4;
        for(int r=0;r<size;++r){
            for(int c=0;c<3;++c)dest[4*r+c]=qfloat16(float(line[3*r+c])/65535.f);
            dest[4*r+3]=qfloat16(1.f);
        }
    }
    lut.report={{"name","c1-"+o.cameraModel.toLower()+"-v9-float"},
                {"camera_model",o.cameraModel},{"algorithm_version",1},{"engine_version",900},
                {"input_profile",icc.name},{"output_profile","sRGB Color Space Profile.icm"},
                {"icc_rendering_intent_value",o.renderingIntent},
                {"icc_black_point_compensation",o.blackPointCompensation},
                {"icc_engine","LittleCMS 2 sampled to a GPU 3D LUT"},
                {"icc_lut_grid",size},{"icc_flags",int(icc.flags)},
                {"processing","GPU demosaic, WB, matrix, exposure, FilmV9, gamma and ICC LUT"},
                {"limitations","ICC is sampled and interpolated on an RGBA16F grid"}};
    return lut;
}

static QImage developEncoded16(QImage romm16,const C1PipelineOptions &o,QJsonObject *report,bool legacyLut) {
    require(romm16.format()==QImage::Format_RGBA64,"C1 pipeline requires RGBA64 linear ROMM input");
    const bool h25=o.cameraModel=="H25";
    CameraIcc icc;
    icc.initialize(o);
    const auto lut=legacyLut?c1LightPhaseChannelLut(o):std::vector<quint16>{};
    QImage result=std::move(romm16);require(!result.isNull(),"Cannot allocate 16-bit C1 output");
    std::vector<quint16> row(size_t(result.width())*3);
    for(int yy=0;yy<result.height();++yy){
        auto *p=reinterpret_cast<quint16 *>(result.scanLine(yy));
        for(int xx=0;xx<result.width();++xx)for(int c=0;c<3;++c)row[3*xx+c]=legacyLut?lut[p[4*xx+c]]:p[4*xx+c];
        icc.convert(row.data(),quint32(result.width()));
        for(int xx=0;xx<result.width();++xx){for(int c=0;c<3;++c)p[4*xx+c]=row[3*xx+c];p[4*xx+3]=65535;}
    }
    if(report){
        *report=QJsonObject{{"name",h25?"c1-h25-legacy":"c1-lightphase-legacy"},{"camera_model",o.cameraModel},{"algorithm_version",1},{"engine_version",700},
            {"input_profile",icc.name},{"input_profile_sha256",QString::fromLatin1(QCryptographicHash::hash(icc.profileBytes,QCryptographicHash::Sha256).toHex())},
            {"film_curve",o.film?(o.cameraModel=="P25"?"Original P25 Auto and Film Standard (shared nine knots)":h25?"shared Film Standard adaptation for H25":"LightPhase Auto -> original Film Standard fallback"):"none (diagnostic bypass; not C1 Linear Response)"},{"film_interpolation","natural cubic with endpoint-tangent extension in V9"},
            {"gamma","native piecewise Gamma1dot8"},{"sensor_range_gain",o.sensorRangeGain},{"software_gain",o.softwareGain},{"exposure_ev",o.exposureEv},
            {"output_profile","sRGB Color Space Profile.icm"},{"output_profile_sha256",QString::fromLatin1(QCryptographicHash::hash(icc.outputBytes,QCryptographicHash::Sha256).toHex())},{"icc_engine","LittleCMS 2"},{"icc_engine_version",int(icc.cms.encodedVersion())},{"icc_rendering_intent",QStringList{"perceptual","relative-colorimetric","saturation","absolute-colorimetric"}[o.renderingIntent]},
            {"icc_rendering_intent_value",o.renderingIntent},{"icc_black_point_compensation",o.blackPointCompensation},{"icc_flags",int(icc.flags)},
            {"icc_input_format",int(CameraIcc::rgb16)},{"icc_output_format",int(CameraIcc::rgb16)},{"icc_native_quality_argument",3},
            {"icc_constructor","cmsCreateMultiprofileTransform; original native constructor arguments verified"},
            {"processing","GPU full-resolution demosaic + WB + RAW matrix; CPU 16-bit original legacy channel curve + original input ICC to sRGB"},
            {"validation","native LUT/matrix/CMM math verified; no same-RAW original C1 export pixel baseline"},
            {"limitations","Bilinear demosaic and estimated optical black remain; C1 matched-dark/calibration, color/noise detail, all levels and CMM rounding are not fully reproduced"}};
    }
    return result.convertToFormat(QImage::Format_RGB888);
}
QImage c1DevelopRomm16(const QImage &image,const C1PipelineOptions &o,QJsonObject *report){
    require(o.cameraModel!="P25","P25 requires its own V9 tone curve");
    return developEncoded16(image,o,report,true);
}
QImage c1DevelopEncodedV9(QImage encoded,const C1PipelineOptions &o,bool piecewise,
                          bool gpuTone,QJsonObject *report){
    auto result=developEncoded16(std::move(encoded),o,report,false);
    if(report){
        (*report)["name"]="c1-"+o.cameraModel.toLower()+"-v9-float";
        (*report)["engine_version"]=900;
        (*report)["processing"]=gpuTone
            ?"GPU demosaic, WB, matrix, exposure, FilmV9 and gamma; CPU RGB16 ICC to sRGB"
            :"GPU demosaic, WB and matrix; CPU exposure, FilmV9, gamma and RGB16 ICC to sRGB";
        (*report)["gamma_selector_piecewise"]=piecewise;
        (*report)["intermediate_range"]="negative and >1 preserved through matrix/exposure/film; quantized only before ICC";
        (*report)["validation"]="Original FilmV9/Gamma math fixtures; complete engine900 pipeline still under validation";
    }
    return result;
}
QImage c1DevelopRommFloat(const std::vector<float> &rgba,int width,int height,
                         const C1PipelineOptions &o,bool piecewise,QJsonObject *report){
    require(width>0&&height>0&&rgba.size()==size_t(width)*height*4,"Invalid C1 V9 float image");
    const float gain=c1ExposureGain(o);
    const auto film=o.cameraModel=="P25"?c1V9P25Film:c1V9LightPhaseFilm;
    QImage encoded(width,height,QImage::Format_RGBA64);
    require(!encoded.isNull(),"Cannot allocate C1 V9 encoded image");
    for(int y=0;y<height;++y){auto *p=reinterpret_cast<quint16*>(encoded.scanLine(y));
        for(int x=0;x<width;++x){for(int c=0;c<3;++c){
            float v=rgba[(size_t(y)*width+x)*4+c];
            if(!std::isfinite(v))throw std::runtime_error("Nonfinite C1 V9 GPU sample");
            v=c1ExposureCurve(v,gain);
            if(o.film)v=film(v);
            v=c1V9Gamma(v,piecewise);
            p[4*x+c]=quint16(std::lround(std::clamp(v,0.f,1.f)*65535.f));
        }p[4*x+3]=65535;}
    }
    return c1DevelopEncodedV9(std::move(encoded),o,piecewise,false,report);
}
