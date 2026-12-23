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

#include <QAction>
#include <QFileDialog>
#include <QJsonArray>
#include <QSet>
#include <QSignalBlocker>
#include <QTabWidget>

#include <diskwrangler/app/appsettings.h>
#include <diskwrangler/ui/discmap.h>

namespace dw {
namespace ui {

// ------------------------------------------------------------------------------------------- the disc map

bool DiscWindow::discMapAvailable(bool forWriting) const {
    const app::Document *d = document();
    if (!d || !d->isOpen() || !d->disc().container()) return false;
    for (int m = 0; m < d->disc().mounts().size(); ++m) {
        const fs::Volume *v = d->disc().volume(m);
        if (v && v->hasUsage() && (!forWriting || writable(m))) return true;
    }
    return false;
}

void DiscWindow::showDiscMap() {
    if (!m_mapWin) {
        m_mapWin = new DiscMapWindow(this, QString());
        m_mapWin->setAttribute(Qt::WA_DeleteOnClose);
        connect(m_mapWin, &DiscMapWindow::clearRequested, this, &DiscWindow::clearUnused);
        connect(m_mapWin, &DiscMapWindow::undeleteRequested, this, &DiscWindow::undeleteFromMap);
        connect(m_mapWin, &DiscMapWindow::ownerClicked, this, [this](int o) {
            if (!m_mapWin || o < 0 || o >= m_mapWin->map().owners.size()) return;
            const fs::UsageOwner &w = m_mapWin->map().owners[o];
            if (!w.deleted) selectItem(w.mount, w.path);
        });
        m_mapStamp.valid = false;
    }
    updateDiscMap();
    m_mapWin->show();
    m_mapWin->raise();
    m_mapWin->activateWindow();
}

void DiscWindow::updateDiscMap() {
    if (!m_mapWin) return;
    const app::Document *d = document();
    MapStamp now;
    if (d && d->isOpen() && d->disc().container()) {
        const device::Container *c = d->disc().container();
        now.container = c;
        now.path = c->path();
        now.kind = int(c->kind());
        now.mounts = d->disc().mounts().size();
        now.layout = c->rawLayout();
        now.staged = c->snapshot();
        now.valid = true;
    }
    const bool same = m_mapStamp.valid && now.valid && now.container == m_mapStamp.container && now.path == m_mapStamp.path &&
                      now.kind == m_mapStamp.kind && now.mounts == m_mapStamp.mounts && now.layout.sameShape(m_mapStamp.layout) &&
                      now.staged == m_mapStamp.staged;
    if (!same) {
        m_mapWin->setWindowTitle("Disc map - " + (now.valid ? documentName() : QString("no disc")));
        QStringList names;
        if (now.valid) {
            for (int m = 0; m < d->disc().mounts().size(); ++m) names << d->mountTitle(m);
            m_mapWin->rebuild(d->disc(), names);
        } else {
            m_mapWin->clear("No disc.");
        }
        m_mapStamp = now;
    }
    QSet<int> lit;
    const QVector<Item> sel = selectedFiles();
    const fs::UsageMap &map = m_mapWin->map();
    for (int o = 0; o < map.owners.size(); ++o)
        if (!map.owners[o].deleted && sel.contains(Item(map.owners[o].mount, map.owners[o].path))) lit.insert(o);
    m_mapWin->setHighlight(lit);
}

bool DiscWindow::selectItem(int mount, const fs::Path &path) {
    for (int i = 0; i < m_panes.size(); ++i) {
        VolumePane *p = m_panes[i];
        if (!p->mounts().contains(mount)) continue;
        QTreeWidgetItem *row = p->findRow(mount, path);
        if (!row) return false;
        if (m_tabs && m_tabs->indexOf(p) >= 0) m_tabs->setCurrentWidget(p);
        for (QTreeWidgetItem *up = row->parent(); up; up = up->parent()) up->setExpanded(true);
        p->clearSelection();
        p->setCurrentItem(row);
        row->setSelected(true);
        p->scrollToItem(row);
        return true;
    }
    return false;
}

// ------------------------------------------------------------------------------------------- undelete

void DiscWindow::setShowDeleted(bool on) {
    if (on == m_showDeleted) return;
    m_showDeleted = on;
    if (QAction *x = action(Act::ShowDeleted)) {
        const QSignalBlocker b(x);
        x->setChecked(on);
    }
    m_deletedStamp.valid = false;
    refresh();
    if (!on) return;
    // say so where a filesystem can't undelete at all (UniFLEX), or nothing was found
    const app::Document *d = document();
    if (!d || !d->isOpen()) return;
    // a disc whose volumes differ (ADFS with a DOS partition) counts what the ones that can undelete show, and names
    // the others
    QStringList none;
    int n = 0, can = 0;
    for (int m = 0; m < d->disc().mounts().size(); ++m) {
        const fs::Volume *v = d->disc().volume(m);
        if (!v) continue;
        QString why;
        if (!v->canUndelete(&why)) none << (d->disc().mounts().size() > 1 ? d->mountTitle(m) + ": " : QString()) + why;
        else ++can;
        n += deletedOf(m).size();
    }
    const QString count = n == 0 ? QString("No deleted files found") : QString("%1 deleted file%2 shown").arg(n).arg(n == 1 ? "" : "s");
    if (!none.isEmpty() && can == 0) showMessage("No undelete: " + none.join("; "));
    else if (!none.isEmpty()) showMessage(count + "; no undelete on " + none.join("; "));
    else showMessage(count);
}

void DiscWindow::readDeleted() const {
    const app::Document *d = document();
    DeletedStamp now;
    if (d && d->isOpen()) {
        now.mounts = d->disc().mounts().size();
        if (const device::Container *c = d->disc().container()) {
            now.container = c;
            now.path = c->path();
            now.staged = c->snapshot();
        }
        now.valid = true;
    }
    if (m_deletedStamp.valid && now.valid && now.container == m_deletedStamp.container && now.path == m_deletedStamp.path &&
        now.mounts == m_deletedStamp.mounts && now.staged == m_deletedStamp.staged)
        return;
    m_deleted.clear();
    if (now.valid && m_showDeleted)
        for (int m = 0; m < now.mounts; ++m)
            if (const fs::Volume *v = d->disc().volume(m)) m_deleted.insert(m, v->deleted());
    m_deletedStamp = now;
    m_deletedStamp.valid = now.valid && m_showDeleted;
}

const QVector<fs::Deleted> *DiscWindow::deletedFiles(int mount) const {
    if (!m_showDeleted) return nullptr;
    readDeleted();
    auto it = m_deleted.constFind(mount);
    return it == m_deleted.constEnd() || it->isEmpty() ? nullptr : &*it;
}

bool DiscWindow::undeleteFile(int mount, const fs::Deleted &d, const QString &name, const fs::AttrValues &attrs,
                              QString *err, fs::Path *where) {
    app::Document *doc = document();
    if (!doc || !doc->isOpen()) { *err = "no disc"; return false; }
    const QString ro = readOnlyReason(mount);
    if (!ro.isEmpty()) { *err = "read-only: " + ro; return false; }
    fs::Volume *v = doc->disc().volume(mount);
    if (!v) { *err = "no such volume"; return false; }
    fs::Path at;
    if (!doc->disc().transact([&](QString *e) { return v->undelete(d, name, attrs, e, &at); }, err)) return false;
    m_deletedStamp.valid = false;
    refreshChanged({mount});
    selectItem(mount, at);
    if (where) *where = at;
    return true;
}

void DiscWindow::undeleteDeleted(int mount, const fs::Deleted &d) {
    app::Document *doc = document();
    if (!doc || !doc->isOpen() || !doc->disc().volume(mount)) return;
    if (!d.restorable) { message("Undelete", QString("%1 can't be undeleted: %2").arg(d.name, d.why)); return; }
    const QString ro = readOnlyReason(mount);
    if (!ro.isEmpty()) { message("Undelete", "Nothing was changed: read-only: " + ro); return; }
    QString name = d.name;
    fs::AttrValues attrs;
    if (d.askUser) attrs["user"] = d.user;
    if (autoAnswer) {
        name.replace('?', 'X');
    } else {
        UndeleteDialog dlg(m_mapWin && m_mapWin->isActiveWindow() ? static_cast<QWidget *>(m_mapWin) : this,
                           doc->disc().volume(mount), d);
        if (dlg.exec() != QDialog::Accepted) return;
        name = dlg.name();
        attrs = dlg.attrs();
    }
    QString err;
    fs::Path at;
    if (!undeleteFile(mount, d, name, attrs, &err, &at)) { message("Undelete", "Nothing was changed: " + err); return; }
    showMessage(QString("Undeleted %1 as %2").arg(d.name, doc->disc().volume(mount)->displayPath(at)));
}

void DiscWindow::undeleteSelected() {
    const QVector<PaneRow> rows = selectedRows();
    if (rows.size() != 1 || !rows.first().isDeleted()) return;
    const QVector<fs::Deleted> l = deletedOf(rows.first().mount);
    if (rows.first().deleted >= l.size()) return;
    undeleteDeleted(rows.first().mount, l[rows.first().deleted]);
}

// A name to undelete d under for a moment, the n'th to try: any will do that no file of the disc has.
static QString passingName(const fs::Deleted &d, int n) {
    QString name = d.name;
    name.replace('?', 'X');
    if (n > 0 && !name.isEmpty()) name[0] = QChar('A' + n - 1);
    return name;
}

bool DiscWindow::exportDeleted(int mount, const fs::Deleted &d, TransferItem *out, QString *err) {
    app::Document *doc = document();
    fs::Volume *v = doc && doc->isOpen() ? doc->disc().volume(mount) : nullptr;
    if (!v) { *err = "no disc"; return false; }
    if (!d.restorable) { *err = d.why; return false; }
    fs::AttrValues attrs;
    if (d.askUser) attrs["user"] = d.user;
    QVector<TransferItem> read;
    for (int n = 0; n <= 26; ++n) {
        bool ok = false;
        QString why;
        // never kept: the transaction is made to fail, which puts the disc back as it was
        doc->disc().transact([&](QString *e) {
            fs::Path at;
            ok = v->undelete(d, passingName(d, n), attrs, e, &at) && exportItems({Item(mount, at)}, &read, e);
            if (ok) e->clear();
            return false;
        }, &why);
        if (ok && why.isEmpty()) {
            *out = read.first();
            out->name = d.name;
            out->hostName.clear();
            out->listed.clear();
            return true;
        }
        if (n == 0 || ok) *err = why;
        if (ok) return false;                            // read, but the disc couldn't be read again afterwards
    }
    return false;
}

bool DiscWindow::extractOneDeleted(bool dates) {
    const QVector<PaneRow> rows = selectedRows();
    if (rows.size() != 1 || !rows.first().isDeleted()) return false;
    const int mount = rows.first().mount;
    const fs::Deleted d = deletedOf(mount).value(rows.first().deleted);
    TransferItem item;
    QString err;
    if (!exportDeleted(mount, d, &item, &err)) {
        message("Extract", QString("%1 can't be extracted: %2").arg(d.name, err));
        return true;
    }
    if (!dates) item.when = QDateTime();
    const QString dir = QFileDialog::getExistingDirectory(this, "Extract to folder",
                                                          AppSettings().value("extractDir").toString());
    if (dir.isEmpty()) return true;
    AppSettings().setValue("extractDir", dir);
    const std::shared_ptr<xfer::HostPolicy> policy = hostPolicy({item});
    xfer::HostPlan plan({item}, dir, *policy);
    if (!confirmOverwrite(plan)) return true;
    QStringList errors;
    QJsonArray json;
    plan.write(nullptr, &json, &errors);
    if (!errors.isEmpty()) message("Extract", errors.join("\n"));
    else showMessage(QString("Extracted the deleted file %1 to %2").arg(d.name, dir));
    return true;
}

void DiscWindow::undeleteFromMap(int owner) {
    const app::Document *doc = document();
    if (!m_mapWin || !doc || !doc->isOpen() || owner < 0 || owner >= m_mapWin->map().owners.size()) return;
    const fs::UsageOwner w = m_mapWin->map().owners[owner];
    const fs::Volume *v = doc->disc().volume(w.mount);
    if (!w.deleted || !v) return;
    QString why;
    if (!v->canUndelete(&why)) { message("Undelete", "No undelete: " + why); return; }
    const QVector<fs::Deleted> l = v->deleted();
    QVector<int> hits;
    for (int i = 0; i < l.size(); ++i) if (!l[i].owner.isRoot() && l[i].owner == w.path) hits << i;
    if (hits.isEmpty()) {
        message("Undelete", QString("%1 can't be undeleted: its entry can't be told apart from the others it shares "
                                    "these sectors with").arg(w.label.isEmpty() ? w.path.name() : w.label));
        return;
    }
    if (hits.size() > 1) {
        message("Undelete", QString("%1 deleted files have this name: choose one in the disc's window (View > Show "
                                    "deleted files)").arg(hits.size()));
        return;
    }
    undeleteDeleted(w.mount, l[hits.first()]);
}

bool DiscWindow::clearUnusedSpace(const fs::WipeOptions &o, fs::WipeResult *result, QString *err) {
    app::Document *d = document();
    if (!d || !d->isOpen()) { *err = "no disc"; return false; }
    auto can = [this](int m, QString *why) { *why = readOnlyReason(m); return why->isEmpty(); };
    if (!d->disc().wipe(o, result, err, false, can)) return false;
    QVector<int> all;
    for (int m = 0; m < d->disc().mounts().size(); ++m) all << m;
    refreshChanged(all);
    return true;
}

void DiscWindow::clearUnused() {
    app::Document *d = document();
    if (!d || !d->isOpen() || !discMapAvailable(true)) return;
    fs::WipeOptions o;
    if (!autoAnswer) {
        WipeDialog dlg(m_mapWin && m_mapWin->isActiveWindow() ? static_cast<QWidget *>(m_mapWin) : this, &d->disc(),
                       [this](int m, QString *why) { *why = readOnlyReason(m); return why->isEmpty(); });
        if (dlg.exec() != QDialog::Accepted) return;
        o = dlg.options();
    }
    fs::WipeResult r;
    QString err;
    if (!clearUnusedSpace(o, &r, &err)) { message("Clear unused space", "Nothing was changed: " + err); return; }
    showMessage(QString("Cleared unused space: %1 sector(s) filled with %2, %3 deleted entr%4 erased")
                    .arg(r.sectors).arg(QString("%1").arg(o.fill, 2, 16, QChar('0')).toUpper()).arg(r.entries)
                    .arg(r.entries == 1 ? "y" : "ies"));
}

} // namespace ui
} // namespace dw
