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
// The commands and runCli (docs/cli.md). One invocation = one transaction = at most one save: every change is staged
// on the opened disc; the first error abandons the run (nothing is written); a run that staged something saves once
// through the program's OpenedImage after the whole disc has been checked.

#include "context.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QHash>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <algorithm>
#include <cstdio>
#include <memory>

#include <diskwrangler/app/clock.h>
#include <diskwrangler/cli/args.h>
#include <diskwrangler/cli/output.h>
#include <diskwrangler/fs/usage.h>

namespace dw {
namespace cli {

namespace {

// ---------------------------------------------------------------------------------------------- options

QVector<OptSpec> globalSpecs(const AppInfo &app) {
    QVector<OptSpec> s = {
        {"json", QChar(), false, false}, {"dry-run", QChar(), false, false}, {"vol", QChar(), true, false},
        {"fs", QChar(), true, false}, {"backup", QChar(), false, false}, {"quiet", 'q', false, false},
        {"help", 'h', false, false}, {"version", QChar(), false, false}};
    auto has = [&](const char *n) { return app.options.contains(n); };
    if (has("sides")) s.append({"sides", QChar(), true, false});
    s.append({"format", 'f', true, false});                    // cpmdw: a diskdef; acorndw: a preset id, on new only
    if (has("diskdefs")) s.append({"diskdefs", QChar(), true, true});
    if (has("charset")) s.append({"charset", QChar(), true, false});
    return s;
}

struct CmdDef {
    QString name;
    QString synopsis;                    // after the command word, for help and usage errors
    QString summary;
    QVector<OptSpec> opts;               // the command's own options (the tool's, filtered)
    int minPos = 0, maxPos = -1;         // positionals after the image (for new: after the file)
};

QVector<CmdDef> commandTable(const AppInfo &app) {
    auto has = [&](const char *n) { return app.options.contains(n); };
    auto keep = [&](QVector<OptSpec> v, const QStringList &toolOnly) {      // drop options this tool doesn't have
        QVector<OptSpec> o;
        for (const OptSpec &s : v)
            if (!toolOnly.contains(s.name) || has(s.name.toUtf8().constData())) o << s;
        return o;
    };
    QVector<CmdDef> t;
    t << CmdDef{"info", "IMAGE", "what the image is", {}, 0, 0};
    t << CmdDef{"check", "IMAGE [--strict]", "check every filesystem on the image", {{"strict", QChar(), false, false}}, 0, 0};
    t << CmdDef{"ls", "IMAGE [PATH] [-R] [-d] [--deleted]", "list a directory (or the deleted files)",
                {{"recursive", 'R', false, false}, {"directory", 'd', false, false}, {"deleted", QChar(), false, false}}, 0, -1};
    t << CmdDef{"get", "IMAGE PATH... HOSTDIR", "extract files to the host",
                keep({{"sidecars", QChar(), true, false}, {"user-folders", QChar(), true, false}, {"trim", QChar(), false, false},
                      {"manifest", QChar(), true, false}, {"replace", QChar(), false, false}, {"skip", QChar(), false, false}},
                     {"sidecars", "user-folders", "trim"}), 2, -1};
    t << CmdDef{"put", "IMAGE HOST... DIR", "add host files and folders",
                keep({{"sidecars", QChar(), true, false}, {"retro", QChar(), true, true}, {"replace", QChar(), false, false},
                      {"skip", QChar(), false, false}, {"letters", QChar(), true, false}, {"force", QChar(), false, false},
                      {"atominpc", QChar(), false, false}},
                     {"sidecars", "atominpc"}), 1, -1};
    t << CmdDef{"rm", "IMAGE PATH... [-r] [--force]", "delete files and directories",
                {{"recursive", 'r', false, false}, {"force", QChar(), false, false}}, 1, -1};
    t << CmdDef{"mkdir", "IMAGE PATH... [-p]", "make directories", {{"parents", 'p', false, false}}, 1, -1};
    t << CmdDef{"mv", "IMAGE FROM TO", "rename or move", {}, 2, 2};
    t << CmdDef{"attr", "IMAGE PATH... [--set KEY=VALUE]...", "show or change attributes", {{"set", QChar(), true, true}}, 1, -1};
    t << CmdDef{"title", "IMAGE [TEXT]", "show or set the title or label", {}, 0, 1};
    t << CmdDef{"boot", "IMAGE [OPTION]", "show or set the boot option", {}, 0, 1};
    t << CmdDef{"new", "FILE --format=ID [...]", "make a blank image",
                keep({{"title", QChar(), true, false}, {"dosboot", QChar(), true, false}, {"container", QChar(), true, false},
                      {"stamps", QChar(), false, false}, {"label", QChar(), true, false}, {"separate-sides", QChar(), false, false},
                      {"track0", QChar(), true, false}, {"replace", QChar(), false, false}, {"list", QChar(), false, false}},
                     {"title", "dosboot", "stamps", "label", "separate-sides", "track0"}), 0, 1};
    t << CmdDef{"convert", "IMAGE [OUT] [--container=KIND] [--to-sides=ORDER]", "write the image in another container",
                keep({{"container", QChar(), true, false}, {"to-sides", QChar(), true, false}, {"track0", QChar(), true, false},
                      {"replace", QChar(), false, false}},
                     {"to-sides", "track0"}), 0, 1};
    t << CmdDef{"copy", "SRC DEST PATH... [--into=DIR] [--to-vol=NAME]", "copy between images",
                {{"into", QChar(), true, false}, {"to-vol", QChar(), true, false}, {"replace", QChar(), false, false},
                 {"skip", QChar(), false, false}, {"letters", QChar(), true, false}, {"force", QChar(), false, false}}, 1, -1};
    t << CmdDef{"map", "IMAGE [--runs|--tracks]", "show what each sector of the disc holds",
                {{"runs", QChar(), false, false}, {"tracks", QChar(), false, false}}, 0, 0};
    t << CmdDef{"wipe", "IMAGE [--fill=BYTE] [--keep-deleted]", "clear unused space (and deleted files' entries)",
                {{"fill", QChar(), true, false}, {"keep-deleted", QChar(), false, false}}, 0, 0};
    t << CmdDef{"undelete", QString("IMAGE PATH [--as=NAME]") + (has("user") ? " [--user=N]" : ""), "restore a deleted file",
                keep({{"as", QChar(), true, false}, {"user", QChar(), true, false}}, {"user"}), 1, 1};
    t << CmdDef{"script", "IMAGE [FILE|-]", "run many commands on one image, one save", {}, 0, 1};
    return t;
}

QString toolPrefix(const Ctx &c) { return c.app.tool + ": "; }

const fs::AttrSpec *volumeSpec(const fs::Volume *v, const QStringList &keys) {
    static QVector<fs::AttrSpec> hold;
    hold = v->volumeAttrs();
    for (const QString &k : keys)
        for (const fs::AttrSpec &s : std::as_const(hold)) if (s.key == k) return &s;
    return nullptr;
}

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

QString tempBeside(const QString &file, const char *tag) {
    const QFileInfo fi(file);
    return fi.absoluteDir().filePath(QString(".%1-%2-%3").arg(tag, QUuid::createUuid().toString(QUuid::Id128).left(8), fi.fileName()));
}

int exitFor(const OpenOutcome &o) { return o.exitCode(); }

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

// ---------------------------------------------------------------------------------------------- the dispatcher

bool dispatch(Ctx &c, const QString &cmd, const Parsed &p, const QStringList &pos, Result *res) {
    if (cmd == "info") return cmdInfo(c, p, pos, res);
    if (cmd == "check") return cmdCheck(c, p, pos, res);
    if (cmd == "ls") return cmdLs(c, p, pos, res);
    if (cmd == "get") return cmdGet(c, p, pos, res);
    if (cmd == "put") return cmdPut(c, p, pos, res);
    if (cmd == "rm") return cmdRm(c, p, pos, res);
    if (cmd == "mkdir") return cmdMkdir(c, p, pos, res);
    if (cmd == "mv") return cmdMv(c, p, pos, res);
    if (cmd == "attr") return cmdAttr(c, p, pos, res);
    if (cmd == "title") return cmdTitle(c, p, pos, res);
    if (cmd == "boot") return cmdBoot(c, p, pos, res);
    if (cmd == "new") return cmdNew(c, p, pos, res);
    if (cmd == "convert") return cmdConvert(c, p, pos, res);
    if (cmd == "copy") return cmdCopy(c, p, pos, res);
    if (cmd == "map") return cmdMap(c, p, pos, res);
    if (cmd == "wipe") return cmdWipe(c, p, pos, res);
    if (cmd == "undelete") return cmdUndelete(c, p, pos, res);
    c.fail(ExitUsage, "unknown command " + cmd);
    return false;
}

const CmdDef *findCmd(const QVector<CmdDef> &t, const QString &n) {
    for (const CmdDef &d : t) if (d.name == n) return &d;
    return nullptr;
}

// One option as help shows it: "-R, --recursive", "--container=VALUE", "--retro=VALUE..." (repeatable).
QString optionText(const OptSpec &o) {
    QString s = o.shortName.isNull() ? QString() : QString("-%1, ").arg(o.shortName);
    s += "--" + o.name;
    if (o.takesValue) s += "=VALUE";
    if (o.repeat) s += "...";
    return s;
}

// What COMMAND --help prints: the usage line, the summary, and the command's own options (the tool's, filtered),
// which the manual pages are checked against (core/ci/check-manpage.sh).
QString commandHelp(const AppInfo &app, const CmdDef &d) {
    QString s = QString("usage: %1 %2 %3\n  %4\n").arg(app.tool, d.name, d.synopsis, d.summary);
    if (!d.opts.isEmpty()) {
        QStringList o;
        for (const OptSpec &spec : d.opts) o << optionText(spec);
        s += "options: " + o.join("  ") + "\n";
    }
    return s;
}

QString usageText(const AppInfo &app, const QVector<CmdDef> &t) {
    QString s = QString("usage: %1 [GLOBAL OPTIONS] COMMAND [OPTIONS] ARGS...\n\ncommands:\n").arg(app.tool);
    for (const CmdDef &d : t) s += QString("  %1 %2\n      %3\n").arg(d.name, d.synopsis, d.summary);
    s += "\nglobal options: --json --dry-run --vol=NAME --fs=ID --backup -q|--quiet -h|--help --version";
    for (const char *o : {"sides", "diskdefs", "charset"}) if (app.options.contains(QString::fromLatin1(o))) s += QString(" --") + o + "=...";
    s += " -f|--format=NAME\n";
    s += QString("'%1 COMMAND --help' lists a command's options. The full reference: 'man %1' (the Linux .deb), or\n"
                 "docs/cli.md in DiskWranglerCore.\n").arg(app.tool);
    return s;
}

bool globalsFrom(const Parsed &p, GlobalOpts *g) {
    g->json = p.has("json"); g->dryRun = p.has("dry-run"); g->backup = p.has("backup"); g->quiet = p.has("quiet");
    g->vol = p.value("vol"); g->fs = p.value("fs"); g->sides = p.value("sides"); g->format = p.value("format");
    g->charset = p.value("charset"); g->diskdefs = p.values("diskdefs");
    return true;
}

Parsed mergeParsed(const Parsed &a, const Parsed &b) {
    Parsed m = a;
    for (auto it = b.opts.begin(); it != b.opts.end(); ++it) m.opts[it.key()] = it.value();
    m.positional = b.positional;
    return m;
}

// ---------------------------------------------------------------------------------------------- script

struct ScriptLine {
    int line = 0;
    QString text, cmd;
    Parsed parsed;
    QStringList pos;
};

bool parseScript(Ctx &c, const QVector<CmdDef> &table, const QString &text, QVector<ScriptLine> *out) {
    static const QStringList forbidden = {"new", "convert", "script"};
    const QStringList lines = text.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        QString l = lines[i];
        if (l.endsWith('\r')) l.chop(1);
        QStringList words;
        QString err;
        if (!tokenise(l, &words, &err)) { c.fail(ExitUsage, QString("script line %1: %2").arg(i + 1).arg(err)); return false; }
        if (words.isEmpty()) continue;
        ScriptLine sl;
        sl.line = i + 1;
        sl.text = l.trimmed();
        sl.cmd = words[0];
        const CmdDef *d = findCmd(table, sl.cmd);
        if (!d) { c.fail(ExitUsage, QString("script line %1: unknown command '%2'").arg(sl.line).arg(sl.cmd)); return false; }
        if (forbidden.contains(sl.cmd)) { c.fail(ExitUsage, QString("script line %1: %2 can't be used in a script").arg(sl.line).arg(sl.cmd)); return false; }
        QVector<OptSpec> specs = d->opts;
        specs.append({"vol", QChar(), true, false});
        if (!parseArgs(words.mid(1), specs, &sl.parsed, &err)) {
            const bool glob = err.contains("--json") || err.contains("--dry-run") || err.contains("--backup") || err.contains("--fs") ||
                              err.contains("--format") || err.contains("--sides") || err.contains("--diskdefs") || err.contains("--charset");
            c.fail(ExitUsage, QString("script line %1: %2%3").arg(sl.line).arg(err, glob ? " (give it on the script command, not on a line)" : QString()));
            return false;
        }
        sl.pos = sl.parsed.positional;
        // positionals: copy SRC PATH...; everything else as on the command line without the image
        int minPos = d->minPos, maxPos = d->maxPos;
        if (sl.cmd == "put") minPos = 1;                       // HOST... DIR (or just DIR with --retro)
        if (sl.pos.size() < minPos || (maxPos >= 0 && sl.pos.size() > maxPos)) {
            c.fail(ExitUsage, QString("script line %1: usage: %2 %3").arg(sl.line).arg(d->name, d->synopsis.section(' ', 1)));
            return false;
        }
        out->append(sl);
    }
    return true;
}

bool cmdScript(Ctx &c, const Parsed &, const QStringList &pos, Result *res, const QVector<CmdDef> &table) {
    QByteArray text;
    if (pos.isEmpty() || pos[0] == "-") {
        QFile in;
        if (!in.open(stdin, QIODevice::ReadOnly)) { c.fail(ExitFailed, QString("cannot read standard input: %1").arg(in.errorString())); return false; }
        text = in.readAll();
    } else {
        QFile f(pos[0]);
        if (!f.open(QIODevice::ReadOnly)) { c.fail(ExitNotFound, QString("%1: %2").arg(pos[0], f.errorString()), pos[0]); return false; }
        text = f.readAll();
    }
    QVector<ScriptLine> lines;
    if (!parseScript(c, table, QString::fromUtf8(text), &lines)) return false;
    QJsonArray results;
    bool ok = true;
    for (const ScriptLine &sl : std::as_const(lines)) {
        QJsonArray outerChanges = c.changes, outerWarnings = c.warnings;
        c.changes = QJsonArray();
        c.warnings = QJsonArray();
        const bool volWas = c.volSet;
        Result r;
        c.err = Error();
        Parsed p = sl.parsed;
        if (!p.has("vol") && !c.g.vol.isEmpty()) p.opts["vol"] << c.g.vol;
        const bool good = dispatch(c, sl.cmd, p, sl.pos, &r);
        QJsonObject lr;
        lr["line"] = sl.line;
        lr["text"] = sl.text;
        lr["command"] = sl.cmd;
        lr["exit"] = good ? 0 : c.err.code;
        lr["result"] = r;
        lr["changes"] = c.changes;
        lr["warnings"] = c.warnings;
        if (good) lr["error"] = QJsonValue(QJsonValue::Null);
        else {
            QJsonObject e;
            e["code"] = c.err.code;
            e["kind"] = exitKind(c.err.code);
            e["message"] = c.err.message;
            e["path"] = c.err.path.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(c.err.path);
            lr["error"] = e;
        }
        results.append(lr);
        for (const QJsonValue &v : std::as_const(c.changes)) outerChanges.append(v);
        for (const QJsonValue &v : std::as_const(c.warnings)) outerWarnings.append(v);
        c.changes = outerChanges;
        c.warnings = outerWarnings;
        (void)volWas;
        if (!good) { c.err.message = QString("script line %1: %2").arg(sl.line).arg(c.err.message); ok = false; break; }
    }
    Result o;
    o["lines"] = results;
    *res = o;
    return ok;
}

} // namespace

// ---------------------------------------------------------------------------------------------- public pieces

QString OpenedImage::volName(int mount) const {
    const fs::Disc &d = const_cast<OpenedImage *>(this)->disc();
    if (mount < 0 || mount >= d.mounts().size()) return QString();
    QString s = d.mounts()[mount].label.toLower();
    s.remove(' ');
    return s;
}

bool OpenedImage::convertTo(const QString &, const ConvertOptions &, QJsonObject *, QString *err, int *exit) {
    *err = "this program can't convert images";
    *exit = ExitUnsupported;
    return false;
}

bool OpenedImage::convertSides(const QString &, QString *err, int *exit) {
    *err = "this image has no side order to change";
    *exit = ExitUnsupported;
    return false;
}

int OpenOutcome::exitCode() const {
    switch (status) {
    case Ok: return ExitOk;
    case NotFound: return ExitNotFound;
    case Failed: return ExitFailed;
    case Usage: return ExitUsage;
    case Foreign: return ExitForeign;
    case Ambiguous: return ExitAmbiguous;
    case Unrecognised: return ExitUnrecognised;
    case Unsupported: return ExitUnsupported;
    }
    return ExitFailed;
}

QString OpenOutcome::verdictName() const {
    switch (verdict.action) {
    case fs::Verdict::Open: return "open";
    case fs::Verdict::Ask: return "ask";
    case fs::Verdict::Handoff: return "handoff";
    case fs::Verdict::None: break;
    }
    return "none";
}

void resolveVerdict(const fs::Verdict &v, const QString &fsOption, OpenOutcome *out) {
    out->verdict = v;
    if (!fsOption.isEmpty()) {
        for (int i = 0; i < v.ranked.size(); ++i) {
            if (v.ranked[i].fsId != fsOption) continue;
            out->chosen = i;
            if (v.ranked[i].foreign()) {
                out->status = OpenOutcome::Foreign;
                out->message = QString("this disc belongs to %1 (%2)").arg(v.ranked[i].owner.name, v.ranked[i].owner.releases);
            } else {
                out->status = OpenOutcome::Ok;
            }
            return;
        }
        out->status = OpenOutcome::Unrecognised;
        out->message = QString("nothing read this disc as '%1'").arg(fsOption);
        return;
    }
    switch (v.action) {
    case fs::Verdict::Open:
        out->chosen = v.best;
        out->status = OpenOutcome::Ok;
        break;
    case fs::Verdict::Ask:
        out->status = OpenOutcome::Ambiguous;
        out->message = QString("this disc could equally be %1 or %2: choose with --fs=%3 or --fs=%4")
                           .arg(v.ranked[v.best].name, v.ranked[v.rival].name, v.ranked[v.best].fsId, v.ranked[v.rival].fsId);
        break;
    case fs::Verdict::Handoff:
        out->chosen = v.best;
        out->status = OpenOutcome::Foreign;
        out->message = QString("this disc belongs to %1 (%2)").arg(v.ranked[v.best].owner.name, v.ranked[v.best].owner.releases);
        break;
    case fs::Verdict::None:
        out->status = OpenOutcome::Unrecognised;
        out->message = "nothing recognised this disc (--fs=ID tries a reading anyway)";
        break;
    }
}

QJsonObject containerInfo(const QString &path, const device::Container &c) {
    QString k;
    switch (c.kind()) {
    case device::Kind::Raw: k = "raw"; break;
    case device::Kind::Imd: k = "imd"; break;
    case device::Kind::Dsk: k = "dsk"; break;
    case device::Kind::Edsk: k = "edsk"; break;
    case device::Kind::Td0: k = "td0"; break;
    case device::Kind::None: k = "none"; break;
    }
    QJsonObject o;
    o["kind"] = k;
    o["name"] = device::kindName(c.kind());
    o["size"] = double(QFileInfo(path).size());
    o["readOnly"] = c.readOnlyContainer();
    return o;
}

// The command line's words for the host reader's first error (xfer/hostread.h): what both console programs say.
bool hostReadFailed(const QVector<xfer::HostReadError> &errors, QString *err, int *exit) {
    if (errors.isEmpty()) return false;
    const xfer::HostReadError &e = errors.first();
    if (e.kind == xfer::HostReadError::NotFound) { *err = QString("%1: no such file or folder").arg(e.path); *exit = ExitNotFound; }
    else { *err = QString("%1: cannot read (%2)").arg(e.path, e.reason); *exit = ExitFailed; }
    return true;
}

} // namespace cli

// ---------------------------------------------------------------------------------------------- runCli

namespace {
using namespace cli;

QByteArray envelope(const Ctx &c, const QString &cmd, bool ok, bool saved, const Result &result, const QString &imageArg) {
    QJsonObject o;
    o["schema"] = 1;
    o["tool"] = c.app.tool;
    o["command"] = cmd;
    o["image"] = imageArg.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(imageArg);
    o["vol"] = c.volSet ? QJsonValue(c.volLabel) : QJsonValue(QJsonValue::Null);
    o["ok"] = ok;
    o["exit"] = c.err.code;
    o["dryRun"] = c.g.dryRun;
    o["saved"] = saved;
    o["result"] = result;
    o["changes"] = c.changes;
    o["warnings"] = c.warnings;
    if (ok) o["error"] = QJsonValue(QJsonValue::Null);
    else {
        QJsonObject e;
        e["code"] = c.err.code;
        e["kind"] = exitKind(c.err.code);
        e["message"] = c.err.message;
        e["path"] = c.err.path.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(c.err.path);
        o["error"] = e;
    }
    return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

} // namespace

int runCli(int argc, char **argv, const cli::AppInfo &app) {
    using namespace cli;
    QStringList args;
    for (int i = 1; i < argc; ++i) args << QString::fromLocal8Bit(argv[i]);
    {   // repeatable output: the clock the programs stamp discs with
        bool ok = false;
        const qint64 epoch = qEnvironmentVariable("SOURCE_DATE_EPOCH").toLongLong(&ok);
        if (ok) dw::setNow(QDateTime::fromSecsSinceEpoch(epoch));
    }
    const QVector<CmdDef> table = commandTable(app);
    const QVector<OptSpec> gspecs = globalSpecs(app);
    Ctx c(app);
    auto usageFail = [&](const QString &msg, const QString &cmd, bool json, const QString &image) {
        c.err.code = ExitUsage; c.err.message = msg;
        if (json) printf("%s", envelope(c, cmd, false, false, Result(), image).constData());
        fprintf(stderr, "%s%s\n", qPrintable(toolPrefix(c)), qPrintable(msg));
        return int(ExitUsage);
    };
    bool jsonWanted = args.contains("--json");
    Parsed lead;
    QStringList rest;
    QString perr;
    if (!parseLeading(args, gspecs, &lead, &rest, &perr)) return usageFail(perr, QString(), jsonWanted, QString());
    if (lead.has("version")) {
        printf("%s %s (DiskWranglerCore %s)\n", qPrintable(app.tool), qPrintable(app.program.version), DW_CORE_VERSION);
        return 0;
    }
    if (rest.isEmpty()) {
        if (lead.has("help")) { printf("%s", qPrintable(usageText(app, table))); return 0; }
        fprintf(stderr, "%s", qPrintable(usageText(app, table)));
        return usageFail("no command given", QString(), jsonWanted, QString());
    }
    const QString cmd = rest[0];
    const CmdDef *def = findCmd(table, cmd);
    if (!def) return usageFail(QString("unknown command '%1' (try --help)").arg(cmd), cmd, jsonWanted, QString());
    QVector<OptSpec> specs = gspecs + def->opts;
    Parsed after;
    if (!parseArgs(rest.mid(1), specs, &after, &perr)) return usageFail(perr, cmd, jsonWanted, QString());
    Parsed p = mergeParsed(lead, after);
    if (p.has("help")) {
        printf("%s", qPrintable(commandHelp(app, *def)));
        return 0;
    }
    globalsFrom(p, &c.g);
    const QStringList positional = p.positional;
    if (!c.g.format.isEmpty() && cmd != "new" && !app.options.contains("format-open"))
        return usageFail(QString("%1 takes --format only on new").arg(app.tool), cmd, c.g.json, QString());
    if (!c.g.sides.isEmpty() && cmd != "new" && c.g.sides != "auto" && c.g.sides != "interleaved" && c.g.sides != "sequential")
        return usageFail("--sides is auto, interleaved or sequential", cmd, c.g.json, QString());
    if (c.g.vol.toLower() == "all" && cmd != "ls" && cmd != "info")
        return usageFail("--vol=all is only for ls and info", cmd, c.g.json, QString());
    if (cmd == "get" && positional.size() >= 1 && positional.last() == "-" && c.g.json)
        return usageFail("get to '-' (stdout) can't be combined with --json", cmd, true, positional.value(0));

    // the argument count, and which positional is the image
    QStringList pos;
    QString imageArg;
    const bool isNew = cmd == "new", isCopy = cmd == "copy";
    int need = def->minPos + (isNew ? 0 : 1);
    if (isCopy) need = 2;                                      // SRC DEST [PATH...]
    if (isNew && p.has("list")) need = 0;
    const int count = positional.size();
    if (count < need || (def->maxPos >= 0 && count > def->maxPos + (isNew ? 0 : 1) + (isCopy ? 1 : 0)))
        return usageFail(QString("usage: %1 %2 %3").arg(app.tool, def->name, def->synopsis), cmd, c.g.json, positional.value(0));
    if (isNew) { pos = positional; imageArg = positional.value(0); }
    else if (isCopy) { imageArg = positional[1]; pos = QStringList{positional[0]} + positional.mid(2); }
    else { imageArg = positional[0]; pos = positional.mid(1); }
    c.imagePath = imageArg;

    Result result;
    bool ok = true, saved = false;
    if (!c.g.diskdefs.isEmpty()) {          // loaded before anything uses the format library, so that a definition
        QString why;                        // skipped is said whatever the command (new loads them again: no-op)
        QStringList warnings;
        int code = ExitFailed;
        ok = app.backend->loadDiskdefs(c.g.diskdefs, &warnings, &why, &code);
        for (const QString &w : std::as_const(warnings)) c.warn(w);
        if (!ok) c.fail(code, why);
    }
    if (ok && !isNew) {
        if (!QFileInfo::exists(imageArg)) {
            c.fail(ExitNotFound, QString("%1: no such file").arg(imageArg), imageArg);
            ok = false;
        } else {
            c.outcome = app.backend->open(imageArg, c.openOptions());
            if (c.outcome.status == OpenOutcome::Ok) c.img = std::move(c.outcome.image);
            else {
                c.fail(c.outcome.exitCode(), c.outcome.message);
                ok = false;
                if (cmd == "info") {
                    fillInfo(c, p, &result);
                    if (!c.g.json && !c.g.quiet) infoText(c, result);          // what was found, and the readings --fs chooses between
                }
                if (c.outcome.status == OpenOutcome::Foreign && c.outcome.chosen >= 0) {
                    result["owner"] = otherAppJson(c.outcome.verdict.ranked[c.outcome.chosen].owner);
                } else if (c.outcome.status == OpenOutcome::Foreign) {
                    result["owner"] = QJsonValue(QJsonValue::Null);
                }
                if (c.outcome.status == OpenOutcome::Ambiguous) {
                    QJsonArray two;
                    two.append(candidateJson(c.outcome.verdict.ranked[c.outcome.verdict.best]));
                    two.append(candidateJson(c.outcome.verdict.ranked[c.outcome.verdict.rival]));
                    result["candidates"] = two;
                }
            }
        }
    }
    if (ok && c.img && !c.g.charset.isEmpty()) c.img->setCharset(c.g.charset);
    if (ok) {
        if (cmd == "script") ok = cmdScript(c, p, pos, &result, table);
        else ok = dispatch(c, cmd, p, pos, &result);
    }
    if (ok && c.img && cmd != "convert" && c.img->dirty()) {
        const fs::Report rep = c.img->disc().validateAll();
        if (!rep.ok()) {
            c.fail(ExitCheck, "the disc failed its check, so nothing was written: " + rep.errors.join("; "));
            ok = false;
        } else if (!c.g.dryRun) {
            QString err;
            if (!c.img->save(c.g.backup, &err)) { c.fail(ExitSave, err); ok = false; }
            else saved = true;
        }
    } else if (ok && c.img && cmd == "convert" && c.img->dirty()) {            // an in-place change of side order
        if (!c.g.dryRun) {
            QString err;
            if (!c.img->save(c.g.backup, &err)) { c.fail(ExitSave, err); ok = false; } else saved = true;
        }
    }
    if (!ok && c.img) c.img->disc().revert();
    if (isNew && ok && !c.g.dryRun) saved = true;
    if (c.g.json) printf("%s", envelope(c, cmd, ok, saved, result, imageArg).constData());
    if (!ok) fprintf(stderr, "%s%s\n", qPrintable(toolPrefix(c)), qPrintable(c.err.message));
    if (!c.g.quiet || !ok)
        for (const QJsonValue &w : std::as_const(c.warnings)) if (!c.g.json) fprintf(stderr, "%swarning: %s\n", qPrintable(toolPrefix(c)), qPrintable(w.toString()));
    fflush(stdout);
    return ok ? 0 : c.err.code;
}

} // namespace dw
