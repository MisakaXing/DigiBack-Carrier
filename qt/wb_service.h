#pragma once
#include <QJsonObject>

// Stateless, versioned, display-independent interface to the existing native
// WB math. Requests never access the camera, change settings or write images.
// Throws std::exception for malformed/unsupported inputs. See modules/white-balance.
QJsonObject processWhiteBalanceRequest(const QJsonObject &request);
