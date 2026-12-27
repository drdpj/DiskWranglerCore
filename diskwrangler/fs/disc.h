/*
 * Discs and transactions - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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

// A Disc is an opened image: one container and the volumes mounted on it (ADFS and the DOS Plus partition inside
// it; DFS side 0 and side 2; one CP/M volume, or one per side). QtCore only. It can stand on something else whose
// changes are staged (device::Staged): a tape image (tape::TapeFile), which has no container (setStaged).
//
// Every change to any volume is staged in the container, so a transaction is simply: take the container's
// snapshot, run the change, and if it fails put the snapshot back and have every volume reload what it caches.
// It is the only rollback there is: the filesystem classes keep no snapshot of their own (step 6b).

#include <QString>
#include <QVector>
#include <functional>
#include <memory>

#include <diskwrangler/device/container.h>
#include <diskwrangler/device/staged.h>
#include <diskwrangler/fs/usage.h>
#include <diskwrangler/fs/volume.h>

namespace dw {
namespace fs {

class Disc {
public:
    struct Mount {
        Mount() = default;
        Mount(const QString &l, std::shared_ptr<Volume> v, bool ro = false, const QString &why = QString(),
              const QString &g = QString())
            : label(l), vol(std::move(v)), readOnly(ro), readOnlyWhy(why), group(g) {}
        QString label;                   // "ADFS", "DOS", "drive 0", "side 1" ...
        std::shared_ptr<Volume> vol;
        bool readOnly = false;
        QString readOnlyWhy;
        QString group;                   // mounts with the same group show as several roots in one tree (DFS sides);
                                         // different groups as tabs (ADFS / DOS)
        // Whether the staged writes touch this mount (validateTouched). Empty: any staged write does (the mount
        // takes the whole disc). Acorn's DOS Plus partition inside ADFS gives its own region.
        std::function<bool()> touched;
        // The mount lies inside a file of an earlier mount (the DOS Plus partition in ADFS's $.DOS.DRIVE_C): on the
        // disc map its report replaces what the earlier mounts said about its sectors (usage.h).
        bool nested = false;
    };

    // The container must outlive the Disc. (An app's image class may own it: Acorn's Adfs::Image does.)
    explicit Disc(device::Container *c = nullptr) : m_c(c), m_s(c) {}
    device::Container *container() const { return m_c; }          // nullptr for a tape
    void setContainer(device::Container *c) { m_c = c; m_s = c; }
    // What the transactions take and put back: the container, or a tape image (which must outlive the Disc).
    device::Staged *staged() const { return m_s; }
    void setStaged(device::Staged *s) { m_c = nullptr; m_s = s; }

    QVector<Mount> &mounts() { return m_mounts; }
    const QVector<Mount> &mounts() const { return m_mounts; }
    // What to tell the user when both sides of the disc hold the same data, or empty: a drive or a program that read
    // side 0 twice leaves an image like that, with nothing else wrong with it. Not for a disc without files: a formatted
    // one can have the same system tracks on both sides. (validateAll adds it to its info, so Check disc shows it.)
    QString sameSidesWarning() const;
    void addMount(const Mount &m) { m_mounts.append(m); }
    void clearMounts() { m_mounts.clear(); }
    Volume *volume(int i) const { return i >= 0 && i < m_mounts.size() ? m_mounts[i].vol.get() : nullptr; }

    // Runs f; if it fails (returns false), the staged writes are put back as they were and every volume reloads,
    // so the disc is exactly as before. err: f's error, or the reload's if that failed too.
    bool transact(const std::function<bool(QString *)> &f, QString *err);
    // Every mount's check(), with the mount's label in front of each line. Errors veto a commit. perMount (if given)
    // gets each mount's own report, in mount order, as check() gave it (an empty one for a mount with no volume).
    Report validateAll(QVector<Report> *perMount = nullptr) const;
    // The same for the mounts the staged writes touch (Mount::touched); the others are left out (an empty report in
    // perMount). A window lets only a volume its changes touch veto a save (an untouched DOS partition with errors,
    // opened read-only, doesn't stop an ADFS change being saved); the command line checks every mount (validateAll).
    Report validateTouched(QVector<Report> *perMount = nullptr) const;
    // Saves: validateAll() (as SaveOptions::validate, before anything else), then the container's checked save.
    // o.validate and o.verify are kept and run as well. Every volume reloads afterwards.
    bool commit(device::Container::SaveOptions o, QString *err);
    // The same for a disc on something other than a container (a tape): validateAll(), refusing the save on an error
    // as commit() does, then save (the program's checked save of its tape), then every volume reloads.
    bool commitWith(const std::function<bool(QString *err)> &save, QString *err);
    bool dirty() const { return m_s && m_s->hasPending(); }
    void revert();                       // drops the staged writes; every volume reloads

    // ----- the disc map (usage.h)
    // What every sector holds, from every mount's Volume::usage, merged as usage.h says. false: no container (a tape),
    // or the container's sectors can't be laid out. A mount whose volume has no map is named in out->notes.
    bool usage(UsageMap *out, QString *err) const;
    // The tracks to draw a raw file in (Acorn's raw images, which have no layout of its own; a UniFLEX disc, opened as
    // one block a track): its stored bytes cut into these tracks, the map synthetic. Given, it is used for a raw file
    // even when the file has a layout of its own. Default: none (a raw file with a layout is drawn in it; one without,
    // 16 sectors of 256 bytes a row).
    void setMapLayout(const device::RawLayout &l) { m_mapLayout = l; }
    // The bytes of one cell of a map this disc made (staged writes included). false: the sector can't be read.
    bool sectorBytes(const UsageMap &map, int cell, QByteArray *out) const;
    device::RawLayout mapLayout() const { return m_mapLayout; }
    // Clears unused space, in one transaction: every sector the map calls free (free, holding old data, or a deleted
    // file's) in a mount that can be changed is filled with o.fill (as its volume stores it, Volume::storedFill; apart
    // from the bytes its volume keeps), writing
    // only sectors whose bytes change; then, with o.deletedEntries, each such mount's Volume::eraseDeleted. writable
    // says which mounts can be changed (default: not Mount::readOnly); the others are listed in result->skipped.
    // dryRun: everything is worked out and counted, then put back. false: nothing was changed (err).
    bool wipe(const WipeOptions &o, WipeResult *result, QString *err, bool dryRun = false,
              const std::function<bool(int mount, QString *why)> &writable = {});

private:
    Report validate(bool touchedOnly, QVector<Report> *perMount) const;
    bool reloadAll(QString *err);
    bool stageWipe(const WipeOptions &o, const QVector<bool> &can, WipeResult *result, QString *err);
    device::Container *m_c = nullptr;
    device::Staged *m_s = nullptr;                   // m_c, or a tape
    QVector<Mount> m_mounts;
    device::RawLayout m_mapLayout;
};

} // namespace fs
} // namespace dw
