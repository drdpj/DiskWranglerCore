/*
 * Command-line layer - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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
// The commands that work on a whole disc: title, boot, new, convert, copy, map and wipe.

#include "context.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUuid>
#include <cstdio>

#include <diskwrangler/cli/output.h>
#include <diskwrangler/fs/usage.h>

namespace dw {
namespace cli {

// ---------------------------------------------------------------------------------------------- title, boot

namespace {

const fs::AttrSpec *volumeSpec(const fs::Volume *v, const QStringList &keys) {
    static QVector<fs::AttrSpec> hold;
    hold = v->volumeAttrs();
    for (const QString &k : keys)
        for (const fs::AttrSpec &s : std::as_const(hold)) if (s.key == k) return &s;
    return nullptr;
}

} // namespace

bool cmdTitle(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), !pos.isEmpty(), &r)) return false;
    const fs::AttrSpec *s = volumeSpec(r.v, {"title", "label"});
    if (!s) { c.fail(ExitUnsupported, QString("%1 has no title or label").arg(r.v->fsId().toUpper())); return false; }
    if (!pos.isEmpty()) {
        QString why;
        if (!r.v->setVolumeAttrs({{s->key, pos[0]}}, &why)) { c.fail(ExitFailed, why); return false; }
        c.changes.append(makeChange("title", r, QString(), QString(), pos[0]).json());
    }
    Result o;
    o["title"] = r.v->volumeValues().value(s->key).toString();
    o["key"] = s->key;
    *res = o;
    if (!c.g.json && !c.g.quiet && pos.isEmpty()) printf("%s\n", qPrintable(o["title"].toString()));
    return true;
}

bool cmdBoot(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), !pos.isEmpty(), &r)) return false;
    const fs::AttrSpec *s = volumeSpec(r.v, {"boot"});
    if (!s) { c.fail(ExitUnsupported, QString("%1 has no boot option").arg(r.v->fsId().toUpper())); return false; }
    if (!pos.isEmpty()) {
        QString t = pos[0].trimmed().toLower();
        static const QStringList words = {"off", "load", "run", "exec"};
        QVariant v;
        QString err;
        if (words.contains(t)) v = words.indexOf(t);
        else if (!parseAttrValue(*s, t, &v, &err)) { c.fail(ExitUsage, err); return false; }
        QString why;
        if (!r.v->setVolumeAttrs({{"boot", v}}, &why)) { c.fail(ExitFailed, why); return false; }
        c.changes.append(makeChange("boot", r, QString(), QString(), pos[0]).json());
    }
    Result o;
    o["boot"] = attrValueJson(*s, r.v->volumeValues().value("boot"));
    *res = o;
    if (!c.g.json && !c.g.quiet && pos.isEmpty()) printf("%s\n", qPrintable(o["boot"].toObject().value("name").toString()));
    return true;
}

// ---------------------------------------------------------------------------------------------- new, convert, copy

namespace {

QString tempBeside(const QString &file, const char *tag) {
    const QFileInfo fi(file);
    return fi.absoluteDir().filePath(QString(".%1-%2-%3").arg(tag, QUuid::createUuid().toString(QUuid::Id128).left(8), fi.fileName()));
}

int exitFor(const OpenOutcome &o) { return o.exitCode(); }

} // namespace

bool cmdNew(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    if (!c.g.diskdefs.isEmpty()) {
        QString why;
        QStringList warnings;
        int code = ExitFailed;
        const bool loaded = c.be()->loadDiskdefs(c.g.diskdefs, &warnings, &why, &code);
        for (const QString &w : std::as_const(warnings)) c.warn(w);
        if (!loaded) { c.fail(code, why); return false; }
    }
    if (p.has("list")) {
        Result o;
        o["formats"] = c.be()->formats();
        *res = o;
        if (!c.g.json && !c.g.quiet) {
            const auto formats = c.be()->formats();
            for (const QJsonValue &f : formats)
                printf("%s\n", qPrintable(f.toObject().contains("id") ? f.toObject().value("id").toString() : f.toObject().value("name").toString()));
        }
        return true;
    }
    if (pos.isEmpty()) { c.fail(ExitUsage, "new needs the file to make"); return false; }
    const QString format = p.value("format", c.g.format);
    if (format.isEmpty()) { c.fail(ExitUsage, "new needs --format (see new --list)"); return false; }
    NewOptions n;
    n.format = format;
    n.title = p.value("title");
    n.sides = c.g.sides;
    n.container = p.value("container");
    n.dosboot = p.value("dosboot");
    n.label = p.value("label");
    n.stamps = p.has("stamps");
    n.separateSides = p.has("separate-sides");
    n.track0 = p.value("track0");
    if (!n.track0.isEmpty() && n.track0 != "own" && n.track0 != "padded") { c.fail(ExitUsage, "--track0 is own or padded"); return false; }
    if (!n.sides.isEmpty() && n.sides != "interleaved" && n.sides != "sequential") { c.fail(ExitUsage, "--sides for new is interleaved or sequential"); return false; }
    const QString file = pos[0];
    if (QFileInfo::exists(file) && !p.has("replace")) { c.fail(ExitConflict, QString("%1 exists: use --replace").arg(file), file); return false; }
    const QString tmp = tempBeside(file, "dwnew");
    QString err;
    int code = ExitFailed;
    if (!c.be()->create(tmp, n, &err, &code)) { QFile::remove(tmp); c.fail(code, err); return false; }
    OpenOptions oo = c.openOptions();
    oo.fs.clear();
    if (c.app.options.contains("format-open")) oo.format = n.format;
    OpenOutcome out = c.be()->open(tmp, oo);
    if (out.status != OpenOutcome::Ok) { QFile::remove(tmp); c.fail(exitFor(out), "the new image can't be opened again: " + out.message); return false; }
    const fs::Report rep = out.image->disc().validateAll();
    QJsonArray vols;
    for (int i = 0; i < out.image->disc().mounts().size(); ++i) vols.append(out.image->volName(i));
    out.image.reset();
    if (!rep.ok()) { QFile::remove(tmp); c.fail(ExitCheck, "the new image fails its check: " + rep.errors.join("; ")); return false; }
    if (c.g.dryRun) QFile::remove(tmp);
    else {
        if (QFileInfo::exists(file)) QFile::remove(file);
        if (!QFile::rename(tmp, file)) { QFile::remove(tmp); c.fail(ExitSave, QString("cannot write %1").arg(file), file); return false; }
    }
    Change ch;
    ch.op = "new"; ch.vol = QString(); ch.path = file; ch.note = format;
    c.changes.append(ch.json());
    Result o;
    o["file"] = file;
    o["format"] = format;
    o["volumes"] = vols;
    *res = o;
    if (!c.g.json && !c.g.quiet) printf("new %s\n", qPrintable(file));
    return true;
}

bool cmdConvert(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    ConvertOptions o;
    o.container = p.value("container");
    o.toSides = p.value("to-sides");
    if (!o.container.isEmpty() && o.container != "raw" && o.container != "imd" && o.container != "dsk" && o.container != "edsk" && o.container != "td0") {
        c.fail(ExitUsage, "--container is raw, imd, dsk or edsk");
        return false;
    }
    if (o.container == "td0") { c.fail(ExitUnsupported, "TeleDisk files can be read but not written"); return false; }
    o.track0 = p.value("track0");
    if (!o.track0.isEmpty() && o.track0 != "own" && o.track0 != "padded") { c.fail(ExitUsage, "--track0 is own or padded"); return false; }
    if (!o.toSides.isEmpty() && o.toSides != "interleaved" && o.toSides != "sequential") { c.fail(ExitUsage, "--to-sides is interleaved or sequential"); return false; }
    QString err;
    int code = ExitFailed;
    if (pos.isEmpty()) {
        if (!o.container.isEmpty() || o.toSides.isEmpty()) { c.fail(ExitUsage, "convert without OUT only changes the side order (--to-sides); name OUT to change the container"); return false; }
        if (!c.img->convertSides(o.toSides, &err, &code)) { c.fail(code, err); return false; }
        Result r;
        r["toSides"] = o.toSides;
        *res = r;
        c.changes.append(Change{"convert", QString(), c.imagePath, QString(), "side order: " + o.toSides}.json());
        return true;
    }
    const QString out = pos[0];
    if (QFileInfo::exists(out) && QFileInfo(out).canonicalFilePath() == QFileInfo(c.imagePath).canonicalFilePath()) { c.fail(ExitUsage, "OUT is the image itself"); return false; }
    if (QFileInfo::exists(out) && !p.has("replace")) { c.fail(ExitConflict, QString("%1 exists: use --replace").arg(out), out); return false; }
    const QString target = c.g.dryRun ? tempBeside(out, "dwconv") : out;
    Result r;
    const bool ok = c.img->convertTo(target, o, &r, &err, &code);
    if (c.g.dryRun) QFile::remove(target);
    if (!ok) { c.fail(code, err); return false; }
    r["out"] = out;
    *res = r;
    c.changes.append(Change{"convert", QString(), out, c.imagePath, o.container}.json());
    if (!c.g.json && !c.g.quiet) printf("convert %s\n", qPrintable(out));
    return true;
}

bool cmdCopy(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    ImportOptions io;
    if (!lettersOption(c, p, &io)) return false;
    VolRef dest;
    if (!resolveVol(c, c.img.get(), p.value("to-vol"), true, &dest)) return false;
    const QString srcPath = pos[0];
    const bool same = QFileInfo::exists(srcPath) && QFileInfo::exists(c.imagePath) &&
                      QFileInfo(srcPath).canonicalFilePath() == QFileInfo(c.imagePath).canonicalFilePath();
    OpenedImage *src = c.img.get();
    if (!same) {
        if (!QFileInfo::exists(srcPath)) { c.fail(ExitNotFound, QString("%1: no such file").arg(srcPath), srcPath); return false; }
        OpenOutcome o = c.be()->open(srcPath, c.openOptions());
        if (o.status != OpenOutcome::Ok) { c.fail(exitFor(o), srcPath + ": " + o.message, srcPath); return false; }
        c.srcImg = std::move(o.image);
        src = c.srcImg.get();
    }
    VolRef sr;
    const bool keepSet = c.volSet;
    c.volSet = true;                                         // "vol" in the envelope is the destination
    const bool okSrc = resolveVol(c, src, p.value("vol", c.g.vol), false, &sr);
    c.volSet = keepSet || c.volSet;
    if (!okSrc) return false;
    QVector<TransferItem> items;
    QStringList froms;
    if (pos.size() == 1) {
        QVector<fs::Entry> l;
        QString why;
        if (!sr.v->list(Path(), &l, &why)) { c.fail(ExitFailed, why); return false; }
        for (const fs::Entry &e : std::as_const(l)) {
            TransferItem t;
            if (!exportItem(c, sr, Path(), e, &t)) return false;
            items.append(t);
            froms << sr.v->displayPath(Path().child(e.name));
        }
    } else {
        for (int i = 1; i < pos.size(); ++i) {
            QVector<Path> nodes;
            if (!expandPaths(c, sr, pos[i], PathUse::Read, &nodes)) return false;
            for (const Path &n : std::as_const(nodes)) {
                if (!exportNode(c, sr, n, &items)) return false;
                froms << sr.v->displayPath(n);
            }
        }
    }
    Path into;
    if (p.has("into") && !parseVolPath(c, dest, p.value("into"), &into)) return false;
    return runImport(c, dest, items, froms, into, io, res);
}

// ---------------------------------------------------------------------------------------------- map, wipe

namespace {

// What the map calls an owner, as the command line writes paths: its volume and its path in that volume's syntax.
QJsonObject ownerJson(Ctx &c, const fs::UsageOwner &o) {
    QJsonObject j;
    const fs::Volume *v = c.img->disc().volume(o.mount);
    j["vol"] = c.img->volName(o.mount);
    j["path"] = v ? v->displayPath(o.path) : o.path.toString();
    j["deleted"] = o.deleted;
    if (!o.label.isEmpty()) j["label"] = o.label;
    return j;
}

QString useKey(fs::Use u) {
    static const char *keys[] = {"outside", "free", "freeData", "deleted", "lost", "system", "directory", "map", "file", "unreadable"};
    return keys[int(u)];
}

// A disc of more than this many sectors (a hard disc) is given as runs unless --tracks is asked for: a line per track
// would be a hundred thousand lines.
const int MapRunsAbove = 20000;

} // namespace

bool cmdMap(Ctx &c, const Parsed &p, const QStringList &, Result *res) {
    if (p.has("runs") && p.has("tracks")) { c.fail(ExitUsage, "--runs and --tracks: give one"); return false; }
    fs::UsageMap map;
    QString why;
    if (!c.img->disc().usage(&map, &why)) { c.fail(ExitUnsupported, why); return false; }
    const bool asRuns = p.has("runs") || (!p.has("tracks") && map.cells.size() > MapRunsAbove);
    QJsonArray tracks, owners, runs;
    for (const fs::UsageOwner &o : std::as_const(map.owners)) owners.append(ownerJson(c, o));
    QStringList lines;
    if (asRuns) {
        // runs: sectors next to each other (in the map's order: track by track) of one kind, one owner, one volume
        const bool vols = map.units.size() > 1;
        int volWidth = 3;
        for (int m = 0; m < map.units.size(); ++m) volWidth = qMax(volWidth, c.img->volName(m).size());
        int kindWidth = 0;
        for (int u = 0; u <= int(fs::Use::Unreadable); ++u) kindWidth = qMax(kindWidth, fs::useName(fs::Use(u)).size());
        lines << QString("%1  %2  %3%4").arg("sectors", 17).arg("count", 9)
                     .arg(vols ? QString("vol").leftJustified(volWidth) + "  " : QString(), QString("what"));
        auto ownerText = [&](int o) {
            const fs::UsageOwner &w = map.owners[o];
            const fs::Volume *v = c.img->disc().volume(w.mount);
            return !w.label.isEmpty() ? w.label : v ? v->displayPath(w.path) : w.path.toString();
        };
        const auto usageRuns = map.runs();
        for (const fs::UsageRun &run : usageRuns) {
            const int i = run.first, j = run.first + run.count;
            const fs::UsageCell &x = map.cells[i];
            const fs::Use u = run.use;
            const int t = map.trackOf(i), lt = map.trackOf(j - 1);
            const fs::UsageTrack &tr = map.tracks[t], &ltr = map.tracks[lt];
            QJsonObject r{{"first", i}, {"count", j - i}, {"use", useKey(u)}, {"owner", x.owner},
                          {"from", QString("%1/%2/%3").arg(tr.cyl).arg(tr.head).arg(tr.ids[i - tr.first])},
                          {"to", QString("%1/%2/%3").arg(ltr.cyl).arg(ltr.head).arg(ltr.ids[j - 1 - ltr.first])}};
            if (x.unit >= 0) r["unit"] = x.unit;
            if (x.mount >= 0) r["vol"] = c.img->volName(x.mount);
            runs.append(r);
            QString what = fs::useName(u).leftJustified(kindWidth);
            if (x.unit >= 0 && x.mount >= 0) {
                const qint64 last = run.lastUnit;
                what += QString("  %1 %2").arg(map.units.value(x.mount), last != x.unit ? QString("%1-%2").arg(x.unit).arg(last) : QString::number(x.unit));
            }
            if (x.owner >= 0) what += "  " + ownerText(x.owner);
            const QString vol = vols ? (x.mount >= 0 ? c.img->volName(x.mount) : QString("-")).leftJustified(volWidth) + "  " : QString();
            lines << QString("%1  %2  %3%4").arg(j - i == 1 ? QString::number(i) : QString("%1-%2").arg(i).arg(j - 1), 17)
                         .arg(j - i, 9).arg(vol, what.trimmed());
        }
    }
    int labelWidth = 0;
    for (const fs::UsageTrack &t : std::as_const(map.tracks)) labelWidth = qMax(labelWidth, QString("%1/%2").arg(t.cyl).arg(t.head).size());
    const auto shownTracks = asRuns ? QVector<fs::UsageTrack>() : map.tracks;
    for (const fs::UsageTrack &t : shownTracks) {
        QString letters;
        QJsonArray own, units, ids;
        bool uniform = true;
        for (int i = 0; i < t.ids.size(); ++i) {
            const fs::UsageCell &x = map.cells[t.first + i];
            letters += fs::useLetter(x.bad ? fs::Use::Unreadable : x.use);
            own.append(x.owner);
            units.append(x.unit);
            ids.append(t.ids[i]);
            if (t.sizes[i] != t.sizes.value(0)) uniform = false;
        }
        QJsonObject j{{"cyl", t.cyl}, {"head", t.head}, {"ids", ids}, {"use", letters}, {"owner", own}, {"unit", units}};
        if (uniform) j["size"] = t.sizes.value(0);
        else { QJsonArray sz; for (int z : t.sizes) sz.append(z); j["sizes"] = sz; }
        tracks.append(j);
        lines << QString("%1  %2").arg(QString("%1/%2").arg(t.cyl).arg(t.head), labelWidth).arg(letters);
    }
    const QVector<fs::UsageMap::Total> tot = map.totals();
    QJsonObject totals;
    QStringList legend, sums;
    for (int u = 0; u < tot.size(); ++u) {
        const fs::Use use = fs::Use(u);
        legend << QString("%1 %2").arg(fs::useLetter(use)).arg(fs::useName(use));
        if (!tot[u].sectors) continue;
        totals[useKey(use)] = QJsonObject{{"sectors", tot[u].sectors}, {"bytes", double(tot[u].bytes)}};
        sums << QString("%1: %2 sector(s), %3 bytes").arg(fs::useName(use)).arg(tot[u].sectors).arg(tot[u].bytes);
    }
    QJsonArray units;
    for (int m = 0; m < map.units.size(); ++m) units.append(QJsonObject{{"vol", c.img->volName(m)}, {"unit", map.units[m]}});
    Result o;
    if (asRuns) {
        o["runs"] = runs;
        o["sectors"] = map.cells.size();
    } else {
        o["tracks"] = tracks;
    }
    o["owners"] = owners;
    o["totals"] = totals;
    o["units"] = units;
    o["notes"] = QJsonArray::fromStringList(map.notes);
    o["conflicts"] = map.conflicts;
    o["synthetic"] = map.synthetic;
    *res = o;
    if (!c.g.json && !c.g.quiet) {
        if (asRuns) printf("(%d sectors, as runs: the first sector counts from 0, track by track)\n", int(map.cells.size()));
        else if (map.synthetic) printf("(the image has no tracks of its own: drawn as tracks of %d sectors)\n", int(map.tracks.value(0).ids.size()));
        for (const QString &l : std::as_const(lines)) printf("%s\n", qPrintable(l));
        printf("\n%s\n\n%s\n", qPrintable(legend.join("  ")), qPrintable(sums.join("\n")));
        if (map.conflicts) printf("%d sector(s) claimed twice\n", map.conflicts);
        for (const QString &n : std::as_const(map.notes)) printf("note: %s\n", qPrintable(n));
    }
    return true;
}

bool cmdWipe(Ctx &c, const Parsed &p, const QStringList &, Result *res) {
    fs::WipeOptions o;
    if (p.has("fill")) {
        QString t = p.value("fill").trimmed();
        if (t.startsWith("0x", Qt::CaseInsensitive)) t = t.mid(2);
        else if (t.startsWith('$') || t.startsWith('&')) t = t.mid(1);
        bool ok = false;
        const uint v = t.toUInt(&ok, 16);
        if (!ok || t.isEmpty() || v > 0xFF) { c.fail(ExitUsage, "--fill is a byte in hex (00 to FF)"); return false; }
        o.fill = quint8(v);
    }
    o.deletedEntries = !p.has("keep-deleted");
    OpenedImage *img = c.img.get();
    fs::Disc &d = img->disc();
    int only = -1;
    const QString volOpt = p.value("vol", c.g.vol);
    if (!volOpt.isEmpty()) {
        QString err;
        only = pickMount(c, img, volOpt, true, &err);
        if (only < 0) { c.fail(err.isEmpty() ? ExitUnsupported : ExitUsage, err.isEmpty() ? "the disc has no filesystem to work on" : err); return false; }
        c.volLabel = d.mounts()[only].label;
        c.volSet = true;
    }
    if (!d.mounts().isEmpty()) {
        const WriteBlock whole = writeBlock(img, 0, false);
        if (whole.blocked()) { c.fail(ExitUnsupported, "read-only: " + readOnlyReason(img, 0, whole)); return false; }
    }
    auto writable = [&](int m, QString *why) {
        if (only >= 0 && m != only) { *why = "not chosen (--vol)"; return false; }
        if (!c.checked.contains(m)) c.checked[m] = d.mounts()[m].vol->check().ok();
        if (!c.checked[m]) { *why = "has errors (see check)"; return false; }
        const WriteBlock w = writeBlock(img, m);
        if (w.blocked()) { *why = w.why.isEmpty() ? QString("read-only") : w.why; return false; }
        return true;
    };
    fs::WipeResult r;
    QString why;
    if (!d.wipe(o, &r, &why, false, writable)) {
        c.fail(why.startsWith("nothing on the disc") ? ExitUnsupported : ExitFailed, why);
        return false;
    }
    for (const QString &s : std::as_const(r.skipped)) if (!s.endsWith("not chosen (--vol)")) c.warn("left alone: " + s);
    Result out;
    out["fill"] = QString("%1").arg(o.fill, 2, 16, QChar('0')).toUpper();
    out["sectors"] = r.sectors;
    out["bytes"] = double(r.bytes);
    out["entries"] = r.entries;
    out["skipped"] = QJsonArray::fromStringList(r.skipped);
    *res = out;
    if (r.sectors || r.entries) {
        Change ch;
        ch.op = "wipe";
        ch.note = QString("%1 sector(s) filled with %2, %3 deleted entr%4 erased")
                      .arg(r.sectors).arg(out["fill"].toString()).arg(r.entries).arg(r.entries == 1 ? "y" : "ies");
        c.changes.append(ch.json());
    }
    if (!c.g.json && !c.g.quiet)
        printf("%d sector(s) filled with %s (%lld bytes changed), %d deleted entr%s erased\n", r.sectors,
               qPrintable(out["fill"].toString()), qlonglong(r.bytes), r.entries, r.entries == 1 ? "y" : "ies");
    return true;
}

} // namespace cli
} // namespace dw
