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
#pragma once
// Writing files on the computer so that nothing is lost when a write fails (core v1.17.0).

#include <QFile>
#include <QString>

namespace dw {

// Writes all of data and hands it to the system. False (f.errorString() says why) when it couldn't be: a small file's
// bytes wait in memory, so without the flush a full disc would only show at close(), which reports nothing.
inline bool writeAll(QFile &f, const QByteArray &data) { return f.write(data) == data.size() && f.flush(); }

// Moves the file `from` to `to`, in the place of whatever file has that name, in one step: if it fails, what was at `to`
// is still there. A symbolic link at `to` goes itself, what it points at stays. (To another disc: copied beside `to`
// first.)
bool moveOnto(const QString &from, const QString &to);

// Puts a copy of `from` at `to`, in the place of whatever file has that name: written beside it, then moveOnto, so a
// failure leaves `to` as it was. The copy can be written to, even when `from` is read-only.
bool copyOnto(const QString &from, const QString &to, QString *err);

// Are these two names of one file: the same path, one a symbolic link to the other, or the same name in another case
// where the disc ignores case? (Two hard links aren't: replacing one leaves the other.)
bool sameFile(const QString &a, const QString &b);

} // namespace dw
