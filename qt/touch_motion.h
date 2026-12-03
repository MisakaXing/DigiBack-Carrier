#pragma once

#include <QCoreApplication>
#include <QVariant>

namespace TouchMotion {
inline void setReduced(bool reduced){
    QCoreApplication::instance()->setProperty("phaseoneReducedMotion",reduced);
}

inline bool reduced(){
    auto *app=QCoreApplication::instance();
    return app&&app->property("phaseoneReducedMotion").toBool();
}

inline int duration(int normal,int reducedDuration=60){
    return reduced()?reducedDuration:normal;
}
}
