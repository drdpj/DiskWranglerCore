// Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
// usagetest: the disc map and clearing unused space (fs/usage.h, Disc::usage, Disc::wipe) on discs made here. DFS
// single and double-sided as raw files drawn in a layout the program gives, DFS in an ImageDisk container (its own
// tracks), FAT with deleted entries before and after live ones, and the rules for several mounts: a FAT volume nested
// in a file of another volume, and the same volume not nested (two filesystems sharing a disc). After every wipe: only
// free sectors and deleted entries changed, every file reads the same, the volume checks clean, and a second wipe
// changes nothing. QtCore only.
#include "testfiles.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>
#include <diskwrangler/device/container.h>
#include <diskwrangler/device/linear.h>
#include <diskwrangler/fs/dfs/dfsvolume.h>
#include <diskwrangler/fs/disc.h>
#include <diskwrangler/fs/fat/fatvolume.h>
#include <diskwrangler/fs/usage.h>

using namespace dw;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("  FAIL: %s\n", qPrintable(QString(msg))); ++failures; } else printf("  ok: %s\n", qPrintable(QString(msg))); } while (0)

static void spit(const QString &p, const QByteArray &d) { QFile f(p); openOrStop(f, QIODevice::WriteOnly); f.write(d); }

static QByteArray catalogue(quint32 sectors, const char *title) {
    QByteArray c(512, 0);
    const QByteArray t = QByteArray(title).leftJustified(12, ' ');
    c.replace(0, 8, t.left(8));
    c.replace(256, 4, t.mid(8, 4));
    c[256 + 6] = char((sectors >> 8) & 3);
    c[256 + 7] = char(sectors & 0xFF);
    return c;
}

static QByteArray blankPc720() {
    QByteArray img(737280, 0);
    const unsigned char bpb[] = {0xEB, 0x3C, 0x90, 'M', 'S', 'D', 'O', 'S', '5', '.', '0', 0x00, 0x02, 2, 1, 0, 2, 112, 0,
                                 0xA0, 0x05, 0xF9, 3, 0, 9, 0, 2, 0};
    img.replace(0, int(sizeof(bpb)), QByteArray(reinterpret_cast<const char *>(bpb), int(sizeof(bpb))));
    img[510] = char(0x55); img[511] = char(0xAA);
    for (int fat : {1, 4}) { img[fat * 512] = char(0xF9); img[fat * 512 + 1] = char(0xFF); img[fat * 512 + 2] = char(0xFF); }
    return img;
}

static device::RawLayout layout(int seclen, int sectrk, int cyls, int heads, int firstId = 0) {
    device::RawLayout l;
    l.seclen = seclen; l.sectrk = sectrk; l.cyls = cyls; l.heads = heads; l.firstId = firstId;
    return l;
}

static int count(const fs::UsageMap &m, fs::Use u) {
    int n = 0;
    for (const fs::UsageCell &c : m.cells) if (!c.bad && c.use == u) ++n;
    return n;
}

static int ownerNamed(const fs::UsageMap &m, const QString &name) {
    for (int i = 0; i < m.owners.size(); ++i) if (m.owners[i].path.name() == name) return i;
    return -1;
}

static QVector<int> cellsOf(const fs::UsageMap &m, int owner) {
    QVector<int> v;
    for (int i = 0; i < m.cells.size(); ++i) if (m.cells[i].owner == owner) v << i;
    return v;
}

// Every file of every mount, read: path -> bytes
static QMap<QString, QByteArray> contents(const fs::Disc &d) {
    QMap<QString, QByteArray> out;
    for (int m = 0; m < d.mounts().size(); ++m) {
        const fs::Volume *v = d.volume(m);
        std::function<void(const fs::Path &)> walk = [&](const fs::Path &dir) {
            QVector<fs::Entry> l;
            QString e;
            if (!v->list(dir, &l, &e)) { out[QString("%1:%2 LIST FAILED").arg(m).arg(dir.toString())] = e.toUtf8(); return; }
            for (const fs::Entry &x : std::as_const(l)) {
                const fs::Path p = dir.child(x.name);
                if (x.isDir()) { walk(p); continue; }
                QByteArray b;
                if (!v->read(p, &b, &e)) b = "READ FAILED " + e.toUtf8();
                out[QString("%1:%2").arg(m).arg(p.toString())] = b;
            }
        };
        walk(fs::Path());
    }
    return out;
}

// Every cell's bytes, as the map lays them out.
static QVector<QByteArray> cellBytes(const fs::Disc &d, device::Container &c, const fs::UsageMap &m) {
    QVector<QByteArray> out(m.cells.size());
    for (const fs::UsageTrack &tr : m.tracks)
        for (int i = 0; i < tr.ids.size(); ++i) {
            QString e;
            if (m.synthetic) {
                const device::RawLayout l = d.mapLayout();
                c.readStored(l.trackOffset(tr.cyl, tr.head) + qint64(i) * tr.sizes[i], tr.sizes[i], &out[tr.first + i], &e);
            } else c.read(tr.cyl, tr.head, i, &out[tr.first + i]);
        }
    return out;
}

// What a wipe must leave: files the same, the volumes clean, every sector used as before; a sector the map called
// free (in a mount that was cleared: cleared) now all the fill byte, every other sector byte for byte as before, apart
// from directory sectors (where deleted entries are erased).
static void checkWipe(const char *what, fs::Disc &d, device::Container &c, const fs::UsageMap &before,
                      const QVector<QByteArray> &bytesBefore, const QMap<QString, QByteArray> &files, quint8 fill,
                      const QVector<int> &cleared = {}, const QString &holder = QString()) {
    fs::UsageMap after;
    QString err;
    CHECK(d.usage(&after, &err), QString("%1: the map after: %2").arg(what, err));
    QMap<QString, QByteArray> now0 = contents(d), was = files;
    if (!holder.isEmpty()) { now0.remove(holder); was.remove(holder); }      // the file holding a nested volume
    CHECK(now0 == was, QString("%1: every file reads the same%2").arg(what, holder.isEmpty() ? QString() : " (but " + holder + ")"));
    CHECK(d.validateAll().ok(), QString("%1: the disc checks clean: %2").arg(what, d.validateAll().errors.join("; ")));
    bool sameUse = after.cells.size() == before.cells.size();
    for (int i = 0; sameUse && i < before.cells.size(); ++i) {
        const fs::Use a = before.cells[i].use, b = after.cells[i].use;
        if (fs::useIsFree(a) != fs::useIsFree(b) || (!fs::useIsFree(a) && a != b)) sameUse = false;
    }
    CHECK(sameUse, QString("%1: every sector is used as it was").arg(what));
    const QVector<QByteArray> now = cellBytes(d, c, after);
    int filled = 0, kept = 0, bad = 0;
    for (int i = 0; i < before.cells.size(); ++i) {
        const fs::UsageCell &x = before.cells[i];
        if (x.bad) continue;
        const bool wiped = fs::useIsFree(x.use) && (cleared.isEmpty() || cleared.contains(x.mount));
        if (wiped) { if (now[i] == QByteArray(now[i].size(), char(fill))) ++filled; else ++bad; }
        else if (x.use == fs::Use::Directory) continue;
        else if (now[i] == bytesBefore[i]) ++kept;
        else ++bad;
    }
    CHECK(bad == 0, QString("%1: %2 free sector(s) are the fill byte, %3 other sector(s) unchanged, %4 wrong").arg(what).arg(filled).arg(kept).arg(bad));
    if (cleared.isEmpty()) CHECK(count(after, fs::Use::FreeData) == 0 && count(after, fs::Use::Deleted) == 0, QString("%1: no free sector holds data, none a deleted file's").arg(what));
}

// A DFS volume on a disc that stores its bytes inverted (as CP/M's Sharp sds400 does): a fill of E5 is stored as 1A.
class InvertedDfs : public dfs::Volume {
public:
    using dfs::Volume::Volume;
    quint8 storedFill(quint8 fill) const override { return quint8(~fill); }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    const QString d = tmp.path();
    QString err;

    printf("DFS single-sided, a raw file drawn as 40 tracks of 10\n");
    {
        QByteArray img(400 * 256, 0);
        img.replace(0, 512, catalogue(400, "MAP TEST"));
        spit(d + "/a.ssd", img);
        device::Container c;
        CHECK(c.open(d + "/a.ssd", &err), "open: " + err);
        c.setRawPadding(0, 0);
        device::Linear lin(&c);
        auto disc = std::make_shared<dfs::Disc>();
        dfs::Layout lay;
        lay.sectorsPerSide = 400;
        CHECK(disc->attach(&lin, quint64(img.size()), 0, lay, &err), "attach: " + err);
        auto vol = std::make_shared<dfs::Volume>(disc);
        fs::Disc fd(&c);
        fd.addMount({"drive 0", vol});
        CHECK(vol->write(fs::Path(), "BOOT", QByteArray(300, 'b'), {}, QDateTime(), false, &err), "write $.BOOT: " + err);
        QByteArray prog(600, 0);
        for (int i = 0; i < prog.size(); ++i) prog[i] = char(i % 251);
        CHECK(vol->write(fs::Path(), "A.PROG", prog, {}, QDateTime(), false, &err), "write A.PROG: " + err);
        CHECK(vol->write(fs::Path(), "DATA", QByteArray(256, 'd'), {}, QDateTime(), false, &err), "write $.DATA: " + err);
        CHECK(vol->remove(fs::Path({"A.PROG"}), &err), "remove A.PROG (its sectors still hold its data): " + err);
        CHECK(lin.write(100 * 256 + 17, "old data", &err), "old data in free sector 100");
        CHECK(lin.write(256 + 8 + 10 * 8, "STALEXX", &err) && lin.write(8 + 10 * 8, "OLDNAME", &err), "a stale entry in catalogue slot 10");

        fs::UsageMap m;
        CHECK(fd.usage(&m, &err) && m.synthetic && m.tracks.size() == 25 && m.tracks[0].ids.size() == 16,
              QString("no layout given: drawn as tracks of 16 sectors (%1 tracks)").arg(m.tracks.size()));
        fd.setMapLayout(layout(256, 10, 40, 1));
        CHECK(fd.usage(&m, &err) && m.synthetic && m.tracks.size() == 40 && m.tracks[3].ids.size() == 10 && m.cells.size() == 400,
              "the program's layout: 40 tracks of 10 sectors: " + err);
        CHECK(m.cells[0].use == fs::Use::Directory && m.cells[1].use == fs::Use::Directory && m.cells[0].owner < 0, "sectors 0-1: the catalogue");
        const int boot = ownerNamed(m, "$.BOOT"), data = ownerNamed(m, "$.DATA");
        CHECK(boot >= 0 && cellsOf(m, boot).size() == 2 && data >= 0 && cellsOf(m, data).size() == 1, "$.BOOT owns 2 sectors, $.DATA 1");
        const QVector<int> bc = cellsOf(m, boot);
        CHECK(bc.size() == 2 && m.cells[bc[0]].nth == 0 && m.cells[bc[1]].nth == 1 && m.cells[bc[1]].unit == m.cells[bc[0]].unit + 1 &&
                  m.cells[bc[0]].use == fs::Use::File, "its sectors in order, numbered by DFS sector");
        const int freeSectors = count(m, fs::Use::FreeBlank) + count(m, fs::Use::FreeData);
        CHECK(freeSectors * 256 == vol->info().free, QString("free on the map = the volume's free space (%1 sectors)").arg(freeSectors));
        CHECK(m.cells[100].use == fs::Use::FreeData, "sector 100: free, holds data");
        CHECK(count(m, fs::Use::FreeData) == 4, QString("A.PROG's 3 sectors and sector 100 hold old data (%1)").arg(count(m, fs::Use::FreeData)));
        const QVector<fs::UsageMap::Total> tot = m.totals();
        CHECK(tot[int(fs::Use::File)].sectors == 3 && tot[int(fs::Use::Directory)].bytes == 512 && tot[int(fs::Use::Outside)].sectors == 0, "totals");

        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        const device::Container::Snapshot snap = c.snapshot();
        fs::WipeResult r;
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err, true) && r.sectors == freeSectors && r.entries == 1, QString("dry run: %1 sectors, %2 entries").arg(r.sectors).arg(r.entries));
        CHECK(c.snapshot() == snap, "a dry run leaves the staging as it was");
        fs::WipeOptions keep;
        keep.deletedEntries = false;
        CHECK(fd.wipe(keep, &r, &err, true) && r.entries == 0, "dry run, keeping deleted entries: none erased");
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == freeSectors && r.entries == 1, "wipe: " + err);
        checkWipe("DFS", fd, c, m, bytes, files, 0xE5);
        QByteArray s;
        lin.read(100 * 256, 256, &s, &err);
        CHECK(s == QByteArray(256, char(0xE5)), "sector 100 is all E5");
        lin.read(8 + 10 * 8, 8, &s, &err);
        QByteArray s1;
        lin.read(256 + 8 + 10 * 8, 8, &s1, &err);
        CHECK(s == QByteArray(8, 0) && s1 == QByteArray(8, 0), "the stale catalogue slot is zeroed");
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == 0 && r.entries == 0, "a second wipe changes nothing");
        fs::WipeOptions zero;
        zero.fill = 0;
        CHECK(fd.wipe(zero, &r, &err) && r.sectors == freeSectors, "another fill byte (00) fills them all again");
        lin.read(100 * 256, 256, &s, &err);
        CHECK(s == QByteArray(256, 0), "sector 100 is all 00");
        fd.mounts()[0].readOnly = true;
        CHECK(!fd.wipe(fs::WipeOptions(), &r, &err) && r.skipped.size() == 1, "a read-only mount is left alone: " + err);
        fd.mounts()[0].readOnly = false;
        CHECK(fd.commit(device::Container::SaveOptions(), &err), "saved: " + err);
    }

    printf("DFS double-sided, interleaved: side 2's files on head 1\n");
    {
        QByteArray img(800 * 256, 0);
        img.replace(0, 512, catalogue(400, "SIDE0"));
        img.replace(10 * 256, 512, catalogue(400, "SIDE2"));
        spit(d + "/b.dsd", img);
        device::Container c;
        CHECK(c.open(d + "/b.dsd", &err), "open: " + err);
        c.setRawPadding(0, 0);
        device::Linear lin(&c);
        dfs::Layout lay;
        lay.doubleSided = true;
        lay.interleaved = true;
        lay.sectorsPerSide = 400;
        auto d0 = std::make_shared<dfs::Disc>(), d2 = std::make_shared<dfs::Disc>();
        CHECK(d0->attach(&lin, quint64(img.size()), 0, lay, &err) && d2->attach(&lin, quint64(img.size()), 1, lay, &err), "attach both sides: " + err);
        auto v0 = std::make_shared<dfs::Volume>(d0), v2 = std::make_shared<dfs::Volume>(d2);
        fs::Disc fd(&c);
        fd.addMount({"drive 0", v0, false, QString(), "DFS"});
        fd.addMount({"drive 2", v2, false, QString(), "DFS"});
        fd.setMapLayout(layout(256, 10, 40, 2));
        CHECK(v2->write(fs::Path(), "SIDE2", QByteArray(2560, 's'), {}, QDateTime(), false, &err), "a file of 10 sectors on side 2: " + err);
        fs::UsageMap m;
        CHECK(fd.usage(&m, &err) && m.tracks.size() == 80 && m.tracks[1].head == 1, "80 tracks, side by side: " + err);
        const int o = ownerNamed(m, "$.SIDE2");
        const QVector<int> cells = cellsOf(m, o);
        bool onHead1 = !cells.isEmpty();
        for (int i : cells) onHead1 = onHead1 && m.tracks[m.trackOf(i)].head == 1;
        CHECK(cells.size() == 10 && onHead1 && m.owners[o].mount == 1, "its 10 sectors are on head 1, owned by drive 2");
        CHECK(m.cells[0].mount == 0 && m.cells[10].mount == 1 && m.cells[10].use == fs::Use::Directory, "each side's catalogue on its own head");
        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        fd.mounts()[0].readOnly = true;
        fs::WipeResult r;
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.skipped.size() == 1 && r.skipped[0].startsWith("drive 0"), "wipe with drive 0 read-only: " + err);
        QByteArray s0, s2;
        lin.read(20 * 256, 256, &s0, &err);      // track 1 side 0, sector 0: drive 0's sector 10
        lin.read(30 * 256 + 256 * 5, 256, &s2, &err);
        CHECK(s0 == QByteArray(256, 0), "drive 0's free space untouched");
        CHECK(s2 == QByteArray(256, char(0xE5)), "drive 2's free space filled");
        fd.mounts()[0].readOnly = false;
        checkWipe("DFS double-sided", fd, c, m, bytes, files, 0xE5, {1});
    }

    printf("DFS in a raw file with tracks of its own (as CP/M opens one): free sectors read a run at a time\n");
    {
        QByteArray img(400 * 256, 0);
        img.replace(0, 512, catalogue(400, "RAW TRACKS"));
        for (int s = 200; s < 210; ++s) img.replace(s * 256 + 40, 3, "old");     // old data in free sectors 200-209
        spit(d + "/t.ssd", img);
        spit(d + "/u.ssd", img);
        // the same bytes twice: one opened with tracks (setRawLayout), one drawn by the map's layout (synthetic)
        device::Container c, u;
        CHECK(c.open(d + "/t.ssd", &err) && c.setRawLayout(layout(256, 10, 40, 1), &err), "open with tracks: " + err);
        CHECK(u.open(d + "/u.ssd", &err), "open: " + err);
        u.setRawPadding(0, 0);
        device::Linear lin(&c), ulin(&u);
        auto disc = std::make_shared<dfs::Disc>(), udisc = std::make_shared<dfs::Disc>();
        dfs::Layout lay;
        lay.sectorsPerSide = 400;
        CHECK(disc->attach(&lin, 400 * 256, 0, lay, &err) && udisc->attach(&ulin, 400 * 256, 0, lay, &err), "attach: " + err);
        auto vol = std::make_shared<dfs::Volume>(disc), uvol = std::make_shared<dfs::Volume>(udisc);
        fs::Disc fd(&c), ud(&u);
        fd.addMount({"drive 0", vol});
        ud.addMount({"drive 0", uvol});
        ud.setMapLayout(layout(256, 10, 40, 1));
        for (auto v : {vol, uvol}) {
            CHECK(v->write(fs::Path(), "BOOT", QByteArray(300, 'b'), {}, QDateTime(), false, &err), "write $.BOOT: " + err);
            CHECK(v->write(fs::Path(), "DATA", QByteArray(1000, 'd'), {}, QDateTime(), false, &err), "write $.DATA: " + err);
        }
        // a staged write (not saved) into free sector 300: the map must see it
        CHECK(lin.write(300 * 256 + 9, "staged", &err) && ulin.write(300 * 256 + 9, "staged", &err), "staged old data in sector 300");
        fs::UsageMap m, um;
        CHECK(fd.usage(&m, &err) && !m.synthetic && m.tracks.size() == 40 && m.cells.size() == 400, "the container's tracks: " + err);
        CHECK(ud.usage(&um, &err) && um.synthetic && um.cells.size() == 400, "the same bytes drawn: " + err);
        bool same = m.cells.size() == um.cells.size();
        for (int i = 0; same && i < m.cells.size(); ++i) same = m.cells[i].use == um.cells[i].use;
        CHECK(same && count(m, fs::Use::FreeData) == 11, QString("cell for cell the same; 11 free sectors hold data (%1)").arg(count(m, fs::Use::FreeData)));
        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        fs::WipeResult r;
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == count(m, fs::Use::FreeData) + count(m, fs::Use::FreeBlank),
              QString("every free sector filled (zeros to E5): %1").arg(r.sectors));
        checkWipe("raw with tracks", fd, c, m, bytes, files, 0xE5);
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == 0, "a second time: nothing to fill");
    }

    printf("a raw file with tracks of its own drawn in the map layout given (UniFLEX's: one block a track)\n");
    {
        QByteArray img(400 * 256, 0);
        img.replace(0, 512, catalogue(400, "DRAWN"));
        for (int s = 200; s < 210; ++s) img.replace(s * 256 + 40, 3, "old");
        spit(d + "/w.ssd", img);
        spit(d + "/x.ssd", img);
        // w: tracks of one sector, drawn 10 a row; x: no tracks, drawn the same
        device::Container c, u;
        CHECK(c.open(d + "/w.ssd", &err) && c.setRawLayout(layout(256, 1, 400, 1), &err), "open with tracks of one sector: " + err);
        CHECK(u.open(d + "/x.ssd", &err), "open: " + err);
        u.setRawPadding(0, 0);
        device::Linear lin(&c), ulin(&u);
        auto disc = std::make_shared<dfs::Disc>(), udisc = std::make_shared<dfs::Disc>();
        dfs::Layout lay;
        lay.sectorsPerSide = 400;
        CHECK(disc->attach(&lin, 400 * 256, 0, lay, &err) && udisc->attach(&ulin, 400 * 256, 0, lay, &err), "attach: " + err);
        auto vol = std::make_shared<dfs::Volume>(disc), uvol = std::make_shared<dfs::Volume>(udisc);
        fs::Disc fd(&c), ud(&u);
        fd.addMount({"drive 0", vol});
        ud.addMount({"drive 0", uvol});
        fs::UsageMap m0;
        CHECK(fd.usage(&m0, &err) && !m0.synthetic && m0.tracks.size() == 400, "no map layout: the file's own tracks of one sector");
        fd.setMapLayout(layout(256, 10, 40, 1));
        ud.setMapLayout(layout(256, 10, 40, 1));
        for (auto v : {vol, uvol})
            CHECK(v->write(fs::Path(), "DATA", QByteArray(1000, 'd'), {}, QDateTime(), false, &err), "write $.DATA: " + err);
        CHECK(lin.write(300 * 256 + 9, "staged", &err) && ulin.write(300 * 256 + 9, "staged", &err), "staged old data in sector 300");
        fs::UsageMap m, um;
        CHECK(fd.usage(&m, &err) && m.synthetic && m.tracks.size() == 40 && m.cells.size() == 400, "drawn in the layout given: " + err);
        CHECK(ud.usage(&um, &err) && um.cells.size() == 400, "the same bytes with no tracks: " + err);
        bool same = true;
        for (int i = 0; same && i < m.cells.size(); ++i) same = m.cells[i].use == um.cells[i].use && m.cells[i].unit == um.cells[i].unit;
        CHECK(same && count(m, fs::Use::FreeData) == 11, QString("cell for cell the same; 11 free sectors hold data (%1)").arg(count(m, fs::Use::FreeData)));
        QByteArray b;
        CHECK(fd.sectorBytes(m, 300, &b) && b.mid(9, 6) == "staged", "a cell's bytes, staged writes included");
        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        fs::WipeResult r;
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == count(m, fs::Use::FreeData) + count(m, fs::Use::FreeBlank),
              QString("every free sector filled: %1").arg(r.sectors));
        checkWipe("raw with tracks, drawn", fd, c, m, bytes, files, 0xE5);
    }

    printf("a volume that stores its bytes inverted: the fill as it stores it (Volume::storedFill)\n");
    {
        device::Container c;
        c.createBlank(device::Kind::Imd, layout(256, 10, 40, 1), "usagetest");
        device::Linear lin(&c);
        CHECK(lin.write(0, catalogue(400, "INV"), &err), "the catalogue: " + err);
        auto disc = std::make_shared<dfs::Disc>();
        dfs::Layout lay;
        lay.sectorsPerSide = 400;
        CHECK(disc->attach(&lin, 400 * 256, 0, lay, &err), "attach: " + err);
        auto vol = std::make_shared<InvertedDfs>(disc);
        fs::Disc fd(&c);
        fd.addMount({"drive 0", vol});
        CHECK(vol->write(fs::Path(), "X", QByteArray(700, 'x'), {}, QDateTime(), false, &err), "write $.X");
        fs::UsageMap m;
        CHECK(fd.usage(&m, &err), "the map: " + err);
        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        fs::WipeResult r;
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == 395, QString("fill E5: %1 sectors written").arg(r.sectors));
        checkWipe("inverted", fd, c, m, bytes, files, 0x1A);
    }

    printf("DFS in an ImageDisk file: the container's own tracks\n");
    {
        device::Container c;
        c.createBlank(device::Kind::Imd, layout(256, 10, 40, 1), "usagetest");
        device::Linear lin(&c);
        CHECK(lin.write(0, catalogue(400, "IMD"), &err), "the catalogue: " + err);
        auto disc = std::make_shared<dfs::Disc>();
        dfs::Layout lay;
        lay.sectorsPerSide = 400;
        CHECK(disc->attach(&lin, 400 * 256, 0, lay, &err), "attach: " + err);
        auto vol = std::make_shared<dfs::Volume>(disc);
        fs::Disc fd(&c);
        fd.addMount({"drive 0", vol});
        CHECK(vol->write(fs::Path(), "X", QByteArray(700, 'x'), {}, QDateTime(), false, &err), "write $.X");
        fs::UsageMap m;
        CHECK(fd.usage(&m, &err) && !m.synthetic && m.tracks.size() == 40 && m.tracks[0].ids.value(9) == 9, "not drawn: the tracks as recorded: " + err);
        CHECK(count(m, fs::Use::FreeBlank) == 400 - 2 - 3 && count(m, fs::Use::FreeData) == 0, "formatted free space (E5) is blank");
        fs::WipeResult r;
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == 0, "a blank E5 disc: nothing to fill");
        fs::WipeOptions o;
        o.fill = 0xF6;
        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        CHECK(fd.wipe(o, &r, &err) && r.sectors == 395, QString("fill F6: %1 sectors").arg(r.sectors));
        checkWipe("ImageDisk", fd, c, m, bytes, files, 0xF6);
    }

    printf("FAT (PC 720K): deleted entries and their clusters\n");
    {
        spit(d + "/c.img", blankPc720());
        device::Container c;
        CHECK(c.open(d + "/c.img", &err), "open");
        c.setRawPadding(0, 0);
        device::Linear lin(&c);
        auto fv = std::make_shared<fat::Volume>();
        CHECK(fv->attach(&lin, 0, 737280, &err), "attach: " + err);
        auto vol = std::make_shared<fat::FsVolume>(fv);
        fs::Disc fd(&c);
        fd.addMount({"DOS", vol});
        fd.setMapLayout(layout(512, 9, 80, 2, 1));
        for (const char *n : {"AAA.TXT", "BBB.TXT", "CCC.TXT"})
            CHECK(vol->write(fs::Path(), n, QByteArray(3000, n[0]), {}, QDateTime(), false, &err), QString("write %1: %2").arg(n, err));
        CHECK(vol->mkdir(fs::Path(), "SUB", &err) && vol->write(fs::Path({"SUB"}), "IN.DAT", QByteArray(100, 'i'), {}, QDateTime(), false, &err),
              "a directory with a file in it: " + err);
        CHECK(vol->remove(fs::Path({"AAA.TXT"}), &err) && vol->remove(fs::Path({"SUB"}), &err) && vol->remove(fs::Path({"CCC.TXT"}), &err),
              "delete AAA.TXT (before the live BBB.TXT), SUB and CCC.TXT (after it)");
        fs::UsageMap m;
        CHECK(fd.usage(&m, &err) && m.tracks.size() == 160 && m.tracks[0].ids.value(0) == 1, "160 tracks of 9, IDs from 1: " + err);
        CHECK(m.cells[0].use == fs::Use::System && m.cells[1].use == fs::Use::Map && m.cells[6].use == fs::Use::Map &&
                  m.cells[7].use == fs::Use::Directory && m.cells[13].use == fs::Use::Directory, "boot sector, two FATs, the root");
        const int ccc = ownerNamed(m, "?CC.TXT"), aaa = ownerNamed(m, "?AA.TXT"), sub = ownerNamed(m, "?UB");
        CHECK(ccc >= 0 && m.owners[ccc].deleted && cellsOf(m, ccc).size() == 6 && m.cells[cellsOf(m, ccc).at(0)].use == fs::Use::Deleted,
              QString("CCC.TXT is ?CC.TXT, deleted, its 3 clusters still free (%1 sectors)").arg(ccc >= 0 ? cellsOf(m, ccc).size() : -1));
        CHECK(aaa >= 0 && cellsOf(m, aaa).size() == 6, "?AA.TXT: 3 clusters");
        CHECK(sub >= 0 && cellsOf(m, sub).size() == 2, "SUB, deleted, shown as ?UB: its one cluster");
        const int bbb = ownerNamed(m, "BBB.TXT");
        CHECK(bbb >= 0 && cellsOf(m, bbb).size() == 6 && m.cells[cellsOf(m, bbb).at(0)].use == fs::Use::File, "BBB.TXT owns its 3 clusters");
        const int freeSectors = count(m, fs::Use::FreeBlank) + count(m, fs::Use::FreeData) + count(m, fs::Use::Deleted);
        CHECK(qint64(freeSectors) * 512 == vol->info().free, QString("free on the map = the volume's (%1 sectors)").arg(freeSectors));
        QByteArray fatBefore, fatAfter;
        lin.read(512, 6 * 512, &fatBefore, &err);
        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        fs::WipeResult r;
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == freeSectors, QString("wipe: %1 sectors, %2 entries: %3").arg(r.sectors).arg(r.entries).arg(err));
        lin.read(512, 6 * 512, &fatAfter, &err);
        CHECK(fatBefore == fatAfter, "the FATs are untouched");
        checkWipe("FAT", fd, c, m, bytes, files, 0xE5);
        QByteArray root;
        lin.read(7 * 512, 7 * 512, &root, &err);
        // slots: 0 AAA (deleted), 1 BBB, 2 CCC (deleted), 3 SUB (deleted)
        int liveLast = -1;
        for (int i = 0; i < 112; ++i) { const quint8 f = quint8(root[i * 32]); if (f && f != 0xE5) liveLast = i; }
        bool shape = true;
        for (int i = 0; i < 112; ++i) {
            const QByteArray slot = root.mid(i * 32, 32);
            const quint8 f = quint8(slot[0]);
            if (f && f != 0xE5) continue;
            const QByteArray want = i < liveLast ? QByteArray(1, char(0xE5)) + QByteArray(31, 0) : QByteArray(32, 0);
            if (slot != want) shape = false;
        }
        CHECK(shape && liveLast == 1, QString("deleted entries: before the last live one E5 and zeros, after it zeros (last live %1)").arg(liveLast));
        CHECK(r.entries == 3, QString("three deleted entries erased (%1)").arg(r.entries));
        CHECK(quint8(root[0]) == 0xE5, "AAA.TXT's slot, before BBB.TXT, is still marked deleted");
        fs::UsageMap after;
        fd.usage(&after, &err);
        CHECK(ownerNamed(after, "?CC.TXT") < 0 && ownerNamed(after, "?UB") < 0 && ownerNamed(after, "?AA.TXT") < 0, "no deleted files on the map afterwards");
        CHECK(fd.wipe(fs::WipeOptions(), &r, &err) && r.sectors == 0 && r.entries == 0, "a second wipe changes nothing");
    }

    printf("Two mounts: a FAT volume inside a file of another, nested and not\n");
    for (bool nested : {true, false}) {
        // The outer volume: a DFS disc of 800 sectors whose one file, $.DRIVE, holds a FAT volume from sector 16.
        QByteArray img(800 * 256, 0);
        img.replace(0, 512, catalogue(800, "OUTER"));
        QByteArray inner = blankPc720();
        inner[19] = char((360) & 0xFF); inner[20] = char(360 >> 8);           // 360 sectors of 512: 180 KB
        spit(d + "/n.ssd", img);
        device::Container c;
        CHECK(c.open(d + "/n.ssd", &err), "open");
        c.setRawPadding(0, 0);
        device::Linear lin(&c);
        auto disc = std::make_shared<dfs::Disc>();
        dfs::Layout lay;
        lay.sectorsPerSide = 800;
        CHECK(disc->attach(&lin, quint64(img.size()), 0, lay, &err), "attach DFS: " + err);
        auto dv = std::make_shared<dfs::Volume>(disc);
        CHECK(dv->write(fs::Path(), "DRIVE", inner.left(360 * 512), {}, QDateTime(), false, &err), "$.DRIVE: a FAT volume of 180 KB: " + err);
        const quint32 start = disc->files()[0].start;
        auto fv = std::make_shared<fat::Volume>();
        CHECK(fv->attach(&lin, start, 360 * 512, &err), QString("the FAT volume at sector %1: %2").arg(start).arg(err));
        auto vol = std::make_shared<fat::FsVolume>(fv);
        CHECK(vol->write(fs::Path(), "IN.TXT", QByteArray(2000, 'n'), {}, QDateTime(), false, &err), "a file in it");
        fs::Disc fd(&c);
        fd.addMount({"DFS", dv, false, QString(), "DFS"});
        fs::Disc::Mount dos("DOS", vol, false, QString(), "DOS");
        dos.nested = nested;
        fd.addMount(dos);
        fd.setMapLayout(layout(256, 10, 80, 1));
        fs::UsageMap m;
        CHECK(fd.usage(&m, &err), "map: " + err);
        const int in = ownerNamed(m, "IN.TXT"), drive = ownerNamed(m, "$.DRIVE");
        const QVector<int> inCells = cellsOf(m, in), driveCells = cellsOf(m, drive);
        const QMap<QString, QByteArray> files = contents(fd);
        const QVector<QByteArray> bytes = cellBytes(fd, c, m);
        fs::WipeResult r;
        if (nested) {
            CHECK(inCells.size() == 8 && m.cells[inCells[0]].mount == 1, "nested: IN.TXT's sectors are the DOS volume's");
            CHECK(m.cells[start].use == fs::Use::System && m.cells[start].mount == 1, "nested: the FAT's boot sector shows as DOS's");
            const int dosFree = count(m, fs::Use::FreeBlank) + count(m, fs::Use::FreeData);
            CHECK(fd.wipe(fs::WipeOptions(), &r, &err), "nested: wipe: " + err);
            CHECK(r.sectors == dosFree, QString("nested: the DFS disc's free space and DOS's free clusters filled (%1 of %2)").arg(r.sectors).arg(dosFree));
            checkWipe("nested", fd, c, m, bytes, files, 0xE5, {}, "0:$.DRIVE");
        } else {
            CHECK(inCells.isEmpty() && driveCells.size() == 360 * 2, "not nested: the sectors stay $.DRIVE's (the first mount's use)");
            CHECK(fd.wipe(fs::WipeOptions(), &r, &err), "not nested: wipe: " + err);
            QByteArray inside;
            lin.read(qint64(start) * 256 + 100 * 512, 512, &inside, &err);
            CHECK(inside == QByteArray(512, 0), "not nested: DOS's free clusters inside $.DRIVE are left alone");
            checkWipe("not nested", fd, c, m, bytes, files, 0xE5);
        }
    }

    printf("Unreadable: a raw file shorter than the layout drawn\n");
    {
        QByteArray img(395 * 256, 0);
        img.replace(0, 512, catalogue(400, "SHORT"));
        spit(d + "/s.ssd", img);
        device::Container c;
        c.open(d + "/s.ssd", &err);
        c.setRawPadding(0, 0);
        fs::Disc fd(&c);
        fd.setMapLayout(layout(256, 10, 40, 1));
        fs::UsageMap m;
        CHECK(fd.usage(&m, &err) && m.cells.size() == 400 && m.cells[394].bad == false && m.cells[395].bad && m.cells[399].bad &&
                  m.totals().at(int(fs::Use::Unreadable)).sectors == 5, "the last 5 sectors of the layout aren't in the file");
        CHECK(m.cells[0].use == fs::Use::Outside, "no mounts: every sector outside");
    }

    printf("Undelete: FAT (core v1.8.0)\n");
    {
        spit(d + "/u.img", blankPc720());
        device::Container c;
        CHECK(c.open(d + "/u.img", &err), "open");
        c.setRawPadding(0, 0);
        device::Linear lin(&c);
        auto fv = std::make_shared<fat::Volume>();
        CHECK(fv->attach(&lin, 0, 737280, &err), "attach: " + err);
        auto vol = std::make_shared<fat::FsVolume>(fv);
        fs::Disc fd(&c);
        fd.addMount({"DOS", vol});
        auto data = [](char ch, int n) { QByteArray b(n, 0); for (int i = 0; i < n; ++i) b[i] = char(ch + i % 7); return b; };
        const QByteArray aaa = data('A', 3000), bbb = data('B', 2100), ccc = data('C', 1025);
        CHECK(vol->write(fs::Path(), "AAA.TXT", aaa, {}, QDateTime(), false, &err) &&
                  vol->write(fs::Path(), "BBB.TXT", bbb, {}, QDateTime(), false, &err) &&
                  vol->write(fs::Path(), "CCC.TXT", ccc, {}, QDateTime(), false, &err) &&
                  vol->write(fs::Path(), "EMPTY.TXT", QByteArray(), {}, QDateTime(), false, &err) &&
                  vol->mkdir(fs::Path(), "SUB", &err) &&
                  vol->write(fs::Path({"SUB"}), "IN.DAT", data('i', 700), {}, QDateTime(), false, &err), "files: " + err);
        CHECK(vol->remove(fs::Path({"SUB", "IN.DAT"}), &err) && vol->remove(fs::Path({"AAA.TXT"}), &err) &&
                  vol->remove(fs::Path({"CCC.TXT"}), &err) && vol->remove(fs::Path({"EMPTY.TXT"}), &err),
              "delete SUB/IN.DAT, AAA.TXT, CCC.TXT, EMPTY.TXT: " + err);
        QString why;
        CHECK(vol->canUndelete(&why), "FAT can undelete");
        auto find = [&](const QString &text) {
            const auto deleted = vol->deleted();
            for (const fs::Deleted &x : deleted) if (x.text == text) return x;
            return fs::Deleted();
        };
        QVector<fs::Deleted> l = vol->deleted();
        QStringList texts;
        for (const fs::Deleted &x : std::as_const(l)) texts << x.text + (x.restorable ? "" : "!");
        CHECK(texts == QStringList({"/?AA.TXT", "/?CC.TXT", "/?MPTY.TXT", "/SUB/?N.DAT"}), "deleted: " + texts.join(", "));
        fs::Deleted a = find("/?AA.TXT");
        CHECK(a.restorable && a.askName && !a.askUser && a.size == 3000 && a.units == 6 && a.owner == fs::Path({"?AA.TXT"}),
              QString("?AA.TXT: 3000 bytes, 3 clusters of 2 sectors, the first character asked (%1 units)").arg(a.units));
        // the map names its sectors the same way
        fs::UsageMap m;
        fd.usage(&m, &err);
        CHECK(ownerNamed(m, "?AA.TXT") >= 0 && m.owners[ownerNamed(m, "?AA.TXT")].path == a.owner, "the map's owner is the deleted file's");
        // refused: a '?' left in, a name that exists, a changed entry; nothing staged by any of them
        const device::Container::Snapshot before = c.snapshot();
        CHECK(!fd.transact([&](QString *e) { return vol->undelete(a, "?AA.TXT", {}, e); }, &err), "a name with '?' is refused: " + err);
        CHECK(!fd.transact([&](QString *e) { return vol->undelete(a, "BBB.TXT", {}, e); }, &err) && err.contains("already exists"),
              "a name a live file has is refused: " + err);
        fs::Deleted stale = a;
        stale.key.replace(stale.key.size() - 8, 8, "ffffffff");      // the entry's size as it isn't
        CHECK(!fd.transact([&](QString *e) { return vol->undelete(stale, "AAA.TXT", {}, e); }, &err) && err.contains("changed"),
              "an entry that has changed since it was listed is refused: " + err);
        CHECK(c.snapshot() == before, "nothing staged by the refusals");
        // restored
        fs::Path where;
        CHECK(fd.transact([&](QString *e) { return vol->undelete(a, "aaa.txt", {}, e, &where); }, &err), "undelete ?AA.TXT as aaa.txt: " + err);
        QByteArray got;
        CHECK(where == fs::Path({"AAA.TXT"}) && vol->read(where, &got, &err) && got == aaa, "AAA.TXT reads back the same");
        CHECK(vol->check().ok(), "check is clean: " + vol->check().errors.join("; "));
        CHECK(find("/?AA.TXT").text.isEmpty(), "no longer listed as deleted");
        fs::Deleted e0 = find("/?MPTY.TXT");
        CHECK(e0.restorable && fd.transact([&](QString *e) { return vol->undelete(e0, "EMPTY.TXT", {}, e); }, &err) &&
                  vol->read(fs::Path({"EMPTY.TXT"}), &got, &err) && got.isEmpty() && vol->check().ok(), "an empty file: " + err);
        fs::Deleted in = find("/SUB/?N.DAT");
        CHECK(in.restorable && in.dir == fs::Path({"SUB"}) && fd.transact([&](QString *e) { return vol->undelete(in, "IN.DAT", {}, e); }, &err) &&
                  vol->read(fs::Path({"SUB", "IN.DAT"}), &got, &err) && got == data('i', 700), "a file in a subdirectory: " + err);
        // space reused: CCC.TXT's clusters taken by a new file (in SUB, so that CCC.TXT's slot in the root stays)
        CHECK(vol->write(fs::Path({"SUB"}), "NEW.DAT", data('N', 4000), {}, QDateTime(), false, &err), "a new file takes the first free clusters: " + err);
        fs::Deleted cc = find("/?CC.TXT");
        CHECK(!cc.restorable && cc.why.contains("now part of /SUB/NEW.DAT") && cc.why.contains("sectors"),
              "?CC.TXT's space is reused: " + cc.why);
        const device::Container::Snapshot before2 = c.snapshot();
        CHECK(!fd.transact([&](QString *e) { return vol->undelete(cc, "CCC.TXT", {}, e); }, &err) && err.contains("NEW.DAT"),
              "undelete refuses, naming the sectors that are gone: " + err);
        CHECK(c.snapshot() == before2, "nothing half-restored");
        // a deleted directory is listed and not restored
        CHECK(vol->remove(fs::Path({"SUB"}), &err), "delete SUB: " + err);
        fs::Deleted sub = find("/?UB");
        CHECK(!sub.text.isEmpty() && !sub.restorable && sub.why.contains("directory"), "?UB, a directory: " + sub.why);
        // other filesystems: none by default
        auto dv = std::make_shared<dfs::Volume>(std::make_shared<dfs::Disc>());
        CHECK(!dv->canUndelete(&why) && why == "DFS keeps nothing to undelete a file from" && dv->deleted().isEmpty() &&
                  !dv->undelete(fs::Deleted(), "X", {}, &err) && err == why, "DFS: no undelete, and why: " + why);
    }

    printf("\n%s\n", failures ? qPrintable(QString("%1 FAILED").arg(failures)) : "ALL PASSED");
    return failures ? 1 : 0;
}
