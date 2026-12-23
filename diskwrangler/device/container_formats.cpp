/*
 * Disc image containers - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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
// container_formats.cpp - reading and writing ImageDisk, CPCEMU DSK / extended DSK and TeleDisk files.
// (Moved from CP/M Disk Wrangler's diskimage.cpp; raw files and staging are in container.cpp.)
#include "container.h"

#include <QDateTime>

#include <diskwrangler/app/clock.h>

namespace dw {
namespace device {

static int u16(const QByteArray &b, int o) { return quint8(b[o]) | quint8(b[o + 1]) << 8; }
static int sizeCode(int size) {
    for (int n = 0; n <= 7; ++n) if ((128 << n) == size) return n;
    return -1;
}

// ------------------------------------------------------------------------------------------- ImageDisk

namespace {
// Reads an ImageDisk file's tracks, one after another.
class ImdReader {
public:
    ImdReader(const QByteArray &file, int at, QString *e) : b(file), i(at), err(e) {}
    bool atEnd() const { return i >= b.size(); }
    bool track(Track *t);

private:
    bool sector(Sector *s);
    bool sizes(int count, int code, QVector<int> *out);
    bool fail(const QString &why) { *err = why; return false; }

    const QByteArray &b;
    int i;                                           // the next byte
    QString *err;
};
}

// The header (mode, cylinder, head and flags, sector count, size code), the maps, then a record for each sector.
bool ImdReader::track(Track *t) {
    const int start = i;
    if (i + 5 > b.size()) return fail(QString("ImageDisk file ends inside a track header at offset %1").arg(i));
    t->mode = quint8(b[i]);
    t->cyl = quint8(b[i + 1]);
    const int head = quint8(b[i + 2]);
    const int ns = quint8(b[i + 3]);
    const int sz = quint8(b[i + 4]);
    i += 5;
    if (t->mode > 5 || (head & 0x3F) > 1 || (sz > 6 && sz != 0xFF))
        return fail(QString("ImageDisk track header at offset %1 is not valid").arg(start));
    t->head = head & 0x3F;
    t->imdHeadFlags = head & 0xC0;
    if (i + ns > b.size()) return fail("ImageDisk file is truncated (sector map)");
    QByteArray smap = b.mid(i, ns), cmap, hmap;
    i += ns;
    if (head & 0x80) { cmap = b.mid(i, ns); i += ns; }
    if (head & 0x40) { hmap = b.mid(i, ns); i += ns; }
    QVector<int> size;
    if (!sizes(ns, sz, &size)) return false;
    for (int k = 0; k < ns; ++k) {
        Sector s;
        s.r = quint8(smap[k]);
        s.size = size[k];
        if (i >= b.size())
            return fail(QString("ImageDisk file is truncated in cylinder %1 head %2").arg(t->cyl).arg(t->head));
        s.c = cmap.isEmpty() ? quint8(t->cyl) : quint8(cmap[k]);
        s.h = hmap.isEmpty() ? quint8(t->head) : quint8(hmap[k]);
        s.n = quint8(qMax(0, sizeCode(s.size)));
        if (!sector(&s)) return false;
        t->secs.append(s);
    }
    t->imdRaw = b.mid(start, i - start);
    return true;
}

// Each sector's size: the track's code for all, or (code FF) a map of its own.
bool ImdReader::sizes(int count, int code, QVector<int> *out) {
    *out = QVector<int>(count, 128 << (code == 0xFF ? 0 : code));
    if (code == 0xFF) {
        if (i + 2 * count > b.size()) return fail("ImageDisk file is truncated (maps)");
        for (int k = 0; k < count; ++k) (*out)[k] = u16(b, i + 2 * k);
        i += 2 * count;
    }
    return i <= b.size() || fail("ImageDisk file is truncated (maps)");
}

// A sector's record: its type, then no data, one byte that fills it (the even types), or all of it.
bool ImdReader::sector(Sector *s) {
    const int type = quint8(b[i++]);
    s->imdType = quint8(type);
    if (type > 8) return fail(QString("ImageDisk sector record type %1 is not valid").arg(type));
    if (type == 0) {
        s->missing = true;
    } else if (type % 2 == 0) {
        if (atEnd()) return fail("ImageDisk file is truncated (sector)");
        s->data = QByteArray(s->size, b[i++]);
    } else {
        if (i + s->size > b.size()) return fail("ImageDisk file is truncated (sector data)");
        s->data = b.mid(i, s->size);
        i += s->size;
    }
    s->deleted = type == 3 || type == 4 || type == 7 || type == 8;
    s->crcError = type >= 5;
    return true;
}

bool Container::parseImd(const QByteArray &b, QString *err) {
    const int end = b.indexOf(char(0x1A));
    if (end < 0) { *err = "ImageDisk header has no end marker"; return false; }
    const QByteArray hdr = b.left(end);
    const int nl = hdr.indexOf('\n');
    m_imdHeader = QString::fromLatin1(nl < 0 ? hdr : hdr.left(nl)).trimmed();
    m_comment = nl < 0 ? QString() : QString::fromLatin1(hdr.mid(nl + 1)).replace("\r\n", "\n").trimmed();
    ImdReader in(b, end + 1, err);
    while (!in.atEnd()) {
        Track t;
        if (!in.track(&t)) return false;
        m_tracks.append(t);
    }
    return true;
}

bool Container::writeImd(QByteArray *out, QString *err) const {
    Q_UNUSED(err);
    QByteArray o;
    if (m_kind == Kind::Imd && !m_file.isEmpty()) {
        o = m_file.left(m_file.indexOf(char(0x1A)) + 1);       // header and comment exactly as they were
    } else {
        QDateTime now = dw::now();
        o = "IMD 1.18: " + now.toString("dd/MM/yyyy HH:mm:ss").toLatin1() + "\r\n";
        if (!m_comment.isEmpty()) o += m_comment.toLatin1().replace("\n", "\r\n") + "\r\n";
        o += char(0x1A);
    }
    for (int ti = 0; ti < m_tracks.size(); ++ti) {
        const Track &t = m_tracks[ti];
        bool changed = false;
        for (int x = 0; x < t.secs.size() && !changed; ++x)
            if (m_pending.contains(key(t.cyl, t.head, t.byId.indexOf(x)))) changed = true;
        if (!changed && m_kind == Kind::Imd && !t.imdRaw.isEmpty()) { o += t.imdRaw; continue; }
        bool sameSize = true;
        for (const Sector &s : t.secs) if (s.size != t.secs[0].size || sizeCode(s.size) < 0 || sizeCode(s.size) > 6) sameSize = false;
        bool cmap = false, hmap = false;
        for (const Sector &s : t.secs) {
            if (s.c != t.cyl) cmap = true;
            if (s.h != t.head) hmap = true;
        }
        int mode = t.mode >= 0 ? t.mode : (m_layout.mode >= 0 ? m_layout.mode : 5);
        o += char(mode);
        o += char(t.cyl);
        o += char(t.head | (cmap ? 0x80 : 0) | (hmap ? 0x40 : 0));
        o += char(t.secs.size());
        o += char(t.secs.isEmpty() ? 0 : sameSize ? sizeCode(t.secs[0].size) : 0xFF);
        for (const Sector &s : t.secs) o += char(s.r);
        if (cmap) for (const Sector &s : t.secs) o += char(s.c);
        if (hmap) for (const Sector &s : t.secs) o += char(s.h);
        if (!sameSize) for (const Sector &s : t.secs) { o += char(s.size & 0xFF); o += char(s.size >> 8); }
        for (int x = 0; x < t.secs.size(); ++x) {
            const Sector &s = t.secs[x];
            if (s.missing || (m_kind != Kind::Raw && s.data.isEmpty())) { o += char(0); continue; }   // (a raw file keeps no copy in data)
            QByteArray d = sectorData(ti, x);
            int base = s.crcError ? (s.deleted ? 7 : 5) : (s.deleted ? 3 : 1);
            bool uniform = d.count(d[0]) == d.size();
            if (uniform) { o += char(base + 1); o += d[0]; }
            else { o += char(base); o += d; }
        }
    }
    *out = o;
    return true;
}

// ------------------------------------------------------------------------------------------- CPCEMU DSK

bool Container::parseDsk(const QByteArray &b, QString *err) {
    if (b.size() < 256) { *err = "DSK file is shorter than its header"; return false; }
    bool ext = m_kind == Kind::Edsk;
    m_comment = QString::fromLatin1(b.mid(0x22, 14)).trimmed().remove(QChar(0));
    int tracks = quint8(b[0x30]), sides = quint8(b[0x31]);
    if (sides < 1 || sides > 2 || tracks < 1) { *err = "DSK header has an impossible track or side count"; return false; }
    int stdSize = u16(b, 0x32);
    int off = 0x100;
    for (int c = 0; c < tracks; ++c)
        for (int h = 0; h < sides; ++h) {
            int tsize = ext ? quint8(b[0x34 + c * sides + h]) * 256 : stdSize;
            if (tsize == 0) continue;                      // EDSK: unformatted track
            if (off + 0x18 > b.size()) {
                if (ext) { *err = QString("DSK file is truncated at cylinder %1").arg(c); return false; }
                c = tracks; break;                          // standard DSK files are sometimes short at the end
            }
            if (!b.mid(off, 10).startsWith("Track-Info")) {
                *err = QString("DSK track block for cylinder %1 head %2 has no Track-Info header").arg(c).arg(h);
                return false;
            }
            Track t;
            t.cyl = c;
            t.head = h;
            int tn = quint8(b[off + 0x14]);
            int ns = quint8(b[off + 0x15]);
            t.dskGap = quint8(b[off + 0x16]);
            t.dskFill = quint8(b[off + 0x17]);
            int hdrLen = qMax(0x100, ((0x18 + 8 * ns) + 255) / 256 * 256);
            int data = off + hdrLen;
            if (off + 0x18 + 8 * ns > b.size()) {
                *err = QString("DSK track block for cylinder %1 head %2 is cut short").arg(c).arg(h);
                return false;
            }
            for (int k = 0; k < ns; ++k) {
                int si = off + 0x18 + 8 * k;
                Sector s;
                s.c = quint8(b[si]); s.h = quint8(b[si + 1]); s.r = quint8(b[si + 2]); s.n = quint8(b[si + 3]);
                s.st1 = quint8(b[si + 4]); s.st2 = quint8(b[si + 5]);
                int nominal = 128 << qMin(int(ext ? s.n : tn), 6);
                int stored = ext ? u16(b, si + 6) : nominal;
                s.size = nominal;
                s.fileOffset = data;
                if (stored == 0 || (s.st1 & 0x01) || (s.st2 & 0x01)) {
                    s.missing = true;
                } else if (data + qMin(stored, nominal) <= b.size()) {
                    s.data = b.mid(data, qMin(stored, nominal));
                    if (stored != nominal) s.crcError = true;   // weak (several copies) or short: never written
                } else {
                    s.missing = true;
                }
                s.deleted = (s.st2 & 0x40) != 0;
                if ((s.st1 & 0x20) || (s.st2 & 0x20)) s.crcError = true;
                data += stored;
                t.secs.append(s);
            }
            m_tracks.append(t);
            off += tsize;
        }
    return true;
}

// ----- what the standard and the extended DSK file share

static const int DskMaxTracks = 204;                         // the header's room for track sizes

// The disc header, but for the track sizes.
static QByteArray dskDiscHeader(const QByteArray &signature, int cyls, int heads) {
    QByteArray o(256, '\0');
    o.replace(0, signature.size(), signature);
    const QByteArray creator = "CPMDiskWrangle";
    o.replace(0x22, creator.size(), creator);
    o[0x30] = char(cyls);
    o[0x31] = char(heads);
    return o;
}

// The header of a track with sectors, its sector list still to be filled in (dskSectorEntry).
static QByteArray dskTrackHeader(const Track &t, int cyl, int head) {
    const int ns = t.secs.size();
    QByteArray tb(qMax(0x100, ((0x18 + 8 * ns) + 255) / 256 * 256), '\0');
    const QByteArray signature = "Track-Info\r\n";
    tb.replace(0, signature.size(), signature);
    tb[0x10] = char(cyl);
    tb[0x11] = char(head);
    tb[0x14] = char(t.secs[0].n);
    tb[0x15] = char(ns);
    tb[0x16] = char(t.dskGap);
    tb[0x17] = char(t.dskFill);
    return tb;
}

// Sector k's place in the list: its ID, and the FDC's status bytes for a bad CRC and deleted data (more: other bits of
// the second).
static void dskSectorEntry(QByteArray *tb, int k, const Sector &s, quint8 more = 0) {
    const int at = 0x18 + 8 * k;
    (*tb)[at] = char(s.c);
    (*tb)[at + 1] = char(s.h);
    (*tb)[at + 2] = char(s.r);
    (*tb)[at + 3] = char(s.n);
    const quint8 crc = s.crcError ? 0x20 : 0;
    (*tb)[at + 4] = char(s.st1 | crc);
    (*tb)[at + 5] = char(s.st2 | crc | (s.deleted ? 0x40 : 0) | more);
}

static void padTo256(QByteArray *b) {
    b->append(QByteArray((b->size() + 255) / 256 * 256 - b->size(), '\0'));
}

bool Container::writeDsk(QByteArray *out, bool extended, QString *err) const {
    if (((m_kind == Kind::Dsk && !extended) || (m_kind == Kind::Edsk && extended)) && !m_file.isEmpty())
        return patchDsk(out, err);
    return extended ? writeExtendedDsk(out, err) : writeStandardDsk(out, err);
}

// The file as it was, with the changed sectors' data put in place: nothing else changes.
bool Container::patchDsk(QByteArray *out, QString *err) const {
    QByteArray o = m_file;
    for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
        int c, h, i;
        unkey(it.key(), &c, &h, &i);
        const Sector *s = sector(c, h, i);
        if (!s || s->fileOffset < 0 || s->fileOffset + s->size > o.size()) {
            *err = "internal: sector position lost";
            return false;
        }
        o.replace(int(s->fileOffset), s->size, it.value().left(s->size));
    }
    *out = o;
    return true;
}

// Each track of its own size (none for an unformatted one), each sector with its length.
bool Container::writeExtendedDsk(QByteArray *out, QString *err) const {
    const int cyls = m_cyls, heads = qMax(1, m_heads);
    if (cyls * heads > DskMaxTracks) { *err = "too many tracks for a DSK file"; return false; }
    QByteArray o = dskDiscHeader("EXTENDED CPC DSK File\r\nDisk-Info\r\n", cyls, heads);
    for (int c = 0; c < cyls; ++c)
        for (int h = 0; h < heads; ++h) {
            const Track *t = track(c, h);
            if (!t || t->secs.isEmpty()) continue;
            const int ti = int(t - m_tracks.constData());
            QByteArray tb = dskTrackHeader(*t, c, h), data;
            for (int k = 0; k < t->secs.size(); ++k) {
                const Sector &s = t->secs[k];
                const QByteArray d = s.missing ? QByteArray() : sectorData(ti, k);
                dskSectorEntry(&tb, k, s, s.missing ? 0x01 : 0);
                tb[0x18 + 8 * k + 6] = char(d.size() & 0xFF);
                tb[0x18 + 8 * k + 7] = char(d.size() >> 8);
                data += d;
            }
            tb += data;
            padTo256(&tb);
            if (tb.size() / 256 > 255) { *err = "a track is too large for a DSK file"; return false; }
            o[0x34 + c * heads + h] = char(tb.size() / 256);
            o += tb;
        }
    *out = o;
    return true;
}

// The original CPCEMU header ("MV - CPCEMU Disk-File"): one track size for the whole disc, no per-sector lengths, so every
// track must be the same size. Older emulators (ubee512's own DSK code, for one) read only this form.
bool Container::writeStandardDsk(QByteArray *out, QString *err) const {
    const int cyls = m_cyls, heads = qMax(1, m_heads);
    if (cyls * heads > DskMaxTracks) { *err = "too many tracks for a DSK file"; return false; }
    int trackSize = -1;
    QByteArray body;
    for (int c = 0; c < cyls; ++c)
        for (int h = 0; h < heads; ++h) {
            const Track *t = track(c, h);
            if (!t || t->secs.isEmpty()) {
                *err = "the disc has an unformatted track, which a standard DSK file can't hold: use an extended DSK";
                return false;
            }
            const int ti = int(t - m_tracks.constData());
            QByteArray tb = dskTrackHeader(*t, c, h);
            for (int k = 0; k < t->secs.size(); ++k) {
                const Sector &s = t->secs[k];
                if (s.n != t->secs[0].n) {
                    *err = "a track has sectors of different sizes, which a standard DSK file can't hold: "
                           "use an extended DSK";
                    return false;
                }
                QByteArray d = s.missing ? QByteArray() : sectorData(ti, k);
                const int nominal = 128 << qMin(int(s.n), 6);
                if (d.size() != nominal)                              // a short or missing sector: filled
                    d = d.left(nominal).leftJustified(nominal, char(t->dskFill));
                dskSectorEntry(&tb, k, s);
                tb += d;
            }
            padTo256(&tb);
            if (trackSize < 0) trackSize = tb.size();
            else if (tb.size() != trackSize) {
                *err = "the tracks are not all the same size, which a standard DSK file needs: use an extended DSK";
                return false;
            }
            body += tb;
        }
    QByteArray o = dskDiscHeader("MV - CPCEMU Disk-File\r\nDisk-Info\r\n", cyls, heads);
    o[0x32] = char(trackSize & 0xFF);
    o[0x33] = char(trackSize >> 8);
    *out = o + body;
    return true;
}

// ------------------------------------------------------------------------------------------- TeleDisk

namespace {
// Reads a TeleDisk file's body (unpacked, where it was packed), from the comment block to the end-of-disc marker.
class Td0Reader {
public:
    Td0Reader(const QByteArray &body, QString *e) : b(body), err(e) {}
    bool comment(QString *out);
    bool atEnd(bool *end);
    bool track(int rate, bool fmDisc, Track *t);

private:
    bool sector(Sector *s);
    bool skipData();
    bool data(int size, QByteArray *out);
    bool repeated(int p, int end, int size, QByteArray *out);
    void pairs(int p, int end, int size, QByteArray *out);
    bool fail(const QString &why) { *err = why; return false; }

    const QByteArray &b;
    int o = 0;                                       // the next byte
    QString *err;
};
}

bool Td0Reader::comment(QString *out) {
    if (b.size() < 10) return fail("TeleDisk comment block is truncated");
    const int len = u16(b, 2);
    if (10 + len > b.size()) return fail("TeleDisk comment block is truncated");
    QByteArray c = b.mid(10, len);
    c.replace('\0', '\n');
    *out = QString::fromLatin1(c).trimmed();
    o = 10 + len;
    return true;
}

// end: the end-of-disc marker is next, not a track. False if the file ends without one.
bool Td0Reader::atEnd(bool *end) {
    if (o >= b.size()) return fail("TeleDisk file ends without an end-of-disc marker");
    *end = quint8(b[o]) == 0xFF;
    return true;
}

bool Td0Reader::track(int rate, bool fmDisc, Track *t) {
    static const int imdModeFm[3] = {2, 1, 0}, imdModeMfm[3] = {5, 4, 3};
    if (o + 4 > b.size()) return fail("TeleDisk track header is truncated");
    const int ns = quint8(b[o]);
    t->cyl = quint8(b[o + 1]);
    t->head = quint8(b[o + 2]) & 1;
    const bool fm = fmDisc || (quint8(b[o + 2]) & 0x80);
    const int r = qMin(rate, 2);
    t->mode = fm ? imdModeFm[r] : imdModeMfm[r];
    o += 4;
    for (int k = 0; k < ns; ++k) {
        Sector s;
        if (!sector(&s)) return false;
        t->secs.append(s);
    }
    return true;
}

bool Td0Reader::sector(Sector *s) {
    if (o + 6 > b.size()) return fail("TeleDisk sector header is truncated");
    s->c = quint8(b[o]);
    s->h = quint8(b[o + 1]);
    s->r = quint8(b[o + 2]);
    s->n = quint8(b[o + 3]);
    const int flags = quint8(b[o + 4]);
    o += 6;
    s->deleted = flags & 0x04;
    s->crcError = flags & 0x02;
    s->size = s->n <= 6 ? 128 << s->n : 0;
    const bool noData = flags & 0x30;
    if (!noData && s->n <= 6) return data(s->size, &s->data);
    s->missing = true;
    return noData || skipData();                     // a sector of an impossible size still has a data block
}

bool Td0Reader::skipData() {
    if (o + 2 > b.size()) return fail("TeleDisk sector is truncated");
    o += 2 + u16(b, o);
    return true;
}

// A sector's data block: its length, how it is packed, the data.
bool Td0Reader::data(int size, QByteArray *out) {
    if (o + 3 > b.size()) return fail("TeleDisk sector is truncated");
    const int len = u16(b, o), method = quint8(b[o + 2]);
    const int end = o + 2 + len;
    if (len < 1 || end > b.size()) return fail("TeleDisk sector data is truncated");
    const int p = o + 3;
    QByteArray d;
    if (method == 0) d = b.mid(p, size);
    else if (method == 1) pairs(p, end, size, &d);
    else if (method != 2) return fail(QString("TeleDisk sector encoding %1 is not known").arg(method));
    else if (!repeated(p, end, size, &d)) return false;
    if (d.size() < size) d.append(QByteArray(size - d.size(), '\0'));
    *out = d.left(size);
    o = end;
    return true;
}

// Packing 1: a count and the two bytes it repeats.
void Td0Reader::pairs(int p, int end, int size, QByteArray *out) {
    for (; out->size() < size && p + 4 <= end; p += 4) {
        const int count = u16(b, p);
        for (int j = 0; j < count && out->size() < size; ++j) {
            *out += b[p + 2];
            *out += b[p + 3];
        }
    }
}

// Packing 2: bytes as they are (a length of 0 and their number), or a pattern of 2^length bytes and how often.
bool Td0Reader::repeated(int p, int end, int size, QByteArray *out) {
    while (out->size() < size && p + 2 <= end) {
        const int len = quint8(b[p]), rep = quint8(b[p + 1]);
        p += 2;
        if (len == 0) {
            *out += b.mid(p, rep);
            p += rep;
            continue;
        }
        if (len > 13) return fail("TeleDisk sector data is not valid");      // a sector is 8192 bytes at most
        const int unit = 1 << len;
        const QByteArray pattern = b.mid(p, unit);
        for (int j = 0; j < rep && out->size() < size; ++j) *out += pattern;
        p += unit;
    }
    return true;
}

bool Container::parseTd0(const QByteArray &file, QString *err) {
    const bool advanced = file[0] == 't';
    const int version = quint8(file[4]);
    m_td0Rate = quint8(file[5]) & 0x7F;
    m_td0Fm = (quint8(file[5]) & 0x80) != 0;
    const int stepping = quint8(file[7]);
    if (advanced && version < 20) {
        *err = QString("TeleDisk %1.%2 'advanced compression' (before version 2.0) is not supported")
                   .arg(version / 10).arg(version % 10);
        return false;
    }
    const QByteArray b = advanced ? lzhufDecode(file.mid(12), 8 * 1024 * 1024) : file.mid(12);
    Td0Reader in(b, err);
    if ((stepping & 0x80) && !in.comment(&m_comment)) return false;
    for (;;) {
        bool end = false;
        if (!in.atEnd(&end)) return false;
        if (end) return true;
        Track t;
        if (!in.track(m_td0Rate, m_td0Fm, &t)) return false;
        m_tracks.append(t);
    }
}

} // namespace device
} // namespace dw
