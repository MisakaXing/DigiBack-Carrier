#pragma once
#include <vector>
#include <cstdint>
#include <QJsonObject>
// Applies a per-body static Q13 gain cache to the native active sensor ROI.
// It performs no black subtraction, defect repair, WB or tone transformation.
// Requires explicit black-corrected input and identity/geometry/hash checks.
// No profile / unknown black domain => applied:false, without modifying pixels.
// A configured but mismatched/corrupt profile throws before touching pixels.
QJsonObject applyCameraSpatialCalibration(std::vector<uint16_t> &pixels,
                                         int width,int height,
                                         const QJsonObject &meta,
                                         const QJsonObject &options);
