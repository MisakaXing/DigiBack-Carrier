#pragma once
#include "white_balance.h"
#include <QByteArray>
#include <QJsonObject>
#include <optional>
struct CameraWBBodyCalibration {
 CameraWBScales scales{1,1};
 QString source="constructor-default-no-temperature-tags",serial,sha256;
 bool serialVerified=false,digestVerified=false;
 std::optional<std::array<float,3>> asShot;
 QJsonObject report()const;
};
// The device-download CAF and IIQ tag 0x110 contain the same calibration domain.
// Decode only known WB entries, preserving per-body identity and original hash.
CameraWBBodyCalibration decodeCameraWBBodyCalibration(const QByteArray &blob,
 const QString &expectedSerial={},const QString &expectedSha256={});
CameraWBBodyCalibration readCameraWBBodyCalibration(const QString &path,
 const QString &expectedSerial={},const QString &expectedSha256={});
