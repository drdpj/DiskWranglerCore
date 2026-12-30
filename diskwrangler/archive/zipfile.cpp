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
#include <diskwrangler/archive/zipfile.h>

#include <QFile>

#include <diskwrangler/tape/gzip.h>

namespace dw {
namespace archive {

static const char FileSig[] = "PK\3\4", DirSig[] = "PK\1\2", EndSig[] = "PK\5\6";
static const int EndSize = 22, DirEntrySize = 46, LocalSize = 30, MaxComment = 0xFFFF;

static quint16 u16(const QByteArray &b, int at) { return quint16(quint8(b[at]) | quint8(b[at + 1]) << 8); }
static quint32 u32(const QByteArray &b, int at) { return quint32(u16(b, at)) | quint32(u16(b, at + 2)) << 16; }

static bool failed(QString *err, const QString &why) {
    if (err) *err = why;
    return false;
}

static QDateTime dosTime(quint16 time, quint16 date) {
    const QDate d(1980 + (date >> 9), date >> 5 & 15, date & 31);
    const QTime t(time >> 11, time >> 5 & 63, (time & 31) * 2);
    return d.isValid() && t.isValid() ? QDateTime(d, t) : QDateTime();
}

bool ZipFile::looksLikeZip(const QByteArray &head) { return head.startsWith(FileSig) || head.startsWith(EndSig); }

bool ZipFile::Entry::extraField(quint16 id, QByteArray *data) const {
    for (int at = 0; at + 4 <= extra.size();) {
        // a last field that claims more than there is gives what there is: some RISC OS zips count its header in its length
        const int len = qMin<int>(u16(extra, at + 2), extra.size() - at - 4);
        if (u16(extra, at) == id) { *data = extra.mid(at + 4, len); return true; }
        at += 4 + len;
    }
    return false;
}

static QString whyUnreadable(const ZipFile::Entry &e) {
    if (e.flags & 1) return "it is encrypted";
    if (e.method != 0 && e.method != 8) return QString("it is packed in a way this program can't read (method %1)").arg(e.method);
    // deflate can't make anything more than 1032 times smaller, so a bigger claim is damage, whatever memory it asks for
    if (e.method == 0 ? e.size != e.packed : e.size / 1032 > e.packed) return "its sizes don't agree";
    return QString();
}

// One entry of the central directory at *at, which is left after it. false: it isn't one.
bool ZipFile::readEntry(const QByteArray &d, int *at, qint64 fileSize, Entry *e) const {
    const int p = *at;
    if (p + DirEntrySize > d.size() || d.mid(p, 4) != QByteArray(DirSig)) return false;
    const int nameLen = u16(d, p + 28), extraLen = u16(d, p + 30), commentLen = u16(d, p + 32);
    if (p + DirEntrySize + nameLen + extraLen + commentLen > d.size()) return false;
    e->system = quint8(d[p + 5]);
    e->flags = u16(d, p + 8);
    e->method = u16(d, p + 10);
    e->when = dosTime(u16(d, p + 12), u16(d, p + 14));
    e->crc = u32(d, p + 16);
    e->packed = u32(d, p + 20);
    e->size = u32(d, p + 24);
    e->offset = u32(d, p + 42);
    const QByteArray raw = d.mid(p + DirEntrySize, nameLen);
    e->name = e->flags & 0x800 ? QString::fromUtf8(raw) : QString::fromLatin1(raw);
    if (e->system == Dos) e->name.replace('\\', '/');        // some DOS programs wrote their own separator
    e->isDir = e->name.endsWith('/');
    while (e->name.endsWith('/')) e->name.chop(1);
    e->extra = d.mid(p + DirEntrySize + nameLen, extraLen);
    if (!e->isDir) e->problem = whyUnreadable(*e);
    if (!e->isDir && qint64(e->offset) + LocalSize + e->packed > fileSize) e->problem = "the zip file is cut short";
    *at = p + DirEntrySize + nameLen + extraLen + commentLen;
    return true;
}

bool ZipFile::open(const QString &path, QString *err) {
    m_path = path;
    m_entries.clear();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return failed(err, f.errorString());
    if (!looksLikeZip(f.peek(4))) return failed(err, "not a zip file");
    // the end record: the last one whose comment ends with the file
    const qint64 tailAt = qMax<qint64>(0, f.size() - EndSize - MaxComment);
    f.seek(tailAt);
    const QByteArray tail = f.readAll();
    int end = tail.lastIndexOf(EndSig);
    while (end >= 0 && (end + EndSize > tail.size() || end + EndSize + u16(tail, end + 20) != tail.size()))
        end = end ? tail.lastIndexOf(EndSig, end - 1) : -1;
    if (end < 0) return failed(err, "the zip file is damaged or cut short: its list of files is missing");
    const int count = u16(tail, end + 10);
    const quint32 dirSize = u32(tail, end + 12), dirAt = u32(tail, end + 16);
    if (u16(tail, end + 4) != 0 || u16(tail, end + 8) != count) return failed(err, "a zip in several parts can't be read");
    if (count == 0xFFFF || dirSize == 0xFFFFFFFFu || dirAt == 0xFFFFFFFFu) return failed(err, "a ZIP64 file can't be read");
    if (qint64(dirAt) + dirSize > tailAt + end) return failed(err, "the zip file is damaged: its list of files is out of place");
    f.seek(dirAt);
    const QByteArray dir = f.read(dirSize);
    int at = 0;
    for (int i = 0; i < count; ++i) {
        Entry e;
        if (!readEntry(dir, &at, f.size(), &e)) {
            m_entries.clear();
            return failed(err, "the zip file is damaged: its list of files can't be read");
        }
        m_entries << e;
    }
    return true;
}

bool ZipFile::read(int i, QByteArray *out, QString *err) const {
    if (i < 0 || i >= m_entries.size() || m_entries[i].isDir) return failed(err, "not a file");
    const Entry &e = m_entries[i];
    if (!e.problem.isEmpty()) return failed(err, e.problem);
    QFile f(m_path);
    if (!f.open(QIODevice::ReadOnly)) return failed(err, f.errorString());
    f.seek(e.offset);
    const QByteArray h = f.read(LocalSize);
    if (h.size() != LocalSize || !h.startsWith(FileSig)) return failed(err, "the zip file is damaged: the file isn't where its list says");
    f.seek(qint64(e.offset) + LocalSize + u16(h, 26) + u16(h, 28));
    const QByteArray packed = f.read(e.packed);
    if (packed.size() != qint64(e.packed)) return failed(err, "the zip file is cut short");
    QByteArray data = packed;
    if (e.method == 8) {
        qint64 pos = 0;
        data.clear();
        QString why;
        if (!tape::inflate(packed, &pos, &data, &why, e.size)) return failed(err, "its data is damaged: " + why);
    }
    // the checksum decides: a zip can list a size that is too big for a file that is whole
    if (tape::crc32(data) != e.crc) return failed(err, "its data is damaged: the checksum is wrong");
    *out = data;
    return true;
}

} // namespace archive
} // namespace dw
