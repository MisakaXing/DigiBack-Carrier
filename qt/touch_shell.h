#pragma once
#include <QWidget>
#include <QList>
#include <QJsonObject>
#include <functional>
class QComboBox; class QScrollArea; class QLabel; class QPlainTextEdit;
class QLineEdit; class QPushButton;
struct TouchShellControls {
    QComboBox *devices, *iso;
    QPushButton *refresh, *setIso, *capture, *cancel, *load, *features;
    QScrollArea *preview;
    QLabel *status, *summary;
    QPlainTextEdit *log;
    QLineEdit *cli;
    QList<QWidget*> whiteBalance, color;
    QList<QPushButton*> imageActions;
    std::function<void(QString)> openPhoto;
    std::function<QJsonObject()> state;
    std::function<void(bool,bool)> setAssist;
    std::function<bool(QString,QString)> selectStorage;
    std::function<void(bool)> blockCapture;
    std::function<bool()> workersIdle;
    std::function<void(double,QPoint,QPoint)> zoomPhoto;
    std::function<void(bool)> blockCameraPower;
    std::function<bool(bool)> startCapture;
    std::function<void(bool)> cameraPowerChanged;
    std::function<void(QString)> clearAfterFormat;
    std::function<void(QString)> sound;
    std::function<bool()> resetViewerPreferences;
    std::function<void()> restartViewer;
    std::function<void(bool)> previewTouchMotion;
    std::function<void()> resetPhotoZoom;
    std::function<void(QPoint)> panPhoto;
    std::function<void(QWidget *batteryWarning)> startupBatteryReady;
    // Explicit construction-time helper injection for offline integration tests only.
    QString rollbackHostEntry,updateVerifyHelper,updateSystemdRunner;
};
QWidget *createTouchShell(const TouchShellControls &controls);
