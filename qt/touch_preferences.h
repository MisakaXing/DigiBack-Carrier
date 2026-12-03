#pragma once
#include <QSettings>

inline QSettings touchPreferences(){
    return QSettings(QSettings::defaultFormat(),QSettings::UserScope,"PhaseOne","TouchShell");
}
