#pragma once
#include <QString>
#include <QStringList>
#include <QJsonObject>
#include <array>
#include <vector>
#include <optional>
#include <cstdint>

struct CameraWBTemperaturePoint {double kelvin,r,g,b;};
struct CameraWBNamedPreset {QString name;std::array<double,3> rgb;};
struct CameraWBTable {
 QString key,namedFunctionVa,kelvinFunctionVa;
 std::vector<CameraWBNamedPreset> named;
 std::vector<CameraWBTemperaturePoint> temperatures;
 bool color=false;
};
struct CameraWBModelResolution {
 QString key,model,reason;
 std::optional<uint32_t> modelId;
 bool resolved=false;
 bool color=false;
 bool variantRequired=false;
 // Model constants and shared mathematical routines are available. Only LP/H25
 // currently have isolated original-function numeric fixtures; complete image
 // proxy/calibration/Auto runtime agreement is a separate validation.
 bool originalMathFixtureAvailable=false;
 QJsonObject report()const;
};
// IDs belong to the Phase One provider namespace. A model ID with two native
// tables (P30) requires explicit original file Make/Model or an explicit table
// key returned by an earlier resolution; the marketing name alone is rejected.
CameraWBModelResolution resolveCameraWhiteBalanceModel(
 std::optional<uint32_t> modelId=std::nullopt,const QString &modelText={},
 const QString &fileMake={},const QString &fileModel={});
const CameraWBTable *cameraWBTableByKey(const QString &key);
// Resolves an exact directory/model alias or a canonical returned key, and
// throws for unknown, ambiguous, or classes with no chromatic factory presets.
const CameraWBTable &requireCameraWBTable(const QString &modelOrKey);
QJsonObject cameraWhiteBalanceCatalogSummary();
