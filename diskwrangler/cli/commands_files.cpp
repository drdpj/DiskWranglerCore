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
// The commands that work on files and directories: get, put, rm, mkdir, mv, attr and undelete.

#include "context.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <algorithm>
#include <cstdio>
#include <memory>

#include <diskwrangler/cli/output.h>
#include <diskwrangler/device/hostfile.h>
#include <diskwrangler/xfer/hostname.h>

namespace dw {
namespace cli {

// ---------------------------------------------------------------------------------------------- get

namespace {

bool collectFiles(const QString &dir, const QString &rel, QStringList *out) {
    const QFileInfoList l = QDir(dir).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
    for (const QFileInfo &f : l) {
        const QString r = rel.isEmpty() ? f.fileName() : rel + "/" + f.fileName();
        if (f.isDir()) collectFiles(f.absoluteFilePath(), r, out);
        else out->append(r);
    }
    return true;
}

// The folders in dir with nothing in them.
void collectEmptyDirs(const QString &dir, const QString &rel, QStringList *out) {
    const auto dirs = QDir(dir).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
    for (const QFileInfo &f : dirs) {
        const QString r = rel.isEmpty() ? f.fileName() : rel + "/" + f.fileName();
        if (QDir(f.absoluteFilePath()).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) out->append(r);
        else collectEmptyDirs(f.absoluteFilePath(), r, out);
    }
}

// What each host file came from: its item's name, or what the disc lists it as where that differs (TransferItem::listed;
// only a volume without folders has such items, so items and the written list go side by side).
QHash<QString, QString> writtenFrom(const QVector<TransferItem> &items, const QJsonArray &jsonItems) {
    QHash<QString, QString> from;
    const bool flat = items.size() == jsonItems.size();
    for (int i = 0; i < jsonItems.size(); ++i) {
        const QJsonObject o = jsonItems[i].toObject();
        from[o["path"].toString()] = flat && !items[i].listed.isEmpty() ? items[i].listed : o["name"].toString();
    }
    return from;
}

// The files get was asked for, as items; unread: the ones that can't be read (exportItem).
bool getItems(Ctx &c, const VolRef &r, const QStringList &paths, QVector<TransferItem> *items, QVector<Error> *unread) {
    for (const QString &path : paths) {
        QVector<Path> nodes;
        if (!expandPaths(c, r, path, PathUse::Read, &nodes)) return false;
        for (const Path &n : std::as_const(nodes))
            if (!exportNode(c, r, n, items, unread)) return false;
    }
    return true;
}

// get to '-': the one file's bytes on standard output.
bool getToStdout(Ctx &c, const QVector<TransferItem> &items) {
    if (c.g.json) { c.fail(ExitUsage, "get to '-' (stdout) can't be combined with --json"); return false; }
    if (items.size() != 1 || items[0].isDir) { c.fail(ExitUsage, "get to '-' needs exactly one file"); return false; }
    const QByteArray d = items[0].data;
    const bool written = fwrite(d.constData(), 1, size_t(d.size()), stdout) == size_t(d.size());
    if (fflush(stdout) == 0 && written) return true;
    c.fail(ExitFailed, "cannot write to standard output");
    return false;
}

// --user-folders=auto: a folder per user when the files come from more than one user area
QString autoUserFolders(const QVector<TransferItem> &items) {
    QSet<int> users;
    for (const TransferItem &t : items)
        if (t.attrs.contains("cpm")) users.insert(t.attrs.value("cpm").value("user").toInt());
    return users.size() > 1 ? "on" : "off";
}

bool getOptions(Ctx &c, const Parsed &p, const QVector<TransferItem> &items, GetOptions *go) {
    go->sidecars = p.value("sidecars", "inf");
    go->userFolders = p.value("user-folders", "auto");
    go->trim = p.has("trim");
    const bool hostFs = c.app.options.contains("sidecars-hostfs");      // acorndw: RISC OS HostFS names (core v1.9.0)
    if (go->sidecars != "inf" && go->sidecars != "none" && !(hostFs && go->sidecars == "hostfs")) {
        c.fail(ExitUsage, hostFs ? "--sidecars is inf, hostfs or none" : "--sidecars is inf or none");
        return false;
    }
    if (go->userFolders != "auto" && go->userFolders != "on" && go->userFolders != "off") {
        c.fail(ExitUsage, "--user-folders is auto, on or off");
        return false;
    }
    if (go->userFolders == "auto") go->userFolders = autoUserFolders(items);
    return true;
}

// The files as get writes them, in a staging folder inside the destination: they are moved from there, so that
// nothing is touched when a name is taken. (A dry run writes nothing in the destination: its staging folder is in a
// temporary one.) The folder goes when this does, whatever became of the files.
class StagedFiles {
public:
    explicit StagedFiles(const QString &destination) : hostDir(destination) {}
    ~StagedFiles() { if (!m_dir.isEmpty()) QDir(m_dir).removeRecursively(); }
    Q_DISABLE_COPY(StagedFiles)
    bool write(Ctx &c, const QVector<TransferItem> &items, const xfer::HostPolicy &policy);
    QString staged(const QString &file) const { return QDir(m_dir).filePath(file); }
    QString destination(const QString &file) const { return QDir(hostDir).filePath(file); }
    bool isSidecar(const QString &file) const {
        return file.endsWith(".inf", Qt::CaseInsensitive) && files.contains(file.left(file.size() - 4));
    }

    const QString hostDir;
    QStringList files, emptyDirs;            // relative to the folder
    QJsonArray jsonItems;                    // as xfer::writeHost describes them, for the manifest
    QSet<QString> skipped;                   // the files --skip leaves out

private:
    std::unique_ptr<QTemporaryDir> m_dry;
    QString m_dir;
};

bool StagedFiles::write(Ctx &c, const QVector<TransferItem> &items, const xfer::HostPolicy &policy) {
    if (c.g.dryRun) {
        m_dry.reset(new QTemporaryDir);
        if (!m_dry->isValid()) {
            c.fail(ExitFailed, "cannot create a temporary folder: " + m_dry->errorString());
            return false;
        }
    } else {
        QDir().mkpath(hostDir);
    }
    const QString name = ".dwcli-" + QUuid::createUuid().toString(QUuid::Id128).left(10);
    m_dir = QDir(m_dry ? m_dry->path() : hostDir).filePath(name);
    QStringList top, errors;
    xfer::writeHost(items, m_dir, policy, &top, &jsonItems, &errors);
    if (!errors.isEmpty()) { c.fail(ExitFailed, errors.join("; ")); return false; }
    collectFiles(m_dir, QString(), &files);
    collectEmptyDirs(m_dir, QString(), &emptyDirs);
    return true;
}

// Names already in the destination: --skip leaves those files out, --replace replaces them, neither is a conflict.
bool checkClashes(Ctx &c, const Parsed &p, StagedFiles *s) {
    for (const QString &f : std::as_const(s->files)) {
        const QString dest = s->destination(f);
        if (!hostNameTaken(dest)) continue;
        if (p.has("skip")) { s->skipped.insert(f); continue; }
        if (!p.has("replace")) {
            c.fail(ExitConflict, QString("%1 exists: use --replace or --skip").arg(QDir::toNativeSeparators(dest)), f);
            return false;
        }
    }
    for (const QString &f : std::as_const(s->files))                          // an .inf goes with its file
        if (f.endsWith(".inf", Qt::CaseInsensitive) && s->skipped.contains(f.left(f.size() - 4))) s->skipped.insert(f);
    return true;
}

bool makeEmptyDirs(Ctx &c, const StagedFiles &s) {
    for (const QString &f : s.emptyDirs)
        if (!QDir().mkpath(s.destination(f))) {
            c.fail(ExitFailed, QString("cannot create the folder %1").arg(QDir::toNativeSeparators(s.destination(f))));
            return false;
        }
    return true;
}

bool moveIntoPlace(Ctx &c, const StagedFiles &s, const QString &file) {
    const QString dest = s.destination(file);
    QDir().mkpath(QFileInfo(dest).absolutePath());
    if (moveOnto(s.staged(file), dest)) return true;
    c.fail(ExitFailed, QString("cannot write %1").arg(dest));
    return false;
}

// What get reports of a file written: from is what it came from on the disc, size is that of the file at `at`.
QJsonObject writtenJson(const QString &file, const QString &from, const QString &at, bool sidecar) {
    QJsonObject w;
    w["host"] = file;
    w["from"] = from.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(from);
    w["size"] = double(QFileInfo(at).size());
    w["sidecar"] = sidecar;
    return w;
}

// Every file moved to its place (a dry run: only reported), but for those skipped. A failure reports no changes.
bool placeFiles(Ctx &c, const VolRef &r, const QVector<TransferItem> &items, const StagedFiles &s,
                QJsonArray *written) {
    const QHash<QString, QString> fromOf = writtenFrom(items, s.jsonItems);
    QVector<Change> changes;
    for (const QString &f : s.files) {
        if (s.skipped.contains(f)) { changes << makeChange("skip", r, f, QString(), "exists"); continue; }
        if (!c.g.dryRun && !moveIntoPlace(c, s, f)) return false;
        const QString from = fromOf.value(f);
        const bool sidecar = s.isSidecar(f);
        written->append(writtenJson(f, from, c.g.dryRun ? s.staged(f) : s.destination(f), sidecar));
        changes << makeChange("add", r, f, from, sidecar ? "sidecar" : QString());
    }
    c.addChanges(changes);
    return true;
}

// --manifest's file is asked about before anything is written: a name already there needs --replace.
bool manifestAllowed(Ctx &c, const Parsed &p) {
    const QString file = p.value("manifest");
    if (file.isEmpty() || p.has("replace") || !hostNameTaken(file)) return true;
    c.fail(ExitConflict, QString("%1 exists: use --replace").arg(QDir::toNativeSeparators(file)), file);
    return false;
}

// --manifest: the files written, as a retro-files document. A symbolic link of that name is replaced by it, not written
// through; but for one in /dev, which is the system's (--manifest=/dev/stdout). Written beside the file and moved into its
// place, so a failure leaves what was there.
bool writeManifest(Ctx &c, const VolRef &r, const StagedFiles &s, const QString &file) {
    QJsonArray kept;
    for (const QJsonValue &ji : s.jsonItems)
        if (!s.skipped.contains(ji.toObject().value("path").toString())) kept.append(ji);
    const QByteArray doc = xfer::makeJson(kept, s.hostDir, c.imagePath, r.v->fsId(), c.app.program.name);
    const QFileInfo there(file);
    const bool device = there.absolutePath() == "/dev" || (there.exists() && !there.isFile() && !there.isSymLink());
    QFile f(device ? file : there.absoluteDir().filePath(".dwlist-" + QUuid::createUuid().toString(QUuid::Id128).left(8)));
    const bool written = f.open(QIODevice::WriteOnly | QIODevice::Truncate) && writeAll(f, doc);
    f.close();
    if (written && (device || moveOnto(f.fileName(), file))) return true;
    c.fail(ExitFailed, QString("cannot write %1: %2").arg(file, written ? "it can't be replaced" : f.errorString()));
    if (!device) QFile::remove(f.fileName());
    return false;
}

QJsonArray unreadJson(const QVector<Error> &unread) {
    QJsonArray a;
    for (const Error &e : unread) a.append(QJsonObject{{"path", e.path}, {"message", e.message}});
    return a;
}

// The files that couldn't be read, once the others are written: each a warning, and the command fails. (Nothing to
// write at all: that is the failure, as for one file.)
bool reportUnread(Ctx &c, const QVector<Error> &unread) {
    if (unread.isEmpty()) return true;
    for (const Error &e : unread) c.warn(e.message);
    const int n = unread.size();
    c.fail(ExitFailed, QString("%1 file%2 could not be read; the rest were extracted").arg(n).arg(n == 1 ? "" : "s"));
    return false;
}

} // namespace

bool cmdGet(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), false, &r)) return false;
    QVector<TransferItem> items;
    QVector<Error> unread;
    const bool toStdout = pos.last() == "-";
    if (!getItems(c, r, pos.mid(0, pos.size() - 1), &items, toStdout ? nullptr : &unread)) return false;
    if (toStdout) {
        *res = Result();
        return getToStdout(c, items);
    }
    if (items.isEmpty() && !unread.isEmpty()) {
        c.err = unread.takeFirst();
        for (const Error &e : std::as_const(unread)) c.warn(e.message);
        return false;
    }
    GetOptions go;
    if (!getOptions(c, p, items, &go) || !manifestAllowed(c, p)) return false;
    QString err;
    int code = ExitFailed;
    const std::shared_ptr<xfer::HostPolicy> policy = c.be()->hostPolicy(go, &err, &code);
    if (!policy) { c.fail(code, err); return false; }

    StagedFiles staged(pos.last());
    if (!staged.write(c, items, *policy) || !checkClashes(c, p, &staged)) return false;
    if (!c.g.dryRun && !makeEmptyDirs(c, staged)) return false;
    QJsonArray written;
    if (!placeFiles(c, r, items, staged, &written)) return false;
    const QString manifest = c.g.dryRun ? QString() : p.value("manifest");
    if (p.has("manifest") && !c.g.dryRun && !writeManifest(c, r, staged, manifest)) return false;

    Result o;
    o["written"] = written;
    o["manifest"] = manifest.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(manifest);
    if (!unread.isEmpty()) o["unread"] = unreadJson(unread);
    *res = o;
    if (!c.g.json && !c.g.quiet)
        for (const QJsonValue &w : std::as_const(written))
            printf("%s\n", qPrintable(w.toObject().value("host").toString()));
    return reportUnread(c, unread);
}

// ---------------------------------------------------------------------------------------------- put, rm, mkdir, mv

bool cmdPut(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), true, &r)) return false;
    ImportOptions io;
    if (!lettersOption(c, p, &io)) return false;
    PutOptions po;
    po.sidecars = p.value("sidecars", "inf");
    if (po.sidecars != "inf" && po.sidecars != "none") { c.fail(ExitUsage, "--sidecars is inf or none"); return false; }
    po.atomInPc = p.has("atominpc");
    const QStringList hostPaths = pos.mid(0, pos.size() - 1);
    const QStringList retro = p.values("retro");
    if (hostPaths.isEmpty() && retro.isEmpty()) { c.fail(ExitUsage, "put needs host files or --retro"); return false; }
    Path dir;
    if (!parseVolPath(c, r, pos.last(), &dir)) return false;
    {
        fs::Entry e;
        QString why;
        if (!dir.isRoot() && r.v->stat(dir, &e, &why) && !e.isDir()) { c.fail(ExitFailed, QString("%1 is a file, not a directory").arg(pos.last())); return false; }
    }
    QVector<TransferItem> items;
    QStringList froms, warns;
    if (!hostPaths.isEmpty()) {
        QString err;
        int code = ExitFailed;
        if (!c.be()->readHost(hostPaths, po, &items, &warns, &err, &code)) { c.fail(code, err); return false; }
        for (const QString &w : std::as_const(warns)) c.warn(w);
        for (int i = 0; i < items.size(); ++i) froms << (items.size() == hostPaths.size() ? hostPaths[i] : items[i].name);
    }
    for (const QString &doc : retro) {
        QFile f(doc);
        if (!f.open(QIODevice::ReadOnly)) { c.fail(ExitNotFound, QString("%1: %2").arg(doc, f.errorString()), doc); return false; }
        QVector<TransferItem> di;
        QString err;
        if (!xfer::readJson(f.readAll(), &di, &err)) { c.fail(ExitFailed, QString("%1: %2").arg(doc, err), doc); return false; }
        for (const TransferItem &t : std::as_const(di)) { items.append(t); froms << doc + ":" + t.name; }
    }
    return runImport(c, r, items, froms, dir, io, res);
}

namespace {

bool unlockBelow(Ctx &c, const VolRef &r, const Path &node, const fs::Entry &e) {
    QString why;
    const auto specs = r.v->fileAttrs();
    for (const fs::AttrSpec &s : specs)
        if (s.type == fs::AttrSpec::Bool && (s.key == "locked" || s.key == "readonly") && e.attrs.value(s.key).toBool())
            if (!r.v->setAttrs(node, {{s.key, false}}, &why)) { c.fail(ExitFailed, QString("%1: %2").arg(r.v->displayPath(node), why)); return false; }
    if (e.isDir()) {
        QVector<fs::Entry> l;
        if (r.v->list(node, &l, &why))
            for (const fs::Entry &k : std::as_const(l)) if (!unlockBelow(c, r, node.child(k.name), k)) return false;
    }
    return true;
}

} // namespace

bool cmdRm(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), true, &r)) return false;
    QVector<Path> nodes;
    for (const QString &t : pos) if (!expandPaths(c, r, t, PathUse::Change, &nodes)) return false;
    // A volume whose order means something (a tape) may name its entries by it (the second GAME is "GAME (2)" only while
    // the first is there): its entries go last first, so removing one never renames one still to be removed.
    if (r.v->caps().ordered) {
        QHash<QString, int> at;
        QSet<QString> listed;
        for (const Path &n : std::as_const(nodes)) {
            const QString dir = n.parent().toString(QChar(0));
            if (listed.contains(dir)) continue;
            listed.insert(dir);
            QVector<fs::Entry> l;
            QString why;
            if (!r.v->list(n.parent(), &l, &why)) continue;
            for (int i = 0; i < l.size(); ++i) at.insert(n.parent().child(l[i].name).toString(QChar(0)), i);
        }
        QVector<Path> once;
        for (const Path &n : std::as_const(nodes)) if (!once.contains(n)) once << n;
        std::stable_sort(once.begin(), once.end(), [&](const Path &a, const Path &b) {
            return at.value(a.toString(QChar(0)), -1) > at.value(b.toString(QChar(0)), -1);
        });
        nodes = once;
    }
    int removed = 0;
    for (const Path &n : std::as_const(nodes)) {
        fs::Entry e;
        QString why;
        if (!statNode(r, n, &e, &why)) continue;                // gone with a directory removed before it
        const QString shown = r.v->displayPath(n);
        if (n.isRoot()) { c.fail(ExitUnsupported, "the root can't be removed"); return false; }
        if (e.isDir() && !p.has("recursive")) { c.fail(ExitUnsupported, QString("%1 is a directory: use -r").arg(shown), shown); return false; }
        const bool locked = isLockedEntry(r, e) || (e.isDir() && anyLockedBelow(r, n));
        if (locked && !p.has("force")) { c.fail(ExitUnsupported, QString("%1 is locked or read-only: use --force").arg(shown), shown); return false; }
        if (locked && !unlockBelow(c, r, n, e)) return false;
        if (!r.v->remove(n, &why)) { c.fail(ExitFailed, QString("%1: %2").arg(shown, why), shown); return false; }
        c.changes.append(makeChange("remove", r, shown).json());
        ++removed;
        if (!c.g.json && !c.g.quiet) printf("remove %s\n", qPrintable(shown));
    }
    Result o;
    o["removed"] = removed;
    *res = o;
    return true;
}

bool cmdMkdir(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), true, &r)) return false;
    if (!r.v->caps().dirs) { c.fail(ExitUnsupported, QString("%1 has no directories").arg(r.v->fsId().toUpper())); return false; }
    const bool parents = p.has("parents");
    int made = 0;
    for (const QString &t : pos) {
        Path path;
        if (!parseVolPath(c, r, t, &path)) return false;
        if (path.isRoot()) {
            if (parents) continue;
            c.fail(ExitConflict, "the root exists already", t);
            return false;
        }
        Path cur;
        for (int k = 0; k < path.parts.size(); ++k) {
            const QString part = path.parts[k];
            const Path next = cur.child(part);
            const bool last = k == path.parts.size() - 1;
            fs::Entry e;
            QString why;
            if (r.v->stat(next, &e, &why)) {
                if (last) {
                    if (parents && e.isDir()) break;
                    c.fail(ExitConflict, QString("%1 exists").arg(r.v->displayPath(next)), r.v->displayPath(next));
                    return false;
                }
                if (!e.isDir()) { c.fail(ExitFailed, QString("%1 is a file").arg(r.v->displayPath(next)), r.v->displayPath(next)); return false; }
            } else {
                if (!last && !parents) { c.fail(ExitNotFound, QString("%1: not found (use -p)").arg(r.v->displayPath(next)), r.v->displayPath(next)); return false; }
                if (!r.v->names().valid(part, NodeKind::Dir, &why)) { c.fail(ExitUsage, QString("%1: %2").arg(part, why), part); return false; }
                if (!r.v->mkdir(cur, part, &why)) { c.fail(ExitFailed, QString("%1: %2").arg(r.v->displayPath(next), why), r.v->displayPath(next)); return false; }
                c.changes.append(makeChange("mkdir", r, r.v->displayPath(next)).json());
                ++made;
                if (!c.g.json && !c.g.quiet) printf("mkdir %s\n", qPrintable(r.v->displayPath(next)));
            }
            cur = next;
        }
    }
    Result o;
    o["made"] = made;
    *res = o;
    return true;
}

bool cmdMv(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), true, &r)) return false;
    Path from, to;
    if (!parseVolPath(c, r, pos[0], &from) || !parseVolPath(c, r, pos[1], &to)) return false;
    fs::Entry e, t;
    QString why;
    if (from.isRoot()) { c.fail(ExitNotFound, QString("%1: not found").arg(pos[0]), pos[0]); return false; }
    if (!statNode(r, from, &e, &why)) { c.fail(ExitNotFound, notFoundText(r, from, pos[0]), pos[0]); return false; }
    if (to.isRoot() || (r.v->stat(to, &t, &why) && t.isDir())) to = to.child(from.name());
    if (r.v->stat(to, &t, &why)) { c.fail(ExitConflict, QString("%1 exists").arg(r.v->displayPath(to)), r.v->displayPath(to)); return false; }
    if (from.parent() != to.parent() && !r.v->caps().renameAcrossDirs) {
        c.fail(ExitUnsupported, QString("%1 can't move a file to another directory").arg(r.v->fsId().toUpper()));
        return false;
    }
    if (!r.v->names().valid(to.name(), e.isDir() ? NodeKind::Dir : NodeKind::File, &why)) { c.fail(ExitUsage, QString("%1: %2").arg(to.name(), why), to.name()); return false; }
    if (!r.v->rename(from, to, &why)) { c.fail(ExitFailed, QString("%1: %2").arg(r.v->displayPath(from), why), r.v->displayPath(from)); return false; }
    c.changes.append(makeChange("rename", r, r.v->displayPath(to), r.v->displayPath(from)).json());
    Result o;
    o["from"] = r.v->displayPath(from);
    o["to"] = r.v->displayPath(to);
    *res = o;
    if (!c.g.json && !c.g.quiet) printf("rename %s %s\n", qPrintable(r.v->displayPath(from)), qPrintable(r.v->displayPath(to)));
    return true;
}

// ---------------------------------------------------------------------------------------------- attr

bool cmdAttr(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    const QStringList sets = p.values("set");
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), !sets.isEmpty(), &r)) return false;
    QVector<Path> nodes;
    for (const QString &t : pos) if (!expandPaths(c, r, t, sets.isEmpty() ? PathUse::Read : PathUse::Change, &nodes)) return false;
    const QVector<fs::AttrSpec> specs = r.v->fileAttrs();
    if (sets.isEmpty()) {
        QJsonArray entries;
        for (const Path &n : std::as_const(nodes)) {
            fs::Entry e;
            QString why;
            if (!statNode(r, n, &e, &why)) { c.fail(ExitNotFound, QString("%1: not found").arg(r.v->displayPath(n))); return false; }
            entries.append(entryJson(*r.v, n.parent(), e));
            if (!c.g.json && !c.g.quiet) printf("%s %s\n", qPrintable(r.v->displayPath(n)), qPrintable(attrSummary(r, e)));
        }
        Result o;
        o["entries"] = entries;
        *res = o;
        return true;
    }
    fs::AttrValues values;
    QStringList keys;
    for (const QString &s : sets) {
        const int eq = s.indexOf('=');
        if (eq <= 0) { c.fail(ExitUsage, QString("--set needs KEY=VALUE, not '%1'").arg(s)); return false; }
        const QString key = s.left(eq).trimmed(), text = s.mid(eq + 1);
        const fs::AttrSpec *spec = nullptr;
        for (const fs::AttrSpec &a : specs) if (a.key.compare(key, Qt::CaseInsensitive) == 0) spec = &a;
        if (!spec) {
            QStringList have;
            for (const fs::AttrSpec &a : specs) have << a.key;
            c.fail(ExitUsage, QString("unknown attribute '%1' (this filesystem has: %2)").arg(key, have.join(", ")));
            return false;
        }
        if (!spec->editable) { c.fail(ExitUsage, QString("attribute '%1' can't be changed").arg(spec->key)); return false; }
        QVariant v;
        QString err;
        if (!parseAttrValue(*spec, text, &v, &err)) { c.fail(ExitUsage, err); return false; }
        values[spec->key] = v;
        keys << spec->key + "=" + text;
    }
    for (const Path &n : std::as_const(nodes)) {
        fs::Entry e;
        QString why;
        if (!statNode(r, n, &e, &why)) { c.fail(ExitNotFound, QString("%1: not found").arg(r.v->displayPath(n))); return false; }
        fs::AttrValues use = values;
        if (e.isDir())
            for (const fs::AttrSpec &a : specs)
                if (!a.dirs && values.contains(a.key)) { c.fail(ExitUsage, QString("%1: a directory has no attribute '%2'").arg(r.v->displayPath(n), a.key)); return false; }
        if (!r.v->setAttrs(n, use, &why)) { c.fail(ExitFailed, QString("%1: %2").arg(r.v->displayPath(n), why), r.v->displayPath(n)); return false; }
        c.changes.append(makeChange("attr", r, r.v->displayPath(n), QString(), keys.join(" ")).json());
        if (!c.g.json && !c.g.quiet) printf("attr %s %s\n", qPrintable(r.v->displayPath(n)), qPrintable(keys.join(" ")));
    }
    Result o;
    o["changed"] = nodes.size();
    *res = o;
    return true;
}

// ---------------------------------------------------------------------------------------------- undelete

// PATH: a deleted file as ls --deleted names it (Deleted::text), a leading '/' optional, case ignored where the volume
// ignores it; or its name alone, when only one deleted file has it.
bool cmdUndelete(Ctx &c, const Parsed &p, const QStringList &pos, Result *res) {
    VolRef r;
    if (!resolveVol(c, c.img.get(), p.value("vol", c.g.vol), true, &r)) return false;
    QString why;
    if (!r.v->canUndelete(&why)) { c.fail(ExitUnsupported, QString("%1: no undelete: %2").arg(r.name, why)); return false; }
    const QVector<fs::Deleted> l = r.v->deleted();
    const Qt::CaseSensitivity cs = r.v->names().caseSensitivity();
    auto bare = [](QString s) { while (s.startsWith('/')) s = s.mid(1); return s; };
    const QString want = bare(pos.value(0));
    int found = -1;
    for (int i = 0; i < l.size() && found < 0; ++i)
        if (bare(l[i].text).compare(want, cs) == 0) found = i;
    if (found < 0) {
        int n = 0;
        for (int i = 0; i < l.size(); ++i)
            if (l[i].name.compare(want, cs) == 0) { if (!n++) found = i; }
        if (n > 1) {
            c.fail(ExitUsage, QString("%1: %2 deleted files have this name; name one as ls --deleted does")
                                  .arg(pos.value(0), QString::number(n)));
            return false;
        }
    }
    if (found < 0) { c.fail(ExitNotFound, QString("%1: no such deleted file (see ls --deleted)").arg(pos.value(0)), pos.value(0)); return false; }
    const fs::Deleted &d = l[found];
    if (!d.restorable) { c.fail(ExitFailed, QString("%1 can't be undeleted: %2").arg(d.text, d.why), d.text); return false; }
    QString name = p.has("as") ? p.value("as").trimmed() : d.name;
    if (d.askName && !p.has("as")) {
        c.fail(ExitUsage, QString("%1: its name has lost a character; give the name with --as=NAME").arg(d.text), d.text);
        return false;
    }
    fs::AttrValues attrs;
    if (d.askUser) {
        int user = d.user;
        if (p.has("user")) {
            bool ok = false;
            user = p.value("user").toInt(&ok);
            if (!ok || user < 0 || user > 31) { c.fail(ExitUsage, "--user is a user number from 0 to 31"); return false; }
        }
        attrs["user"] = user;
    } else if (p.has("user")) {
        c.fail(ExitUsage, QString("%1 keeps its user number: --user isn't needed").arg(d.text));
        return false;
    }
    Path where;
    if (!r.v->undelete(d, name, attrs, &why, &where)) { c.fail(ExitFailed, QString("%1: %2").arg(d.text, why), d.text); return false; }
    const QString shown = r.v->displayPath(where);
    c.changes.append(makeChange("undelete", r, shown, d.text).json());
    Result o;
    o["path"] = shown;
    o["from"] = d.text;
    *res = o;
    if (!c.g.json && !c.g.quiet) printf("undelete %s -> %s\n", qPrintable(d.text), qPrintable(shown));
    return true;
}

} // namespace cli
} // namespace dw
