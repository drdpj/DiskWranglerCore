/*
 * Writing host files - part of DiskWranglerCore, used by the Disk Wranglers
 * Copyright (C) 2026 Daniel Jameson
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "hostfile.h"

#include <QDir>
#include <QFileInfo>
#include <QUuid>

#ifdef Q_OS_WIN
#include <windows.h>
#include <string>
#else
#include <cerrno>
#include <cstdio>
#include <sys/stat.h>
#endif

namespace dw {

static QString nameBeside(const QString &file) {
    const QFileInfo fi(file);
    const QString random = QUuid::createUuid().toString(QUuid::Id128).left(8);
    return fi.absoluteDir().filePath(QString(".dwcopy-%1-%2").arg(random, fi.fileName()));
}

bool copyOnto(const QString &from, const QString &to, QString *err) {
    const QString tmp = nameBeside(to);
    QFile source(from);
    bool ok = source.copy(tmp) && QFileInfo(tmp).size() == source.size();
    if (!ok) {
        *err = source.error() == QFileDevice::NoError ? QString("the copy is not complete") : source.errorString();
    } else {
        QFile::setPermissions(tmp, QFile::permissions(tmp) | QFile::WriteOwner);
        ok = moveOnto(tmp, to);
        if (!ok) *err = "the file there can't be replaced";
    }
    if (!ok) QFile::remove(tmp);
    return ok;
}

#ifdef Q_OS_WIN

bool moveOnto(const QString &from, const QString &to) {
    const std::wstring a = QDir::toNativeSeparators(QFileInfo(from).absoluteFilePath()).toStdWString();
    const std::wstring b = QDir::toNativeSeparators(QFileInfo(to).absoluteFilePath()).toStdWString();
    return MoveFileExW(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
}

bool sameFile(const QString &a, const QString &b) {
    const QFileInfo x(a), y(b);
    if (x.absoluteFilePath().compare(y.absoluteFilePath(), Qt::CaseInsensitive) == 0) return true;
    return x.exists() && y.exists() && x.canonicalFilePath().compare(y.canonicalFilePath(), Qt::CaseInsensitive) == 0;
}

#else

bool moveOnto(const QString &from, const QString &to) {
    if (::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0) return true;
    if (errno != EXDEV) return false;
    QString err;
    return copyOnto(from, to, &err) && QFile::remove(from);          // (to is on another disc; its copy beside it isn't)
}

bool sameFile(const QString &a, const QString &b) {
    const QFileInfo x(a), y(b);
    if (x.absoluteFilePath() == y.absoluteFilePath()) return true;
    if (!x.exists() || !y.exists()) return false;
    if (x.canonicalFilePath() == y.canonicalFilePath()) return true;
    // the name in another case, on a disc that ignores it: one file, though it has only one name
    struct stat s, t;
    return ::stat(QFile::encodeName(a).constData(), &s) == 0 && ::stat(QFile::encodeName(b).constData(), &t) == 0 &&
           s.st_dev == t.st_dev && s.st_ino == t.st_ino && s.st_nlink == 1;
}

#endif

} // namespace dw
