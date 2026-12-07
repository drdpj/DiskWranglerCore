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
#pragma once

// The disc map (docs/design.md, "Disc map"; plan discmap.md). QtCore only.
//
// A UsageMap says what every sector of a disc holds: one cell per sector, in tracks (cylinder and head) as the
// container has them, each cell of one kind (Use), most of them owned by a file or a deleted file's old entry.
// Disc::usage() builds it: it lays out the cells from the container, asks each mount's volume to report its sectors
// into a UsageSink (Volume::usage), and merges the reports. Disc::wipe() clears what the map calls free.
//
// How the reports of several mounts are merged (the DOS Plus partition inside an ADFS file, Acorn's 640K disc that
// is ADFS and DOS Plus at once, DFS sides, CP/M sides):
//  * A nested mount (Disc::Mount::nested: one that lies inside a file of an earlier mount, as the DOS Plus partition
//    lies in $.DOS.DRIVE_C) replaces whatever the earlier mounts said about the sectors it reports.
//  * Otherwise a sector some mount uses is never free, whatever another mount says; between two uses the first
//    mount's stays. So a disc two filesystems share (the 640K hybrid) is cleared only where neither uses it.
//  * Within one mount a use beats free, and a deleted file's data beats plain free space.
// A volume reports free space only for sectors it covers whole; a sector partly free is left alone.

#include <QByteArray>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <diskwrangler/device/container.h>
#include <diskwrangler/device/linear.h>
#include <diskwrangler/fs/volume.h>

namespace dw {
namespace fs {

// What a sector holds. The order matters only for drawing a run of sectors as one cell (Disc map of a hard disc):
// the highest kind in the run is shown.
enum class Use : quint8 {
    Outside,        // no volume says anything about it
    FreeBlank,      // free, every byte the same (apart from bytes the filesystem keeps there)
    FreeData,       // free, but holding old data
    Deleted,        // free, still holding a deleted file's data as its old entry says
    Lost,           // marked in use, but no file owns it
    System,         // boot tracks, reserved sectors, a boot loader
    Directory,      // catalogue, directory, SIR, fdns
    Map,            // free space map, FAT, allocation map, free-list blocks
    File,           // a file's data (or its index or map sectors)
    Unreadable,     // the container holds no good data for it (missing, a CRC error, duplicate IDs)
};
QString useName(Use u);                 // "free (blank)", "deleted file" ...
QChar useLetter(Use u);                 // the map's text: '.', 'o', 'x', '!', 'B', 'D', 'M', '#', '?', '-'
bool useIsFree(Use u);                  // FreeBlank, FreeData, Deleted: what a wipe fills
bool useIsUsed(Use u);                  // Lost, System, Directory, Map, File

// A file, or a deleted file's old entry, owning some sectors.
struct UsageOwner {
    int mount = -1;
    Path path;                          // a deleted file: its directory and its name as far as it is known
    QString label;                      // what to call it ("A.BOOT", "?ORD.COM (deleted)"); empty: path as shown
    bool deleted = false;
};

struct UsageTrack {
    int cyl = 0, head = 0;
    int first = 0;                      // its first cell in UsageMap::cells
    QVector<int> ids;                   // the sector IDs, in the cells' order (ascending ID)
    QVector<int> sizes;                 // each sector's size in bytes
};

struct UsageCell {
    qint32 owner = -1;                  // into UsageMap::owners
    qint32 unit = -1;                   // the volume's own number for it (logical sector, block, cluster), -1 none
    qint32 nth = -1;                    // its place among its owner's cells, from 0
    Use use = Use::Outside;
    qint8 mount = -1;                   // the mount whose report it took
    qint8 keep = -1;                    // free: which of UsageMap::keeps says the bytes the filesystem keeps there
    bool bad = false;                   // unreadable (shown as such; never written)
};

// The ranges [first, second) of a sector's bytes that a wipe leaves as they are (FLEX's links, UniFLEX's free list).
typedef QVector<QPair<int, int>> KeepRanges;

// A stretch of cells next to each other (in the map's order: track by track) of one kind, one owner and one mount.
struct UsageRun {
    int first = 0, count = 0;
    Use use = Use::Outside;             // Unreadable for a bad cell
    int owner = -1, mount = -1;
    qint64 unit = -1, lastUnit = -1;    // the volume's numbers of its first and last cells
};

class UsageMap {
public:
    QVector<UsageTrack> tracks;
    QVector<UsageCell> cells;
    QVector<UsageOwner> owners;
    QVector<KeepRanges> keeps;
    QStringList units;                  // per mount: what UsageCell::unit counts ("sector", "block", "cluster")
    QStringList notes;                  // what the map couldn't show ("DOS: no disc map for this filesystem")
    int conflicts = 0;                  // sectors two files (or two mounts) both claimed
    bool synthetic = false;             // the tracks are the program's layout (a raw file with none of its own)

    int trackOf(int cell) const;        // the track holding a cell, -1 if none
    struct Total { int sectors = 0; qint64 bytes = 0; };
    QVector<Total> totals() const;      // by Use, indexed int(Use)
    int cellSize(int cell) const;
    QVector<UsageRun> runs() const;     // the whole map as runs (map --runs, the window's list for a hard disc)
    int runOf(const QVector<UsageRun> &runs, int cell) const;   // the run holding a cell, -1 if none
};

// What a volume fills in Volume::usage. Marks name sectors of the volume's own disc by bytes of a Linear (any slice
// of the disc's) or by physical sector; each says what the sectors hold, who owns them (owner(), or -1), and the
// volume's own unit number of the first one (unitBytes long each, so later sectors count on).
class UsageSink {
public:
    virtual ~UsageSink() = default;
    virtual int owner(const Path &path, const QString &label = QString(), bool deleted = false) = 0;
    virtual void setUnitName(const QString &name) = 0;            // default "sector"
    // [off, off + len) of lin, in its own numbering.
    virtual void mark(const device::Linear &lin, qint64 off, qint64 len, Use use, int owner = -1, qint64 unit = -1,
                      int unitBytes = 0) = 0;
    // Free space, by bytes of lin. keep: bytes of each sector a wipe leaves alone. deleted >= 0: a deleted file's owner.
    virtual void markFree(const device::Linear &lin, qint64 off, qint64 len, const KeepRanges &keep = {}, int deleted = -1,
                          qint64 unit = -1, int unitBytes = 0) = 0;
    // One physical sector (index in ascending-ID order), for a volume that addresses sectors itself (CP/M).
    virtual void markSector(int cyl, int head, int idx, Use use, int owner = -1, qint64 unit = -1) = 0;
    virtual void markFreeSector(int cyl, int head, int idx, const KeepRanges &keep = {}, int deleted = -1, qint64 unit = -1) = 0;
};

struct WipeOptions {
    quint8 fill = 0xE5;
    bool deletedEntries = true;         // also erase deleted files' directory entries (Volume::eraseDeleted)
};

struct WipeResult {
    int sectors = 0;                    // sectors written (only those whose bytes changed)
    qint64 bytes = 0;                   // bytes changed in them
    int entries = 0;                    // deleted directory entries erased
    QStringList skipped;                // mounts left alone, and why ("DOS: read-only")
};

// The helper for Volume::eraseDeleted: writes bytes at off of lin only if they differ from what is there. true: done
// (*changed says whether anything was written).
bool writeIfDifferent(device::Linear &lin, qint64 off, const QByteArray &bytes, bool *changed, QString *err);

// Where stored byte off of a container laid out as l lies (raw layouts side after side too). false: beyond it.
bool locateStoredIn(const device::RawLayout &l, qint64 off, int *cyl, int *head, int *idx, int *at, int *seclen);

} // namespace fs
} // namespace dw
