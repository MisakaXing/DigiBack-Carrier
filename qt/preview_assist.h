#pragma once
#include <QImage>
struct PreviewMasks { QImage zebra, peaking; };
// Display-only masks, never written into JPEG/RAW. Work bounded to a 1280px proxy.
PreviewMasks makePreviewMasks(const QImage &source);
