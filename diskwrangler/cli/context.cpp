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
// What the commands share: picking a volume, reading paths, exporting and importing files, and the reasons for a refusal.

#include "context.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <cstdio>

#include <diskwrangler/cli/output.h>

namespace dw {
namespace cli {

// ---------------------------------------------------------------------------------------------- volumes

// --vol name -> mount index; -1 and err if none matches. "" is the default: the first writable mount, else the first.
int pickMount(Ctx &c, OpenedImage *img, const QString &opt, bool preferWritable, QString *err) {
    fs::Disc &d = img->disc();
    const int n = d.mounts().size();
    if (opt.isEmpty()) {
        if (preferWritable)
            for (int i = 0; i < n; ++i) if (!d.mounts()[i].readOnly) return i;
        return n > 0 ? 0 : -1;
    }
    const QString o = opt.toLower();
    QStringList names;
    for (int i = 0; i < n; ++i) {
        const QString v = img->volName(i);
        names << v;
        if (v == o) return i;
    }
    static const QRegularExpression tail("^[a-z]+(\\d+)$");
    for (int i = 0; i < n; ++i) {
        const QRegularExpressionMatch m = tail.match(img->volName(i));
        if (m.hasMatch() && m.captured(1) == o) return i;
    }
    *err = QString("no volume called '%1' on this disc; it has: %2").arg(opt, names.join(", "));
    Q_UNUSED(c);
    return -1;
}

WriteBlock writeBlock(OpenedImage *img, int mount, bool withMount) {
    WriteBlock w;
    const fs::Disc::Mount &m = img->disc().mounts()[mount];
    const QString whole = img->readOnlyWhy();
    device::Container *k = img->disc().container();
    if (!whole.isEmpty()) w.why = whole;
    else if (k && k->readOnlyContainer()) w.why = "TeleDisk files can't be written; use convert to make a writable copy";
    else if (k && !k->path().isEmpty() && !QFileInfo(k->path()).isWritable()) w.why = "the image file can't be written";
    else if (withMount && m.readOnly) { w.why = m.readOnlyWhy; w.ofVolume = true; }
    return w;
}

// The text after "read-only: " for a refused write.
QString readOnlyReason(OpenedImage *img, int mount, const WriteBlock &w) {
    return w.ofVolume ? (w.why.isEmpty() ? img->volName(mount) : img->volName(mount) + ": " + w.why) : w.why;
}

bool resolveVol(Ctx &c, OpenedImage *img, const QString &opt, bool forWrite, VolRef *out) {
    QString err;
    const int i = pickMount(c, img, opt, forWrite, &err);
    if (i < 0) { c.fail(err.isEmpty() ? ExitUnsupported : ExitUsage, err.isEmpty() ? "the disc has no filesystem to work on" : err); return false; }
    const fs::Disc::Mount &m = img->disc().mounts()[i];
    out->mount = i;
    out->v = m.vol.get();
    out->label = m.label;
    out->name = img->volName(i);
    out->readOnly = m.readOnly;
    out->why = m.readOnlyWhy;
    if (!c.volSet) { c.volLabel = m.label; c.volSet = true; }
    if (forWrite) {
        // the whole image first, then the check (a disc with errors is exit 4 even where the volume is read-only
        // because of them), then the volume's own reason
        const WriteBlock w = writeBlock(img, i, false);
        if (w.blocked()) { c.fail(ExitUnsupported, "read-only: " + readOnlyReason(img, i, w)); return false; }
        if (!c.checked.contains(i)) c.checked[i] = m.vol->check().ok();
        if (!c.checked[i]) { c.fail(ExitCheck, QString("%1 has errors (see check), so nothing was changed").arg(out->name)); return false; }
        const WriteBlock wv = writeBlock(img, i);
        if (wv.blocked()) { c.fail(ExitUnsupported, "read-only: " + readOnlyReason(img, i, wv)); return false; }
    }
    return true;
}

bool parseVolPath(Ctx &c, const VolRef &r, const QString &text, Path *out) {
    QString why;
    if (!r.v->parsePath(text, out, &why)) { c.fail(ExitUsage, QString("%1: %2").arg(text, why)); return false; }
    return true;
}

bool statNode(const VolRef &r, const Path &p, fs::Entry *e, QString *why) { return r.v->stat(p, e, why); }

namespace {

// The nodes a path names: itself when it is there, or every match of the wildcards in its names. Empty: nothing.
QVector<Path> matchPaths(const VolRef &r, const Path &p) {
    if (!std::any_of(p.parts.begin(), p.parts.end(), hasWildcard)) {
        fs::Entry e;
        QString why;
        return statNode(r, p, &e, &why) ? QVector<Path>{p} : QVector<Path>();
    }
    const Qt::CaseSensitivity cs = r.v->names().caseSensitivity();
    QVector<Path> cur = {Path()};
    for (const QString &part : p.parts) {
        QVector<Path> next;
        for (const Path &base : cur) {
            QString why;
            if (!hasWildcard(part)) {
                fs::Entry e;
                if (r.v->stat(base.child(part), &e, &why)) next << base.child(part);
                continue;
            }
            QVector<fs::Entry> l;
            if (!r.v->list(base, &l, &why)) continue;
            for (const fs::Entry &e : std::as_const(l))
                if (wildcardMatch(part, e.name, cs)) next << base.child(e.name);
        }
        cur = next;
    }
    return cur;
}

} // namespace

// Why p (as typed) names nothing. A command that changes the disc never reads something instead (Volume::readInstead), but says
// where it is.
QString notFoundText(const VolRef &r, const Path &p, const QString &typed) {
    QString text = QString("%1: not found").arg(typed), note;
    Path instead;
    if (r.v->readInstead(p, &instead, &note) && !matchPaths(r, instead).isEmpty())
        text += QString(" (%1 is in the default directory)").arg(r.v->displayPath(instead));
    return text;
}

// Paths for a user's PATH text: the node itself, or every match of a wildcard in a name. A pattern with no match, or
// a literal that isn't there, is exit 3.
bool expandPaths(Ctx &c, const VolRef &r, const QString &text, PathUse use, QVector<Path> *out) {
    Path p;
    if (!parseVolPath(c, r, text, &p)) return false;
    QVector<Path> found = matchPaths(r, p);
    if (found.isEmpty() && use == PathUse::Read) {
        Path instead;
        QString note;
        if (r.v->readInstead(p, &instead, &note)) found = matchPaths(r, instead);
        if (!found.isEmpty()) c.warn(note);
    }
    if (found.isEmpty()) {
        if (std::any_of(p.parts.begin(), p.parts.end(), hasWildcard)) c.fail(ExitNotFound, QString("%1: nothing matches").arg(text), text);
        else c.fail(ExitNotFound, notFoundText(r, p, r.v->displayPath(p)), r.v->displayPath(p));
        return false;
    }
    *out += found;
    return true;
}

bool isLockedEntry(const VolRef &r, const fs::Entry &e) {
    const auto specs = r.v->fileAttrs();
    for (const fs::AttrSpec &s : specs)
        if (s.type == fs::AttrSpec::Bool && (s.key == "locked" || s.key == "readonly") && e.attrs.value(s.key).toBool()) return true;
    return false;
}

bool anyLockedBelow(const VolRef &r, const Path &dir) {
    QVector<fs::Entry> l;
    QString why;
    if (!r.v->list(dir, &l, &why)) return false;
    for (const fs::Entry &e : std::as_const(l)) {
        if (isLockedEntry(r, e)) return true;
        if (e.isDir() && anyLockedBelow(r, dir.child(e.name))) return true;
    }
    return false;
}

Change makeChange(const QString &op, const VolRef &r, const QString &path, const QString &from, const QString &note) {
    Change c;
    c.op = op; c.vol = r.label; c.path = path; c.from = from; c.note = note;
    return c;
}

// Whether what has just failed to be read is only to be noted.
static bool noted(Ctx &c, QVector<Error> *unread) {
    if (!unread || c.err.code != ExitFailed) return false;
    unread->append(c.err);
    c.err = Error();
    return true;
}

// An item (with its kids) for a node, as a copy or an extract carries it.
bool exportItem(Ctx &c, const VolRef &r, const Path &dir, const fs::Entry &e, TransferItem *out,
                QVector<Error> *unread) {
    const Path p = dir.child(e.name);
    TransferItem t;
    t.name = r.v->transferName(e);
    if (t.name != e.shown()) t.listed = r.v->listedName(e);
    t.hostName = r.v->hostNameFor(e);
    if (t.hostName.isEmpty() && e.shown() != e.name) t.hostName = e.name;     // "GAME (2)": two GAMEs don't collide
    t.isDir = e.isDir();
    t.when = e.modified;
    t.attrs = r.v->toRetroIn(dir, e);
    t.sourceFs = r.v->sourceFsOf(dir, e);
    QString why;
    if (e.isDir()) {
        QVector<fs::Entry> l;
        if (!r.v->list(p, &l, &why)) { c.fail(ExitFailed, QString("%1: %2").arg(r.v->displayPath(p), why), r.v->displayPath(p)); return false; }
        for (const fs::Entry &k : std::as_const(l)) {
            TransferItem kid;
            if (exportItem(c, r, p, k, &kid, unread)) t.kids.append(kid);
            else if (!noted(c, unread)) return false;
        }
    } else if (!r.v->read(p, &t.data, &why)) {
        c.fail(ExitFailed, QString("%1: %2").arg(r.v->displayPath(p), why), r.v->displayPath(p));
        return false;
    }
    *out = t;
    return true;
}

namespace {

bool exportPath(Ctx &c, const VolRef &r, const Path &p, TransferItem *out, QVector<Error> *unread) {
    fs::Entry e;
    QString why;
    if (!statNode(r, p, &e, &why)) { c.fail(ExitNotFound, QString("%1: not found").arg(r.v->displayPath(p))); return false; }
    if (p.isRoot()) e.name = QString();
    return exportItem(c, r, p.parent(), e, out, unread);
}

} // namespace

// The root as a path to extract or copy is everything in it (its entries, not an unnamed folder).
bool exportNode(Ctx &c, const VolRef &r, const Path &p, QVector<TransferItem> *out, QVector<Error> *unread) {
    if (!p.isRoot()) {
        TransferItem t;
        if (!exportPath(c, r, p, &t, unread)) return noted(c, unread);
        out->append(t);
        return true;
    }
    QVector<fs::Entry> l;
    QString why;
    if (!r.v->list(Path(), &l, &why)) { c.fail(ExitFailed, why); return false; }
    for (const fs::Entry &e : std::as_const(l)) {
        TransferItem t;
        if (exportItem(c, r, Path(), e, &t, unread)) out->append(t);
        else if (!noted(c, unread)) return false;
    }
    return true;
}

// The attribute letters of an entry for a text listing: each yes/no attribute that is a list column, has a letter and
// is set on the entry, in the volume's letter order (the order of its specs unless it says otherwise).
QString attrSummary(const VolRef &r, const fs::Entry &e) {
    QVector<fs::AttrSpec> specs = r.v->fileAttrs();
    const QStringList order = r.v->attrLetterOrder();
    if (!order.isEmpty()) {
        QVector<fs::AttrSpec> sorted;
        for (const QString &k : order)
            for (const fs::AttrSpec &a : std::as_const(specs)) if (a.key == k) sorted << a;
        for (const fs::AttrSpec &a : std::as_const(specs)) if (!order.contains(a.key)) sorted << a;
        specs = sorted;
    }
    QString s;
    for (const fs::AttrSpec &a : std::as_const(specs))
        if (a.type == fs::AttrSpec::Bool && a.column && !a.letter.isEmpty() && e.attrs.value(a.key).toBool() && (!e.isDir() || a.dirs))
            s += a.letter;
    return s;
}

// ---------------------------------------------------------------------------------------------- importing

bool lettersOption(Ctx &c, const Parsed &p, ImportOptions *o) {
    o->replace = p.has("replace");
    o->skip = p.has("skip");
    o->force = p.has("force");
    o->letters = p.value("letters", "dirs");
    if (o->replace && o->skip) { c.fail(ExitUsage, "--replace and --skip can't be combined"); return false; }
    if (o->letters != "dirs" && o->letters != "flatten") { c.fail(ExitUsage, "--letters is dirs or flatten"); return false; }
    return true;
}

// The Importer's error kinds as exit codes (docs/cli.md, "Exit codes").
static int exitForImport(xfer::ImportError::Kind k) {
    switch (k) {
    case xfer::ImportError::Conflict: return ExitConflict;
    case xfer::ImportError::Locked: return ExitUnsupported;
    default: return ExitFailed;
    }
}

// The command line runs the Importer with neither a conflict callback nor a directory hook, and onError = Stop: the
// options decide, and the first failure abandons the run.
bool runImport(Ctx &c, const VolRef &dest, QVector<TransferItem> &items, const QStringList &froms, const Path &dir,
               const ImportOptions &io, Result *res) {
    c.be()->prepareIncoming(&items, dest.v);
    c.be()->configureTarget(dest.v, io);
    xfer::Importer imp(dest.v, dest.label, io);
    xfer::ImportResult ir;
    xfer::ImportError ie;
    const bool ok = imp.import(items, froms, dir, &ir, &ie);
    c.addChanges(ir.changes);
    for (const QString &w : std::as_const(ir.warnings)) c.warn(w);
    *res = ir.json();
    if (!ok) {
        c.err.code = exitForImport(ie.kind);
        c.err.message = ie.message;
        c.err.path = ie.path;
        return false;
    }
    if (!c.g.json && !c.g.quiet)
        for (const Change &ch : std::as_const(ir.changes)) printf("%s %s\n", qPrintable(ch.op), qPrintable(ch.path));
    return true;
}

} // namespace cli
} // namespace dw
