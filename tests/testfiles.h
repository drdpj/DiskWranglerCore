// Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
// Opening files in the tests: a file that can't be opened stops the test at once, saying which.
#pragma once

#include <QFile>

inline void openOrStop(QFile &f, QIODevice::OpenMode mode) {
    if (!f.open(mode)) qFatal("can't open %s: %s", qPrintable(f.fileName()), qPrintable(f.errorString()));
}

// Makes an empty file.
inline void touch(const QString &path) {
    QFile f(path);
    openOrStop(f, QIODevice::WriteOnly);
}
