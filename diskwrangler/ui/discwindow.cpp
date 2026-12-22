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
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QLayout>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <algorithm>

#include <diskwrangler/app/appsettings.h>
#include <diskwrangler/app/handoff.h>
#include <diskwrangler/ui/discmap.h>
#include <diskwrangler/ui/handoffdialog.h>
#include <diskwrangler/xfer/hostname.h>
#include <diskwrangler/xfer/mime.h>

namespace dw {
namespace ui {

bool DiscWindow::autoAnswer = false;

QList<DiscWindow *> &DiscWindow::all() { static QList<DiscWindow *> w; return w; }

DiscWindow *DiscWindow::byId(quint64 id) {
    const auto windows = all();
    for (DiscWindow *w : windows) if (w->id() == id) return w;
    return nullptr;
}

DiscWindow::DiscWindow(QWidget *parent) : QMainWindow(parent) { all().append(this); }

DiscWindow::~DiscWindow() {
    all().removeAll(this);
    for (VolumePane *p : std::as_const(m_panes)) p->disconnect(this);    // the panes outlive this part of the window: no updateUi from them now
    QApplication::clipboard()->disconnect(this);
}

// ------------------------------------------------------------------------------------------- setting up

namespace {
// Keeps a window at least as wide as all its menus (core v1.10.0), so it can't be made so narrow that some of them
// fold away behind the menu bar's extension button. The bar's size hint is its full width, however narrow it is, but
// QMainWindow's layout counts only the bar's height; so the window's minimum width is set to the wider of the bar and
// what the layout needs, and set again when either changes (the minimum height stays the layout's).
class MenuBarFloor : public QObject {
public:
    MenuBarFloor(QMainWindow *w, QMenuBar *bar) : QObject(w), m_window(w), m_bar(bar) {
        bar->installEventFilter(this);
        w->installEventFilter(this);
        later();
    }

protected:
    bool eventFilter(QObject *o, QEvent *e) override {
        switch (e->type()) {
        case QEvent::ActionAdded: case QEvent::ActionRemoved: case QEvent::ActionChanged:
        case QEvent::FontChange: case QEvent::StyleChange: case QEvent::Polish: case QEvent::LayoutRequest:
            if (o == m_bar || o == m_window) later();
            break;
        default:
            break;
        }
        return QObject::eventFilter(o, e);
    }

private:
    void later() {                          // once the bar and the layout have taken the change in
        if (m_pending) return;
        m_pending = true;
        QTimer::singleShot(0, this, [this] { m_pending = false; update(); });
    }
    void update() {
        int w = m_bar->sizeHint().width();
        if (m_window->layout()) w = qMax(w, m_window->layout()->totalMinimumSize().width());
        if (m_window->minimumWidth() != w) m_window->setMinimumWidth(w);
    }
    QMainWindow *m_window;
    QMenuBar *m_bar;
    bool m_pending = false;
};
} // namespace

void DiscWindow::setupKit() {
    new MenuBarFloor(this, menuBar());
    m_groups = paneGroups();
    if (m_groups.isEmpty()) m_groups << QString();
    for (const QString &g : std::as_const(m_groups)) {
        VolumePane *p = createPane(g);
        p->setHost(this);
        p->setPaneLayout(paneLayout(g));
        m_panes << p;
        connect(p, &QTreeWidget::itemSelectionChanged, this, &DiscWindow::updateUi);
        connect(p, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *it) {
            const PaneRow r = VolumePane::rowOf(it);
            if (r.isFile()) activateFile(r);
        });
        connect(p, &QWidget::customContextMenuRequested, this, &DiscWindow::showContextMenu);
        connect(p, &VolumePane::pathsDropped, this, [this, p](const QStringList &paths, QTreeWidgetItem *target) {
            hostFilesDropped(p, target, paths);
        });
    }
    if (m_panes.size() == 1) {
        setCentralWidget(m_panes.first());
    } else {
        m_tabs = new QTabWidget(this);
        for (int i = 0; i < m_panes.size(); ++i) m_tabs->addTab(m_panes[i], paneTitle(m_groups[i]));
        for (int i = m_panes.size() - 1; i >= 0; --i)       // a tab that isn't wanted yet: its pane stays in the window
            if (!paneShown(m_groups[i])) m_tabs->removeTab(i);
        connect(m_tabs, &QTabWidget::currentChanged, this, &DiscWindow::updateUi);
        setCentralWidget(m_tabs);
    }

    // The standard actions, in this order (the program puts them in its menus in its own).
    struct Slot { Act a; void (DiscWindow::*f)(); };
    const QVector<Slot> table = {
        {Act::NewWindow, &DiscWindow::newWindow}, {Act::NewImage, &DiscWindow::newImageDialog},
        {Act::Open, &DiscWindow::openDialog}, {Act::SaveAs, &DiscWindow::saveAsDialog}, {Act::Revert, &DiscWindow::revert},
        {Act::View, &DiscWindow::viewSelected}, {Act::Extract, &DiscWindow::extractSelected},
        {Act::AddFiles, &DiscWindow::addFilesDialog}, {Act::AddFolder, &DiscWindow::addFolderDialog},
        {Act::Copy, &DiscWindow::copySelected}, {Act::Paste, &DiscWindow::paste}, {Act::Rename, &DiscWindow::renameSelected},
        {Act::Properties, &DiscWindow::editProperties}, {Act::Delete, &DiscWindow::deleteSelected},
        {Act::NewDirectory, &DiscWindow::newDirectory},
        {Act::DiscMap, &DiscWindow::showDiscMap}, {Act::ClearUnused, &DiscWindow::clearUnused},
        {Act::Undelete, &DiscWindow::undeleteSelected},
    };
    auto make = [this](Act a) -> QAction * {
        const ActionSpec s = actionSpec(a);
        if (s.text.isEmpty()) return nullptr;
        auto *x = new QAction(s.text, this);
        if (!s.keys.isEmpty()) x->setShortcuts(s.keys);
        if (!s.iconText.isEmpty()) x->setIconText(s.iconText);
        if (!s.toolTip.isEmpty()) x->setToolTip(s.toolTip);
        m_actions.insert(int(a), x);
        return x;
    };
    for (const Slot &s : table)
        if (QAction *x = make(s.a)) connect(x, &QAction::triggered, this, [this, s] { (this->*s.f)(); });
    if (QAction *x = make(Act::Save)) connect(x, &QAction::triggered, this, [this] { save(); });
    if (QAction *x = make(Act::Close)) connect(x, &QAction::triggered, this, &QWidget::close);
    if (QAction *x = make(Act::Quit)) connect(x, &QAction::triggered, qApp, &QApplication::closeAllWindows);
    if (QAction *x = make(Act::ShowDeleted)) {
        x->setCheckable(true);
        x->setChecked(m_showDeleted);
        connect(x, &QAction::toggled, this, &DiscWindow::setShowDeleted);
    }
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, &DiscWindow::updateUi);
}

VolumePane *DiscWindow::createPane(const QString &) { return new VolumePane; }

// ------------------------------------------------------------------------------------------- dropped host files

bool DiscWindow::dropOpensFiles() const {
    const app::Document *d = document();
    return !(d && d->isOpen());
}

bool DiscWindow::dropSkipsFile(const QString &path) const { return QFileInfo(path).isDir(); }

void DiscWindow::hostFilesDropped(VolumePane *pane, QTreeWidgetItem *target, const QStringList &paths) {
    if (dropOpensFiles()) openDropped(paths);
    else droppedOnDisc(pane, target, paths);
}

void DiscWindow::openDropped(const QStringList &paths) {
    QTimer::singleShot(0, this, [this, paths] {
        for (const QString &p : paths) {
            if (dropSkipsFile(p)) continue;
            if (dropOpensFiles()) { openFile(p); continue; }      // this window while it opens nothing, then new ones
            DiscWindow *w = createWindow();
            if (!w) { openFile(p); continue; }
            if (!w->openFile(p) && closeFailedWindow()) w->close();
        }
    });
}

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

VolumePane *DiscWindow::pane(const QString &group) const {
    const int i = m_groups.indexOf(group);
    return i >= 0 ? m_panes.value(i) : m_panes.value(0);
}

VolumePane *DiscWindow::currentPane() const {
    if (m_tabs) return qobject_cast<VolumePane *>(m_tabs->currentWidget());
    return m_panes.value(0);
}

const fs::Disc *DiscWindow::paneDisc() const {
    const app::Document *d = document();
    return d && d->isOpen() ? &d->disc() : nullptr;
}

QString DiscWindow::documentName() const {
    const app::Document *d = document();
    return d && !d->path().isEmpty() ? QFileInfo(d->path()).fileName() : QString("untitled");
}

// ------------------------------------------------------------------------------------------- rows

QString DiscWindow::rootLabel(int mount) const {
    const app::Document *d = document();
    return d ? d->mountTitle(mount) : QString();
}

void DiscWindow::decorateRow(QTreeWidgetItem *row, int, const fs::Path &, const fs::Entry *entry) const {
    if (entry) row->setText(0, entry->shown());
}

// Each group's tab shown or not, and its text, as the program says now; a tab goes back in its place in the order.
void DiscWindow::updateTabs() {
    if (!m_tabs) return;
    for (int i = 0; i < m_panes.size(); ++i) {
        const int at = m_tabs->indexOf(m_panes[i]);
        if (!paneShown(m_groups[i])) {
            if (at >= 0) m_tabs->removeTab(at);
            continue;
        }
        const QString text = paneTitle(m_groups[i]);
        if (at >= 0) { m_tabs->setTabText(at, text); continue; }
        int pos = 0;
        for (int j = 0; j < i; ++j) if (m_tabs->indexOf(m_panes[j]) >= 0) ++pos;
        m_tabs->insertTab(pos, m_panes[i], text);
    }
}

void DiscWindow::refresh() {
    m_deletedStamp.valid = false;
    const fs::Disc *disc = paneDisc();
    updateTabs();
    for (int i = 0; i < m_panes.size(); ++i) {
        QVector<int> mounts;
        if (disc)
            for (int m = 0; m < disc->mounts().size(); ++m)
                if (m_panes.size() == 1 || disc->mounts()[m].group == m_groups[i]) mounts << m;
        m_panes[i]->setMounts(mounts);
        m_panes[i]->refresh();
    }
    updateUi();
}

void DiscWindow::filesUnder(int mount, const fs::Path &dir, QVector<fs::Path> *out) const {
    const fs::Disc *disc = paneDisc();
    const fs::Volume *v = disc ? disc->volume(mount) : nullptr;
    QVector<fs::Entry> entries;
    QString err;
    if (!v || !v->list(dir, &entries, &err)) return;
    for (const fs::Entry &e : std::as_const(entries)) {
        if (e.isDir()) filesUnder(mount, dir.child(e.name), out);
        else out->append(dir.child(e.name));
    }
}

QVector<PaneRow> DiscWindow::selectedRows() const {
    const VolumePane *p = currentPane();
    return p ? p->selectedRows() : QVector<PaneRow>();
}

QVector<DiscWindow::Item> DiscWindow::selectedFiles() const {
    QVector<Item> v;
    const auto rows = selectedRows();
    for (const PaneRow &r : rows) {
        if (r.isDeleted()) continue;                     // not a file of the disc (Undelete acts on it)
        if (r.isFile()) { v << Item(r.mount, r.path); continue; }
        QVector<fs::Path> under;
        filesUnder(r.mount, r.path, &under);
        for (const fs::Path &p : std::as_const(under)) v << Item(r.mount, p);
    }
    QVector<Item> unique;
    for (const Item &i : std::as_const(v)) if (!unique.contains(i)) unique << i;
    return unique;
}

// ------------------------------------------------------------------------------------------- the window's state

QString DiscWindow::readOnlyReason(int mount) const {
    const app::Document *d = document();
    if (!d || !d->isOpen() || d->disc().mounts().isEmpty()) return "no disc";
    return d->readOnlyWhy(mount);
}

QString DiscWindow::title() const {
    const app::Document *d = document();
    const QString n = d && d->isOpen() ? documentName() : QString("no disc");
    return n + (d && d->dirty() ? " *" : "") + " - " + appInfo().name;
}

void DiscWindow::updateActions() {
    const app::Document *d = document();
    const bool open = d && d->isOpen();
    const bool have = open && !d->disc().mounts().isEmpty();
    const QVector<PaneRow> rows = selectedRows();
    const int mount = rows.isEmpty() ? (currentPane() && !currentPane()->mounts().isEmpty() ? currentPane()->mounts().first() : 0)
                                     : rows.first().mount;
    const bool w = have && writable(mount);
    const bool files = have && !selectedFiles().isEmpty();
    const bool oneFile = rows.size() == 1 && rows.first().isFile();
    auto set = [this](Act a, bool on) { if (QAction *x = action(a)) x->setEnabled(on); };
    set(Act::Save, have && d->dirty() && w);
    set(Act::SaveAs, open);
    set(Act::Revert, open && d->dirty() && !d->path().isEmpty());
    set(Act::AddFiles, w);
    set(Act::AddFolder, w);
    set(Act::NewDirectory, w);
    set(Act::Delete, w && files);
    set(Act::Properties, files);
    set(Act::Rename, w && oneFile);
    set(Act::Extract, files);
    set(Act::Copy, files);
    set(Act::Paste, w);
    set(Act::View, have && oneFile);
}

void DiscWindow::updateUi() {
    updateActions();
    // the disc map's two, here, not in updateActions: a program that replaces that without calling it still gets them
    for (Act a : {Act::DiscMap, Act::ClearUnused})
        if (QAction *x = action(a)) x->setEnabled(discMapAvailable(a == Act::ClearUnused));
    if (m_mapWin) {
        m_mapWin->setClearEnabled(discMapAvailable(true));
        m_mapWin->setUndeleteEnabled(discMapAvailable(true));
    }
    // undelete's two, here for the same reason
    {
        const app::Document *d = document();
        const bool have = d && d->isOpen() && !d->disc().mounts().isEmpty();
        const QVector<PaneRow> rows = selectedRows();
        if (QAction *x = action(Act::ShowDeleted)) x->setEnabled(have);
        if (QAction *x = action(Act::Undelete))
            x->setEnabled(have && m_showDeleted && rows.size() == 1 && rows.first().isDeleted() && writable(rows.first().mount));
        // Extract: a deleted file only when it is chosen by itself
        const bool onlyDeleted = !rows.isEmpty() && std::all_of(rows.begin(), rows.end(),
                                                                [](const PaneRow &r) { return r.isDeleted(); });
        if (QAction *x = action(Act::Extract)) if (onlyDeleted) x->setEnabled(rows.size() == 1);
    }
    setWindowTitle(title());
    presentStatus(statusVariants());
    updateDiscMap();
}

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

QString DiscWindow::withExtension(const QString &title, const QString &path, const QString &ext) {
    if (!QFileInfo(path).suffix().isEmpty()) return path;
    const QString longer = path + "." + ext;
    if (!hostNameTaken(longer) || autoAnswer) return longer;
    const QString question = QFileInfo(longer).fileName() + " already exists in that folder. Overwrite it?";
    const auto buttons = QMessageBox::Yes | QMessageBox::No;
    const auto answer = QMessageBox::question(this, title, question, buttons, QMessageBox::No);
    return answer == QMessageBox::Yes ? longer : QString();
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

void DiscWindow::presentStatus(const QStringList &variants) { statusBar()->showMessage(variants.value(0)); }

void DiscWindow::showMessage(const QString &text) { statusBar()->showMessage(text); }

void DiscWindow::message(const QString &title, const QString &text, bool warning) {
    if (autoAnswer) { showMessage(title + ": " + text.section('\n', 0, 0)); return; }
    if (warning) QMessageBox::warning(this, title, text);
    else QMessageBox::information(this, title, text);
}

void DiscWindow::showContextMenu(const QPoint &pos) {
    const QList<QAction *> acts = contextActions();
    VolumePane *p = qobject_cast<VolumePane *>(sender());
    if (acts.isEmpty() || !p) return;
    QMenu m;
    for (QAction *a : acts) { if (a) m.addAction(a); else m.addSeparator(); }
    m.exec(p->viewport()->mapToGlobal(pos));
}

// ------------------------------------------------------------------------------------------- closing, saving

bool DiscWindow::confirmDiscard() {
    const app::Document *d = document();
    if (!d || !d->dirty()) return true;
    if (autoAnswer) return true;
    auto r = QMessageBox::question(this, "Unsaved changes", "Discard the changes to " + QFileInfo(d->path()).fileName() + "?",
                                   QMessageBox::Discard | QMessageBox::Cancel);
    return r == QMessageBox::Discard;
}

void DiscWindow::closeEvent(QCloseEvent *e) {
    if (confirmDiscard()) e->accept(); else e->ignore();
}

bool DiscWindow::beforeSave() {
    const app::Document *d = document();
    for (int m = 0; m < d->disc().mounts().size(); ++m)
        if (!writable(m)) { message("Save", "The disc is read-only: " + readOnlyReason(m)); return false; }
    return true;
}

QString DiscWindow::savedMessage() const { return "Saved " + documentName(); }

bool DiscWindow::save() {
    app::Document *d = document();
    if (!d || !d->isOpen() || !d->dirty()) return true;
    if (!beforeSave()) return false;
    QString err;
    if (!d->save(keepBackup(), &err)) { message("Save", "Not saved: " + err); return false; }
    afterSave();
    refresh();
    showMessage(savedMessage());
    return true;
}

void DiscWindow::saveAsDialog() {
    const app::Document *d = document();
    if (!d || !d->isOpen()) return;
    QString path;
    device::Kind kind = device::Kind::None;
    if (askSaveAs(&path, &kind)) saveAs(path, kind);
}

bool DiscWindow::saveAs(const QString &path, device::Kind kind) {
    app::Document *d = document();
    if (!d || !d->isOpen()) return false;
    QString err;
    if (!d->saveAs(path, kind, &err)) { message("Save As", "Not saved: " + err); return false; }
    if (!afterSaveAs(path, &err)) { message("Save As", err); return false; }
    refresh();
    return true;
}

void DiscWindow::revertDocument() {
    if (app::Document *d = document()) d->revert();
}

void DiscWindow::revert() {
    const app::Document *d = document();
    if (!d || !d->isOpen() || d->path().isEmpty()) return;
    revertDocument();
    refresh();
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

// ------------------------------------------------------------------------------------------- Extract: the pattern for copying out

bool DiscWindow::exportItems(const QVector<Item> &items, QVector<TransferItem> *out, QString *err) const {
    out->clear();
    const fs::Disc *disc = paneDisc();
    if (!disc) { *err = "no disc"; return false; }
    for (const Item &i : items) {
        const fs::Volume *v = disc->volume(i.mount);
        if (!v) { *err = "no such volume"; return false; }
        fs::Entry e;
        if (!v->stat(i.path, &e, err)) return false;
        TransferItem t;
        if (!exportEntry(v, i.path, e, &t, err, 0)) return false;
        out->append(t);
    }
    return true;
}

bool DiscWindow::exportEntry(const fs::Volume *v, const fs::Path &path, const fs::Entry &e, TransferItem *t, QString *err,
                             int depth) const {
    t->name = v->transferName(e);
    if (t->name != e.shown()) t->listed = v->listedName(e);
    t->hostName = v->hostNameFor(e);
    if (t->hostName.isEmpty() && e.shown() != e.name) t->hostName = e.name;   // "GAME (2)": two GAMEs don't collide
    t->when = e.modified;
    t->attrs = v->toRetroIn(path.parent(), e);
    t->sourceFs = v->fsId();
    t->isDir = e.isDir();
    if (!e.isDir()) return v->read(path, &t->data, err);
    if (depth > 64) { *err = "directory nesting too deep"; return false; }
    QVector<fs::Entry> kids;
    if (!v->list(path, &kids, err)) return false;
    for (const fs::Entry &k : std::as_const(kids)) {
        TransferItem x;
        if (!exportEntry(v, path.child(k.name), k, &x, err, depth + 1)) return false;
        t->kids.append(x);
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
    if (!exportItems(items, &t, &err)) { message("Extract", err); return; }
    const std::shared_ptr<xfer::HostPolicy> policy = hostPolicy(t);
    xfer::HostPlan plan(t, dir, *policy);
    if (!confirmOverwrite(plan)) return;
    QStringList errors;
    QJsonArray json;
    plan.write(nullptr, &json, &errors);
    if (!errors.isEmpty()) message("Extract", errors.join("\n"));
    showMessage(extractedMessage(t.size(), dir));
}

bool DiscWindow::extractTo(const QVector<Item> &items, const QString &dir, int *files, QStringList *errors, QJsonArray *json,
                           QString *err) {
    QVector<TransferItem> t;
    if (!exportItems(items, &t, err)) return false;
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

// ------------------------------------------------------------------------------------------- opening (step 5g)

bool DiscWindow::openFile(const QString &path, int force) {
    if (!beforeOpen(path)) return false;
    fs::Verdict verdict;
    if (!detectImage(path, force, &verdict)) return false;
    const fs::Candidate *pick = verdict.bestCandidate();
    if (verdict.action == fs::Verdict::Ask) {          // two kinds of disc equally likely: the user says which
        const int a = autoAnswer ? 0 : askWhich(this, path, *verdict.bestCandidate(), *verdict.rivalCandidate());
        if (a < 0) { openStopped(); return false; }
        if (a == 1) pick = verdict.rivalCandidate();
    }
    if (pick && pick->foreign()) {                     // another program's disc: started there, or the program's words
        openStopped();
        if (autoAnswer) return false;
        const NotOpened m = handOverMessage(path, verdict, *pick);
        QString why;
        if (!app::handedBack(path) && app::startOtherApp(pick->owner, path, &why)) showStarted(this, *pick, path, m.startedTitle);
        else showNotOpened(path, m, pick);
        return false;
    }
    if (!openDocument(path, verdict, pick, force)) return false;
    afterOpen(path);
    return true;
}

DiscWindow *DiscWindow::openInWindow(const QString &path) {
    const app::Document *d = document();
    DiscWindow *w = d && d->isOpen() ? createWindow() : nullptr;
    if (!w) return openFile(path) ? this : nullptr;
    if (w->openFile(path)) return w;
    if (closeFailedWindow()) w->close();
    return nullptr;
}

DiscWindow::NotOpened DiscWindow::handOverMessage(const QString &path, const fs::Verdict &, const fs::Candidate &pick) const {
    NotOpened m;
    m.title = "Open";
    m.text = QFileInfo(path).fileName() + ": " + pick.description;
    return m;
}

QString DiscWindow::locateProgram(const fs::OtherApp &app) { return chooseOtherApp(this, app); }

bool DiscWindow::showNotOpened(const QString &path, const NotOpened &m, const fs::Candidate *owner) {
    if (autoAnswer) return false;
    QMessageBox box(m.warning ? QMessageBox::Warning : QMessageBox::Information, m.title, m.text, QMessageBox::Ok, this);
    box.setTextFormat(m.format);
    QPushButton *locate = nullptr;
    if (owner && owner->foreign()) box.setInformativeText(releasesLink(owner->owner));
    if (m.selectable) box.setTextInteractionFlags(Qt::TextBrowserInteraction);
    QVector<QPushButton *> own;
    for (const NotOpened::Button &b : m.buttons) own << box.addButton(b.text, QMessageBox::ActionRole);
    if (owner && owner->foreign()) locate = addLocateButton(&box, owner->owner);
    box.exec();
    for (int i = 0; i < own.size(); ++i)
        if (box.clickedButton() == own[i] && m.buttons[i].run) m.buttons[i].run();
    if (!owner) return false;
    return locateAndStart(this, &box, locate, *owner, path,
                          [this](QWidget *, const fs::OtherApp &a) { return locateProgram(a); }, m.startedTitle);
}

} // namespace ui
} // namespace dw
