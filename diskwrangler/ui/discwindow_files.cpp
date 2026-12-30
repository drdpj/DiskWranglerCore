/*
 * The disc window - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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
#include <diskwrangler/ui/discwindow.h>

#include <QApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QJsonArray>
#include <QMessageBox>
#include <QMimeData>
#include <QUrl>

#include <diskwrangler/app/appsettings.h>
#include <diskwrangler/xfer/mime.h>

namespace dw {
namespace ui {

// ------------------------------------------------------------------------------------------- Copy and Paste
// Edit > Copy takes a copy of the items there and then; inside this program a paste uses that copy (the clipboard
// carries a token naming it), so it gets what was selected at the time even if the disc has changed or its window has
// closed since. For the desktop and other programs the clipboard offers the files, as a drag does.

static QVector<TransferItem> &clipItems() { static QVector<TransferItem> v; return v; }
static QByteArray &clipToken() { static QByteArray t; return t; }

static int countFiles(const QVector<TransferItem> &v) {
    int n = 0;
    for (const TransferItem &x : v) n += x.isDir ? countFiles(x.kids) : 1;
    return n;
}

int DiscWindow::publishCopy(const QVector<TransferItem> &items, const DragSpec &spec) {
    static int serial = 0;
    clipItems() = items;
    clipToken() = QByteArray::number(qint64(QCoreApplication::applicationPid())) + ":" + QByteArray::number(++serial);
    auto *m = new DragOutMime([items](QVector<TransferItem> *out, QString *) { *out = items; return true; }, spec);
    m->setForClipboard(true);
    m->setData(DW_MIME_CLIP, clipToken());
    QApplication::clipboard()->setMimeData(m);
    static bool once = false;                  // the copied files live in a folder removed at exit: don't leave
    if (!once) {                               // a clipboard behind that names them
        once = true;
        QObject::connect(qApp, &QCoreApplication::aboutToQuit, qApp, [] {
            const QMimeData *c = QApplication::clipboard()->mimeData();
            if (c && c->hasFormat(DW_MIME_CLIP) && QApplication::clipboard()->ownsClipboard()) QApplication::clipboard()->clear();
        });
    }
    return countFiles(items);
}

QStringList DiscWindow::clipboardPaths(const QMimeData *m) {
    QStringList paths;
    const auto urls = m->urls();
    for (const QUrl &u : urls)
        if (u.isLocalFile()) paths << u.toLocalFile();
    if (paths.isEmpty() && m->hasFormat("x-special/gnome-copied-files")) {
        const QList<QByteArray> lines = m->data("x-special/gnome-copied-files").split('\n');
        for (int i = 1; i < lines.size(); ++i) {               // line 0 is "copy" or "cut"
            QUrl u = QUrl::fromEncoded(lines[i].trimmed());
            if (u.isLocalFile()) paths << u.toLocalFile();
        }
    }
    return paths;
}

bool DiscWindow::clipboardUsable() {
    const QMimeData *m = QApplication::clipboard()->mimeData();
    return m && (m->hasFormat(DW_MIME_CLIP) || m->hasFormat(xfer::RetroFilesMime) || m->hasUrls() ||
                 m->hasFormat("x-special/gnome-copied-files"));
}

bool DiscWindow::pasteClipboard(const PasteTo &to) {
    const QMimeData *m = QApplication::clipboard()->mimeData();
    if (!m) return false;
    if (m->hasFormat(DW_MIME_CLIP) && !clipToken().isEmpty() && m->data(DW_MIME_CLIP) == clipToken()) {
        to.copied(clipItems());                            // copied in this program: nothing written to the host
        return true;
    }
    if (m->hasFormat(xfer::RetroFilesMime)) {              // another copy of this program, or another program
        const QByteArray json = m->data(xfer::RetroFilesMime);
        if (!json.isEmpty()) { to.retroFiles(json); return true; }
    }
    const QStringList paths = clipboardPaths(m);           // files copied in a file manager: as Add files
    if (paths.isEmpty()) return false;
    to.paths(paths);
    return true;
}

// ------------------------------------------------------------------------------------------- Delete: the pattern for a change

QString DiscWindow::deleteQuestion(const QVector<Item> &items) const {
    if (items.size() != 1) return QString("Delete %1 files?").arg(items.size());
    const fs::Volume *v = paneDisc() ? paneDisc()->volume(items[0].mount) : nullptr;
    return QString("Delete %1?").arg(v ? v->displayPath(items[0].path) : items[0].path.toString());
}

bool DiscWindow::deleteFiles(const QVector<Item> &items, QString *err) {
    app::Document *d = document();
    if (!d || !d->isOpen()) { *err = "no disc"; return false; }
    for (const Item &i : items)
        if (!writable(i.mount)) { *err = "read-only: " + readOnlyReason(i.mount); return false; }
    return d->disc().transact([&](QString *e) {
        for (const Item &i : items) {
            fs::Volume *v = d->disc().volume(i.mount);
            if (!v) { *e = "no such volume"; return false; }
            if (!canRemove(i, e) || !v->remove(i.path, e)) return false;
        }
        return true;
    }, err);
}

bool DiscWindow::confirmDelete(const QVector<Item> &items) {
    return autoAnswer || QMessageBox::question(this, "Delete", deleteQuestion(items)) == QMessageBox::Yes;
}

void DiscWindow::deleteSelected() {
    const QVector<Item> items = deleteItems();
    if (items.isEmpty()) return;
    if (!confirmDelete(items)) return;
    QVector<int> mounts;
    for (const Item &i : items) if (!mounts.contains(i.mount)) mounts << i.mount;
    if (deleteEachOnItsOwn()) {
        QStringList errors;
        for (const Item &i : items) {
            QString err;
            if (!deleteFiles({i}, &err)) errors << deleteItemError(i, err);
        }
        refreshChanged(mounts);
        if (!errors.isEmpty()) message("Delete", errors.join("\n"));
        return;
    }
    QString err;
    if (!deleteFiles(items, &err)) message("Delete", deleteFailedText(err));
    refreshChanged(mounts);
}

// ------------------------------------------------------------------------------------------- Properties, disc attributes, Check
// The pattern for a change made through a program's dialog: the dialog is the program's and only says what changes;
// the kit checks the mounts are writable, makes the change inside Disc::transact (a failure puts everything back) and
// refreshes.

bool DiscWindow::applyProperties(const QVector<PropertyChange> &changes, QString *err) {
    app::Document *d = document();
    if (!d || !d->isOpen()) { *err = "no disc"; return false; }
    for (const PropertyChange &c : changes)
        if (!writable(c.item.mount)) { *err = "read-only: " + readOnlyReason(c.item.mount); return false; }
    return d->disc().transact([&](QString *e) {
        for (const PropertyChange &c : changes) {
            fs::Volume *v = d->disc().volume(c.item.mount);
            if (!v) { *e = "no such volume"; return false; }
            if (!c.attrs.isEmpty() && !v->setAttrs(c.item.path, c.attrs, e)) return false;
            if (c.moves() && !v->rename(c.item.path, c.to, e)) return false;
        }
        return true;
    }, err);
}

void DiscWindow::editProperties() {
    const QVector<Item> items = propertiesItems();
    if (items.isEmpty()) return;
    PropertiesEdit edit;
    if (!propertiesEditor(items, &edit)) return;
    QVector<int> mounts;
    for (const Item &i : items) if (!mounts.contains(i.mount)) mounts << i.mount;
    if (edit.eachOnItsOwn) {
        QStringList errors;
        for (const PropertyChange &c : std::as_const(edit.changes)) {
            QString err;
            if (!applyProperties({c}, &err)) errors << propertiesItemError(c, err);
        }
        refreshChanged(mounts);
        if (!errors.isEmpty()) message("Properties", errors.join("\n"));
        return;
    }
    QString err;
    if (!applyProperties(edit.changes, &err)) message("Properties", propertiesFailedText(err));
    refreshChanged(mounts);
}

bool DiscWindow::applyVolumeAttrs(int mount, const fs::AttrValues &values, QString *err) {
    app::Document *d = document();
    if (!d || !d->isOpen()) { *err = "no disc"; return false; }
    if (!writable(mount)) { *err = "read-only: " + readOnlyReason(mount); return false; }
    return d->disc().transact([&](QString *e) {
        fs::Volume *v = d->disc().volume(mount);
        if (!v) { *e = "no such volume"; return false; }
        return v->setVolumeAttrs(values, e);
    }, err);
}

void DiscWindow::editVolume(int mount, const QString &key) {
    VolumeEdit edit;
    if (!volumeEditor(mount, key, &edit)) return;
    QString err;
    if (!applyVolumeAttrs(mount, edit.values, &err)) message(edit.title, err);
    refreshChanged({mount});
}

QString DiscWindow::checkText(const fs::Report &all, const QVector<fs::Report> &) const {
    QString s;
    if (all.ok() && all.warnings.isEmpty()) s += "No problems found.\n";
    if (!all.errors.isEmpty()) s += "Errors:\n" + all.errors.join("\n") + "\n";
    if (!all.warnings.isEmpty()) s += "Warnings:\n" + all.warnings.join("\n") + "\n";
    if (!all.info.isEmpty()) s += all.info.join("\n") + "\n";
    return s.trimmed();
}

void DiscWindow::showCheck(const fs::Report &all, const QVector<fs::Report> &perMount) {
    message("Check disc", checkText(all, perMount), !all.ok());
}

void DiscWindow::checkDisc() {
    const fs::Disc *disc = paneDisc();
    if (!disc) return;
    QVector<fs::Report> per;
    const fs::Report all = disc->validateAll(&per);
    showCheck(all, per);
}

QString DiscWindow::overwriteQuestion(const QStringList &files) {
    if (files.size() == 1) return files.first() + " already exists in that folder. Overwrite it?";
    const int most = 10;
    QString names = QStringList(files.mid(0, most)).join(", ");
    if (files.size() > most) names += QString(" and %1 more").arg(files.size() - most);
    return QString("%1 files already exist in that folder: %2. Overwrite them?")
        .arg(QString::number(files.size()), names);
}

bool DiscWindow::confirmOverwrite(const xfer::HostPlan &plan) {
    const QStringList files = plan.overwritten();
    return files.isEmpty() || autoAnswer ||
           QMessageBox::question(this, "Extract", overwriteQuestion(files), QMessageBox::Yes | QMessageBox::No,
                                 QMessageBox::No) == QMessageBox::Yes;
}

// ------------------------------------------------------------------------------------------- Extract: the pattern for copying out

// Whether what has just failed to be read (err) is only to be noted.
static bool noted(const fs::Volume *v, const fs::Path &path, QString *err, QStringList *unread) {
    if (!unread) return false;
    unread->append(QString("%1: %2").arg(v->displayPath(path), *err));
    err->clear();
    return true;
}

bool DiscWindow::exportItems(const QVector<Item> &items, QVector<TransferItem> *out, QString *err,
                             QStringList *unread) const {
    out->clear();
    const fs::Disc *disc = paneDisc();
    if (!disc) { *err = "no disc"; return false; }
    for (const Item &i : items) {
        const fs::Volume *v = disc->volume(i.mount);
        if (!v) { *err = "no such volume"; return false; }
        fs::Entry e;
        TransferItem t;
        if (v->stat(i.path, &e, err) && exportEntry(v, i.path, e, &t, err, 0, unread)) out->append(t);
        else if (!noted(v, i.path, err, unread)) return false;
    }
    return true;
}

bool DiscWindow::exportEntry(const fs::Volume *v, const fs::Path &path, const fs::Entry &e, TransferItem *t, QString *err,
                             int depth, QStringList *unread) const {
    t->name = v->transferName(e);
    if (t->name != e.shown()) t->listed = v->listedName(e);
    t->hostName = v->hostNameFor(e);
    if (t->hostName.isEmpty() && e.shown() != e.name) t->hostName = e.name;   // "GAME (2)": two GAMEs don't collide
    t->when = e.modified;
    t->attrs = v->toRetroIn(path.parent(), e);
    t->sourceFs = v->sourceFsOf(path.parent(), e);
    t->isDir = e.isDir();
    if (!e.isDir()) return v->read(path, &t->data, err);
    if (depth > 64) { *err = "directory nesting too deep"; return false; }
    QVector<fs::Entry> kids;
    if (!v->list(path, &kids, err)) return false;
    for (const fs::Entry &k : std::as_const(kids)) {
        TransferItem x;
        if (exportEntry(v, path.child(k.name), k, &x, err, depth + 1, unread)) t->kids.append(x);
        else if (!noted(v, path.child(k.name), err, unread)) return false;
    }
    return true;
}

std::shared_ptr<xfer::HostPolicy> DiscWindow::hostPolicy(const QVector<TransferItem> &) const {
    return std::make_shared<xfer::HostPolicy>();
}

QString DiscWindow::extractedMessage(int files, const QString &dir) const {
    return QString("Extracted %1 file%2 to %3").arg(files).arg(files == 1 ? "" : "s").arg(dir);
}

void DiscWindow::extractSelected() {
    if (extractOneDeleted()) return;
    const QVector<Item> items = selectedFiles();
    if (items.isEmpty()) return;
    QString dir = QFileDialog::getExistingDirectory(this, "Extract to folder", AppSettings().value("extractDir").toString());
    if (dir.isEmpty()) return;
    AppSettings().setValue("extractDir", dir);
    QVector<TransferItem> t;
    QString err;
    QStringList errors;
    if (!exportItems(items, &t, &err, &errors)) { message("Extract", err); return; }
    if (t.isEmpty()) { message("Extract", errors.join("\n")); return; }
    const std::shared_ptr<xfer::HostPolicy> policy = hostPolicy(t);
    xfer::HostPlan plan(t, dir, *policy);
    if (!confirmOverwrite(plan)) return;
    QJsonArray json;
    plan.write(nullptr, &json, &errors);
    if (!errors.isEmpty()) message("Extract", errors.join("\n"));
    showMessage(extractedMessage(t.size(), dir));
}

bool DiscWindow::extractTo(const QVector<Item> &items, const QString &dir, int *files, QStringList *errors, QJsonArray *json,
                           QString *err) {
    QVector<TransferItem> t;
    if (!exportItems(items, &t, err, errors)) return false;
    QStringList top;
    xfer::writeHost(t, dir, *hostPolicy(t), &top, json, errors);
    *files = t.size();
    return true;
}

// ------------------------------------------------------------------------------------------- importing: the import session

ImportHooks DiscWindow::importHooks(int) { return ImportHooks(); }

xfer::Conflict DiscWindow::askReplace(int mount, const fs::Path &target, const fs::Entry &, const TransferItem &) {
    const fs::Disc *disc = paneDisc();
    const fs::Volume *v = disc ? disc->volume(mount) : nullptr;
    const QString shown = v ? v->displayPath(target) : target.toString();
    const auto b = QMessageBox::question(this, "File exists", shown + " already exists. Replace it?",
                                         QMessageBox::Yes | QMessageBox::YesToAll | QMessageBox::No | QMessageBox::NoToAll | QMessageBox::Cancel);
    switch (b) {
    case QMessageBox::Yes: return xfer::Conflict::Replace;
    case QMessageBox::YesToAll: return xfer::Conflict::ReplaceAll;
    case QMessageBox::No: return xfer::Conflict::Skip;
    case QMessageBox::NoToAll: return xfer::Conflict::SkipAll;
    default: return xfer::Conflict::Cancel;
    }
}

xfer::ImportResult DiscWindow::importItems(int mount, const fs::Path &dir, const QVector<TransferItem> &items,
                                           const QStringList &froms, const QVector<xfer::ImportError> &readErrors) {
    app::Document *d = document();
    ImportHooks h = importHooks(mount);
    if (!h.conflict)
        h.conflict = [this, mount](const fs::Path &t, const fs::Entry &e, const TransferItem &i) { return askReplace(mount, t, e, i); };
    const xfer::ConflictCallback ask = h.conflict;
    h.conflict = [ask](const fs::Path &t, const fs::Entry &e, const TransferItem &i) {
        return autoAnswer ? xfer::Conflict::Replace : ask(t, e, i);    // tests: the first, "go ahead" answer
    };
    ImportSession s(d && d->isOpen() ? &d->disc() : nullptr, mount, h);
    const xfer::ImportResult r = s.run(items, froms, dir, readOnlyReason(mount), readErrors);
    refreshChanged({mount});
    importSummary(r);
    return r;
}

void DiscWindow::importSummary(const xfer::ImportResult &r) {
    const int files = r.added + r.replaced;
    QString s = QString("Added %1 file%2").arg(files).arg(files == 1 ? "" : "s");
    if (r.replaced) s += QString(" (%1 replaced)").arg(r.replaced);
    if (r.skipped) s += QString(", skipped %1").arg(r.skipped);
    showMessage(s + ".");
    QStringList errors;
    for (const xfer::ImportError &e : r.errors) errors << e.message;
    if (!errors.isEmpty()) message("Add files", s + ".\n\n" + errors.join("\n"));
}

} // namespace ui
} // namespace dw
