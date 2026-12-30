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
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QLayout>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>

#include <diskwrangler/app/handoff.h>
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
    setAcceptDrops(true);
    makePanes();
    makeActions();
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, &DiscWindow::updateUi);
}

// A pane for each group: the only one fills the window, several have a tab each.
void DiscWindow::makePanes() {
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
    if (m_panes.size() == 1) { setCentralWidget(m_panes.first()); return; }
    m_tabs = new QTabWidget(this);
    for (int i = 0; i < m_panes.size(); ++i) m_tabs->addTab(m_panes[i], paneTitle(m_groups[i]));
    for (int i = m_panes.size() - 1; i >= 0; --i)       // a tab that isn't wanted yet: its pane stays in the window
        if (!paneShown(m_groups[i])) m_tabs->removeTab(i);
    connect(m_tabs, &QTabWidget::currentChanged, this, &DiscWindow::updateUi);
    setCentralWidget(m_tabs);
}

// The standard actions, in this order (the program puts them in its menus in its own).
void DiscWindow::makeActions() {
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
    for (const Slot &s : table)
        if (QAction *x = makeAction(s.a)) connect(x, &QAction::triggered, this, [this, s] { (this->*s.f)(); });
    if (QAction *x = makeAction(Act::Save)) connect(x, &QAction::triggered, this, [this] { save(); });
    if (QAction *x = makeAction(Act::Close)) connect(x, &QAction::triggered, this, &QWidget::close);
    if (QAction *x = makeAction(Act::Quit)) connect(x, &QAction::triggered, qApp, &QApplication::closeAllWindows);
    if (QAction *x = makeAction(Act::ShowDeleted)) {
        x->setCheckable(true);
        x->setChecked(m_showDeleted);
        connect(x, &QAction::toggled, this, &DiscWindow::setShowDeleted);
    }
}

// The action as the program words it (actionSpec), or null when it has none.
QAction *DiscWindow::makeAction(Act a) {
    const ActionSpec s = actionSpec(a);
    if (s.text.isEmpty()) return nullptr;
    auto *x = new QAction(s.text, this);
    if (!s.keys.isEmpty()) x->setShortcuts(s.keys);
    if (!s.iconText.isEmpty()) x->setIconText(s.iconText);
    if (!s.toolTip.isEmpty()) x->setToolTip(s.toolTip);
    m_actions.insert(int(a), x);
    return x;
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

bool DiscWindow::abovePanes(const QPoint &pos) const {
    return centralWidget() && pos.y() < centralWidget()->mapTo(this, QPoint(0, 0)).y();
}

// The files a drop above the panes would open. None from a disc window, this program's or another's: those files are
// copies in a temporary folder that goes when that program ends, no place to open a disc and change it.
QStringList DiscWindow::droppedToOpen(const QMimeData *m) const {
    QStringList files;
    if (m->hasFormat(DW_MIME_SOURCE) || m->hasFormat(xfer::RetroFilesMime)) return files;
    const auto urls = m->urls();
    for (const QUrl &u : urls)
        if (u.isLocalFile() && !dropSkipsFile(u.toLocalFile())) files << u.toLocalFile();
    return files;
}

// Taken wherever it enters the window: Qt sends no moves to a widget that refused the enter, so a drag that came in
// over the status bar could never be dropped on the menus. The moves say where it can be let go.
void DiscWindow::dragEnterEvent(QDragEnterEvent *e) {
    if (droppedToOpen(e->mimeData()).isEmpty()) return;
    e->setDropAction(Qt::CopyAction);
    e->accept();
}

void DiscWindow::dragMoveEvent(QDragMoveEvent *e) {
    if (!abovePanes(VolumePane::dropPos(e))) { e->ignore(); return; }
    e->setDropAction(Qt::CopyAction);
    e->accept();
}

void DiscWindow::dropEvent(QDropEvent *e) {
    const QStringList files = droppedToOpen(e->mimeData());
    if (files.isEmpty() || !abovePanes(VolumePane::dropPos(e))) { e->ignore(); return; }
    e->setDropAction(Qt::CopyAction);
    e->accept();
    openDropped(files);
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

QString DiscWindow::withExtension(const QString &title, const QString &path, const QString &ext) {
    if (!QFileInfo(path).suffix().isEmpty()) return path;
    const QString longer = path + "." + ext;
    if (!hostNameTaken(longer) || autoAnswer) return longer;
    const QString question = QFileInfo(longer).fileName() + " already exists in that folder. Overwrite it?";
    const auto buttons = QMessageBox::Yes | QMessageBox::No;
    const auto answer = QMessageBox::question(this, title, question, buttons, QMessageBox::No);
    return answer == QMessageBox::Yes ? longer : QString();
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
