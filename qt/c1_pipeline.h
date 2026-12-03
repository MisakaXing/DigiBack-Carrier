#pragma once
#include <QImage>
#include <QJsonObject>
#include <QtCore/qfloat16.h>
#include <array>
#include <vector>

// The legacy LightPhase color branch recovered from C1 9. Separate from WB.
// Input is full-range normalized, matrix-transformed, linear ROMM RGB16.
// It does not implement C1's demosaic, matched dark, or local adjustments.
struct C1PipelineOptions {
    QString profile = "Product Flash";
    QString cameraModel = "LightPhase";
    bool film = true;
    float exposureEv = 0;
    float sensorRangeGain = 1.119f;
    float softwareGain = 1;
    int renderingIntent = 0; // Original default: perceptual.
    bool blackPointCompensation = false;
};
struct C1IccLut {
    int size = 0;
    std::vector<qfloat16> rgba;
    QJsonObject report;
};
C1IccLut c1SampleIcc(const C1PipelineOptions &options, int size);
float c1ExposureCurve(float x, float gain);
float c1Gamma1dot8(float x);
float c1LightPhaseFilm(float x);
float c1ExposureGain(const C1PipelineOptions &options);
std::vector<quint16> c1LightPhaseChannelLut(const C1PipelineOptions &options);
QImage c1DevelopRomm16(const QImage &romm16, const C1PipelineOptions &options, QJsonObject *report);
QImage c1DevelopEncodedV9(QImage encoded, const C1PipelineOptions &options, bool piecewiseGamma,
                          bool gpuTone, QJsonObject *report);
// Normalized float RGB from the engine-900 matrix stage; RGBA layout.
QImage c1DevelopRommFloat(const std::vector<float> &rgba, int width, int height,
                         const C1PipelineOptions &options, bool piecewiseGamma,
                         QJsonObject *report);
