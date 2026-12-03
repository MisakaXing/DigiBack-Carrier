#pragma once
#include <array>
#include <cstdint>
#include <vector>
#include <QByteArray>
#include <QJsonObject>
#include <QString>

// A factory calibration belongs to one physical sensor. Both identifiers are
// required; camera model or image dimensions alone must never select this map.
struct LightPhaseSourceCalibrationOptions {
    QString serial;
    QByteArray calibrationSha256;
    bool enabled=true;
};
struct LightPhaseSourceCalibrationResult {
    std::vector<uint16_t> pixels;
    QJsonObject report;
    bool applied=false;
};
QByteArray lightPhaseBB010542CalibrationSha256();

// Input is the full 3120x2060 sensor after the caller's black correction.
// This function performs no black subtraction. The recovered native cached
// calibration applies a source-independent Q13 map to active pixels only.
LightPhaseSourceCalibrationResult applyLightPhaseSourceCalibration(
    const std::vector<uint16_t> &correctedFullSensorU16,int width,int height,
    const LightPhaseSourceCalibrationOptions &options);

struct LightPhaseNativeProxyGeometry {
    bool recognized=false;
    std::array<int,4> sensorRoi{0,0,0,0};
    int width=0,height=0;
    QString roiCfa;
};
// Default C1 PreviewSizeInPx=2560, limited to 1/2 of the LightPhase max crop.
// Sensor ROI follows the original IIQ decoder's tag-based bitmap coordinates.
// This does not change the application's full-resolution JPEG crop.
LightPhaseNativeProxyGeometry lightPhaseNativeProxyGeometry(
    int sensorWidth,int sensorHeight,const QString &serial);
