/*
 * Transfer layer - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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
#include "importer.h"

#include <QJsonArray>

#include <diskwrangler/app/clock.h>

namespace dw {
namespace xfer {

QJsonObject Change::json() const {
    QJsonObject o;
    o["op"] = op;
    o["vol"] = vol;
    o["path"] = path;
    o["from"] = from.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(from);
    o["note"] = note.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(note);
    return o;
}

QJsonObject ImportResult::json() const {
    QJsonObject o;
    o["added"] = added;
    o["replaced"] = replaced;
    o["skipped"] = skipped;
    o["dirs"] = dirs;
    QJsonArray a;
    for (const auto &p : renamed) {
        QJsonObject x;
        x["from"] = p.first;
        x["to"] = p.second;
        a.append(x);
    }
    o["renamed"] = a;
    return o;
}

static ImportError makeError(ImportError::Kind kind, const QString &msg, const QString &path = QString()) {
    ImportError e;
    e.kind = kind;
    e.message = msg;
    e.path = path;
    return e;
}

// Under Continue the item's error is recorded and the run goes on (true); under Stop it is the run's error (false).
bool Importer::fail(ImportResult *r, ImportError::Kind kind, const QString &msg, const QString &path, const QString &from,
                    const QString &why, ImportError::Cause cause, const QString &name) {
    ImportError e = makeError(kind, msg, path);
    e.from = from;
    e.why = why.isEmpty() ? msg : why;
    e.cause = cause;
    e.name = name;
    if (m_onError == OnError::Continue) {
        r->errors << e;
        if (m_errorHook) m_errorHook(e);
        return true;
    }
    m_err = e;
    m_abandon = true;
    return false;
}

bool Importer::exists(const fs::Path &p, fs::Entry *e) const {
    QString err;
    fs::Entry x;
    if (!m_o.exactNames || p.isRoot()) return m_v->stat(p, e ? e : &x, &err);
    QVector<fs::Entry> l;
    if (!m_v->list(p.parent(), &l, &err)) return false;
    for (const fs::Entry &f : std::as_const(l))
        if (f.name == p.name()) { if (e) *e = f; return true; }
    return false;
}

QString Importer::madeKey(const fs::Path &dir, const QString &name) const {
    const bool cs = m_v->names().caseSensitivity() == Qt::CaseSensitive;
    const QString k = m_v->displayPath(dir) + QChar(0) + name;
    return cs ? k : k.toLower();
}

// NAME -> NAME~1, NAME~2 ...: the base is shortened until the volume takes the name (a FAT extension and a DFS
// directory letter stay), and the name is free in the volume and in what this run made.
QString Importer::uniqueName(const fs::Path &dir, const QString &name, NodeKind kind) const {
    QString prefix = name, stem, ext;
    if (m_v->fsId() == "dfs" && name.size() >= 3 && name[1] == '.') { prefix = name.left(2); stem = name.mid(2); }
    else { prefix.clear(); stem = name; }
    if (kind == NodeKind::File && m_v->caps().dirs) {                    // FAT: the extension stays after the suffix
        const int dot = stem.lastIndexOf('.');
        if (dot > 0) { ext = stem.mid(dot); stem = stem.left(dot); }
    }
    for (int i = 1; i < 1000; ++i) {
        const QString suf = "~" + QString::number(i);
        for (int keep = stem.size(); keep >= 1; --keep) {
            const QString cand = prefix + stem.left(keep) + suf + ext;
            QString why;
            if (!m_v->names().valid(cand, kind, &why)) continue;
            if (m_made.contains(madeKey(dir, cand)) || exists(dir.child(cand), nullptr)) break;   // taken: next number
            return cand;
        }
    }
    return name;
}

bool Importer::ensureDir(const fs::Path &dir, ImportResult *r, ImportError *e) {
    fs::Path cur;
    for (const QString &part : dir.parts) {
        const fs::Path next = cur.child(part);
        fs::Entry x;
        if (exists(next, &x)) {
            if (!x.isDir()) {
                *e = makeError(ImportError::Failed, QString("a file called %1 is in the way").arg(m_v->displayPath(next)), m_v->displayPath(next));
                e->cause = ImportError::FileInTheWay;
                e->name = x.name;
                return false;
            }
        } else {
            QString why;
            if (!guarded([&](QString *msg) { return m_v->mkdir(cur, part, msg); }, &why)) {
                *e = makeError(ImportError::Failed, QString("%1: %2").arg(m_v->displayPath(next), why), m_v->displayPath(next));
                e->cause = ImportError::MakeDir;          // (why stays the whole message, as it always was)
                e->name = part;
                return false;
            }
            if (m_v->caps().dirs) {
                ++r->dirs;
                Change c; c.op = "mkdir"; c.vol = m_label; c.path = m_v->displayPath(next);
                r->changes << c;
            }
        }
        cur = next;
    }
    return true;
}

bool Importer::import(const QVector<TransferItem> &items, const QStringList &froms, const fs::Path &dir, ImportResult *r, ImportError *err) {
    m_abandon = false;
    m_err = ImportError();
    ImportError e;
    if (!ensureDir(dir, r, &e)) {
        fail(r, e.kind, e.message, e.path, m_v->displayPath(dir), e.why, e.cause, e.name);
        if (m_abandon && err) *err = m_err;
        return !m_abandon;
    }
    for (int i = 0; i < items.size(); ++i)
        if (!importOne(items[i], i < froms.size() ? froms[i] : items[i].name, dir, QString(), r)) break;
    if (m_abandon && err) *err = m_err;
    return !m_abandon;
}

void Importer::log(ImportResult *r, const QString &op, const QString &path, const QString &from,
                   const QString &note) const {
    Change c;
    c.op = op;
    c.vol = m_label;
    c.path = path;
    c.from = from;
    c.note = note;
    r->changes << c;
}

bool Importer::importOne(const TransferItem &item, const QString &from, const fs::Path &dir, const QString &prefix,
                         ImportResult *r) {
    if (item.isDir && !m_v->caps().dirs) return importWithoutDirs(item, from, dir, prefix, r);
    if (item.isDir || prefix.isEmpty()) return importPlaced(item, from, dir, r);
    TransferItem named = item;                             // a file of a folder the directory hook put Into a prefix
    named.name = prefix + item.name;
    return importPlaced(named, from, dir, r);
}

// A folder (or CP/M user area) arriving where there are no directories: its files go in the target directory, or where
// the directory hook says.
bool Importer::importWithoutDirs(const TransferItem &folder, const QString &from, const fs::Path &dir,
                                 const QString &prefix, ImportResult *r) {
    DirChoice ch;
    if (m_dirHook) ch = m_dirHook(folder, dir);
    fs::Path into = dir;
    QString pre = prefix;
    switch (ch.action) {
    case DirChoice::Cancel:
        r->cancelled = true;
        return false;
    case DirChoice::Skip:
        log(r, "skip", m_v->displayPath(dir), from, "folder");
        return true;
    case DirChoice::Into:
        into = ch.dir;
        pre = ch.prefix;
        break;
    case DirChoice::Flatten: {
        const QString id = m_v->fsId();
        const QString fsName = id == "cpm" ? QString("CP/M") : id == "torch" ? QString("Torch CP/N") : id.toUpper();
        r->warnings << QString("%1 has no directories: the files of '%2' were put in %3")
                           .arg(fsName, folder.name, m_v->displayPath(dir));
        if (!folder.kids.isEmpty()) ++r->flattened;
        break;
    }
    }
    for (const TransferItem &k : folder.kids)
        if (!importOne(k, from + "/" + k.name, into, pre, r)) return false;
    return true;
}

// Finds the item's place on the volume (its directory made, its name unique in this run) and puts it there.
bool Importer::importPlaced(const TransferItem &it, const QString &from, const fs::Path &dir, ImportResult *r) {
    const fs::Placement p = m_place ? m_place(it, dir) : m_v->placeIncoming(it, dir);
    if (!p.warning.isEmpty())                              // a name's own warning may already say which
        r->warnings << (p.warning.startsWith(from + ": ") ? p.warning : QString("%1: %2").arg(from, p.warning));
    ImportError e;
    if (!ensureDir(p.dir, r, &e)) return fail(r, e.kind, e.message, e.path, from, e.why, e.cause, e.name);
    Place at;
    at.dir = p.dir;
    at.name = p.name;
    at.warning = p.warning;
    if (m_o.renameRepeats && m_made.contains(madeKey(p.dir, p.name))) {
        at.name = uniqueName(p.dir, p.name, it.isDir ? NodeKind::Dir : NodeKind::File);
        r->renamed.append({p.name, at.name});
        r->warnings << QString("%1: the name %2 was already made in this run: called %3 instead")
                           .arg(from, p.name, at.name);
    }
    at.target = at.dir.child(at.name);
    at.shown = m_v->displayPath(at.target);
    at.there = exists(at.target, &at.old);
    return it.isDir ? importDir(it, from, at, r) : importFile(it, from, at, r);
}

bool Importer::importDir(const TransferItem &it, const QString &from, const Place &at, ImportResult *r) {
    if (at.there && !at.old.isDir())
        return fail(r, ImportError::Failed, QString("a file called %1 is in the way").arg(at.shown), at.shown, from,
                    QString(), ImportError::FileInTheWay, at.name);
    if (!at.there) {
        QString why;
        if (!guarded([&](QString *x) { return m_v->mkdir(at.dir, at.name, x); }, &why))
            return fail(r, ImportError::Failed, QString("%1: %2").arg(at.shown, why), at.shown, from, why,
                        ImportError::MakeDir, at.name);
        ++r->dirs;
        log(r, "mkdir", at.shown, from, at.warning);
    }
    m_made.insert(madeKey(at.dir, at.name));
    for (const TransferItem &k : it.kids)
        if (!importOne(k, from + "/" + k.name, at.target, QString(), r)) return false;
    return true;
}

bool Importer::importFile(const TransferItem &it, const QString &from, const Place &at, ImportResult *r) {
    bool goOn = true;
    if (at.there && !mayReplace(it, from, at, r, &goOn)) return goOn;
    // the file's changes go through the caller's guard, if any, so that a failure leaves nothing of it
    QString why;
    if (!guarded([&](QString *e) { return writeFile(it, at, e); }, &why))
        return fail(r, ImportError::Failed, QString("%1: %2").arg(at.shown, why), at.shown, from, why,
                    ImportError::Write, at.name);
    m_made.insert(madeKey(at.dir, at.name));
    if (at.there) ++r->replaced; else ++r->added;
    log(r, at.there ? "replace" : "add", at.shown, from, at.warning);
    return true;
}

static bool isLock(const fs::AttrSpec &s) {
    return s.type == fs::AttrSpec::Bool && (s.key == "locked" || s.key == "readonly");
}

// Something of the file's name is there: may it be replaced? Asks the conflict callback, or goes by the options. false:
// the file is left out, and *goOn is what importFile returns.
bool Importer::mayReplace(const TransferItem &it, const QString &from, const Place &at, ImportResult *r, bool *goOn) {
    if (at.old.isDir()) {
        const QString msg = QString("a directory called %1 is in the way").arg(at.shown);
        *goOn = fail(r, ImportError::Failed, msg, at.shown, from, QString(), ImportError::DirInTheWay, at.name);
        return false;
    }
    bool skip = false, unlock = false;
    if (m_conflict) {                                      // the window's question; "all" answers are remembered
        Conflict a = m_all == 1 ? Conflict::Replace : m_all == 2 ? Conflict::Skip : m_conflict(at.target, at.old, it);
        if (a == Conflict::ReplaceAll) { m_all = 1; a = Conflict::Replace; }
        if (a == Conflict::SkipAll) { m_all = 2; a = Conflict::Skip; }
        if (a == Conflict::Cancel) {
            r->cancelled = true;
            *goOn = false;
            return false;
        }
        skip = a == Conflict::Skip;
        unlock = true;                                     // a Replace answer replaces a locked file too
    } else {                                               // the command line's options
        if (!m_o.skip && !m_o.replace) {
            const QString msg = QString("%1 exists: use --replace or --skip").arg(at.shown);
            *goOn = fail(r, ImportError::Conflict, msg, at.shown, from);
            return false;
        }
        skip = m_o.skip;
        unlock = m_o.force;
    }
    if (skip) {
        ++r->skipped;
        log(r, "skip", at.shown, from, "exists");
        *goOn = true;
        return false;
    }
    const QVector<fs::AttrSpec> specs = m_v->fileAttrs();
    for (const fs::AttrSpec &s : specs)
        if (isLock(s) && at.old.attrs.value(s.key).toBool() && !unlock) {
            const QString msg = QString("%1 is %2: use --force to replace it")
                                    .arg(at.shown, s.key == "locked" ? "locked" : "read-only");
            *goOn = fail(r, ImportError::Locked, msg, at.shown, from);
            return false;
        }
    return true;
}

// Unlocks the file it replaces, if any, then writes it.
bool Importer::writeFile(const TransferItem &it, const Place &at, QString *e) const {
    if (at.there && m_o.unlockBeforeReplace) {
        const auto specs = m_v->fileAttrs();
        for (const fs::AttrSpec &s : specs)
            if (isLock(s) && at.old.attrs.value(s.key).toBool() && !m_v->setAttrs(at.target, {{s.key, false}}, e))
                return false;
    }
    const QDateTime when = it.when.isValid() ? it.when : dw::now();
    return m_v->write(at.dir, at.name, it.data, attrsFor(it, at), when, at.there, e);
}

fs::AttrValues Importer::attrsFor(const TransferItem &it, const Place &at) const {
    if (m_attrs) return m_attrs(it, at.there ? &at.old : nullptr);
    fs::AttrValues attrs = m_v->fromRetro(it.attrs, NodeKind::File);
    // a plain file over a file keeps the old file's attributes. Plain: the item carries no attributes, or none this
    // volume takes (a DFS volume's fromRetro always gives "locked", so the first test is what catches a host file
    // there)
    if (!at.there || !(it.attrs.isEmpty() || attrs.isEmpty())) return attrs;
    attrs = at.old.attrs;
    const auto specs = m_v->fileAttrs();
    for (const fs::AttrSpec &s : specs)
        if (s.key == "locked" || s.key == "readonly") attrs.remove(s.key);     // (cleared above when forced)
    return attrs;
}

} // namespace xfer
} // namespace dw
