#pragma once
#include <QJsonObject>
#include <QString>
QJsonObject renderRaw(const QString &metaPath, const QString &outputPath, const QJsonObject &options = {});
QJsonObject runSelfTest(const QString &directory);
