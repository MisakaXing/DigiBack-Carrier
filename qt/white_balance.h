#pragma once
#include "camera_wb_catalog.h"
#include <array>
#include <vector>
#include <cstdint>
#include <QString>
#include <QStringList>
using CameraWBScales = std::array<double,2>; // Per-body red/blue calibration, green remains unity.
struct WhiteBalanceEstimate {
    std::array<float,3> gains{1,1,1};
    QString method;
    int samples=0;
    float confidence=0;
    float temperatureKelvin=5000;
    float tint=0;
};
struct WhiteBalanceOptions {
    QString method="camera-auto";
    QString cameraModel="LightPhase"; // Explicit model for Kelvin, priors and named presets.
    CameraWBScales calibrationScales{1,1};
    float strength=1;
    float temperatureBias=0; // Kelvin offset; positive values warm the image.
    float tintBias=0; // Positive magenta; recovered native linear tint factor.
    std::array<float,3> referenceGains{1.268546f,1,1.1511f};
    // Set true for an actual file/camera/reference WB, even if its values happen
    // to equal the legacy LP default. With no supplied reference, use this
    // model's native daylight; unknown generic methods fall back to unity.
    bool referenceGainsSpecified=false;
    // Optional original exposure priors. Zero/unknown fields take the native
    // metadata-absent branch; a mechanical lens aperture must not be guessed.
    float fNumber=0;
    float exposureSeconds=0;
    int iso=0;
    int flashFired=-1;
};
struct CameraWhiteBalanceTile {
    std::array<float,3> gains{1,1,1};
    float confidence=0;
    float blueScene=0;
    float greenScene=0;
    int gradients=0;
};
// Recovered C1 LightPhase scalar proxy resampler. Input is a complete grid of
// CFA cells: R/B sensor samples, G=floor((G0+G1)/2), without WB or gamma.
// This implements the 16.16 area weights and the original denominator +1.
// Source calibration, C1 proxy dimensions and SturdyJPEG remain separate.
std::vector<std::array<float,3>> lightPhaseAreaProxy(
    const std::vector<std::array<float,3>> &cells,int sourceWidth,int sourceHeight,
    int outputWidth,int outputHeight);
// Exact recovered scalar tile statistics on RGB16; reference is G-normalized.
// Exposed separately to compare against the isolated original x64 worker.
CameraWhiteBalanceTile captureOneWhiteBalanceTile(
    const std::vector<std::array<uint16_t,3>> &rgb,int width,int height,
    int x,int y,int tileWidth,int tileHeight,const std::array<float,3> &reference);
// Model constants come from exact native vtable/factory bindings. Resolve IDs
// with resolveCameraWhiteBalanceModel() and pass its key to these APIs.
// Unknown, ambiguous, and monochrome/no-chromatic-preset models throw.
// Factory enumeration contains only recovered names. Derived UI presets are separate.
QStringList cameraWhiteBalancePresets(const QString &model);
std::array<float,3> cameraWhiteBalancePreset(const QString &model,const QString &name,CameraWBScales scales={1,1});
// Explicit non-factory presets: cloudy=6500K, shade=7500K, HMI=5600K.
std::array<float,3> cameraDerivedWhiteBalancePreset(const QString &model,const QString &name,CameraWBScales scales={1,1});
std::array<float,3> cameraTemperatureTint(const QString &model,float kelvin,float tint=0,CameraWBScales scales={1,1});
std::array<float,2> cameraGainsToTemperatureTint(const QString &model,const std::array<float,3> &gains,CameraWBScales scales={1,1});
QStringList lightPhaseWhiteBalancePresets();
std::array<float,3> lightPhaseWhiteBalancePreset(const QString &name);
// Recovered native KelvinConverter math: h=R/(R+B), inverse-square-root
// temperature, 3100/6600-K endpoint construction and rational blue interpolation.
// Model APIs use their original point table and optional per-body R/B calibration.
// H25 and LightPhase are compared to isolated original converter/outer math;
// source/proxy calibration and complete application runtime remain separate.
// The legacy LightPhase wrappers use BB010542 unit calibration. Original
// x64 SSE comparison covers 4195 cases, with small float reciprocal residuals.
std::array<float,3> lightPhaseTemperatureTint(float kelvin,float tint=0);
std::array<float,2> lightPhaseGainsToTemperatureTint(const std::array<float,3> &gains);
// Linear native-camera RGB only, after black correction and before any matrix.
// Camera-auto ports V2012 math including exposure/flash priors. Original C1
// proxy cache/dimensions and upstream calibration remain separate stages.
WhiteBalanceEstimate estimateWhiteBalance(const std::vector<std::array<float,3>> &grid,
                                         int width,int height,float white,
                                         const WhiteBalanceOptions &options);
WhiteBalanceEstimate estimateWhiteBalance(const std::vector<std::array<float,3>> &grid,
                                         int width,int height,float white,
                                         const QString &method="grayness-index");
