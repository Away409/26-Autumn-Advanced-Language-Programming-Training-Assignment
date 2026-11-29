#pragma once

#include "core/LevelData.h"

struct Levels {
    QList<LevelData> stages;
    QString source;
};

Levels loadLevels(const QString &applicationDirectory);
LevelLayout placeLevel(const LevelData &level, const QSize &workArea);
