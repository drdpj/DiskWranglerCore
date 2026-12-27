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
// The commands that only read a disc: info, check and ls.

#include "context.h"

#include <QFileInfo>
#include <algorithm>
#include <cstdio>

#include <diskwrangler/cli/output.h>

namespace dw {
namespace cli {

// ---------------------------------------------------------------------------------------------- info, check, ls

void fillInfo(Ctx &c, const Parsed &p, Result *res) {
    const OpenOutcome &o = c.outcome;
    Result r;
    r["container"] = o.container.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(o.container);
    r["verdict"] = o.verdictName();
    QJsonArray cands;
    for (const fs::Candidate &k : o.verdict.ranked) cands.append(candidateJson(k));
    r["candidates"] = cands;
    if (o.chosen >= 0 && o.chosen < o.verdict.ranked.size()) r["chosen"] = candidateJson(o.verdict.ranked[o.chosen]);
    else r["chosen"] = QJsonValue(QJsonValue::Null);
    const fs::Candidate *bc = o.verdict.bestCandidate();
    const fs::Candidate *own = o.chosen >= 0 && o.chosen < o.verdict.ranked.size() ? &o.verdict.ranked[o.chosen] : bc;
    r["owner"] = own && own->foreign() && o.verdict.action != fs::Verdict::Open ? QJsonValue(otherAppJson(own->owner)) : QJsonValue(QJsonValue::Null);
    QJsonArray vols;
    if (c.img) {
        const QString opt = p.value("vol", c.g.vol);
        QVector<int> which;
        if (opt.isEmpty() || opt.toLower() == "all") for (int i = 0; i < c.img->disc().mounts().size(); ++i) which << i;
        else {
            QString err;
            const int i = pickMount(c, c.img.get(), opt, false, &err);
            if (i < 0) { c.fail(ExitUsage, err); return; }
            which << i;
        }
        for (int i : std::as_const(which)) {
            const fs::Disc::Mount &m = c.img->disc().mounts()[i];
            QJsonObject v;
            v["vol"] = c.img->volName(i);
            v["label"] = m.label;
            v["fsId"] = m.vol->fsId();
            v["readOnly"] = m.readOnly;
            v["readOnlyWhy"] = m.readOnlyWhy.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(m.readOnlyWhy);
            v["caps"] = capsJson(m.vol->caps());
            v["info"] = volumeInfoJson(m.vol->info());
            v["volumeAttrs"] = attrsJson(m.vol->volumeAttrs(), m.vol->volumeValues(), false);
            v["volumeAttrSpecs"] = attrSpecsJson(m.vol->volumeAttrs());
            v["fileAttrSpecs"] = attrSpecsJson(m.vol->fileAttrs());
            vols.append(v);
        }
        r["app"] = c.img->app();
    } else {
        r["app"] = QJsonValue(QJsonValue::Null);
    }
    r["volumes"] = vols;
    *res = r;
}

namespace {

void line(const QString &s) { printf("%s\n", qPrintable(s)); }
void indented(const QString &s) { line("  " + s); }

void infoContainer(Ctx &c, const QJsonObject &k) {
    if (k.isEmpty()) return;
    const device::Container *ct = c.img ? c.img->disc().container() : nullptr;
    const bool ro = k["readOnly"].toBool() || !QFileInfo(c.imagePath).isWritable() || (ct && !ct->writable());
    line(QString("container: %1, %2 bytes%3")
             .arg(k["kind"].toString()).arg(qint64(k["size"].toDouble())).arg(ro ? ", read-only" : ""));
}

// What was found, its notes (returned), and the other readings.
QStringList infoDetection(Ctx &c, const Result &res) {
    const QJsonObject ch = res["chosen"].toObject();
    QString detection = "detection: " + res["verdict"].toString();
    if (!ch.isEmpty()) detection += QString(": %1 (%2)").arg(ch["description"].toString(), ch["tier"].toString());
    line(detection);
    QStringList notes;
    const auto noteList = ch["notes"].toArray();
    for (const QJsonValue &n : noteList)
        if (!n.toString().isEmpty()) {
            notes << n.toString();
            indented(n.toString());
        }
    const QJsonArray cands = res["candidates"].toArray();
    for (int i = 0; i < cands.size(); ++i) {
        if (i == c.outcome.chosen) continue;
        const QJsonObject o = cands[i].toObject();
        indented(QString("also: %1 (%2)").arg(o["description"].toString(), o["tier"].toString()));
    }
    return notes;
}

void infoFormatOrSides(const QJsonObject &app) {
    const QJsonObject fmt = app["format"].toObject(), sides = app["sides"].toObject();
    if (!fmt.isEmpty()) {
        const QString name = fmt["name"].toString();
        // (a custom format's name and origin are both "detected")
        if (name == "detected" || name == "by-hand") line("format: custom, not in the library");
        else line(QString("format: %1 (%2)").arg(name, fmt["origin"].toString()));
        if (!fmt["summary"].toString().isEmpty()) indented(fmt["summary"].toString());
    } else if (sides["doubleSided"].toBool()) {
        const QString how = sides["forced"].toBool() ? "forced" : sides["confirmed"].toBool() ? "detected" : "assumed";
        line(QString("sides: %1, %2").arg(sides["order"].toString(), how));
    }
}

// cpmdw reports its own confidence and the reason for it; acorndw's reading is the chosen candidate's tier. notes:
// those already shown.
void infoReading(Ctx &c, const QJsonObject &app, const QJsonObject &chosen, const QStringList &notes) {
    const bool own = app.contains("confidence");
    const QString confidence = own ? app["confidence"].toString() : chosen["tier"].toString();
    const bool safe = own ? app["safeToWrite"].toBool() : chosen.value("safeToWrite").toBool(true);
    line(QString("reading: %1, %2").arg(confidence, safe ? "safe to write" : "read-only"));
    const QString why = own ? app["why"].toString() : QString();
    if (!why.isEmpty() && !notes.contains(why)) indented(why);            // (cpmdw's candidate notes already say it)
    if (!safe && !c.img->readOnlyWhy().isEmpty()) indented(c.img->readOnlyWhy());
}

void infoDefinition(const QJsonObject &app) {
    const QString diskdef = app["format"].toObject().value("diskdef").toString();
    if (!app.contains("fromLibrary") || app["fromLibrary"].toBool() || diskdef.isEmpty()) return;
    line("definition:");
    const auto lines = diskdef.split('\n');
    for (const QString &l : lines) indented(l);
    indented("To change this disc, save the definition to a file, give it a name,");
    indented("and pass --diskdefs=FILE --format=NAME with each command.");
}

void infoVolume(Ctx &c, const QJsonObject &o) {
    const QJsonObject i = o["info"].toObject();
    const QString vol = o["vol"].toString();
    QString head = QString("volume %1: %2 (%3)").arg(vol, o["label"].toString(), o["fsId"].toString());
    for (int m = 0; m < c.img->disc().mounts().size(); ++m) {
        if (c.img->volName(m) != vol) continue;
        const WriteBlock w = writeBlock(c.img.get(), m);
        if (!w.blocked()) continue;
        const bool said = w.why.isEmpty() || w.why == c.img->readOnlyWhy();        // (by the reading)
        head += said ? QString(", read-only") : ", read-only: " + w.why;
    }
    line(head);
    if (!i["title"].toString().isEmpty()) indented(QString("title: \"%1\"").arg(i["title"].toString()));
    const qint64 total = qint64(i["total"].toDouble()), free = qint64(i["free"].toDouble());
    indented(QString("%1 used, %2 free, %3 bytes").arg(total - free).arg(free).arg(total));
}

} // namespace

// info as text (docs/cli.md, "info text layout"), made from the JSON fillInfo built: the container, the detection, the
// format (cpmdw) or side order (acorndw), the reading, the definition (cpmdw, a layout not in the library) and the
// volumes. A disc that could not be opened has only the first two: what was found, and the other readings --fs chooses
// between.
void infoText(Ctx &c, const Result &res) {
    infoContainer(c, res["container"].toObject());
    const QStringList notes = infoDetection(c, res);
    if (!c.img) return;
    const QJsonObject app = res["app"].toObject();
    infoFormatOrSides(app);
    infoReading(c, app, res["chosen"].toObject(), notes);
    infoDefinition(app);
    const auto volumes = res["volumes"].toArray();
    for (const QJsonValue &v : volumes) infoVolume(c, v.toObject());
}

bool cmdInfo(Ctx &c, const Parsed &p, const QStringList &, Result *res) {
    fillInfo(c, p, res);
    if (c.err.failed()) return false;
    const QString sides = c.img ? c.img->disc().sameSidesWarning() : QString();
    if (!sides.isEmpty()) c.warn(sides);
    if (!c.g.json && !c.g.quiet) infoText(c, *res);
    return true;
}

bool cmdCheck(Ctx &c, const Parsed &p, const QStringList &, Result *res) {
    const fs::Report r = c.img->disc().validateAll();
    Result o;
    o["errors"] = QJsonArray::fromStringList(r.errors);
    o["warnings"] = QJsonArray::fromStringList(r.warnings);
    o["info"] = QJsonArray::fromStringList(r.info);
    *res = o;
    if (!r.ok()) { c.fail(ExitCheck, QString("%1 error(s) found").arg(r.errors.size())); return false; }
    if (p.has("strict") && !r.warnings.isEmpty()) { c.fail(ExitCheck, QString("%1 warning(s) found (--strict)").arg(r.warnings.size())); return false; }
    return true;
}

namespace {

// ---- the text of ls (docs/cli.md, "ls text layout"). The entries are collected first, with the JSON in the order the
// volume lists them, and formatted in a second pass: the columns, their widths and which of them show at all depend on
// every entry of the listing.

struct LsRow {
    QStringList key;                     // sort key: the levels of the path, lower case (user areas in number order)
    QString name, type, attrs, size, date;
    int attrWidth = 0;                   // letters the volume can show: its attribute column stays even if none is set
};

struct LsBlock {                         // what is listed of one volume: one header, then its entries
    QString header;
    QVector<LsRow> rows;
};

struct LsOut {
    QJsonArray entries;                  // JSON: in the order the volume lists them
    QVector<LsBlock> blocks;             // text
    LsBlock &block() { return blocks.last(); }
};

// A level's sort key where it is a user area: "user 10" after "user 2".
QString numberedKey(const QString &s) {
    QString out;
    for (int i = 0; i < s.size();) {
        if (!s[i].isDigit()) { out += s[i++].toLower(); continue; }
        int j = i;
        while (j < s.size() && s[j].isDigit()) ++j;
        out += s.mid(i, j - i).rightJustified(12, '0');
        i = j;
    }
    return out;
}

// By name, ignoring case, level by level, so a directory comes before its contents and the entries of each directory
// are in name order; CP/M: user area first (numerically), then name.
bool rowLess(const LsRow &a, const LsRow &b) {
    const int n = qMin(a.key.size(), b.key.size());
    for (int i = 0; i < n; ++i) {
        const int c = a.key[i].compare(b.key[i]);
        if (c != 0) return c < 0;
    }
    if (a.key.size() != b.key.size()) return a.key.size() < b.key.size();
    return a.name < b.name;              // names that differ only in case: a fixed order
}

void emitEntry(const VolRef &r, const Path &dir, const fs::Entry &e, bool withVol, LsOut *out) {
    QJsonObject o = entryJson(*r.v, dir, e);
    if (withVol) o["vol"] = r.name;
    out->entries.append(o);
    const Path p = dir.child(e.name);
    const bool users = r.v->caps().namespaces;
    LsRow row;
    if (r.v->caps().ordered) row.key << QString::number(out->block().rows.size()).rightJustified(10, '0');   // as listed
    else
        for (int i = 0; i < p.parts.size(); ++i) row.key << (users && i == 0 ? numberedKey(p.parts[i]) : p.parts[i].toLower());
    // a labelled entry (a tape's second GAME, named "GAME (2)") is listed by its label, as the window shows it; --json
    // gives both
    row.name = (withVol ? r.name + ":" : QString()) + r.v->displayPath(e.label.isEmpty() ? p : dir.child(e.label));
    row.type = e.isDir() ? "D" : "";
    row.attrs = attrSummary(r, e);
    const auto specs = r.v->fileAttrs();
    for (const fs::AttrSpec &a : specs)
        if (a.type == fs::AttrSpec::Bool && a.column && !a.letter.isEmpty()) ++row.attrWidth;
    if (!e.isDir()) row.size = (e.sizeExact || !r.v->marksInexactSizes() ? QString() : QString("~")) + QString::number(e.size);
    if (e.modified.isValid()) row.date = e.modified.toString("yyyy-MM-dd HH:mm");
    out->block().rows.append(row);
}

// NAME  TYPE  ATTRIBUTES  SIZE  DATE: a column that is empty in every row is left out (the attribute column stays
// wherever the volume has attributes to show, so a listing keeps its shape), the others are as wide as their
// widest cell, two spaces between, nothing trailing.
QStringList lsLines(QVector<LsRow> rows) {
    std::stable_sort(rows.begin(), rows.end(), rowLess);
    int wName = 0, wAttrs = 0, wSize = 0;
    bool anyType = false, anyDate = false;
    for (const LsRow &r : rows) {
        wName = qMax(wName, int(r.name.size()));
        wAttrs = qMax(wAttrs, qMax(int(r.attrs.size()), r.attrWidth));
        wSize = qMax(wSize, int(r.size.size()));
        anyType = anyType || !r.type.isEmpty();
        anyDate = anyDate || !r.date.isEmpty();
    }
    QStringList lines;
    for (const LsRow &r : rows) {
        QStringList cols = {r.name.leftJustified(wName)};
        if (anyType) cols << r.type.leftJustified(1);
        if (wAttrs) cols << r.attrs.leftJustified(wAttrs);
        if (wSize) cols << r.size.rightJustified(wSize);
        if (anyDate) cols << r.date;
        QString line = cols.join("  ");
        while (line.endsWith(' ')) line.chop(1);
        lines << line;
    }
    return lines;
}

// VOL: LABEL "TITLE", USED used, FREE free[, read-only]
QString lsHeader(OpenedImage *img, const VolRef &r) {
    const fs::VolumeInfo vi = r.v->info();
    QString h = QString("%1: %2").arg(r.name, r.label);
    const QString note = img->volumeNote(r.mount);
    if (!note.isEmpty()) h += QString(" (%1)").arg(note);
    if (!vi.title.isEmpty()) h += QString(" \"%1\"").arg(vi.title);
    h += QString(", %1 used, %2 free").arg(vi.total - vi.free).arg(vi.free);
    if (writeBlock(img, r.mount).blocked()) h += ", read-only";
    return h;
}

bool listChildren(Ctx &c, const VolRef &r, const Path &dir, bool recursive, bool withVol, LsOut *out) {
    QVector<fs::Entry> l;
    QString why;
    if (!r.v->list(dir, &l, &why)) { c.fail(ExitFailed, QString("%1: %2").arg(r.v->displayPath(dir), why), r.v->displayPath(dir)); return false; }
    const fs::Caps caps = r.v->caps();
    for (const fs::Entry &e : std::as_const(l)) {
        if (dir.isRoot() && caps.namespaces && !caps.dirs && e.kind == NodeKind::Namespace) {      // CP/M: every user's files
            if (!listChildren(c, r, dir.child(e.name), recursive, withVol, out)) return false;
            continue;
        }
        emitEntry(r, dir, e, withVol, out);
        if (recursive && e.kind == NodeKind::Dir && !listChildren(c, r, dir.child(e.name), true, withVol, out)) return false;
    }
    return true;
}

// ls --deleted: the deleted files of each volume listed, whether each can be undeleted, and why not.
bool lsDeleted(Ctx &c, const QVector<int> &which, bool all, Result *res) {
    QJsonArray entries;
    QStringList text;
    for (int i : which) {
        VolRef r;
        if (!resolveVol(c, c.img.get(), c.img->volName(i), false, &r)) return false;
        text << lsHeader(c.img.get(), r);
        QString why;
        if (!r.v->canUndelete(&why)) text << "(no undelete: " + why + ")";
        const QVector<fs::Deleted> l = r.v->deleted();
        int wName = 0, wSize = 0;
        for (const fs::Deleted &d : l) {
            wName = qMax(wName, int((all ? r.name + ":" : QString()).size() + d.text.size()));
            wSize = qMax(wSize, int(QString::number(d.size).size()) + (d.sizeExact || !r.v->marksInexactSizes() ? 0 : 1));
        }
        for (const fs::Deleted &d : l) {
            QJsonObject o;
            if (all) o["vol"] = r.name;
            o["path"] = d.text;
            o["name"] = d.name;
            o["size"] = double(d.size);
            o["sizeExact"] = d.sizeExact;
            if (d.modified.isValid()) o["modified"] = d.modified.toString(Qt::ISODate);
            o["restorable"] = d.restorable;
            if (!d.restorable) o["why"] = d.why;
            QJsonArray ask;
            if (d.askName) ask.append("name");
            if (d.askUser) ask.append("user");
            o["ask"] = ask;
            entries.append(o);
            const QString size = (d.sizeExact || !r.v->marksInexactSizes() ? QString() : QString("~")) + QString::number(d.size);
            QString line = QString("%1  %2  %3").arg(((all ? r.name + ":" : QString()) + d.text).leftJustified(wName),
                                                     size.rightJustified(wSize),
                                                     d.restorable ? QString("can be undeleted") : "can't be undeleted: " + d.why);
            text << line;
        }
    }
    Result o;
    o["entries"] = entries;
    *res = o;
    if (!c.g.json && !c.g.quiet) for (const QString &l : std::as_const(text)) printf("%s\n", qPrintable(l));
    return true;
}

} // namespace

bool cmdLs(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    const QString opt = p.value("vol", c.g.vol);
    QVector<int> which;
    const bool all = opt.toLower() == "all";
    if (all) for (int i = 0; i < c.img->disc().mounts().size(); ++i) which << i;
    else {
        QString err;
        const int i = pickMount(c, c.img.get(), opt, false, &err);
        if (i < 0) { c.fail(err.isEmpty() ? ExitUnsupported : ExitUsage, err.isEmpty() ? "nothing to list" : err); return false; }
        which << i;
    }
    if (p.has("deleted")) {
        if (!pos.isEmpty() || p.has("recursive") || p.has("directory")) {
            c.fail(ExitUsage, "ls --deleted lists the whole volume: no PATH, -R or -d");
            return false;
        }
        return lsDeleted(c, which, all, res);
    }
    LsOut out;
    for (int i : std::as_const(which)) {
        VolRef r;
        if (!resolveVol(c, c.img.get(), c.img->volName(i), false, &r)) return false;
        const bool rec = p.has("recursive");
        out.blocks.append(LsBlock());
        if (!p.has("directory")) out.block().header = lsHeader(c.img.get(), r);        // -d: no header
        if (pos.isEmpty()) {
            if (!listChildren(c, r, Path(), rec, all, &out)) return false;
            continue;
        }
        for (const QString &text : pos) {
            QVector<Path> nodes;
            if (!expandPaths(c, r, text, PathUse::Read, &nodes)) return false;
            for (const Path &n : std::as_const(nodes)) {
                fs::Entry e;
                QString why;
                if (!statNode(r, n, &e, &why)) { c.fail(ExitNotFound, QString("%1: not found").arg(text)); return false; }
                if (p.has("directory") || !e.isDir()) emitEntry(r, n.parent(), e, all, &out);
                else if (!listChildren(c, r, n, rec, all, &out)) return false;
            }
        }
    }
    Result o;
    o["entries"] = out.entries;
    *res = o;
    if (!c.g.json && !c.g.quiet)
        for (const LsBlock &b : std::as_const(out.blocks)) {
            if (!b.header.isEmpty()) printf("%s\n", qPrintable(b.header));
            const auto lines = lsLines(b.rows);
            for (const QString &line : lines) printf("%s\n", qPrintable(line));
        }
    return true;
}

} // namespace cli
} // namespace dw
