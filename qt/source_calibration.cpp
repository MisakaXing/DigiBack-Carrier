#include "source_calibration.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QtEndian>
#include <algorithm>
#include <stdexcept>

namespace {
constexpr int activeLeft=22,activeTop=5,activeWidth=3072,activeHeight=2048;
#if __has_include("bb010542_calibration_cache.inc")
const char cacheBase64[]=
#include "bb010542_calibration_cache.inc"
;
const std::vector<uint16_t> &factoryCache() {
    static const auto cache=[] {
        const QByteArray delta=qUncompress(QByteArray::fromBase64(cacheBase64));
        if(delta.size()!=activeWidth*activeHeight*2)
            throw std::runtime_error("BB010542 calibration cache decompression failed");
        std::vector<uint16_t> map(size_t(activeWidth)*activeHeight);
        qFromLittleEndian<uint16_t>(delta.constData(),map.size(),map.data());
        for(int y=2;y<activeHeight;++y)
            for(int x=0;x<activeWidth;++x) {
                const size_t i=size_t(y)*activeWidth+x;
                map[i]=uint16_t(map[i]+map[i-activeWidth*2]);
            }
        QByteArray canonical(int(map.size()*2),Qt::Uninitialized);
        qToLittleEndian<uint16_t>(map.data(),map.size(),canonical.data());
        if(QCryptographicHash::hash(canonical,QCryptographicHash::Sha256).toHex()!=
           "eabf3a6b67e05bc33d5a8fac77e0e407c8f48f048dd132115dcdf2ae2a1bc50c")
            throw std::runtime_error("BB010542 calibration cache SHA256 mismatch");
        return map;
    }();
    return cache;
}
#endif
}

QByteArray lightPhaseBB010542CalibrationSha256() {
    return "e2562ac312d0fde38d39707ee71ab6851786ac49416dba26b943db3b8a4969f0";
}

LightPhaseSourceCalibrationResult applyLightPhaseSourceCalibration(
    const std::vector<uint16_t> &input,int width,int height,
    const LightPhaseSourceCalibrationOptions &options) {
    if(width<=0||height<=0||input.size()!=size_t(width)*height)
        throw std::runtime_error("Source calibration input dimensions do not match");
    LightPhaseSourceCalibrationResult out;
    out.pixels=input;
    out.report=QJsonObject{
        {"applied",false},{"serial",options.serial},
        {"calibration_sha256",QString::fromLatin1(options.calibrationSha256)},
        {"input_domain","full sensor U16 after caller black correction"},
        {"additional_black_subtraction",false},
        {"complete_c1_static_calibration",false}};
    QString reason;
    if(!options.enabled) reason="disabled";
    else if(options.serial.trimmed()!="BB010542") reason="no factory profile for this serial";
    else if(options.calibrationSha256.trimmed().toLower()!=lightPhaseBB010542CalibrationSha256())
        reason="factory calibration SHA256 does not match BB010542";
    else if(width!=3120||height!=2060) reason="factory profile requires 3120x2060 source";
    if(!reason.isEmpty()) {out.report["reason"]=reason;return out;}
#if __has_include("bb010542_calibration_cache.inc")
    const auto &map=factoryCache();
    for(int y=0;y<activeHeight;++y)
        for(int x=0;x<activeWidth;++x) {
            const size_t i=size_t(y+activeTop)*width+x+activeLeft;
            const uint32_t v=(uint32_t(input[i])*map[size_t(y)*activeWidth+x]+4096u)>>13;
            out.pixels[i]=uint16_t(std::min(v,65535u));
        }
    out.applied=true;
    out.report["applied"]=true;
    out.report["method"]="C1 BB010542 factory cached gain map Q13";
    out.report["active_sensor_roi"]=QJsonArray{activeLeft,activeTop,activeWidth,activeHeight};
    out.report["native_dll_sha256"]="8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62";
    out.report["native_cache_sha256"]="eabf3a6b67e05bc33d5a8fac77e0e407c8f48f048dd132115dcdf2ae2a1bc50c";
    out.report["native_cache_generation"]="CCalibrationData::SetData; CalculateCalibration(cache, true), initial map=8192, BG2=false";
    out.report["native_state_transition"]="0 to 2; CreateFlag=0x7fdfb; RAW-CHM filename switch absent";
    out.report["implemented_tags"]=QJsonArray{"0x401 luma grids","0x40b red/blue grids"};
    out.report["unreproduced_stages"]=QJsonArray{
        "matched dark and sensor row correction","original BlackClamp/BlackClean",
        "0x400 defect/column/spot repair","G2 and other model-specific static operations",
        "SturdyJPEG preview cache encoding/decoding"};
#else
    out.report["reason"]="local BB010542 factory calibration cache is unavailable";
#endif
    return out;
}

LightPhaseNativeProxyGeometry lightPhaseNativeProxyGeometry(int w,int h,const QString &serial) {
    if(w!=3120||h!=2060||serial.trimmed()!="BB010542") return {};
    return {true,{30,13,3056,2032},1528,1016,"RGGB"};
}
