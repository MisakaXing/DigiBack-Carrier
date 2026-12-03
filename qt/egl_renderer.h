#pragma once
#include <QImage>
#include <QString>
#include <array>
#include <functional>
#include <vector>

struct EglRawJob {
    int width, height, left, top, outputWidth, outputHeight;
    const std::vector<quint16> &pixels;
    const std::vector<float> &black;
    const std::array<int,4> &cfa;
    const std::array<float,3> &wb;
    const float *matrix;
    float ceiling, scale;
    QString fragment;
    bool linear16 = false;
    bool linearFloat = false;
    // Consume bounded float strips before allocating the next one. Sensor
    // textures remain full size so demosaic samples across strip boundaries.
    std::function<void(int top, int rows, const std::vector<float> &)> floatTile;
    std::function<void(int top, QImage encoded)> encodedTile;
    int tileRows = 256;
    int iccGrid = 0;
    const void *iccData = nullptr;
};
struct EglRawResult { QImage image; QString renderer, vendor; std::vector<float> rgba32; };
EglRawResult renderSurfacelessEgl(const EglRawJob &job);
