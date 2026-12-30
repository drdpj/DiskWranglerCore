/*
 * Reading zip files - part of DiskWranglerCore, used by Acorn Disk Wrangler, CP/M Disk Wrangler and FLEX Disk Wrangler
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

// Zip files, read only (PKWARE's APPNOTE). QtCore only. What a zip holds comes from its central directory; a file is
// unpacked when it is asked for, and its CRC-32 is checked. Stored and deflated files can be read; one
// packed another way, or encrypted, is listed with the reason in problem. Not read: zips in several parts, ZIP64.
#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QVector>

namespace dw {
namespace archive {

class ZipFile {
public:
    enum HostSystem { Dos = 0, Unix = 3, Acorn = 13 };       // Entry::system: what made the entry
    struct Entry {
        QString name;                    // the whole path as stored, folders parted by '/', none at the end
        bool isDir = false;
        quint8 system = 0;
        quint16 flags = 0, method = 0;   // method: 0 stored, 8 deflated
        quint32 crc = 0, packed = 0, size = 0;
        QDateTime when;                  // local time, no zone; invalid if the zip's date is
        QByteArray extra;                // the extra fields, as stored
        QString problem;                 // why it can't be read; empty: it can
        // The data of the extra field with this ID (false: it has none).
        bool extraField(quint16 id, QByteArray *data) const;
        quint32 offset = 0;              // of its local header in the file
    };

    static bool looksLikeZip(const QByteArray &head);        // the first four bytes: a file, or the end of an empty zip
    // Reads the directory. false: not a zip, or one that is damaged or of a kind not read (err).
    bool open(const QString &path, QString *err);
    QString path() const { return m_path; }
    const QVector<Entry> &entries() const { return m_entries; }
    // Entry i's data. false: it can't be read, or isn't what the directory says (err).
    bool read(int i, QByteArray *out, QString *err) const;

private:
    bool readEntry(const QByteArray &directory, int *at, qint64 fileSize, Entry *e) const;
    QString m_path;
    QVector<Entry> m_entries;
};

} // namespace archive
} // namespace dw
