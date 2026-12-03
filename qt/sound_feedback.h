#pragma once
#include <QSettings>

namespace SoundFeedback {
inline const QString Master="captureSound";
inline const QString Tap="tapSound";
inline const QString Raw="rawSound";
inline const QString Render="renderSound";
inline const QString Ready="readySound";
inline const QString Error="captureErrorSound";
inline const QString Boot="bootSound";
inline const QString Wake="wakeSound";

inline bool enabled(const QSettings &prefs,const QString &event){
    return prefs.value(Master,true).toBool() &&
           prefs.value(event,event==Raw||event==Boot||event==Wake).toBool();
}
}
