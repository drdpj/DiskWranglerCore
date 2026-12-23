/*
 * Disc map: what each sector of a disc holds - part of DiskWranglerCore, used by Acorn, CP/M and FLEX Disk Wrangler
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
#include "usage.h"
#include "disc.h"

#include <QHash>

#include <functional>

namespace dw {
namespace fs {

QString useName(Use u) {
    switch (u) {
    case Use::Outside: return "outside the filesystem";
    case Use::FreeBlank: return "free (blank)";
    case Use::FreeData: return "free, holds data";
    case Use::Deleted: return "deleted file";
    case Use::Lost: return "in use, no file";
    case Use::System: return "boot / system";
    case Use::Directory: return "directory";
    case Use::Map: return "map";
    case Use::File: return "file";
    case Use::Unreadable: return "unreadable";
    }
    return QString();
}

QChar useLetter(Use u) {
    switch (u) {
    case Use::Outside: return '-';
    case Use::FreeBlank: return '.';
    case Use::FreeData: return 'o';
    case Use::Deleted: return 'x';
    case Use::Lost: return '!';
    case Use::System: return 'B';
    case Use::Directory: return 'D';
    case Use::Map: return 'M';
    case Use::File: return '#';
    case Use::Unreadable: return '?';
    }
    return '-';
}

bool useIsFree(Use u) { return u == Use::FreeBlank || u == Use::FreeData || u == Use::Deleted; }
bool useIsUsed(Use u) { return u == Use::Lost || u == Use::System || u == Use::Directory || u == Use::Map || u == Use::File; }

int UsageMap::trackOf(int cell) const {
    int lo = 0, hi = tracks.size() - 1;
    while (lo <= hi) {                                   // the last track starting at or before cell
        const int mid = (lo + hi) / 2;
        if (tracks[mid].first <= cell) lo = mid + 1; else hi = mid - 1;
    }
    if (hi < 0 || cell - tracks[hi].first >= tracks[hi].ids.size()) return -1;
    return hi;
}

int UsageMap::cellSize(int cell) const {
    const int t = trackOf(cell);
    return t < 0 ? 0 : tracks[t].sizes.value(cell - tracks[t].first);
}

QVector<UsageRun> UsageMap::runs() const {
    QVector<UsageRun> out;
    for (int i = 0; i < cells.size();) {
        const UsageCell &x = cells[i];
        const Use u = x.bad ? Use::Unreadable : x.use;
        int j = i + 1;
        while (j < cells.size()) {
            const UsageCell &y = cells[j];
            if ((y.bad ? Use::Unreadable : y.use) != u || y.owner != x.owner || y.mount != x.mount) break;
            ++j;
        }
        UsageRun r;
        r.first = i; r.count = j - i; r.use = u; r.owner = x.owner; r.mount = x.mount;
        r.unit = x.unit; r.lastUnit = cells[j - 1].unit;
        out.append(r);
        i = j;
    }
    return out;
}

int UsageMap::runOf(const QVector<UsageRun> &runs, int cell) const {
    int lo = 0, hi = runs.size() - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (runs[mid].first <= cell) lo = mid + 1; else hi = mid - 1;
    }
    return hi >= 0 && cell < runs[hi].first + runs[hi].count ? hi : -1;
}

QVector<UsageMap::Total> UsageMap::totals() const {
    QVector<Total> t(int(Use::Unreadable) + 1);
    for (const UsageTrack &tr : tracks)
        for (int i = 0; i < tr.ids.size(); ++i) {
            const UsageCell &c = cells[tr.first + i];
            Total &x = t[int(c.bad ? Use::Unreadable : c.use)];
            ++x.sectors;
            x.bytes += tr.sizes[i];
        }
    return t;
}

bool locateStoredIn(const device::RawLayout &l, qint64 off, int *cyl, int *head, int *idx, int *at, int *seclen) {
    if (!l.valid() || off < 0 || off >= l.bytes()) return false;
    const qint64 t0 = l.track0Bytes(), tb = l.trackBytes();
    qint64 in = 0;
    if (l.sideBySide) {
        *head = int(off / l.sideBytes());
        const qint64 s = off % l.sideBytes();
        if (s < t0) { *cyl = 0; in = s; }
        else { *cyl = 1 + int((s - t0) / tb); in = (s - t0) % tb; }
    } else if (off < t0 * l.heads) {
        *cyl = 0;
        *head = int(off / t0);
        in = off % t0;
    } else {
        const qint64 t = (off - t0 * l.heads) / tb;
        *cyl = 1 + int(t / l.heads);
        *head = int(t % l.heads);
        in = (off - t0 * l.heads) % tb;
    }
    *seclen = *cyl == 0 && l.t0sectrk > 0 ? l.t0seclen : l.seclen;
    *idx = int(in / *seclen);
    *at = int(in % *seclen);
    return true;
}

bool writeIfDifferent(device::Linear &lin, qint64 off, const QByteArray &bytes, bool *changed, QString *err) {
    *changed = false;
    QByteArray cur;
    if (!lin.read(off, bytes.size(), &cur, err)) return false;
    if (cur == bytes) return true;
    *changed = true;
    return lin.write(off, bytes, err);
}

namespace {

struct Mark {
    int mount = -1;
    bool nested = false;
    bool bySector = false;
    qint64 off = 0, len = 0;            // stored bytes
    int cyl = 0, head = 0, idx = 0;     // bySector
    Use use = Use::Outside;
    int owner = -1;
    qint64 unit = -1;                   // the unit of the run's first byte
    int unitBytes = 0;
    qint64 runPos = 0;                  // where this piece starts in the volume's run
    int keep = -1;
};

class Collector : public UsageSink {
public:
    Collector(UsageMap *m, QVector<Mark> *marks, int mount, bool nested) : m_map(m), m_marks(marks), m_mount(mount), m_nested(nested) {}
    QString unitName = "sector";

    int owner(const Path &path, const QString &label, bool deleted) override {
        m_map->owners.append(UsageOwner{m_mount, path, label, deleted});
        return m_map->owners.size() - 1;
    }
    void setUnitName(const QString &name) override { unitName = name; }
    void mark(const device::Linear &lin, qint64 off, qint64 len, Use use, int owner, qint64 unit, int unitBytes) override {
        add(lin, off, len, use, owner, unit, unitBytes, -1);
    }
    void markFree(const device::Linear &lin, qint64 off, qint64 len, const KeepRanges &keep, int deleted, qint64 unit,
                  int unitBytes) override {
        add(lin, off, len, deleted >= 0 ? Use::Deleted : Use::FreeBlank, deleted, unit, unitBytes, keepIndex(keep));
    }
    void markSector(int cyl, int head, int idx, Use use, int owner, qint64 unit) override {
        sector(cyl, head, idx, use, owner, unit, -1);
    }
    void markFreeSector(int cyl, int head, int idx, const KeepRanges &keep, int deleted, qint64 unit) override {
        sector(cyl, head, idx, deleted >= 0 ? Use::Deleted : Use::FreeBlank, deleted, unit, keepIndex(keep));
    }

private:
    int keepIndex(const KeepRanges &k) {
        if (k.isEmpty()) return -1;
        int i = m_map->keeps.indexOf(k);
        if (i < 0) { m_map->keeps.append(k); i = m_map->keeps.size() - 1; }
        return i;
    }
    void sector(int cyl, int head, int idx, Use use, int owner, qint64 unit, int keep) {
        Mark m;
        m.mount = m_mount; m.nested = m_nested; m.bySector = true;
        m.cyl = cyl; m.head = head; m.idx = idx; m.use = use; m.owner = owner; m.unit = unit; m.keep = keep;
        m_marks->append(m);
    }
    // The run in the Linear's numbering, cut where the side order moves to another track, as stored offsets.
    void add(const device::Linear &lin, qint64 off, qint64 len, Use use, int owner, qint64 unit, int unitBytes, int keep) {
        if (lin.isNull() || off < 0) return;
        len = qMin(len, lin.size() - off);
        qint64 pos = 0;
        while (pos < len) {
            quint64 room = 0;
            const qint64 s = qint64(lin.order().toFile(quint64(lin.base() + off + pos), &room));
            const qint64 n = qMin<qint64>(len - pos, qint64(qMin<quint64>(room, quint64(len - pos))));
            Mark m;
            m.mount = m_mount; m.nested = m_nested;
            m.off = s; m.len = n; m.use = use; m.owner = owner; m.unit = unit; m.unitBytes = unitBytes; m.runPos = pos;
            m.keep = keep;
            m_marks->append(m);
            pos += n;
        }
    }
    UsageMap *m_map;
    QVector<Mark> *m_marks;
    int m_mount;
    bool m_nested;
};

quint64 trackKey(int c, int h) { return quint64(quint32(c)) << 8 | quint64(h & 0xFF); }

// Lays a map's merge rules (usage.h) over one cell.
struct Merger {
    UsageMap *map;
    QVector<int> nth;
    void apply(int i, const Mark &m, qint64 unit) {
        UsageCell &x = map->cells[i];
        bool take;
        if (x.mount < 0) take = true;
        else if (m.nested && x.mount != m.mount) take = true;
        else if (useIsUsed(m.use) && useIsUsed(x.use)) {
            take = false;
            if (x.mount == m.mount && x.owner != m.owner) ++map->conflicts;
        } else if (useIsUsed(m.use)) take = true;
        else if (useIsUsed(x.use)) take = false;
        else take = x.mount == m.mount && m.use == Use::Deleted && x.use != Use::Deleted;
        if (!take) return;
        x.use = m.use;
        x.owner = m.owner;
        x.mount = qint8(m.mount);
        x.unit = qint32(unit);
        x.keep = qint8(m.keep);
        x.nth = m.owner >= 0 ? nth[m.owner]++ : -1;
    }
};

bool blankExcept(const QByteArray &d, const KeepRanges &keep) {
    if (keep.isEmpty()) {
        const char *p = d.constData();
        for (int i = 1; i < d.size(); ++i) if (p[i] != p[0]) return false;
        return true;
    }
    int first = -1;
    for (int i = 0; i < d.size(); ++i) {
        bool kept = false;
        for (const auto &k : keep) if (i >= k.first && i < k.second) { kept = true; break; }
        if (kept) continue;
        if (first < 0) first = quint8(d[i]);
        else if (quint8(d[i]) != first) return false;
    }
    return true;
}

} // namespace

// ------------------------------------------------------------------------------------------------- Disc

namespace {

// Reads and writes a cell of the map: through the physical view, or a raw file's stored bytes.
struct CellIo {
    device::Container *c;
    const UsageMap *map;
    device::RawLayout lay;
    bool read(int cell, QByteArray *out) const {
        const int t = map->trackOf(cell);
        if (t < 0) return false;
        const UsageTrack &tr = map->tracks[t];
        const int i = cell - tr.first;
        if (!map->synthetic) return c->read(tr.cyl, tr.head, i, out);
        QString e;
        return c->readStored(lay.trackOffset(tr.cyl, tr.head) + qint64(i) * tr.sizes[i], tr.sizes[i], out, &e);
    }
    bool write(int cell, const QByteArray &d, QString *err) const {
        const int t = map->trackOf(cell);
        if (t < 0) { *err = "no such sector"; return false; }
        const UsageTrack &tr = map->tracks[t];
        const int i = cell - tr.first;
        if (!map->synthetic) return c->write(tr.cyl, tr.head, i, d, err);
        return c->writeStored(lay.trackOffset(tr.cyl, tr.head) + qint64(i) * tr.sizes[i], d, err);
    }
};

device::RawLayout drawingLayout(const device::Container &c, const device::RawLayout &given) {
    if (given.valid()) return given;
    device::RawLayout l;
    l.seclen = 256;
    l.sectrk = 16;
    l.heads = 1;
    l.firstId = 0;
    l.cyls = int(qMax<qint64>(1, (c.storedSize() + 4095) / 4096));
    return l;
}

// Where a cell's bytes lie in a raw file's stored bytes (as CellIo reads them), -1 if nowhere.
qint64 storedOffset(const device::Container *c, const UsageMap &map, const device::RawLayout &lay, const UsageTrack &t, int i) {
    if (map.synthetic) return lay.trackOffset(t.cyl, t.head) + qint64(i) * t.sizes[i];
    const device::Sector *s = c->sector(t.cyl, t.head, i);
    return s ? s->fileOffset : -1;
}

// Runs through the cells of a raw file for which want(cell) holds, reading those next to each other in the file
// together (up to 1 MB at a time), and gives each to f with its bytes. f returns false to stop.
bool forStoredRuns(const device::Container *c, const UsageMap &map, const device::RawLayout &lay,
                   const std::function<bool(int)> &want, const std::function<bool(int, const QByteArray &)> &f) {
    const qint64 Chunk = 1 << 20;
    qint64 runStart = -1, runEnd = -1;
    QVector<QPair<int, int>> runCells;            // cell, its size
    bool ok = true;
    auto flush = [&] {
        if (runCells.isEmpty() || !ok) { runCells.clear(); return; }
        QByteArray d;
        QString e;
        if (c->readStored(runStart, runEnd - runStart, &d, &e) && d.size() == runEnd - runStart) {
            qint64 at = 0;
            for (const auto &rc : runCells) {
                if (!f(rc.first, d.mid(int(at), rc.second))) { ok = false; break; }
                at += rc.second;
            }
        }
        runCells.clear();
        runStart = runEnd = -1;
    };
    for (const UsageTrack &t : map.tracks) {
        for (int i = 0; i < t.ids.size() && ok; ++i) {
            const qint64 off = storedOffset(c, map, lay, t, i);
            if (off < 0 || !want(t.first + i)) { flush(); continue; }
            if (off != runEnd || runEnd - runStart + t.sizes[i] > Chunk) { flush(); runStart = runEnd = off; }
            runCells.append(qMakePair(t.first + i, t.sizes[i]));
            runEnd += t.sizes[i];
        }
    }
    flush();
    return ok;
}

} // namespace

bool Disc::sectorBytes(const UsageMap &map, int cell, QByteArray *out) const {
    out->clear();
    if (!m_c || cell < 0 || cell >= map.cells.size() || map.cells[cell].bad) return false;
    const CellIo io{m_c, &map, map.synthetic ? drawingLayout(*m_c, m_mapLayout) : device::RawLayout()};
    return io.read(cell, out);
}

namespace {

// Draws a disc's map in stages, in this order: its tracks, what the volumes mark on them, then what free space holds.
class MapBuilder {
public:
    MapBuilder(device::Container *c, UsageMap *map) : m_c(c), m_map(map) { m_haveStored = c->storedLayout(&m_lay); }
    void tracksAsRecorded();
    void tracksDrawn(const device::RawLayout &lay);
    void place(const QVector<Mark> &marks);
    void lookAtFreeSpace();

private:
    UsageTrack *addTrack(int cyl, int head);
    bool placeSector(Merger *merge, const Mark &m) const;
    bool placeRun(Merger *merge, const Mark &m) const;
    void lookAt(int cell, const QByteArray &bytes);

    device::Container *m_c;
    UsageMap *m_map;
    device::RawLayout m_lay;             // how the stored bytes lie on the tracks, when that is known
    bool m_haveStored = false;
    QHash<quint64, int> m_trackIndex;    // trackKey -> index in m_map->tracks
};

UsageTrack *MapBuilder::addTrack(int cyl, int head) {
    UsageTrack t;
    t.cyl = cyl;
    t.head = head;
    t.first = m_map->cells.size();
    m_trackIndex.insert(trackKey(cyl, head), m_map->tracks.size());
    m_map->tracks.append(t);
    return &m_map->tracks.last();
}

// The tracks and sectors the container has.
void MapBuilder::tracksAsRecorded() {
    for (int cyl = 0; cyl < m_c->cylinders(); ++cyl)
        for (int head = 0; head < m_c->heads(); ++head) {
            const int n = m_c->sectorCount(cyl, head);
            if (n <= 0) continue;
            UsageTrack *t = addTrack(cyl, head);
            for (int i = 0; i < n; ++i) {
                const device::Sector *s = m_c->sector(cyl, head, i);
                t->ids.append(s ? s->r : i);
                t->sizes.append(s ? s->size : 0);
                UsageCell cell;
                cell.bad = !m_c->sectorUsable(cyl, head, i);
                m_map->cells.append(cell);
            }
        }
}

// Rows of a layout given, for a raw file: its stored bytes cut into them.
void MapBuilder::tracksDrawn(const device::RawLayout &lay) {
    m_lay = lay;
    m_haveStored = true;
    m_map->synthetic = true;
    for (int cyl = 0; cyl < lay.cyls; ++cyl)
        for (int head = 0; head < lay.heads; ++head) {
            UsageTrack *t = addTrack(cyl, head);
            const bool own0 = cyl == 0 && lay.t0sectrk > 0;
            const int n = own0 ? lay.t0sectrk : lay.sectrk, size = own0 ? lay.t0seclen : lay.seclen;
            for (int i = 0; i < n; ++i) {
                t->ids.append(lay.firstId + i);
                t->sizes.append(size);
                m_map->cells.append(UsageCell());
            }
        }
    // a stored view shorter than the layout: the sectors past its end can't be read
    const qint64 size = m_c->storedSize();
    for (const UsageTrack &t : std::as_const(m_map->tracks))
        for (int i = 0; i < t.ids.size(); ++i)
            if (lay.trackOffset(t.cyl, t.head) + qint64(i + 1) * t.sizes[i] > size)
                m_map->cells[t.first + i].bad = true;
}

void MapBuilder::place(const QVector<Mark> &marks) {
    Merger merge{m_map, QVector<int>(m_map->owners.size(), 0)};
    bool unplaced = false;
    for (const Mark &m : marks)
        if (!(m.bySector ? placeSector(&merge, m) : placeRun(&merge, m))) unplaced = true;
    if (unplaced) m_map->notes << "some sectors the filesystem names are not on the disc";
}

// false: not on the disc, or not all of it.
bool MapBuilder::placeSector(Merger *merge, const Mark &m) const {
    const int t = m_trackIndex.value(trackKey(m.cyl, m.head), -1);
    if (t < 0 || m.idx < 0 || m.idx >= m_map->tracks[t].ids.size()) return false;
    merge->apply(m_map->tracks[t].first + m.idx, m, m.unit);
    return true;
}

// The same for a run of stored bytes: every sector it covers, one covered in part only when it is in use.
bool MapBuilder::placeRun(Merger *merge, const Mark &m) const {
    if (!m_haveStored) return false;
    const qint64 end = m.off + m.len;
    for (qint64 s = m.off; s < end;) {
        int cyl, head, idx, at, sl;
        if (!locateStoredIn(m_lay, s, &cyl, &head, &idx, &at, &sl)) return false;
        const qint64 start = s - at, stop = start + sl;
        const int t = m_trackIndex.value(trackKey(cyl, head), -1);
        const bool whole = start >= m.off && stop <= end;
        if (t >= 0 && idx < m_map->tracks[t].ids.size() && (whole || !useIsFree(m.use))) {
            const qint64 unit = m.unit < 0 || m.unitBytes <= 0
                                    ? m.unit
                                    : m.unit + (m.runPos + qMax<qint64>(0, start - m.off)) / m.unitBytes;
            merge->apply(m_map->tracks[t].first + idx, m, unit);
        }
        s = stop;
    }
    return true;
}

void MapBuilder::lookAt(int cell, const QByteArray &bytes) {
    UsageCell &c = m_map->cells[cell];
    if (!blankExcept(bytes, c.keep >= 0 ? m_map->keeps[c.keep] : KeepRanges())) c.use = Use::FreeData;
}

// Free space: blank, or holding old data.
void MapBuilder::lookAtFreeSpace() {
    const auto candidate = [this](int i) {
        return m_map->cells[i].use == Use::FreeBlank && !m_map->cells[i].bad;
    };
    if (m_map->synthetic || m_c->kind() == device::Kind::Raw) {
        // A raw file (a hard disc is millions of sectors): free sectors next to each other in the file are read
        // together. A raw file with tracks of its own (a CP/M hard disc of 128-byte sectors) gives each sector's
        // place in the file; its staged writes are in the stored bytes too.
        forStoredRuns(m_c, *m_map, m_lay, candidate, [this](int i, const QByteArray &d) {
            lookAt(i, d);
            return true;
        });
        return;
    }
    const CellIo io{m_c, m_map, m_lay};
    for (int i = 0; i < m_map->cells.size(); ++i) {
        if (!candidate(i)) continue;
        QByteArray d;
        if (io.read(i, &d)) lookAt(i, d);
    }
}

// What every mounted volume says of its sectors; the map gets their owners, unit names and what can't be shown.
QVector<Mark> collectMarks(const QVector<Disc::Mount> &mounts, UsageMap *out) {
    QVector<Mark> marks;
    for (int m = 0; m < mounts.size(); ++m) {
        const Disc::Mount &mt = mounts[m];
        out->units.append("sector");
        if (!mt.vol) continue;
        if (!mt.vol->hasUsage()) {
            out->notes << QString("%1: no disc map for %2").arg(mt.label, mt.vol->fsId().toUpper());
            continue;
        }
        Collector col(out, &marks, m, mt.nested);
        QString e;
        if (!mt.vol->usage(&col, &e)) {
            out->notes << mt.label + ": " + e;
            continue;
        }
        out->units[m] = col.unitName;
    }
    return marks;
}

} // namespace

bool Disc::usage(UsageMap *out, QString *err) const {
    *out = UsageMap();
    if (!m_c) { *err = m_s ? "a tape has no disc map" : "no disc"; return false; }
    if (!m_c->isOpen()) { *err = "no disc"; return false; }
    MapBuilder build(m_c, out);
    // a raw file is drawn in the program's map layout when it gives one, even when the file has tracks of its own (a
    // UniFLEX disc opened as one 512-byte block a track): the layout is only how the stored bytes are cut into rows
    const bool drawn = m_c->kind() == device::Kind::Raw && m_mapLayout.valid();
    if (m_c->hasPhysical() && !drawn) build.tracksAsRecorded();
    else build.tracksDrawn(drawingLayout(*m_c, m_mapLayout));
    build.place(collectMarks(m_mounts, out));
    build.lookAtFreeSpace();
    *err = QString();
    return true;
}

namespace {

// Which volumes' free space may be cleared; the others are named in result->skipped, with the reason.
QVector<bool> clearable(const QVector<Disc::Mount> &mounts, const std::function<bool(int, QString *)> &writable,
                        WipeResult *result) {
    QVector<bool> can(mounts.size(), false);
    for (int m = 0; m < mounts.size(); ++m) {
        const Disc::Mount &mt = mounts[m];
        if (!mt.vol) continue;
        QString why;
        if (writable) {
            can[m] = writable(m, &why);
        } else {
            can[m] = !mt.readOnly;
            why = mt.readOnlyWhy.isEmpty() ? QString("read-only") : mt.readOnlyWhy;
        }
        if (can[m] && !mt.vol->hasUsage()) {
            can[m] = false;
            why = "no disc map for " + mt.vol->fsId().toUpper();
        }
        if (!can[m]) result->skipped << mt.label + ": " + (why.isEmpty() ? QString("read-only") : why);
    }
    return can;
}

// Fills the free sectors of the volumes that may be cleared (can), but for the bytes the map says to keep.
class FreeSpaceFiller {
public:
    FreeSpaceFiller(device::Container *c, const UsageMap &map, const device::RawLayout &lay,
                    const QVector<Disc::Mount> &mounts, const QVector<bool> &can, quint8 fill, WipeResult *result)
        : m_c(c), m_map(map), m_lay(lay), m_io{c, &map, lay}, m_mounts(mounts), m_can(can), m_fill(fill),
          m_result(result) {}
    bool run(QString *err);

private:
    bool wanted(int i) const;
    bool fill(int i, const QByteArray &d, QString *err);

    device::Container *m_c;
    const UsageMap &m_map;
    const device::RawLayout m_lay;
    const CellIo m_io;
    const QVector<Disc::Mount> &m_mounts;
    const QVector<bool> &m_can;
    const quint8 m_fill;
    WipeResult *m_result;
};

bool FreeSpaceFiller::wanted(int i) const {
    const UsageCell &c = m_map.cells[i];
    return useIsFree(c.use) && !c.bad && c.mount >= 0 && m_can[c.mount];
}

// d: what cell i holds now. A cell that holds the fill already isn't written.
bool FreeSpaceFiller::fill(int i, const QByteArray &d, QString *err) {
    const UsageCell &c = m_map.cells[i];
    QByteArray w(d.size(), char(m_mounts[c.mount].vol->storedFill(m_fill)));
    if (c.keep >= 0)
        for (const auto &k : m_map.keeps.at(c.keep))
            for (int b = qMax(0, k.first); b < qMin(k.second, d.size()); ++b) w[b] = d[b];
    if (w == d) return true;
    for (int b = 0; b < d.size(); ++b)
        if (w[b] != d[b]) ++m_result->bytes;
    ++m_result->sectors;
    return m_io.write(i, w, err);
}

bool FreeSpaceFiller::run(QString *err) {
    if (m_map.synthetic || m_c->kind() == device::Kind::Raw)
        // a raw file's free sectors read a run at a time (as the map reads them); a write stages only its own
        return forStoredRuns(m_c, m_map, m_lay, [this](int i) { return wanted(i); },
                             [this, err](int i, const QByteArray &d) { return fill(i, d, err); });
    for (int i = 0; i < m_map.cells.size(); ++i) {
        if (!wanted(i)) continue;
        QByteArray d;
        if (!m_io.read(i, &d)) continue;
        if (!fill(i, d, err)) return false;
    }
    return true;
}

} // namespace

// Stages the clearing: the free sectors of the volumes that may be cleared (can), and their deleted entries.
bool Disc::stageWipe(const WipeOptions &o, const QVector<bool> &can, WipeResult *result, QString *err) {
    UsageMap map;
    if (!usage(&map, err)) return false;
    device::RawLayout lay;
    if (map.synthetic) lay = drawingLayout(*m_c, m_mapLayout);
    if (!FreeSpaceFiller(m_c, map, lay, m_mounts, can, o.fill, result).run(err)) return false;
    if (!o.deletedEntries) return true;
    for (int m = 0; m < m_mounts.size(); ++m) {
        if (!can[m]) continue;
        QString why;
        if (!m_mounts[m].vol->eraseDeleted(result, &why)) {
            *err = m_mounts[m].label + ": " + why;
            return false;
        }
    }
    return true;
}

bool Disc::wipe(const WipeOptions &o, WipeResult *result, QString *err, bool dryRun,
                const std::function<bool(int, QString *)> &writable) {
    *result = WipeResult();
    if (!m_c) { *err = "a tape has no free space to clear"; return false; }
    if (!m_c->writable()) { *err = "the image is read-only"; return false; }
    const QVector<bool> can = clearable(m_mounts, writable, result);
    if (!can.contains(true)) {
        *err = "nothing on the disc can be cleared (" + result->skipped.join("; ") + ")";
        return false;
    }

    const std::shared_ptr<const void> before = m_s->stagedState();
    QString e;
    const bool ok = stageWipe(o, can, result, &e);
    if (!ok || dryRun) {
        m_s->restoreStaged(before);
        reloadAll(nullptr);
        if (!ok) *err = e;
        return ok;
    }
    QString re;
    if (!reloadAll(&re)) {
        m_s->restoreStaged(before);
        reloadAll(nullptr);
        *err = "reading the disc again failed: " + re;
        return false;
    }
    return true;
}

} // namespace fs
} // namespace dw
