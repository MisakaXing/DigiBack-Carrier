#include "../qt/source_calibration.h"
#include <QCryptographicHash>
#include <QtEndian>
#include <cassert>
#include <iostream>

int main() {
    constexpr int w=3120,h=2060;
    std::vector<uint16_t> input(size_t(w)*h);
    for(size_t i=0;i<input.size();++i) {
        const uint32_t mixed=uint32_t(i)*1103515245u+12345u;
        input[i]=uint16_t(mixed>>8);
        const int row=int(i/w);
        if(row<180) input[i]=0;
        else if(row<360) input[i]=65535;
        else if(row<540) input[i]=8192;
    }
    LightPhaseSourceCalibrationOptions opt{"BB010542",lightPhaseBB010542CalibrationSha256(),true};
    const auto calibrated=applyLightPhaseSourceCalibration(input,w,h,opt);
    assert(calibrated.applied);
    QByteArray canonical(int(input.size()*2),Qt::Uninitialized);
    qToLittleEndian<uint16_t>(calibrated.pixels.data(),calibrated.pixels.size(),canonical.data());
    // Original x64 SetData -> CalculateCalibration(cache,true) -> Apply,
    // independently executed across all levels, zeros and saturation.
    assert(QCryptographicHash::hash(canonical,QCryptographicHash::Sha256).toHex()==
           "0667ccabfc2ee4b66951edcc7f7d6731d6b3a1357a83d59bed85f00192a047fc");
    opt.serial="BB010543";
    auto skipped=applyLightPhaseSourceCalibration(input,w,h,opt);
    assert(!skipped.applied && skipped.pixels==input);
    opt.serial="BB010542";opt.calibrationSha256="wrong";
    skipped=applyLightPhaseSourceCalibration(input,w,h,opt);
    assert(!skipped.applied && skipped.pixels==input);
    opt.calibrationSha256=lightPhaseBB010542CalibrationSha256();opt.enabled=false;
    skipped=applyLightPhaseSourceCalibration(input,w,h,opt);
    assert(!skipped.applied && skipped.pixels==input);
    auto g=lightPhaseNativeProxyGeometry(w,h,"BB010542");
    const std::array<int,4> expected{30,13,3056,2032};
    assert(g.recognized && g.sensorRoi==expected && g.width==1528 && g.height==1016 && g.roiCfa=="RGGB");
    assert(!lightPhaseNativeProxyGeometry(w,h,"unknown").recognized);
    std::cout << "C1 source calibration: original x64 full sensor fixture and profile guards pass\n";
}
