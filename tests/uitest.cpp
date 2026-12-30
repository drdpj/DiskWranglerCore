// Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
// uitest: the window kit (5c, 5e, 5f, 5g: rows, Delete, Extract, the import session, Properties, disc attributes, Check,
// the open pipeline with the hand-over's Locate...; 6c: Copy and Paste's clipboard, the panes' drops, files dropped on
// an empty window, a new window of the program's class, the start-up),
// the small helpers both programs use (file dialog filters, sizes, root labels, delete keys, tree column
// layout), the plain text and hex views, the viewer registry (order, replacing, choosing the view to open on) and the
// viewer dialog built on it (view menu, a view's check boxes, the 1 MiB limit, "Save as text" names). Run offscreen.
#include <QApplication>
#include <QMainWindow>
#include <QMenuBar>
#include <QCheckBox>
#include <QClipboard>
#include <QDir>
#include <QDropEvent>
#include <QFileDialog>
#include <QMimeData>
#include <QUrl>
#include <QWindow>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <algorithm>
#include <cstdio>
#include <ctime>
#ifdef Q_OS_UNIX
#include <utime.h>
#endif
#include <diskwrangler/text/textviews.h>
#include <diskwrangler/text/viewers.h>
#include <diskwrangler/ui/treecolumns.h>
#include <diskwrangler/ui/uihelpers.h>
#include <diskwrangler/ui/viewerdialog.h>
#include <diskwrangler/app/appsettings.h>
#include <diskwrangler/app/handoff.h>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <QJsonArray>
#include <QJsonObject>
#include <diskwrangler/ui/discwindow.h>
#include <diskwrangler/ui/handoffdialog.h>
#include <diskwrangler/ui/startup.h>
#include <diskwrangler/xfer/mime.h>
#include <diskwrangler/xfer/retrofiles.h>
#include "testfiles.h"
#include "memvolume.h"
#include <diskwrangler/fs/fat/fatvolume.h>
#include <diskwrangler/fs/usage.h>
#include <QKeyEvent>
#include <QLineEdit>
#include <QSpinBox>
#include <QImage>
#include <QMouseEvent>

using namespace dw;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("  FAIL: %s\n", msg); ++failures; } else printf("  ok: %s\n", msg); } while (0)

// A viewer like CP/M's text view: stops at a marker byte when asked, and reports where it was.
struct MarkerViewer : FileViewer {
    QString id() const override { return "marker"; }
    QString name() const override { return "Marker text"; }
    int order() const override { return 0; }
    int accepts(const QByteArray &d, const QVariantMap &) const override { return d.contains(char(0x1A)) || text::looksLikeText(d) ? 2 : 0; }
    QVector<ViewOption> options(const QByteArray &) const override { return {{"stop", "Stop at ^Z", "end of text", true}, {"nat", "National", QString(), false}}; }
    ViewResult render(const QByteArray &d, const QVariantMap &o) const override {
        int z = d.indexOf(char(0x1A));
        ViewResult r{text::plain(o["stop"].toBool() && z >= 0 ? d.left(z) : d), QString()};
        if (z >= 0) r.note = QString("^Z at byte %1").arg(z);
        if (o.contains("ctx")) r.text += "[" + o["ctx"].toString() + "]";
        return r;
    }
};

// A viewer like Acorn's BASIC view: only suits some bytes, wants the whole file, and a better score than text.
struct AllViewer : FileViewer {
    QString id() const override { return "all"; }
    QString name() const override { return "Whole file"; }
    int order() const override { return 20; }
    int accepts(const QByteArray &d, const QVariantMap &) const override { return d.startsWith("ALL") ? 3 : 0; }
    bool wantsAllData() const override { return true; }
    ViewResult render(const QByteArray &d, const QVariantMap &) const override { return {QString("%1 bytes seen").arg(d.size()), "whole"}; }
};

static QLabel *info(QWidget *w) { return w->findChildren<QLabel *>().constLast(); }      // the line under the text is the last label

static QCheckBox *box(QWidget *w, const QString &label) {
    const auto boxes = w->findChildren<QCheckBox *>();
    for (QCheckBox *b : boxes) if (b->text() == label) return b;
    return nullptr;
}

// ------------------------------------------------------------------------------------------- the window kit (step 5c)

// A window of the kit over a MemDocument: what a program's main window fills in, at its plainest.
class KitWindow : public dw::ui::DiscWindow {
public:
    // setUp false: the derived window calls setupKit() itself (its own hooks are only there once it is made).
    explicit KitWindow(memvol::MemDocument *d, dw::ui::PaneLayout l = {}, bool setUp = true) : m_doc(d), m_layout(l) {
        if (m_layout.columns.isEmpty()) m_layout.columns = {{"Name", "", false}, {"Size", "100000", true}};
        if (!setUp) return;
        setupKit();
        refresh();
    }
    dw::app::Document *document() const override { return m_doc; }
    dw::app::AppInfo appInfo() const override { dw::app::AppInfo a; a.name = "Kit Test"; return a; }
    QStringList shown;                                         // what the status line was given (first variant), and messages
protected:
    ActionSpec actionSpec(Act a) const override {
        switch (a) {
        case Act::Save: return {"&Save", {QKeySequence::Save}, QString(), QString()};
        case Act::Delete: return {"&Delete", {}, "Delete", QString()};
        case Act::Extract: return {"E&xtract to folder...", {}, "Extract", QString()};
        case Act::Rename: return {"Re&name...", {}, QString(), QString()};
        default: return {};
        }
    }
    dw::ui::PaneLayout paneLayout(const QString &) const override { return m_layout; }
    void decorateRow(QTreeWidgetItem *row, int mount, const dw::fs::Path &p, const dw::fs::Entry *e) const override {
        DiscWindow::decorateRow(row, mount, p, e);
        if (e && !e->isDir()) dw::setNumCell(row, 1, QString::number(e->size));
        row->setData(0, Qt::UserRole, 7);                     // a program's own role, beside the kit's
    }
    QStringList statusVariants() const override { return {QString("%1 mounts").arg(m_doc->disc().mounts().size())}; }
    void showMessage(const QString &t) override { shown << t; }
private:
    memvol::MemDocument *m_doc;
    dw::ui::PaneLayout m_layout;
};

// A window with three pane groups as tabs that the test shows and hides, rows ordered and cut short as a program asks,
// and Delete of the selected rows (folders included), each on its own (step 5i: Acorn Disk Wrangler's window).
class TabWindow : public KitWindow {
public:
    explicit TabWindow(memvol::MemDocument *d) : KitWindow(d, {}, false) {}
    QSet<QString> hidden;                                     // groups whose tab isn't wanted
    QMap<QString, QString> titles;
    QMap<QString, dw::ui::PaneLayout> layouts;
    bool reverse = false;                                     // orderRows: the "two" group's rows backwards
    QString noChildren;                                       // listChildren: a directory left empty
    bool deleteAnswer = true;
    int deleteAsked = 0;
    void build() { setupKit(); refresh(); }
protected:
    QStringList paneGroups() const override { return {"one", "two", "three"}; }
    QString paneTitle(const QString &g) const override { return titles.value(g, g); }
    bool paneShown(const QString &g) const override { return !hidden.contains(g); }
    dw::ui::PaneLayout paneLayout(const QString &g) const override {
        dw::ui::PaneLayout l = layouts.value(g);
        if (l.columns.isEmpty()) l.columns = {{"Name", "", false}};
        return l;
    }
    void orderRows(int mount, const dw::fs::Path &, QVector<dw::fs::Entry> *e) const override {
        if (reverse && document()->disc().mounts()[mount].group == "two") std::reverse(e->begin(), e->end());
    }
    bool listChildren(int, const dw::fs::Path &dir, int) const override { return dir.name() != noChildren; }
    QVector<Item> deleteItems() const override {
        QVector<Item> v;
        const auto rows = selectedRows();
        for (const dw::ui::PaneRow &r : rows) if (!r.root) v << Item(r.mount, r.path);
        return v;
    }
    bool confirmDelete(const QVector<Item> &) override { ++deleteAsked; return deleteAnswer; }
    bool deleteEachOnItsOwn() const override { return true; }
};

// A window whose import questions are answered from a script, and which records its summaries (step 5e).
class ImportWindow : public KitWindow {
public:
    explicit ImportWindow(memvol::MemDocument *d) : KitWindow(d) {}
    using DiscWindow::importItems;
    QList<dw::xfer::Conflict> answers;                        // the next answers to "exists: replace it?"
    QStringList asked;                                        // the names asked about
    dw::ui::ImportHooks hooks;
    int summaries = 0;
    dw::xfer::ImportResult last;
protected:
    dw::ui::ImportHooks importHooks(int) override { return hooks; }
    dw::xfer::Conflict askReplace(int, const dw::fs::Path &t, const dw::fs::Entry &, const dw::TransferItem &) override {
        asked << t.name();
        return answers.isEmpty() ? dw::xfer::Conflict::Cancel : answers.takeFirst();
    }
    void importSummary(const dw::xfer::ImportResult &r) override { ++summaries; last = r; }
};

// A window whose Properties and disc-attribute dialogs are scripted, and which records what Check showed (step 5f).
class PropsWindow : public KitWindow {
public:
    explicit PropsWindow(memvol::MemDocument *d) : KitWindow(d) {}
    bool accept = true;                                       // the Properties dialog's answer
    PropertiesEdit next;                                      // ... and what it changes
    QVector<Item> asked;                                      // the items it was shown
    int dialogs = 0;
    bool volAccept = true;
    VolumeEdit nextVol;
    QStringList volAsked;                                     // "mount:key"
    dw::fs::Report checkAll;
    QVector<dw::fs::Report> checkPer;
    QString checkShown;
protected:
    bool propertiesEditor(const QVector<Item> &items, PropertiesEdit *e) override { ++dialogs; asked = items; *e = next; return accept; }
    bool volumeEditor(int m, const QString &k, VolumeEdit *e) override {
        volAsked << QString("%1:%2").arg(m).arg(k);
        *e = nextVol;
        return volAccept;
    }
    void showCheck(const dw::fs::Report &all, const QVector<dw::fs::Report> &per) override {
        checkAll = all;
        checkPer = per;
        checkShown = checkText(all, per);
        DiscWindow::showCheck(all, per);
    }
};

// A window whose detection is scripted, and which records what the open pipeline asked of it (step 5g).
class OpenWindow : public KitWindow {
public:
    explicit OpenWindow(memvol::MemDocument *d) : KitWindow(d) {}
    dw::fs::Verdict verdict;                                  // what detectImage gives
    bool readable = true;                                     // false: detectImage fails
    bool opens = true;                                        // openDocument's answer
    QStringList calls;                                        // the hooks called, in order
    QString opened;                                           // the description of the reading openDocument was given
    QString located;                                          // what Locate...'s chooser answers
    QList<OpenWindow *> made;                                 // windows createWindow made
    bool closeFailed = true;
    QVector<NotOpened::Button> buttons;                       // the program's buttons on the hand-over message
    QString startedTitle;                                     // ... and its title for the "opened in" message
protected:
    bool detectImage(const QString &, int force, dw::fs::Verdict *v) override {
        calls << QString("detect %1").arg(force);
        *v = verdict;
        return readable;
    }
    bool openDocument(const QString &, const dw::fs::Verdict &, const dw::fs::Candidate *pick, int) override {
        calls << "open";
        opened = pick ? pick->description : QString("(none)");
        return opens;
    }
    void openStopped() override { calls << "stopped"; }
    void afterOpen(const QString &) override { calls << "after"; }
    NotOpened handOverMessage(const QString &path, const dw::fs::Verdict &v, const dw::fs::Candidate &pick) const override {
        NotOpened m = DiscWindow::handOverMessage(path, v, pick);
        m.buttons = buttons;
        m.startedTitle = startedTitle;
        return m;
    }
    QString locateProgram(const dw::fs::OtherApp &) override { return located; }
    DiscWindow *createWindow() override {
        auto *w = new OpenWindow(new memvol::MemDocument(1));
        w->verdict = verdict;
        w->opens = opens;
        made << w;
        return w;
    }
    bool closeFailedWindow() const override { return closeFailed; }
};

// Answers the message boxes that come up, in turn: each answer is a button's text (without &); records each box as
// "title|text|informative|buttons".
class BoxAnswerer : public QObject {
public:
    QStringList answers, seen;
    BoxAnswerer() {
        auto *t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this] {
            auto *b = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!b || answers.isEmpty() || b->property("answered").toBool()) return;
            b->setProperty("answered", true);
            QStringList names;
            QAbstractButton *pick = nullptr;
            const auto buttons = b->buttons();
            for (QAbstractButton *x : buttons) {
                const QString n = x->text().remove('&');
                names << n;
                if (!pick && n == answers.first()) pick = x;
            }
            names.sort();
            seen << b->windowTitle() + "|" + b->text() + "|" + b->informativeText() + "|" + names.join(",");
            answers.removeFirst();
            if (pick) pick->click(); else b->reject();
        });
        t->start(20);
    }
};

static dw::fs::Candidate candidate(const QString &desc, dw::fs::Tier t, const dw::fs::OtherApp &owner = dw::fs::OtherApp()) {
    dw::fs::Candidate c;
    c.fsId = owner.isNull() ? "mem" : "other";
    c.name = owner.isNull() ? "MEM" : "Other";
    c.description = desc;
    c.tier = t;
    c.owner = owner;
    c.probe = owner.isNull() ? "mem" : "other";
    return c;
}

static void openTests() {
#ifdef Q_OS_UNIX
    printf("== window kit: the open pipeline, the hand-over and Locate... (step 5g)\n");
    using dw::fs::Verdict;
    using dw::fs::Tier;
    QCoreApplication::setOrganizationName("diskwranglercore-uitest");
    QCoreApplication::setApplicationName("openpipeline");
    QTemporaryDir tmp;
    const dw::fs::OtherApp other{"no-such-wrangler-xyz", "No Such Wrangler", "No Such Wrangler", "https://example.org/nsw"};
    AppSettings().remove("otherApps/" + other.id);
    AppSettings().remove("handoff/quiet/" + other.id);
    const QString img = tmp.filePath("disc.img"), out = tmp.filePath("out.txt");
    touch(img);
    // the other program: a script that writes what it was given; one under the name the lookup expects, one not
    auto script = [&](const QString &name) {
        const QString p = tmp.filePath(name);
        QFile s(p);
        openOrStop(s, QIODevice::WriteOnly);
        s.write(QString("#!/bin/sh\nprintf '%s\\n' \"$1\" > '%1.part' && mv '%1.part' '%1'\n").arg(out).toUtf8());
        s.close();
        s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        return p;
    };
    const QString prog = script(other.id), wrong = script("fakewrangler");
    const QString notRunnable = tmp.filePath("sub/" + other.id);
    QDir(tmp.path()).mkdir("sub");
    touch(notRunnable);
    auto waitOut = [&] {
        QElapsedTimer t;
        t.start();
        while (!QFile::exists(out) && t.elapsed() < 10000) QThread::msleep(20);
        QFile o(out);
        const QString got = o.open(QIODevice::ReadOnly) ? QString::fromUtf8(o.readAll()).trimmed() : QString();
        QFile::remove(out);
        return got;
    };

    memvol::MemDocument doc(1, img);
    OpenWindow w(&doc);
    const dw::fs::Candidate mine = candidate("a MEM disc", Tier::Certain), mine2 = candidate("a MEM disc, read another way", Tier::Likely),
                            theirs = candidate("a disc of the other program", Tier::Likely, other);
    QString why;

    // the settings: what Locate... stores
    CHECK(!dw::app::isOtherApp(wrong, other, &why) && why.contains("is called no-such-wrangler-xyz"), qPrintable("a file of another name isn't the program: " + why));
    CHECK(!dw::app::isOtherApp(notRunnable, other, &why) && why == "it is not a program that can be run", qPrintable("nor one that can't be run: " + why));
    CHECK(!dw::app::setOtherAppPath(other, wrong, &why) && AppSettings().value("otherApps/" + other.id).toString().isEmpty(), "neither is stored");
    CHECK(dw::app::isOtherApp(prog, other, &why) && dw::app::isOtherApp(tmp.filePath("sub/../" + other.id), other, &why), "the program itself is");

    // Open: detection's verdict, then the program opens the best reading
    dw::ui::DiscWindow::autoAnswer = true;
    w.verdict = dw::fs::decide({mine});
    CHECK(w.openFile(img, 1) && w.calls == QStringList({"detect 1", "open", "after"}) && w.opened == "a MEM disc",
          qPrintable("Open: detect (with force), open the best reading, afterOpen: " + w.calls.join(", ")));
    w.calls.clear();
    w.readable = false;
    CHECK(!w.openFile(img) && w.calls == QStringList({"detect -1"}), "a file detection can't read: nothing else is asked");
    w.readable = true;
    w.calls.clear();
    w.opens = false;
    CHECK(!w.openFile(img) && w.calls == QStringList({"detect -1", "open"}), "a reading the program can't open: false, no afterOpen");
    w.opens = true;
    w.calls.clear();
    w.verdict = dw::fs::decide({});
    CHECK(w.verdict.action == Verdict::None && w.openFile(img) && w.opened == "(none)", "nothing recognised it: the program is asked with no reading");

    // Ask: two readings from two probes equally likely
    dw::fs::Candidate a = mine2, b = mine2;
    b.description = "a MEM disc, the rival";
    b.probe = "mem2";
    w.verdict = dw::fs::decide({a, b});
    w.calls.clear();
    CHECK(w.verdict.action == Verdict::Ask && w.openFile(img) && w.opened == "a MEM disc, read another way",
          "Ask under autoAnswer: the first reading");
    dw::ui::DiscWindow::autoAnswer = false;
    {
        BoxAnswerer ans;
        ans.answers = QStringList({"Cancel"});
        w.calls.clear();
        CHECK(!w.openFile(img) && w.calls == QStringList({"detect -1", "stopped"}) && ans.seen.size() == 1
                  && ans.seen[0].startsWith("Which kind of disc?|disc.img could be either of these"),
              qPrintable("Ask, cancelled: openStopped, nothing opened: " + ans.seen.join(" / ")));
        ans.answers = QStringList({"Open as MEM"});
        // both buttons say "Open as MEM": the first is the best reading
        CHECK(w.openFile(img) && w.opened == "a MEM disc, read another way", "Ask, answered: that reading is opened");
    }

    // Handoff: the other program owns it
    w.verdict = dw::fs::decide({theirs});
    CHECK(w.verdict.action == Verdict::Handoff, "a disc another program owns: hand-over");
    dw::ui::DiscWindow::autoAnswer = true;
    w.calls.clear();
    CHECK(!w.openFile(img) && w.calls == QStringList({"detect -1", "stopped"}) && !QFile::exists(out),
          "under autoAnswer: not started, nothing shown, the window put back");
    dw::ui::DiscWindow::autoAnswer = false;
    {
        BoxAnswerer ans;
        ans.answers = QStringList({"OK"});
        CHECK(!w.openFile(img) && ans.seen.size() == 1, "not found: one message");
        CHECK(ans.seen.value(0) == "Open|disc.img: a disc of the other program|<a href=\"https://example.org/nsw\">Get No Such Wrangler</a>|Locate...,OK",
              qPrintable("... the program's words, the link to get it, and Locate... (deliberate change 7): " + ans.seen.value(0)));
        CHECK(AppSettings().value("otherApps/" + other.id).toString().isEmpty() && !QFile::exists(out), "OK: nothing stored, nothing started");

        // the program's own button
        bool ran = false;
        w.buttons = {{"Choose a format...", [&ran] { ran = true; }}};
        ans.answers = QStringList({"Choose a format..."});
        w.openFile(img);
        CHECK(ran && ans.seen.value(1).endsWith("|Choose a format...,Locate...,OK"), qPrintable("a program's button is on it and runs: " + ans.seen.value(1)));
        w.buttons.clear();

        // Locate..., a file that isn't the program: said so, nothing stored
        w.located = wrong;
        ans.answers = QStringList({"Locate...", "OK"});
        CHECK(!w.openFile(img) && ans.seen.size() == 4 && ans.seen[3].startsWith("Locate No Such Wrangler|" + wrong + " is not No Such Wrangler: its program file is called"),
              qPrintable("Locate..., the wrong file: " + ans.seen.value(3)));
        CHECK(AppSettings().value("otherApps/" + other.id).toString().isEmpty() && !QFile::exists(out), "... not stored, not started");

        // Locate..., cancelled
        w.located.clear();
        ans.answers = QStringList({"Locate..."});
        w.openFile(img);
        CHECK(ans.answers.isEmpty() && AppSettings().value("otherApps/" + other.id).toString().isEmpty(), "Locate..., the chooser cancelled: nothing stored");

        // Locate..., the program: stored, started with the image, and said so
        w.located = prog;
        ans.answers = QStringList({"Locate...", "OK"});
        const int before = ans.seen.size();
        CHECK(!w.openFile(img), "Locate...: still not opened here");
        CHECK(AppSettings().value("otherApps/" + other.id).toString() == prog, "the program is stored as otherApps/<id>");
        CHECK(waitOut() == img, "it is started with the image");
        CHECK(ans.seen.size() == before + 2 && ans.seen.last().startsWith("Opened in No Such Wrangler|This is an Other disc, so it has been opened in No Such Wrangler.|disc.img: "),
              qPrintable("... and the window says so: " + ans.seen.value(ans.seen.size() - 1)));

        // found now: started straight away, the message titled as the program says
        w.startedTitle = "A disc of theirs";
        ans.answers = QStringList({"OK"});
        CHECK(!w.openFile(img) && waitOut() == img && ans.seen.last().startsWith("A disc of theirs|This is an Other disc, so it has been opened in No Such Wrangler.|"),
              qPrintable("found: started at once, the message titled by the program (startedTitle): " + ans.seen.last()));
        w.startedTitle.clear();

        // ... and with "Don't show this again", no message at all
        AppSettings().setValue("handoff/quiet/" + other.id, true);
        ans.answers.clear();
        const int seen = ans.seen.size();
        w.calls.clear();
        CHECK(!w.openFile(img) && waitOut() == img && ans.seen.size() == seen && w.calls == QStringList({"detect -1", "stopped"}),
              "the next time: started, no message (\"Don't show this again\")");

        // a stored path that no longer works is ignored, and Locate... is offered again
        QFile::remove(prog);
        CHECK(dw::app::findOtherApp(other).isEmpty(), "a stored program that has gone is ignored");
        ans.answers = QStringList({"OK"});
        w.openFile(img);
        CHECK(ans.seen.last().endsWith("|Locate...,OK"), "... so Locate... is offered again");
        script(other.id);

        // the program was handed the image by the other one: found, so no Locate...
        qputenv(dw::app::HandoffVariable, img.toUtf8());
        ans.answers = QStringList({"OK"});
        w.openFile(img);
        CHECK(ans.seen.last().endsWith("|OK") && !ans.seen.last().contains("Locate") && !QFile::exists(out),
              qPrintable("handed back: not started again, and no Locate... (it was found): " + ans.seen.last()));
        qunsetenv(dw::app::HandoffVariable);

        // handOff's own message (a program that gives its title and text) has Locate... too
        AppSettings().remove("otherApps/" + other.id);
        QFile::remove(tmp.filePath(other.id));
        ans.answers = QStringList({"OK"});
        CHECK(!dw::ui::handOff(&w, theirs, img, "A disc of theirs", "Open it with No Such Wrangler.")
                  && ans.seen.last() == "A disc of theirs|Open it with No Such Wrangler.|<a href=\"https://example.org/nsw\">Get No Such Wrangler</a>|Locate...,OK",
              qPrintable("handOff's own message: " + ans.seen.last()));
    }

    // a new window: Open... in an empty window opens there; else in a new one, closed again if it fails
    dw::ui::DiscWindow::autoAnswer = true;
    w.verdict = dw::fs::decide({mine});
    doc.closed = true;
    CHECK(w.openInWindow(img) == &w && w.made.isEmpty(), "no image open: Open... opens in this window");
    doc.closed = false;
    dw::ui::DiscWindow *nw = w.openInWindow(img);
    CHECK(nw && nw != &w && w.made.size() == 1 && nw == w.made[0], "an image open: in a new window");
    w.opens = false;
    w.made.clear();
    CHECK(!w.openInWindow(img) && w.made.size() == 1 && !w.made[0]->isVisible(), "a new window that couldn't open it is closed");
    w.closeFailed = false;
    w.made.clear();
    CHECK(!w.openInWindow(img) && w.made.size() == 1, "... unless the program keeps it");
    dw::ui::DiscWindow::autoAnswer = false;
    AppSettings().remove("otherApps/" + other.id);
    AppSettings().remove("handoff/quiet/" + other.id);
#endif
}

static QStringList rowTexts(QTreeWidget *t) {
    QStringList out;
    QList<QPair<QTreeWidgetItem *, int>> q;
    for (int i = 0; i < t->topLevelItemCount(); ++i) q << qMakePair(t->topLevelItem(i), 0);
    while (!q.isEmpty()) {
        auto p = q.takeFirst();
        out << QString(p.second * 2, ' ') + p.first->text(0);
        for (int i = p.first->childCount() - 1; i >= 0; --i) q.prepend(qMakePair(p.first->child(i), p.second + 1));
    }
    return out;
}

static void kitTests() {
    using dw::fs::Path;
    using Item = dw::ui::DiscWindow::Item;
    dw::ui::DiscWindow::autoAnswer = true;
    QString err;

    printf("== window kit: one mount (rows, roles, columns)\n");
    {
        memvol::MemDocument doc(1, "/tmp/kit.img");
        auto *v = doc.vol(0);
        v->write(Path(), "a.txt", "aaa", {}, QDateTime(), false, &err);
        v->mkdir(Path(), "dir", &err);
        v->write(Path({"dir"}), "b.txt", "bbbb", {}, QDateTime(), false, &err);
        v->write(Path(), "c.txt", "c", {{"locked", true}}, QDateTime(), false, &err);
        doc.markClean();
        KitWindow w(&doc);
        dw::ui::VolumePane *p = w.pane();
        CHECK(p && w.centralWidget() == p && w.panes().size() == 1, "one group: one pane, the central widget");
        CHECK(p->columnCount() == 2 && p->headerItem()->text(1) == QString("Size") + dw::NumPad, "columns from the program's layout");
        const QStringList rows = rowTexts(p);
        CHECK(rows == QStringList({"MEM", "  a.txt", "  c.txt", "  dir", "    b.txt"}), qPrintable("rows in the volume's order, the root titled by the mount: " + rows.join("|")));
        QTreeWidgetItem *b = p->findRow(0, Path({"dir", "b.txt"}));
        const dw::ui::PaneRow r = dw::ui::VolumePane::rowOf(b);
        CHECK(b && r.mount == 0 && r.path == Path({"dir", "b.txt"}) && r.isFile() && b->data(0, Qt::UserRole).toInt() == 7,
              "a row carries (mount, Path, kind) and the program's own role");
        CHECK(b && b->text(1) == QString("4") + dw::NumPad, "decorateRow writes the cells");
        CHECK(p->findRow(0, Path({"dir"}))->isExpanded() && p->topLevelItem(0)->isExpanded(), "ExpandAll: every row with something under it opens");
        CHECK(w.windowTitle() == "kit.img - Kit Test" && w.shown.isEmpty(), qPrintable("title: " + w.windowTitle()));
        CHECK(w.action(dw::ui::DiscWindow::Act::Save) && !w.action(dw::ui::DiscWindow::Act::View), "only the actions the program names are made");

        // selection
        p->findRow(0, Path({"dir"}))->setSelected(true);
        p->findRow(0, Path({"a.txt"}))->setSelected(true);
        QVector<Item> sel = w.selectedFiles();
        CHECK(sel.size() == 2 && sel.contains(Item(0, Path({"a.txt"}))) && sel.contains(Item(0, Path({"dir", "b.txt"}))),
              "the selection as (mount, Path): a folder stands for the files under it");
        CHECK(w.action(dw::ui::DiscWindow::Act::Delete)->isEnabled() && !w.action(dw::ui::DiscWindow::Act::Rename)->isEnabled(),
              "Delete enabled with files selected; Rename only for one file");

        // expansion and selection kept across a refresh
        p->findRow(0, Path({"dir"}))->setExpanded(false);
        v->mkdir(Path(), "new", &err);
        v->write(Path({"new"}), "n.txt", "n", {}, QDateTime(), false, &err);
        w.refresh();
        CHECK(!p->findRow(0, Path({"dir"}))->isExpanded() && p->findRow(0, Path({"new"}))->isExpanded(),
              "a folder closed stays closed; a new one opens");
        CHECK(p->findRow(0, Path({"dir"}))->isSelected() && p->findRow(0, Path({"a.txt"}))->isSelected(), "the selection is kept");

        // Delete: one transaction; a refusal half way puts everything back
        p->clearSelection();
        doc.markClean();
        w.refresh();
        CHECK(!doc.dirty(), "nothing changed yet (the disc as made)");
        CHECK(!w.deleteFiles({Item(0, Path({"a.txt"})), Item(0, Path({"c.txt"}))}, &err) && err.contains("locked"),
              qPrintable("deleting a.txt and the locked c.txt fails: " + err));
        dw::fs::Entry e;
        CHECK(v->stat(Path({"a.txt"}), &e, &err) && !doc.dirty(), "a.txt is back, nothing is staged");
        p->findRow(0, Path({"a.txt"}))->setSelected(true);
        p->findRow(0, Path({"dir"}))->setSelected(true);
        w.deleteSelected();
        CHECK(!p->findRow(0, Path({"a.txt"})) && !p->findRow(0, Path({"dir", "b.txt"})) && p->findRow(0, Path({"c.txt"})),
              "Delete removes the selected files, and the rows go");
        CHECK(doc.dirty() && w.windowTitle() == "kit.img * - Kit Test", "the document is changed: the title says so");
        p->findRow(0, Path({"c.txt"}))->setSelected(true);
        w.deleteSelected();
        CHECK(p->findRow(0, Path({"c.txt"})) && !w.shown.isEmpty() && w.shown.last().startsWith("Delete: Nothing was deleted: "),
              qPrintable("a refused delete: the program's text, the file stays: " + w.shown.value(w.shown.size() - 1)));

        // Save
        CHECK(w.save() && doc.saves() == 1 && !doc.dirty() && w.shown.last() == "Saved kit.img" && w.windowTitle() == "kit.img - Kit Test",
              "Save: the document saves, the window says so");
        doc.vol(0)->write(Path(), "z.txt", "z", {}, QDateTime(), false, &err);
        doc.readOnly = "a test";
        w.refresh();
        CHECK(!w.save() && doc.saves() == 1 && w.shown.last() == "Save: The disc is read-only: a test", "a read-only disc isn't saved");
        CHECK(!w.action(dw::ui::DiscWindow::Act::Save)->isEnabled() && !w.deleteFiles({Item(0, Path({"z.txt"}))}, &err) && err == "read-only: a test",
              "read-only: Save off, Delete refused");
        doc.readOnly.clear();
    }

    printf("== window kit: never narrower than its menus or its pane (core v1.10.0)\n");
    {
        memvol::MemDocument doc(1, "/tmp/kit-menus.img");
        KitWindow w(&doc);
        dw::ui::VolumePane *p = w.pane();
        for (const char *m : {"&File", "&Edit", "&View", "&Disc", "&Tools", "&Window", "&Help", "A long menu name", "Another long one"})
            w.menuBar()->addMenu(m);
        w.show();
        QApplication::processEvents();
        QApplication::processEvents();
        const int bar = w.menuBar()->sizeHint().width();
        CHECK(bar > p->minimumWidth() && w.minimumWidth() == bar, "menus wider than the pane: the window's minimum is the menu bar's width");
        const int height = w.minimumHeight();
        p->setMinimumWidth(bar + 100);
        QApplication::processEvents();
        QApplication::processEvents();
        CHECK(w.minimumWidth() >= bar + 100 && w.minimumHeight() == height, "a pane wider than the menus: the pane's; the height is the layout's");
        dw::setupTreeColumns(p, {{"Name", "", false}, {"Size", "100000", true}});
        QApplication::processEvents();
        QApplication::processEvents();
        CHECK(w.minimumWidth() == bar, "and back to the menus'");
    }

    printf("== window kit: two mounts in one group; Extract\n");
    {
        memvol::MemDocument doc(2, "/tmp/two.img");
        doc.vol(0)->write(Path(), "zero.txt", "side zero\n", {}, QDateTime(), false, &err);
        doc.vol(1)->mkdir(Path(), "d", &err);
        doc.vol(1)->write(Path({"d"}), "one.bin", QByteArray("\x01\x02\x03", 3), {{"locked", true}}, QDateTime(), false, &err);
        dw::ui::PaneLayout l;
        l.expand = dw::ui::PaneLayout::ExpandRoots;
        l.reselectFolders = false;
        l.columns = {{"Name", "", false}};
        KitWindow w(&doc, l);
        dw::ui::VolumePane *p = w.pane();
        CHECK(p->topLevelItemCount() == 2 && p->topLevelItem(0)->text(0) == "part 0" && p->topLevelItem(1)->text(0) == "part 1",
              "two mounts in one group: two root rows in one pane");
        CHECK(p->topLevelItem(1)->isExpanded() && !p->findRow(1, Path({"d"}))->isExpanded(), "ExpandRoots: only the roots open at first");
        p->findRow(1, Path({"d"}))->setSelected(true);
        p->findRow(0, Path({"zero.txt"}))->setSelected(true);
        QVector<Item> sel = w.selectedFiles();
        CHECK(sel.size() == 2 && sel.contains(Item(1, Path({"d", "one.bin"}))) && sel.contains(Item(0, Path({"zero.txt"}))),
              "the selection spans both roots");
        QTemporaryDir td;
        int n = 0;
        QStringList errors;
        QJsonArray j;
        CHECK(w.extractTo(sel, td.path(), &n, &errors, &j, &err) && n == 2 && errors.isEmpty(), "Extract writes them");
        QFile a(td.path() + "/zero.txt"), b(td.path() + "/one.bin");
        CHECK(a.open(QIODevice::ReadOnly) && a.readAll() == "side zero\n" && b.open(QIODevice::ReadOnly) && b.readAll() == QByteArray("\x01\x02\x03", 3),
              "the files hold the bytes read from each volume");
        bool locked = false;
        for (const QJsonValue &x : j)
            if (x.toObject().value("name").toString() == "one.bin")
                locked = x.toObject().value("attributes").toObject().value("mem").toObject().value("locked").toBool();
        const QByteArray doc2 = dw::xfer::makeJson(j, td.path(), "two.img", "mem", "Kit Test");
        QVector<dw::TransferItem> back;
        CHECK(j.size() == 2 && locked && dw::xfer::readJson(doc2, &back, &err) && back.size() == 2,
              qPrintable("the retro-files items carry each file's attributes, and the document reads back: " + err));
        // a file that can't be read is left out and named, in a folder too; a copy still takes all or nothing
        doc.vol(0)->write(Path(), "torn.txt", "x", {}, QDateTime(), false, &err);
        doc.vol(0)->damaged = QStringList{"torn.txt"};
        doc.vol(1)->write(Path({"d"}), "torn.bin", "x", {}, QDateTime(), false, &err);
        doc.vol(1)->damaged = QStringList{"d/torn.bin"};
        QTemporaryDir td2;
        errors.clear();
        const QVector<Item> four = {Item(0, Path({"zero.txt"})), Item(0, Path({"torn.txt"})), Item(1, Path({"d"}))};
        CHECK(w.extractTo(four, td2.path(), &n, &errors, &j, &err) && n == 2 && errors.size() == 2 &&
                  errors.join(' ').contains("torn.txt: a sector is lost") &&
                  errors.join(' ').contains("torn.bin: a sector is lost"),
              qPrintable("Extract goes past files it can't read and names them: " + errors.join("; ")));
        CHECK(QFileInfo::exists(td2.path() + "/zero.txt") && QFileInfo::exists(td2.path() + "/d/one.bin") &&
                  !QFileInfo::exists(td2.path() + "/torn.txt") && !QFileInfo::exists(td2.path() + "/d/torn.bin"),
              "the others are written");
        QVector<dw::TransferItem> carried;
        CHECK(!w.exportItems(four, &carried, &err) && err.contains("a sector is lost"),
              qPrintable("a copy stops at the first: " + err));
        doc.vol(0)->remove(Path({"torn.txt"}), &err);
        doc.vol(1)->remove(Path({"d", "torn.bin"}), &err);
        w.refresh();
        CHECK(!p->findRow(1, Path({"d"}))->isSelected() && p->findRow(0, Path({"zero.txt"}))->isSelected(),
              "reselectFolders off: a refresh keeps the files selected, not the folders");
    }

    printf("== window kit: tabs that come and go, rows as the program wants them, Delete one by one (step 5i)\n");
    {
        memvol::MemDocument doc(3, "/tmp/tabs.img");
        doc.disc().mounts()[0].group = "one";
        doc.disc().mounts()[1].group = "two";
        doc.disc().mounts()[2].group = "three";
        doc.vol(0)->write(Path(), "a.txt", "a", {}, QDateTime(), false, &err);
        doc.vol(0)->mkdir(Path(), "d", &err);
        doc.vol(0)->write(Path({"d"}), "in.txt", "in", {}, QDateTime(), false, &err);
        for (const char *n : {"x", "y", "z"}) doc.vol(1)->write(Path(), n, n, {}, QDateTime(), false, &err);
        doc.vol(1)->write(Path(), "w", "w", {{"locked", true}}, QDateTime(), false, &err);
        doc.vol(2)->mkdir(Path(), "deep", &err);
        doc.vol(2)->write(Path({"deep"}), "hidden.txt", "h", {}, QDateTime(), false, &err);
        TabWindow w(&doc);
        w.hidden = {"two"};
        dw::ui::PaneLayout once;                                // rebuilt from nothing at every refresh
        once.expand = dw::ui::PaneLayout::ExpandRoots;
        once.keepSelection = false;
        once.rootsAlwaysOpen = true;
        w.layouts["one"] = once;
        dw::ui::PaneLayout keep;
        keep.keepCurrent = true;
        w.layouts["two"] = keep;
        w.titles["two"] = "Two (read-only)";
        w.noChildren = "deep";
        w.build();
        QTabWidget *t = w.tabWidget();
        auto tabTexts = [t] { QStringList l; for (int i = 0; t && i < t->count(); ++i) l << t->tabText(i); return l; };
        CHECK(t && w.centralWidget() == t && tabTexts() == QStringList({"one", "three"}), qPrintable("a group not wanted has no tab: " + tabTexts().join("|")));
        CHECK(w.pane("two") && t->indexOf(w.pane("two")) < 0 && w.pane("two")->topLevelItemCount() == 1, "its pane is still there, with its rows");
        w.hidden.clear();
        w.refresh();
        CHECK(tabTexts() == QStringList({"one", "Two (read-only)", "three"}) && t->widget(1) == w.pane("two"),
              qPrintable("wanted again: back in its place, with the program's text: " + tabTexts().join("|")));
        w.titles["two"] = "Two";
        w.hidden = {"one"};
        t->setCurrentWidget(w.pane("one"));
        w.refresh();
        CHECK(tabTexts() == QStringList({"Two", "three"}) && w.currentPane() != w.pane("one"), "the text follows the program; a tab goes");
        w.hidden.clear();
        w.refresh();
        CHECK(tabTexts() == QStringList({"one", "Two", "three"}), "and comes back first");

        dw::ui::VolumePane *one = w.pane("one");
        CHECK(one->topLevelItem(0)->isExpanded() && !one->findRow(0, Path({"d"}))->isExpanded(), "ExpandRoots");
        one->findRow(0, Path({"a.txt"}))->setSelected(true);
        one->setCurrentItem(one->findRow(0, Path({"a.txt"})));
        one->topLevelItem(0)->setExpanded(false);
        w.refresh();
        CHECK(one->selectedItems().isEmpty() && !one->currentItem() && one->topLevelItem(0)->isExpanded(),
              "keepSelection off: nothing selected or current after a refresh; rootsAlwaysOpen: the root opens again");

        dw::ui::VolumePane *two = w.pane("two");
        CHECK(rowTexts(two) == QStringList({"part 1", "  w", "  x", "  y", "  z"}), qPrintable("the volume's order: " + rowTexts(two).join("|")));
        w.reverse = true;
        two->setCurrentItem(two->findRow(1, Path({"y"})));
        two->findRow(1, Path({"x"}))->setSelected(true);
        w.refresh();
        CHECK(rowTexts(two) == QStringList({"part 1", "  z", "  y", "  x", "  w"}), qPrintable("orderRows: " + rowTexts(two).join("|")));
        CHECK(two->currentItem() == two->findRow(1, Path({"y"})) && two->findRow(1, Path({"x"}))->isSelected(),
              "keepCurrent: the current row is current again, the selection kept");
        dw::ui::VolumePane *three = w.pane("three");
        CHECK(three->findRow(2, Path({"deep"})) && three->findRow(2, Path({"deep"}))->childCount() == 0, "listChildren false: the directory has no rows under it");

        QVector<dw::TransferItem> out;
        CHECK(w.exportItems({Item(0, Path({"d"}))}, &out, &err) && out.size() == 1 && out[0].isDir && out[0].name == "d" &&
                  out[0].kids.size() == 1 && out[0].kids[0].name == "in.txt" && out[0].kids[0].data == "in",
              "exportItems: a folder is an item with what is in it");
        doc.vol(0)->labels["d/in.txt"] = "SAME";
        w.refresh();
        CHECK(w.pane("one")->findRow(0, Path({"d", "in.txt"})) && w.pane("one")->findRow(0, Path({"d", "in.txt"}))->text(0) == "SAME",
              "a labelled entry's row shows its label, and is found by its name");
        CHECK(w.exportItems({Item(0, Path({"d", "in.txt"}))}, &out, &err) && out.size() == 1 && out[0].name == "SAME" &&
                  out[0].hostName == "in.txt" && out[0].data == "in",
              "exportItems: a labelled entry goes as its label, with its own name for the host");
        doc.vol(0)->labels.clear();
        w.refresh();

        t->setCurrentWidget(two);
        two->clearSelection();
        for (const char *n : {"w", "x", "z"}) two->findRow(1, Path({n}))->setSelected(true);
        w.deleteAnswer = false;
        w.deleteSelected();
        CHECK(w.deleteAsked == 1 && two->findRow(1, Path({"x"})), "confirmDelete says no: nothing deleted");
        w.deleteAnswer = true;
        w.shown.clear();
        w.deleteSelected();
        CHECK(!two->findRow(1, Path({"x"})) && !two->findRow(1, Path({"z"})) && two->findRow(1, Path({"w"})) && two->findRow(1, Path({"y"})),
              "deleteEachOnItsOwn: the files that can go go, the locked one stays");
        CHECK(w.shown.size() == 1 && w.shown[0] == "Delete: w: w is locked", qPrintable("the failure listed after: " + w.shown.join("|")));
        t->setCurrentWidget(one);
        one->findRow(0, Path({"d"}))->setSelected(true);
        w.deleteSelected();
        dw::fs::Entry e;
        CHECK(!doc.vol(0)->stat(Path({"d"}), &e, &err) && !doc.vol(0)->stat(Path({"d", "in.txt"}), &e, &err), "a folder deleted with what is in it");
    }

    printf("== import session: the conflict question, Continue, Cancel, hooks (step 5e)\n");
    {
        using dw::xfer::Conflict;
        auto file = [](const QString &n, const QByteArray &d) { dw::TransferItem t; t.name = n; t.data = d; return t; };
        memvol::MemDocument doc(1, "/tmp/imp.img");
        auto *v = doc.vol(0);
        for (const char *n : {"a", "b", "c", "d"}) v->write(Path(), n, "old", {}, QDateTime(), false, &err);
        v->write(Path(), "l", "old", {{"locked", true}}, QDateTime(), false, &err);
        doc.markClean();
        ImportWindow w(&doc);
        dw::ui::DiscWindow::autoAnswer = false;               // the scripted answers below are the questions' answers
        QByteArray got;

        // Replace, Skip; then Replace all: asked once more, the rest replaced without asking
        w.answers = {Conflict::Replace, Conflict::Skip, Conflict::ReplaceAll};
        auto r = w.importItems(0, Path(), {file("a", "A1"), file("b", "B1"), file("new1", "N"), file("c", "C1"), file("d", "D1")});
        CHECK(w.asked == QStringList({"a", "b", "c"}) && r.added == 1 && r.replaced == 3 && r.skipped == 1 && r.errors.isEmpty(),
              qPrintable("Replace, Skip, Replace all: asked for a, b and c only: " + w.asked.join(",")));
        CHECK(v->read(Path({"a"}), &got, &err) && got == "A1" && v->read(Path({"b"}), &got, &err) && got == "old" &&
              v->read(Path({"d"}), &got, &err) && got == "D1", "a and d replaced, b kept");
        CHECK(w.summaries == 1 && w.pane()->findRow(0, Path({"new1"})), "the window refreshed, then gave its summary");

        // Skip all
        w.asked.clear();
        w.answers = {Conflict::SkipAll};
        r = w.importItems(0, Path(), {file("a", "A2"), file("b", "B2"), file("new2", "N")});
        CHECK(w.asked == QStringList({"a"}) && r.skipped == 2 && r.added == 1 && v->read(Path({"a"}), &got, &err) && got == "A1",
              "Skip all: asked once, both skipped, the new file added");

        // Cancel half way: what was done is kept
        w.asked.clear();
        w.answers = {Conflict::Cancel};
        r = w.importItems(0, Path(), {file("new3", "N"), file("a", "A3"), file("new4", "N")});
        dw::fs::Entry e;
        CHECK(r.cancelled && r.added == 1 && v->stat(Path({"new3"}), &e, &err) && !v->stat(Path({"new4"}), &e, &err) &&
              v->read(Path({"a"}), &got, &err) && got == "A1", "Cancel: new3 (before it) kept, a and new4 not done");

        // a locked file is replaced on a Replace answer (unlocked first)
        w.asked.clear();
        w.answers = {Conflict::Replace};
        r = w.importItems(0, Path(), {file("l", "L1")});
        CHECK(r.replaced == 1 && v->read(Path({"l"}), &got, &err) && got == "L1", "a locked file is replaced on a Replace answer");

        // an error in the middle: recorded with its source, the rest imported, and nothing of the failed file left
        // (MemVolume takes the file before finding it doesn't fit: the per-file transaction puts that back)
        w.asked.clear();
        r = w.importItems(0, Path(), {file("x1", "1"), file("big", QByteArray(70000, 'z')), file("x2", "2")}, {"/h/x1", "/h/big", "/h/x2"});
        CHECK(r.added == 2 && r.errors.size() == 1 && r.errors[0].from == "/h/big" && r.errors[0].why == "the volume is full" &&
              r.errors[0].message == "/big: the volume is full", qPrintable("one error, with its source and its reason: " + (r.errors.isEmpty() ? QString() : r.errors[0].message)));
        CHECK(!v->stat(Path({"big"}), &e, &err) && v->stat(Path({"x2"}), &e, &err), "the file that failed left nothing; the next one was imported");

        // the read-only check, and the program's read errors first
        doc.readOnly = "a test";
        dw::xfer::ImportError re;
        re.kind = dw::xfer::ImportError::Failed;
        re.message = re.why = "h.txt: can't be read";
        r = w.importItems(0, Path(), {file("y", "y")}, {}, {re});
        CHECK(r.added == 0 && r.errors.size() == 2 && r.errors[0].message == "h.txt: can't be read" &&
              r.errors[1].message == "The disc is read-only: a test" && !v->stat(Path({"y"}), &e, &err), "read-only: nothing written, said after the read errors");
        doc.readOnly.clear();

        // the program's hooks: prepare, beforeRun, placement, attributes, a folder's files into a directory with a prefix
        w.hooks.prepare = [](QVector<dw::TransferItem> *items) { for (auto &t : *items) t.name = t.name.toLower(); };
        int before = 0;
        w.hooks.beforeRun = [&before](const QVector<dw::TransferItem> &items) { ++before; return items.size() != 3; };
        r = w.importItems(0, Path(), {file("P", "p"), file("Q", "q"), file("R", "r")});
        CHECK(before == 1 && r.cancelled && r.added == 0 && !v->stat(Path({"p"}), &e, &err), "beforeRun false: cancelled, nothing written");
        w.hooks.place = [](const dw::TransferItem &t, const Path &target) {
            dw::fs::Placement p;
            p.dir = target.isRoot() ? Path({"in"}) : target;
            p.name = "f_" + t.name;
            return p;
        };
        w.hooks.attrs = [](const dw::TransferItem &t, const dw::fs::Entry *replacing) {
            return dw::fs::AttrValues{{"locked", t.name == "keep" ? replacing && replacing->attrs.value("locked").toBool() : true}};
        };
        r = w.importItems(0, Path(), {file("P", "p"), file("Q", "q")});
        CHECK(r.added == 2 && v->read(Path({"in", "f_p"}), &got, &err) && got == "p" && v->stat(Path({"in", "f_q"}), &e, &err) &&
              e.attrs.value("locked").toBool(), "prepare, then the program's placement (dir made) and attributes");
        w.hooks = dw::ui::ImportHooks();
        w.hooks.options.renameRepeats = false;
        w.asked.clear();
        w.answers = {Conflict::Replace};
        r = w.importItems(0, Path(), {file("twice", "1"), file("twice", "2")});
        CHECK(w.asked == QStringList({"twice"}) && r.added == 1 && r.replaced == 1 && v->read(Path({"twice"}), &got, &err) && got == "2",
              "renameRepeats off: a name made twice in a run is a file that exists, so it is asked about");
        w.hooks = dw::ui::ImportHooks();
        w.asked.clear();
        w.answers = {Conflict::Skip};
        r = w.importItems(0, Path(), {file("TWICE", "3")});
        CHECK(w.asked == QStringList({"TWICE"}) && r.skipped == 1, "the volume's case rule: TWICE is the file twice (asked about)");
        w.hooks.options.exactNames = true;
        w.asked.clear();
        r = w.importItems(0, Path(), {file("TWICE", "3")});
        CHECK(w.asked.isEmpty() && r.added == 1 && v->read(Path({"TWICE"}), &got, &err) && got == "3",
              "exactNames: only the same name is the same file (TWICE added beside twice)");
        w.hooks = dw::ui::ImportHooks();
        r = w.importItems(0, Path(), {file("again", "1"), file("again", "2")});
        CHECK(r.added == 2 && r.renamed.size() == 1 && v->stat(Path({"again~1"}), &e, &err), "the default: the second is renamed");

        // autoAnswer: the first, "go ahead" answer (Replace) without asking
        dw::ui::DiscWindow::autoAnswer = true;
        w.asked.clear();
        r = w.importItems(0, Path(), {file("a", "A9")});
        CHECK(w.asked.isEmpty() && r.replaced == 1 && v->read(Path({"a"}), &got, &err) && got == "A9", "autoAnswer: replaced without asking");

        // the session alone, without a window: no conflict callback, so the options decide (as on the command line)
        dw::ui::ImportHooks h;
        h.options.skip = true;
        dw::ui::ImportSession s(&doc.disc(), 0, h);
        r = s.run({file("a", "A10"), file("solo", "s")}, {}, Path());
        CHECK(r.skipped == 1 && r.added == 1 && v->read(Path({"a"}), &got, &err) && got == "A9", "a session without a question: the options decide");
    }

    printf("== window kit: Properties, disc attributes and Check as hooks (step 5f)\n");
    {
        using Change = dw::ui::DiscWindow::PropertyChange;
        memvol::MemDocument doc(2, "/tmp/props.img");
        auto *v = doc.vol(0);
        v->write(Path(), "a", "A", {}, QDateTime(), false, &err);
        v->write(Path(), "b", "B", {}, QDateTime(), false, &err);
        v->write(Path(), "c", "C", {{"locked", true}}, QDateTime(), false, &err);
        v->mkdir(Path(), "dir", &err);
        v->write(Path({"dir"}), "d", "D", {}, QDateTime(), false, &err);
        doc.vol(1)->write(Path(), "e", "E", {}, QDateTime(), false, &err);
        doc.markClean();
        PropsWindow w(&doc);
        dw::ui::VolumePane *p = w.pane();
        dw::fs::Entry e;
        QByteArray got;

        // the items: the selection's files (a folder stands for those under it), across both mounts
        p->findRow(0, Path({"dir"}))->setSelected(true);
        p->findRow(0, Path({"a"}))->setSelected(true);
        p->findRow(1, Path({"e"}))->setSelected(true);
        w.accept = false;
        w.editProperties();
        CHECK(w.dialogs == 1 && w.asked.size() == 3 && w.asked.contains(Item(0, Path({"dir", "d"}))) && w.asked.contains(Item(0, Path({"a"})))
                  && w.asked.contains(Item(1, Path({"e"}))),
              "the dialog is shown the selected files, a folder standing for its files, from both mounts");
        CHECK(!doc.dirty(), "cancelled: nothing changes");

        // several files, one transaction: attributes, a rename, a move to another folder, a file on the other mount
        w.accept = true;
        Change c1; c1.item = Item(0, Path({"a"})); c1.attrs = {{"locked", true}};
        Change c2; c2.item = Item(0, Path({"b"})); c2.to = Path({"b2"});
        Change c3; c3.item = Item(0, Path({"dir", "d"})); c3.to = Path({"d"});
        Change c4; c4.item = Item(1, Path({"e"})); c4.attrs = {{"locked", true}}; c4.to = Path({"e"});   // `to` the same: no rename
        w.next.changes = {c1, c2, c3, c4};
        w.editProperties();
        CHECK(v->stat(Path({"a"}), &e, &err) && e.attrs.value("locked").toBool() && v->stat(Path({"b2"}), &e, &err)
                  && !v->stat(Path({"b"}), &e, &err) && v->read(Path({"d"}), &got, &err) && got == "D"
                  && doc.vol(1)->stat(Path({"e"}), &e, &err) && e.attrs.value("locked").toBool(),
              "the changes are made: attributes set, renamed, moved out of the folder, on both mounts");
        CHECK(doc.dirty() && p->findRow(0, Path({"b2"})) && !p->findRow(0, Path({"b"})) && p->findRow(0, Path({"d"})),
              "the document is changed and the rows are refreshed");

        // a change refused half way: everything is put back, the program's words
        doc.markClean();
        w.shown.clear();
        Change r1; r1.item = Item(0, Path({"b2"})); r1.attrs = {{"locked", true}};
        Change r2; r2.item = Item(0, Path({"c"})); r2.to = Path({"c2"});                // c is locked: the rename is refused
        w.next.changes = {r1, r2};
        w.editProperties();
        CHECK(v->stat(Path({"b2"}), &e, &err) && !e.attrs.value("locked").toBool() && v->stat(Path({"c"}), &e, &err) && !doc.dirty(),
              "a refused change: the attribute set before it is put back, nothing is staged");
        CHECK(!w.shown.isEmpty() && w.shown.last() == "Properties: Nothing was changed: c is locked",
              qPrintable("... and the window says so: " + w.shown.value(w.shown.size() - 1)));

        // each on its own: the one that fails is listed, the rest kept
        w.shown.clear();
        w.next.eachOnItsOwn = true;
        w.editProperties();
        CHECK(v->stat(Path({"b2"}), &e, &err) && e.attrs.value("locked").toBool() && v->stat(Path({"c"}), &e, &err) && doc.dirty(),
              "eachOnItsOwn: the change that works is kept");
        CHECK(!w.shown.isEmpty() && w.shown.last() == "Properties: c: c is locked", qPrintable("... the one refused is listed: " + w.shown.value(w.shown.size() - 1)));
        w.next = dw::ui::DiscWindow::PropertiesEdit();

        // nothing to change: nothing written
        doc.markClean();
        Change n1; n1.item = Item(0, Path({"a"}));
        CHECK(w.applyProperties({n1}, &err) && !doc.dirty(), "a change with no attributes and nowhere to go writes nothing");

        // read-only
        doc.readOnly = "a test";
        w.refresh();
        CHECK(!w.applyProperties({c1}, &err) && err == "read-only: a test", "read-only: Properties refused");
        CHECK(!w.applyVolumeAttrs(0, {{"title", "X"}}, &err) && err == "read-only: a test", "read-only: a disc attribute refused");
        doc.readOnly.clear();
        w.refresh();

        // a disc attribute: the program's dialog, the kit's change
        doc.markClean();
        w.shown.clear();
        w.nextVol.values = {{"title", "HELLO"}};
        w.nextVol.title = "Disc title";
        w.editVolume(1, "title");
        CHECK(w.volAsked == QStringList({"1:title"}) && doc.vol(1)->title() == "HELLO" && doc.vol(0)->title().isEmpty() && doc.dirty(),
              "editVolume: the dialog is asked for that mount and key; the value set on that mount only");
        doc.markClean();
        w.nextVol.values = {{"title", "MUCH TOO LONG"}};
        w.editVolume(1, "title");
        CHECK(doc.vol(1)->title() == "HELLO" && !doc.dirty() && !w.shown.isEmpty() && w.shown.last() == "Disc title: a title has at most 10 characters",
              qPrintable("refused: unchanged, the message titled by the program: " + w.shown.value(w.shown.size() - 1)));
        w.volAccept = false;
        w.nextVol.values = {{"title", "NO"}};
        w.editVolume(1, "title");
        CHECK(doc.vol(1)->title() == "HELLO" && !doc.dirty(), "cancelled: nothing changes");

        // Check: Disc::validateAll, with each mount's report
        w.shown.clear();
        w.checkDisc();
        CHECK(w.checkAll.ok() && w.checkPer.size() == 2 && w.shown.last() == "Check disc: No problems found.",
              qPrintable("a clean disc: " + w.shown.value(w.shown.size() - 1)));
        doc.vol(1)->write(Path(), "bad1", "x", {}, QDateTime(), false, &err);
        v->write(Path(), "warn1", "x", {}, QDateTime(), false, &err);
        w.checkDisc();
        CHECK(!w.checkAll.ok() && w.checkAll.errors == QStringList({"part 1: bad1: bad"}) && w.checkAll.warnings == QStringList({"part 0: warn1: odd"}),
              "the whole report: each line with its mount's label");
        CHECK(w.checkPer.size() == 2 && w.checkPer[0].errors.isEmpty() && w.checkPer[0].warnings == QStringList({"warn1: odd"})
                  && w.checkPer[1].errors == QStringList({"bad1: bad"}),
              "each mount's own report, as its check() gave it");
        CHECK(w.checkShown == "Errors:\npart 1: bad1: bad\nWarnings:\npart 0: warn1: odd" && w.shown.last() == "Check disc: Errors:",
              qPrintable("the default text: " + QString(w.checkShown).replace('\n', '|')));
        QVector<dw::fs::Report> per;
        const dw::fs::Report all = doc.disc().validateAll(&per);
        CHECK(per.size() == 2 && all.errors.size() == 1 && doc.disc().validateAll().errors == all.errors,
              "Disc::validateAll gives the same with or without the reports per mount");
    }
    dw::ui::DiscWindow::autoAnswer = false;
}

// Step 6c: a pane whose drop rules the test sets, and a window with one; what each drop signal gave.
class RulesPane : public dw::ui::VolumePane {
public:
    DropRules rules;
    using VolumePane::acceptable;
protected:
    DropRules dropRules() const override { return rules; }
};
class DropWindow : public KitWindow {
public:
    explicit DropWindow(memvol::MemDocument *d) : KitWindow(d, {}, false) {
        setupKit();
        rp()->setDragSource(id(), 3);
        rp()->setAcceptDrops(true);
        connect(rp(), &dw::ui::VolumePane::internalDrop, this, [this](const QByteArray &p, QTreeWidgetItem *) { got << "items:" + QString(p); });
        connect(rp(), &dw::ui::VolumePane::retroFilesDropped, this, [this](const QByteArray &j, QTreeWidgetItem *) { got << "json:" + QString(j); });
        refresh();
    }
    RulesPane *rp() const { return static_cast<RulesPane *>(pane()); }
    QStringList got;                                           // the drop signals, and droppedOnDisc's paths
    using DiscWindow::hostFilesDropped;
protected:
    dw::ui::VolumePane *createPane(const QString &) override { return new RulesPane; }
    void droppedOnDisc(dw::ui::VolumePane *, QTreeWidgetItem *, const QStringList &paths) override { got << "disc:" + paths.join(","); }
};
// A window the kit makes with makeWindow (a default constructor), for New window and createWindow.
class MadeWindow : public KitWindow {
public:
    MadeWindow() : KitWindow(new memvol::MemDocument(1)) { ++count; }
    static int count;
protected:
    DiscWindow *createWindow() override { return makeWindow<MadeWindow>(); }
};
int MadeWindow::count = 0;
// Files dropped on a window that opens them: which were opened here and which in new windows.
class OpensWindow : public KitWindow {
public:
    explicit OpensWindow(memvol::MemDocument *d) : KitWindow(d) {}
    QStringList opened;                                        // "<window>:<file>", in order
    QList<OpensWindow *> made;
    QString fails;                                             // a file that doesn't open
    bool closeFailed = true;
    using DiscWindow::hostFilesDropped;
    using DiscWindow::openFile;
protected:
    bool detectImage(const QString &p, int, dw::fs::Verdict *v) override {
        *v = dw::fs::Verdict();                                // nothing recognised: openDocument with no reading
        return QFileInfo(p).fileName() != fails;
    }
    bool openDocument(const QString &p, const dw::fs::Verdict &, const dw::fs::Candidate *, int) override {
        opened << QString("%1:%2").arg(m_root ? "new" : "this").arg(QFileInfo(p).fileName());
        static_cast<memvol::MemDocument *>(document())->closed = false;
        return true;
    }
    bool dropSkipsFile(const QString &p) const override { return DiscWindow::dropSkipsFile(p) || p.endsWith(".skip"); }
    DiscWindow *createWindow() override {
        auto *d = new memvol::MemDocument(1);
        d->closed = true;
        auto *w = new OpensWindow(d);
        w->m_root = m_root ? m_root : this;
        w->fails = fails;
        w->m_log = m_log ? m_log : &opened;
        w->show();
        made << w;
        return w;
    }
    bool closeFailedWindow() const override { return closeFailed; }
    void afterOpen(const QString &) override { if (m_log) *m_log << opened; opened.clear(); }
public:
    OpensWindow *m_root = nullptr;
    QStringList *m_log = nullptr;
};

static QMimeData *mimeWith(const QMap<QString, QByteArray> &formats, const QList<QUrl> &urls = {}) {
    auto *m = new QMimeData;
    for (auto it = formats.begin(); it != formats.end(); ++it) m->setData(it.key(), it.value());
    if (!urls.isEmpty()) m->setUrls(urls);
    return m;
}
static bool sendDrop(QTreeWidget *t, QMimeData *m) {
    const QPoint pt(5, 5);
    QDragEnterEvent en(pt, Qt::CopyAction, m, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(t->viewport(), &en);
    QDropEvent ev(QPointF(pt), Qt::CopyAction, m, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(t->viewport(), &ev);
    return en.isAccepted();
}

// A drag from the computer as Qt's own window gets it, which finds the widget under the pointer itself: in at the first
// point, over the others, let go at the last. Whether it could be let go there.
static bool dragOver(QWidget *w, QMimeData *m, const QList<QPoint> &points) {
    const auto mods = Qt::NoModifier;
    QDragEnterEvent en(points.first(), Qt::CopyAction, m, Qt::LeftButton, mods);
    QApplication::sendEvent(w->windowHandle(), &en);
    bool taken = false;
    for (const QPoint &p : points) {
        QDragMoveEvent mv(p, Qt::CopyAction, m, Qt::LeftButton, mods);
        QApplication::sendEvent(w->windowHandle(), &mv);
        taken = mv.isAccepted();
    }
    if (taken) {
        QDropEvent ev(QPointF(points.last()), Qt::CopyAction, m, Qt::LeftButton, mods);
        QApplication::sendEvent(w->windowHandle(), &ev);
    } else {
        QDragLeaveEvent lv;
        QApplication::sendEvent(w->windowHandle(), &lv);
    }
    delete m;
    QCoreApplication::processEvents();
    return taken;
}

static void dropOnBarsTests() {
    printf("== window kit: files dropped on the menu bar or the button bar open in windows of their own\n");
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    for (const char *n : {"a.img", "b.img", "x.skip"}) { QFile f(dir + "/" + n); openOrStop(f, QIODevice::WriteOnly); f.write("x"); }
    auto url = [&](const char *n) { return QUrl::fromLocalFile(dir + "/" + n); };
    memvol::MemDocument doc(1);                    // a disc is open
    QStringList log;
    OpensWindow w(&doc);
    w.m_log = &log;
    w.menuBar()->setNativeMenuBar(false);
    w.menuBar()->addMenu("File")->addAction("Open");
    auto *tb = w.addToolBar("Buttons");
    auto *button = new QPushButton("Save");
    tb->addWidget(button);
    w.statusBar()->showMessage("status");
    w.pane()->setAcceptDrops(true);
    w.resize(600, 400);
    w.show();
    QCoreApplication::processEvents();
    auto mid = [&](QWidget *x) { return x->mapTo(&w, x->rect().center()); };
    const QPoint menu = mid(w.menuBar()), bar = mid(button), list = mid(w.pane()), status = mid(w.statusBar());

    CHECK(dragOver(&w, mimeWith({}, {url("a.img")}), {menu}) && log == QStringList({"new:a.img"}), "the menu bar: a new window");
    log.clear();
    CHECK(dragOver(&w, mimeWith({}, {url("x.skip"), url("a.img"), url("b.img")}), {bar}) &&
              log == QStringList({"new:a.img", "new:b.img"}), "a button of the button bar: a new window each, skipped files left");
    log.clear();
    CHECK(dragOver(&w, mimeWith({}, {url("a.img")}), {status, list, menu}) && log == QStringList({"new:a.img"}),
          "in over the status bar and the list, let go on the menu bar");
    log.clear();
    CHECK(!dragOver(&w, mimeWith({}, {url("a.img")}), {menu, status}) && log.isEmpty(), "the status bar takes nothing");
    dragOver(&w, mimeWith({}, {url("a.img")}), {menu, list});
    CHECK(log.isEmpty(), "in over the menu bar, let go on the list: the list's drop, nothing opened");
    CHECK(!dragOver(&w, mimeWith({}, {QUrl::fromLocalFile(dir)}), {menu}), "a folder: not taken");
    CHECK(!dragOver(&w, mimeWith({{dw::xfer::RetroFilesMime, "{}"}}, {url("a.img")}), {menu}) &&
              !dragOver(&w, mimeWith({{DW_MIME_SOURCE, "1:2:3"}}, {url("a.img")}), {menu}) && log.isEmpty(),
          "files dragged out of a disc: not taken");
    doc.closed = true;
    CHECK(dragOver(&w, mimeWith({}, {url("a.img"), url("b.img")}), {menu}) && log == QStringList({"this:a.img", "new:b.img"}),
          "no disc open: the first opens here");
    for (OpensWindow *x : std::as_const(w.made)) delete x;
}

static void sixcTests() {
    using dw::fs::Path;
    using DW = dw::ui::DiscWindow;
    printf("== window kit: Copy and Paste's clipboard (step 6c)\n");
    {
        QTemporaryDir tmp;
        dw::TransferItem f, d, k1, k2;
        f.name = "ONE"; f.data = "one";
        k1.name = "K1"; k1.data = "k1"; k2.name = "K2"; k2.data = "k2";
        d.name = "DIR"; d.isDir = true; d.kids = {k1, k2};
        dw::DragSpec spec;
        spec.policy = std::make_shared<dw::xfer::HostPolicy>();
        spec.filesystem = "mem"; spec.generator = "Kit Test"; spec.imageName = "kit.img";
        spec.tempPrefix = tmp.path() + "/kit-drag-";
        CHECK(DW::publishCopy({f, d}, spec) == 3, "publishCopy counts the files, those in folders too");
        const QMimeData *cm = QApplication::clipboard()->mimeData();
        CHECK(cm && cm->hasFormat(DW_MIME_CLIP) && cm->hasFormat(dw::xfer::RetroFilesMime) && cm->hasUrls() &&
                  cm->hasFormat("x-special/gnome-copied-files") && DW::clipboardUsable(),
              "the clipboard: this program's token, the retro-files JSON, the files, GNOME's list");
        QStringList took;
        DW::PasteTo to;
        to.copied = [&](const QVector<dw::TransferItem> &v) { took << "copied"; for (const auto &x : v) took << x.name + QString::number(x.kids.size()); };
        to.retroFiles = [&](const QByteArray &) { took << "json"; };
        to.paths = [&](const QStringList &p) { took << "paths"; for (const QString &x : p) took << QFileInfo(x).fileName(); };
        CHECK(DW::pasteClipboard(to) && took == QStringList({"copied", "ONE0", "DIR2"}), qPrintable("this program's copy, nothing written: " + took.join(",")));
        CHECK(QDir(tmp.path()).entryList({"kit-drag-*"}, QDir::Dirs).isEmpty(), "no drag folder made for a paste here");
        took.clear();
        QApplication::clipboard()->setMimeData(mimeWith({{DW_MIME_CLIP, "1:1"}, {dw::xfer::RetroFilesMime, "{}"}}));
        CHECK(DW::clipboardUsable() && DW::pasteClipboard(to) && took == QStringList({"json"}), "another process's token: the retro-files JSON");
        took.clear();
        QApplication::clipboard()->setMimeData(mimeWith({}, {QUrl::fromLocalFile("/tmp/a.txt"), QUrl("http://example.com/b")}));
        CHECK(DW::pasteClipboard(to) && took == QStringList({"paths", "a.txt"}), "a file manager's files (local ones only)");
        took.clear();
        QApplication::clipboard()->setMimeData(mimeWith({{"x-special/gnome-copied-files", "copy\nfile:///tmp/g1\nfile:///tmp/g2"}}));
        CHECK(DW::clipboardUsable() && DW::pasteClipboard(to) && took == QStringList({"paths", "g1", "g2"}), "GNOME's list (its first line is copy or cut)");
        took.clear();
        QApplication::clipboard()->setText("just text");
        CHECK(!DW::clipboardUsable() && !DW::pasteClipboard(to) && took.isEmpty(), "plain text: nothing to paste");
        QApplication::clipboard()->clear();
    }

    printf("== window kit: drops sorted by the pane (step 6c)\n");
    {
        memvol::MemDocument doc(1, "/tmp/drops.img");
        DropWindow w(&doc), other(&doc);
        RulesPane *t = w.rp();
        const QByteArray mine = t->sourceTag(), theirs = other.rp()->sourceTag();
        CHECK(mine == QByteArray::number(qint64(QCoreApplication::applicationPid())) + ":" + QByteArray::number(w.id()) + ":3",
              "a pane's tag: pid:window:pane");
        const QByteArray json = "{\"format\":\"retro-files\"}";
        const QList<QUrl> files = {QUrl::fromLocalFile("/tmp/f1"), QUrl::fromLocalFile("/tmp/f2")};
        auto drop = [&](QMimeData *m) { w.got.clear(); const bool ok = sendDrop(t, m); delete m; return ok; };
        CHECK(drop(mimeWith({{DW_MIME_ITEMS, "payload"}, {DW_MIME_SOURCE, theirs}, {dw::xfer::RetroFilesMime, json}}, files)) &&
                  w.got == QStringList({"items:payload"}), "items from another window of this process: internalDrop, nothing else");
        CHECK(!drop(mimeWith({{DW_MIME_ITEMS, "payload"}, {DW_MIME_SOURCE, mine}}, files)) && w.got.isEmpty(), "not back onto the pane they came from");
        t->rules.fromItself = true;
        CHECK(drop(mimeWith({{DW_MIME_ITEMS, "payload"}, {DW_MIME_SOURCE, mine}})) && w.got == QStringList({"items:payload"}), "... unless the pane takes them (fromItself)");
        t->rules = {};
        QByteArray stranger = theirs;
        stranger.prepend("9");                                  // another process
        CHECK(drop(mimeWith({{DW_MIME_ITEMS, "payload"}, {DW_MIME_SOURCE, stranger}, {dw::xfer::RetroFilesMime, json}}, files)) &&
                  w.got == QStringList({"json:" + QString(json)}), "another process's items: its retro-files JSON");
        QByteArray gone = QByteArray::number(qint64(QCoreApplication::applicationPid())) + ":12345:0";
        CHECK(!dw::ui::VolumePane::fromThisProcess(mimeWith({{DW_MIME_ITEMS, "x"}, {DW_MIME_SOURCE, gone}})), "a window that isn't open: not ours");
        CHECK(drop(mimeWith({}, files)) && w.got == QStringList({"disc:/tmp/f1,/tmp/f2"}), "local files: pathsDropped, then droppedOnDisc (a disc is open)");
        t->rules.filesNotJson = true;
        CHECK(drop(mimeWith({{dw::xfer::RetroFilesMime, json}}, files)) && w.got == QStringList({"disc:/tmp/f1,/tmp/f2"}), "filesNotJson: the files, not the JSON");
        t->rules = {};
        t->rules.take = false;
        CHECK(!drop(mimeWith({{dw::xfer::RetroFilesMime, json}}, files)) && w.got.isEmpty(), "take false: nothing");
        t->rules = {};
        t->rules.filesOnly = true;
        CHECK(!drop(mimeWith({{dw::xfer::RetroFilesMime, json}})) && w.got.isEmpty(), "filesOnly: not JSON alone");
        CHECK(drop(mimeWith({{dw::xfer::RetroFilesMime, json}}, files)) && w.got == QStringList({"json:" + QString(json)}),
              "filesOnly takes a drop with files; the drop is still sorted as usual");
        CHECK(!t->acceptable(mimeWith({{"text/plain", "x"}})), "anything else: not taken");
    }

    printf("== window kit: files dropped on a window that opens them; a new window (step 6c)\n");
    {
        QTemporaryDir tmp;
        const QString dir = tmp.path();
        for (const char *n : {"a.img", "b.img", "c.img", "x.skip", "bad.img"}) { QFile f(dir + "/" + n); openOrStop(f, QIODevice::WriteOnly); f.write("x"); }
        QDir().mkpath(dir + "/folder");
        memvol::MemDocument doc(1);
        doc.closed = true;
        QStringList log;
        OpensWindow w(&doc);
        w.m_log = &log;
        w.fails = "bad.img";
        w.hostFilesDropped(w.pane(), nullptr, {dir + "/folder", dir + "/a.img", dir + "/x.skip", dir + "/b.img", dir + "/bad.img", dir + "/c.img"});
        CHECK(log.isEmpty(), "queued: nothing opens inside the drop handler");
        QCoreApplication::processEvents();
        CHECK(log == QStringList({"this:a.img", "new:b.img", "new:c.img"}), qPrintable("the first here, the rest in new windows; folders and skipped files left: " + log.join(",")));
        CHECK(w.made.size() == 3 && !w.made[1]->isVisible() && w.made[0]->isVisible() && w.made[2]->isVisible(),
              "a new window whose disc didn't open is closed again (closeFailedWindow)");
        for (OpensWindow *x : std::as_const(w.made)) delete x;
        // a window with a disc: droppedOnDisc (the default does nothing)
        memvol::MemDocument open1(1);
        DropWindow dw(&open1);
        dw.hostFilesDropped(dw.pane(), nullptr, {dir + "/a.img"});
        CHECK(dw.got == QStringList({"disc:" + dir + "/a.img"}), "a disc open: droppedOnDisc");
        // makeWindow and New window
        auto *m = DW::makeWindow<MadeWindow>();
        CHECK(MadeWindow::count == 1 && m->isVisible() && m->testAttribute(Qt::WA_DeleteOnClose), "makeWindow: shown, deleted when closed");
        m->newWindow();
        CHECK(MadeWindow::count == 2, "New window: createWindow");
        const auto windows = DW::all();
        for (DW *x : windows) if (dynamic_cast<MadeWindow *>(x)) x->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        CHECK(std::none_of(DW::all().begin(), DW::all().end(), [](DW *x) { return dynamic_cast<MadeWindow *>(x) != nullptr; }), "and closed, they are deleted");
    }
}

// Last: it changes the application's names.
// ------------------------------------------------------------------------------------------------ the disc map

// A PC 720K FAT disc in a raw image made in memory (its own tracks: 80 cylinders, 2 heads, 9 sectors of 512).
class FatDocument : public dw::app::Document {
public:
    // big: a 20 MB FAT16 disc (40960 sectors of 512, in tracks of 32), too many sectors to draw one by one; mixed: a
    // second mount after it, a MemVolume (no undelete) on a container of its own, as ADFS beside a DOS partition
    explicit FatDocument(bool big = false, bool mixed = false) {
        dw::device::RawLayout l;
        l.seclen = 512; l.sectrk = big ? 32 : 9; l.cyls = big ? 1280 : 80; l.heads = big ? 1 : 2; l.firstId = 1;
        m_c.createBlank(dw::device::Kind::Raw, l, QString());
        m_lin = dw::device::Linear(&m_c);
        QByteArray boot(512 * (big ? 113 : 14), 0);
        const unsigned char small[] = {0xEB, 0x3C, 0x90, 'M', 'S', 'D', 'O', 'S', '5', '.', '0', 0x00, 0x02, 2, 1, 0, 2, 112, 0,
                                       0xA0, 0x05, 0xF9, 3, 0, 9, 0, 2, 0};
        const unsigned char large[] = {0xEB, 0x3C, 0x90, 'M', 'S', 'D', 'O', 'S', '5', '.', '0', 0x00, 0x02, 4, 1, 0, 2, 0x00, 0x02,
                                       0x00, 0xA0, 0xF8, 40, 0, 32, 0, 1, 0};
        boot.replace(0, 28, QByteArray(reinterpret_cast<const char *>(big ? large : small), 28));
        boot[510] = char(0x55); boot[511] = char(0xAA);
        const auto fats = big ? QVector<int>{1, 41} : QVector<int>{1, 4};
        for (int fat : fats) {
            boot[fat * 512] = char(big ? 0xF8 : 0xF9);
            for (int k = 1; k < (big ? 4 : 3); ++k) boot[fat * 512 + k] = char(0xFF);
        }
        QString err;
        m_lin.write(0, boot, &err);
        m_fat = std::make_shared<dw::fat::Volume>();
        m_fat->attach(&m_lin, 0, big ? 40960 * 512 : 737280, &err);
        m_disc.setContainer(&m_c);
        m_disc.addMount({"DOS", std::make_shared<dw::fat::FsVolume>(m_fat)});
        if (mixed) {
            dw::device::RawLayout ml;
            ml.seclen = 256; ml.sectrk = 16; ml.cyls = 16; ml.heads = 1;
            m_c2.createBlank(dw::device::Kind::Raw, ml, QString());
            auto mv = std::make_shared<memvol::MemVolume>(&m_c2, 0, 65536);
            mv->format(&err);
            m_disc.addMount({"MEM", mv});
        }
    }
    dw::fs::Disc &disc() override { return m_disc; }
    const dw::fs::Disc &disc() const override { return m_disc; }
    bool isOpen() const override { return true; }
    QString path() const override { return "/nowhere/fat.img"; }
    bool save(bool, QString *) override { m_c.discardPending(); return true; }
    bool saveAs(const QString &, dw::device::Kind, QString *) override { return true; }
    QString readOnlyWhy(int) const override { return readOnly; }
    QString readOnly;
private:
    dw::device::Container m_c, m_c2;
    dw::device::Linear m_lin;
    std::shared_ptr<dw::fat::Volume> m_fat;
    dw::fs::Disc m_disc;
};

class MapWindow : public dw::ui::DiscWindow {
public:
    explicit MapWindow(dw::app::Document *d) : m_doc(d) { setupKit(); refresh(); }
    dw::app::Document *document() const override { return m_doc; }
    dw::app::AppInfo appInfo() const override { dw::app::AppInfo a; a.name = "Map Test"; return a; }
    QStringList shown;
protected:
    ActionSpec actionSpec(Act a) const override {
        switch (a) {
        case Act::DiscMap: return {"Disc &map...", {}, QString(), QString()};
        case Act::ClearUnused: return {"&Clear unused space...", {}, QString(), QString()};
        case Act::ShowDeleted: return {"Show &deleted files", {}, QString(), QString()};
        case Act::Undelete: return {"&Undelete...", {}, QString(), QString()};
        case Act::Extract: return {"E&xtract to folder...", {}, QString(), QString()};
        default: return {};
        }
    }
    dw::ui::PaneLayout paneLayout(const QString &) const override { dw::ui::PaneLayout l; l.columns = {{"Name", "", false}}; return l; }
    void showMessage(const QString &t) override { shown << t; }
    void message(const QString &title, const QString &text, bool) override { shown << title + ": " + text; }
private:
    dw::app::Document *m_doc;
};

#define CHECKQ(cond, msg) CHECK(cond, qPrintable(QString(msg)))

static void discMapTests() {
    using namespace dw;
    FatDocument doc;
    MapWindow w(&doc);
    QString err;
    fs::Volume *v = doc.disc().volume(0);
    CHECKQ(doc.disc().transact([&](QString *e) {
              return v->write(fs::Path(), "GONE.TXT", QByteArray(2000, 'g'), {}, QDateTime(), false, e) &&
                     v->write(fs::Path(), "KEEP.TXT", QByteArray(3000, 'k'), {}, QDateTime(), false, e) &&
                     v->remove(fs::Path({"GONE.TXT"}), e);
          }, &err), "two files written, one deleted: " + err);
    w.refresh();
    CHECKQ(w.action(ui::DiscWindow::Act::DiscMap)->isEnabled() && w.action(ui::DiscWindow::Act::ClearUnused)->isEnabled(), "both actions enabled");
    CHECKQ(!w.discMapWindow(), "no map until asked for");
    w.action(ui::DiscWindow::Act::DiscMap)->trigger();
    ui::DiscMapWindow *m = w.discMapWindow();
    CHECKQ(m && m->isVisible() && m->windowTitle() == "Disc map - fat.img", "Disc map opens its window: " + (m ? m->windowTitle() : QString()));
    if (!m) return;
    CHECKQ(m->map().cells.size() == 1440 && !m->map().synthetic && m->map().tracks.size() == 160 && m->grid()->rows() == 160,
          "1440 sectors in the raw file's own 160 tracks");
    int deleted = 0, keepOwner = -1;
    for (const fs::UsageCell &c : m->map().cells) if (c.use == fs::Use::Deleted) ++deleted;
    for (int o = 0; o < m->map().owners.size(); ++o) if (m->map().owners[o].path == fs::Path({"KEEP.TXT"})) keepOwner = o;
    CHECKQ(deleted == 4 && keepOwner >= 0, QString("GONE.TXT's 2 clusters shown deleted (%1 sectors), KEEP.TXT owns some").arg(deleted));
    int keepCell = -1;
    for (int i = 0; i < m->map().cells.size() && keepCell < 0; ++i) if (m->map().cells[i].owner == keepOwner) keepCell = i;
    const QString tip = m->grid()->describe(keepCell);
    CHECKQ(tip.startsWith("Cylinder 1, side 0, sector ID 1 (512 bytes)") && tip.contains("/KEEP.TXT, its sector 1") && tip.contains("File"), "a cell's tooltip: " + tip);

    // a sector shown beside the grid: what it is, and its bytes
    CHECKQ(m->hexText().isEmpty() && m->detailText().startsWith("Click a sector"), "nothing shown until a sector is clicked");
    {
        const QRect r = m->grid()->rectOf(keepCell);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(r.center()), m->grid()->mapToGlobal(QPointF(r.center())), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
#else
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(r.center()), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
#endif
        QApplication::sendEvent(m->grid(), &press);
    }
    CHECKQ(m->grid()->current() == keepCell, "a click shows the sector");
    const QString det = m->detailText();
    CHECKQ(det.contains("cylinder 1, side 0, sector ID 1") && det.contains("512 bytes") && det.contains("sector 18 of 1440 on the disc, 1 of 9")
               && det.contains("/KEEP.TXT") && det.contains("its sector 1 of 6") && det.contains("\nSector\n18"),
           "its details: " + det);
    CHECKQ(m->hexText().startsWith("0000  6B 6B 6B 6B 6B 6B 6B 6B  6B 6B") && m->hexText().contains("kkkkkkkkkkkkkkkk")
               && m->hexText().split('\n').size() == 32, "its bytes in hex: " + m->hexText().left(80));
    auto key = [&](int k) { QKeyEvent e(QEvent::KeyPress, k, Qt::NoModifier); QApplication::sendEvent(m->grid(), &e); };
    key(Qt::Key_Right);
    CHECKQ(m->grid()->current() == keepCell + 1 && m->detailText().contains("sector ID 2"), "the right arrow: the next sector");
    key(Qt::Key_Up);
    CHECKQ(m->grid()->current() == keepCell + 1 - 9 && m->detailText().contains("cylinder 0, side 1, sector ID 2"), "the up arrow: the track before");
    m->showCell(0);
    CHECKQ(m->detailText().contains("System") || m->detailText().contains("system"), "the boot sector: " + m->detailText());
    CHECKQ(m->hexText().startsWith("0000  EB 3C 90 4D 53 44 4F 53") && m->hexText().contains(".<.MSDOS5.0"), "its bytes: " + m->hexText().left(80));
    m->showCell(keepCell);

    // the selection both ways
    ui::VolumePane *pane = w.pane();
    QTreeWidgetItem *row = pane->findRow(0, fs::Path({"KEEP.TXT"}));
    CHECKQ(row, "KEEP.TXT has a row");
    if (row) { pane->setCurrentItem(row); row->setSelected(true); }
    CHECKQ(m->grid()->highlight() == QSet<int>{keepOwner}, "selecting KEEP.TXT picks its cells out on the map");
    pane->clearSelection();
    CHECKQ(m->grid()->highlight().isEmpty(), "and nothing when nothing is selected");
    emit m->grid()->ownerClicked(keepOwner);
    CHECKQ(w.selectedFiles().size() == 1 && w.selectedFiles().at(0).path == fs::Path({"KEEP.TXT"}), "a click on its cell selects KEEP.TXT in the window");

    // clearing
    const device::Container::Snapshot staged = doc.disc().container()->snapshot();
    ui::WipeDialog dlg(&w, &doc.disc(), [&](int mt, QString *why) { *why = w.readOnlyReason(mt); return why->isEmpty(); });
    const QString what = dlg.findChildren<QLabel *>().constLast()->text();
    CHECKQ(what.contains("sector(s) will be filled with E5.") && what.contains("1 deleted entry will be erased."), "the dialog says what it will change: " + what);
    CHECKQ(doc.disc().container()->snapshot() == staged, "the dialog's dry run leaves the staging as it was");
    const bool before = ui::DiscWindow::autoAnswer;
    ui::DiscWindow::autoAnswer = true;
    w.action(ui::DiscWindow::Act::ClearUnused)->trigger();
    CHECKQ(!w.shown.isEmpty() && w.shown.last().startsWith("Cleared unused space: ") && w.shown.last().endsWith("filled with E5, 1 deleted entry erased"),
          "Clear unused space: " + w.shown.value(w.shown.size() - 1));
    deleted = 0;
    for (const fs::UsageCell &c : m->map().cells) if (c.use == fs::Use::Deleted || c.use == fs::Use::FreeData) ++deleted;
    CHECKQ(doc.dirty() && deleted == 0, "the disc is changed, and the map shows it at once: no deleted file, no old data");
    CHECKQ(m->grid()->current() == keepCell && m->hexText().startsWith("0000  6B 6B"), "the sector shown stays shown, read again");
    ui::WipeDialog again(&w, &doc.disc(), [&](int mt, QString *why) { *why = w.readOnlyReason(mt); return why->isEmpty(); });
    CHECKQ(again.findChildren<QLabel *>().constLast()->text().startsWith("Nothing to change"), "a second time: nothing to change");
    again.findChild<QLineEdit *>()->setText("0");
    emit again.findChild<QLineEdit *>()->editingFinished();
    CHECKQ(again.options().fill == 0 && again.findChildren<QLabel *>().constLast()->text().contains("will be filled with 00."), "another byte: 00");
    ui::DiscWindow::autoAnswer = before;

    doc.readOnly = "test reason";
    w.updateUi();
    CHECKQ(w.action(ui::DiscWindow::Act::DiscMap)->isEnabled() && !w.action(ui::DiscWindow::Act::ClearUnused)->isEnabled(),
          "read-only: the map is there, clearing isn't");
    doc.readOnly.clear();

    memvol::MemDocument mem;
    MapWindow mw(&mem);
    CHECKQ(!mw.action(ui::DiscWindow::Act::DiscMap)->isEnabled(), "a disc with no volume that has a map: no Disc map");
    m->close();
    QApplication::processEvents();

    // a hard disc: the strip, and the list of its runs under it
    {
        FatDocument hd(true);
        MapWindow hw(&hd);
        fs::Volume *hv = hd.disc().volume(0);
        CHECKQ(hd.disc().transact([&](QString *e) {
                   return hv->write(fs::Path(), "ONE.BIN", QByteArray(9000, '1'), {}, QDateTime(), false, e) &&
                          hv->write(fs::Path(), "TWO.BIN", QByteArray(5000, '2'), {}, QDateTime(), false, e) &&
                          hv->write(fs::Path(), "THREE.BIN", QByteArray(7000, '3'), {}, QDateTime(), false, e) &&
                          hv->remove(fs::Path({"TWO.BIN"}), e);
               }, &err), "a 20 MB FAT16 disc, three files, one deleted: " + err);
        hw.refresh();
        hw.action(ui::DiscWindow::Act::DiscMap)->trigger();
        ui::DiscMapWindow *hm = hw.discMapWindow();
        CHECKQ(hm && hm->map().cells.size() == 40960 && hm->runsList()->isVisibleTo(hm), "40960 sectors: the runs listed");
        if (hm) {
            const QVector<fs::UsageRun> &runs = hm->runs();
            int next = 0, two = -1, three = -1;
            bool joined = true;
            for (int r = 0; r < runs.size(); ++r) {
                joined = joined && runs[r].first == next && (r == 0 || runs[r].use != runs[r - 1].use || runs[r].owner != runs[r - 1].owner);
                next = runs[r].first + runs[r].count;
                if (runs[r].use == fs::Use::Deleted) two = r;
                if (runs[r].owner >= 0 && hm->map().owners[runs[r].owner].path == fs::Path({"THREE.BIN"})) three = r;
            }
            CHECKQ(joined && next == 40960 && hm->runsList()->topLevelItemCount() == runs.size() && two >= 0 && three >= 0 &&
                       runs[two].count == 12 && runs[three].count == 16,
                   QString("%1 runs, end to end: ?WO.BIN's 12 deleted sectors, THREE.BIN's 16").arg(runs.size()));
            QTreeWidgetItem *runRow = hm->runsList()->topLevelItem(three);
            CHECKQ(runRow && runRow->text(1) == "16" && runRow->text(2) == "file" && runRow->text(4) == "/THREE.BIN", "its row: " + (runRow ? runRow->text(0) + " " + runRow->text(4) : QString()));
            hm->runsList()->setCurrentItem(runRow);
            CHECKQ(hm->grid()->current() == runs[three].first && hm->detailText().contains("/THREE.BIN") && hm->hexText().startsWith("0000  33 33"),
                   "a row clicked: its first sector shown");
            hm->showCell(runs[two].first + 5);
            CHECKQ(hm->runsList()->currentItem() == hm->runsList()->topLevelItem(two) && hm->runsList()->currentItem()->text(4).contains("WO.BIN (deleted)"),
                   "a sector shown: its run's row selected");
            CHECKQ(hm->map().runOf(runs, -1) == -1 && hm->map().runOf(runs, 40959) == runs.size() - 1 && hm->map().runOf(runs, 40960) == -1, "runOf at the ends");
            hm->close();
        }
        QApplication::processEvents();
    }

    // a disc too big to draw a cell a sector: runs, as many to a row as the width takes
    fs::UsageMap big;
    fs::UsageTrack t;
    t.first = 0;
    for (int i = 0; i < 40000; ++i) { t.ids << i; t.sizes << 256; big.cells << fs::UsageCell(); }
    big.tracks << t;
    big.cells[5].use = fs::Use::File;
    ui::DiscMapGrid g;
    g.setMap(&big, {"HD"}, {nullptr});
    g.show();
    g.resize(700, 400);
    QApplication::processEvents();
    const int perRow = g.stripWidth();
    CHECKQ(perRow >= 16 && perRow <= 700 / 14 && perRow > 640 / 14 - 8 && g.rows() == (20000 + perRow - 1) / perRow && g.describe(4).startsWith("Sectors 4 to 5") &&
               g.describe(4).contains("file: 1"),
           QString("40000 sectors, 700 pixels: %1 rows of %2 runs of 2: %3").arg(g.rows()).arg(perRow).arg(g.describe(4)));
    g.resize(300, 400);
    QApplication::processEvents();
    CHECKQ(g.stripWidth() < perRow && g.rows() == (20000 + g.stripWidth() - 1) / g.stripWidth(), "narrower: shorter rows, more of them");
}

// Answers the next folder question with dir.
static void chooseFolder(const QString &dir) {
    QTimer::singleShot(50, qApp, [dir] {
        auto *f = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!f) return;
        f->findChild<QLineEdit *>("fileNameEdit")->setText(dir);
        QMetaObject::invokeMethod(f, "accept");
    });
}

// Extract on a deleted file (deliberate change 25, core v1.14.0). rows: ?ONE.TXT, whose bytes are gone, and
// ?OST.TXT, whose space is used again.
static void extractDeletedTests(MapWindow *w, const QVector<QTreeWidgetItem *> &rows, const QByteArray &gone) {
    using namespace dw;
    QAction *extract = w->action(ui::DiscWindow::Act::Extract);
    QTreeWidget *pane = rows[0]->treeWidget();
    const device::Container::Snapshot snap = w->document()->disc().container()->snapshot();
    QTemporaryDir td;
    CHECK(extract->isEnabled(), "one deleted file chosen: Extract enabled");
    chooseFolder(td.path());
    extract->trigger();
    QFile f(td.path() + "/_ONE.TXT");
    const QStringList written = QDir(td.path()).entryList(QDir::Files);
    CHECKQ(written == QStringList("_ONE.TXT") && f.open(QIODevice::ReadOnly) && f.readAll() == gone,
           "Extract: that file and no other, its bytes: " + written.join(","));
    CHECKQ(w->shown.last() == "Extracted the deleted file ?ONE.TXT to " + td.path(), "said: " + w->shown.last());
    CHECK(w->document()->disc().container()->snapshot() == snap && w->deletedOf(0).size() == 2, "the disc as it was");
    BoxAnswerer box;
    box.answers << "No";
    f.close();
    CHECK(f.open(QIODevice::WriteOnly) && f.write("mine") == 4, "a file of that name there");
    f.close();
    chooseFolder(td.path());
    extract->trigger();
    CHECKQ(box.seen.value(0).contains("_ONE.TXT already exists in that folder. Overwrite it?") && f.size() == 4,
           "asked before it is overwritten; No leaves it: " + box.seen.value(0));
    // a file of the disc has the name it would be given while it is read
    QString err;
    fs::Volume *v = w->document()->disc().volume(0);
    CHECK(w->document()->disc().transact([&](QString *e) {
              return v->rename(fs::Path({"KEEP.TXT"}), fs::Path({"XONE.TXT"}), e);
          }, &err), "KEEP.TXT renamed XONE.TXT");
    TransferItem t;
    const QVector<fs::Deleted> now = v->deleted();
    int one = -1;
    for (int i = 0; i < now.size(); ++i) if (now[i].name == "?ONE.TXT" && now[i].size == gone.size()) one = i;
    CHECKQ(one >= 0 && w->exportDeleted(0, now.value(one), &t, &err) && t.data == gone && t.name == "?ONE.TXT",
           "read all the same: " + err);
    w->document()->disc().container()->restore(snap);
    CHECK(v->reload(&err), "the disc put back");
    // the other can't be read; two at once: greyed
    pane->clearSelection();
    pane->setCurrentItem(rows[1]);
    rows[1]->setSelected(true);
    extract->trigger();
    CHECKQ(w->shown.last().startsWith("Extract: ?OST.TXT can't be extracted: ") &&
               w->shown.last().contains("TAKER.BIN"), "one whose space is used: why: " + w->shown.last());
    rows[0]->setSelected(true);
    w->updateUi();
    CHECK(pane->selectedItems().size() < 2 || !extract->isEnabled(), "two deleted files chosen: Extract greyed");
}

// Extract never overwrites a file without asking (deliberate change 26, core v1.15.0): the program's own names,
// sidecars too.
class SidecarWindow : public MapWindow {
public:
    using MapWindow::MapWindow;
    using DiscWindow::withExtension;
protected:
    struct Policy : dw::xfer::HostPolicy {
        QString hostName(const dw::TransferItem &it) const override { return it.name.toLower(); }
        QString sidecarName(const dw::TransferItem &, const QString &host) const override { return host + ".inf"; }
        QByteArray sidecar(const dw::TransferItem &) const override { return "sidecar"; }
    };
    std::shared_ptr<dw::xfer::HostPolicy> hostPolicy(const QVector<dw::TransferItem> &) const override {
        return std::make_shared<Policy>();
    }
};

static QByteArray bytesOf(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

static void overwriteTests() {
    using namespace dw;
    CHECKQ(ui::DiscWindow::overwriteQuestion({"A", "A.inf", "Drive 2/A"}) ==
               "3 files already exist in that folder: A, A.inf, Drive 2/A. Overwrite them?",
           "several files: how many, and which");
    QStringList many;
    for (int i = 1; i <= 12; ++i) many << QString("F%1").arg(i);
    CHECKQ(ui::DiscWindow::overwriteQuestion(many) == 
               "12 files already exist in that folder: F1, F2, F3, F4, F5, F6, F7, F8, F9, F10 and 2 more. "
               "Overwrite them?",
           "many: the first ten");
    FatDocument doc;
    SidecarWindow w(&doc);
    QString err;
    fs::Volume *v = doc.disc().volume(0);
    CHECKQ(doc.disc().transact([&](QString *e) {
              return v->write(fs::Path(), "ONE.TXT", "one", {}, QDateTime(), false, e) &&
                     v->write(fs::Path(), "TWO.TXT", "two", {}, QDateTime(), false, e);
          }, &err), "two files written: " + err);
    w.refresh();
    ui::VolumePane *pane = w.pane();
    pane->findRow(0, fs::Path({"ONE.TXT"}))->setSelected(true);
    pane->findRow(0, fs::Path({"TWO.TXT"}))->setSelected(true);
    w.updateUi();
    QTemporaryDir td;
    BoxAnswerer box;
    const auto extract = [&](const QString &answer) {
        box.seen.clear();
        box.answers = QStringList(answer);
        chooseFolder(td.path());
        w.action(ui::DiscWindow::Act::Extract)->trigger();
        return box.seen.value(0);
    };
    const QString one = td.path() + "/one.txt", twoInf = td.path() + "/two.txt.inf";
    CHECKQ(extract("No").isEmpty() && bytesOf(one) == "one" && bytesOf(twoInf) == "sidecar",
           "nothing there: not asked, written");
    for (const char *n : {"one.txt", "one.txt.inf", "two.txt"}) QFile::remove(td.path() + "/" + n);
    { QFile f(twoInf); CHECK(f.open(QIODevice::WriteOnly) && f.write("mine") == 4, "a sidecar's name there"); }
    const int said = w.shown.size();
    QString asked = extract("No");
    CHECKQ(asked == "Extract|two.txt.inf already exists in that folder. Overwrite it?||No,Yes", "asked: " + asked);
    CHECKQ(bytesOf(twoInf) == "mine" && QDir(td.path()).entryList(QDir::Files).size() == 1 && w.shown.size() == said,
           "No: that file as it was, none of the others written, nothing said");
    asked = extract("Yes");
    CHECKQ(!asked.isEmpty() && bytesOf(twoInf) == "sidecar" && bytesOf(one) == "one" &&
               w.shown.last() == "Extracted 2 files to " + td.path(), "Yes: all of them written: " + w.shown.last());
}

// A new image's name typed without an extension: the file it will be is asked about (deliberate change 26).
static void extensionTests() {
    FatDocument doc;
    SidecarWindow w(&doc);
    QTemporaryDir td;
    const QString bare = td.path() + "/new.disc/untitled", longer = bare + ".adl";
    CHECK(QDir().mkpath(td.path() + "/new.disc"), "a folder with a dot in its name");
    BoxAnswerer box;
    box.answers << "No" << "Yes";
    CHECKQ(w.withExtension("New", bare, "adl") == longer &&
               w.withExtension("New", bare + ".img", "adl") == bare + ".img" && box.seen.isEmpty(),
           "added when there is none, and not asked: nothing of that name is there");
    { QFile f(longer); CHECK(f.open(QIODevice::WriteOnly) && f.write("mine") == 4, "a file of the longer name"); }
    CHECKQ(w.withExtension("New", longer, "adl") == longer && box.seen.isEmpty(),
           "typed in full: the dialog has asked");
    CHECKQ(w.withExtension("New", bare, "adl").isEmpty() &&
               box.seen.value(0) == "New|untitled.adl already exists in that folder. Overwrite it?||No,Yes",
           "asked, No: no name: " + box.seen.value(0));
    CHECKQ(w.withExtension("New", bare, "adl") == longer && box.seen.size() == 2, "Yes: the longer name");
}

// Undelete (core v1.8.0): View > Show deleted files, Undelete, the map's Undelete button, the dialog; and the outline of
// the sector shown on the map.
static void undeleteTests() {
    using namespace dw;
    FatDocument doc;
    MapWindow w(&doc);
    QString err;
    fs::Volume *v = doc.disc().volume(0);
    QByteArray gone(2000, 0);
    for (int i = 0; i < gone.size(); ++i) gone[i] = char(i * 3);
    CHECKQ(doc.disc().transact([&](QString *e) {
              return v->mkdir(fs::Path(), "SUB", e) && v->write(fs::Path(), "GONE.TXT", gone, {}, QDateTime(), false, e) &&
                     v->write(fs::Path(), "LOST.TXT", QByteArray(1500, 'l'), {}, QDateTime(), false, e) &&
                     v->write(fs::Path(), "KEEP.TXT", QByteArray(3000, 'k'), {}, QDateTime(), false, e) &&
                     v->remove(fs::Path({"LOST.TXT"}), e) &&
                     v->write(fs::Path({"SUB"}), "TAKER.BIN", QByteArray(5000, 't'), {}, QDateTime(), false, e) &&
                     v->remove(fs::Path({"GONE.TXT"}), e);
          }, &err), "files written, two deleted, one's space taken again: " + err);
    w.refresh();
    QAction *show = w.action(ui::DiscWindow::Act::ShowDeleted), *und = w.action(ui::DiscWindow::Act::Undelete);
    CHECKQ(show && und && show->isCheckable() && !show->isChecked() && show->isEnabled() && !und->isEnabled(),
           "Show deleted files: there, off; Undelete greyed");
    ui::VolumePane *pane = w.pane();
    auto deletedRows = [&] {
        QVector<QTreeWidgetItem *> out;
        QList<QTreeWidgetItem *> q;
        for (int i = 0; i < pane->topLevelItemCount(); ++i) q << pane->topLevelItem(i);
        while (!q.isEmpty()) {
            QTreeWidgetItem *it = q.takeFirst();
            if (ui::VolumePane::rowOf(it).isDeleted()) out << it;
            for (int i = 0; i < it->childCount(); ++i) q << it->child(i);
        }
        return out;
    };
    CHECKQ(deletedRows().isEmpty(), "no deleted rows while it is off");
    show->trigger();
    QVector<QTreeWidgetItem *> rows = deletedRows();
    CHECKQ(w.showingDeleted() && rows.size() == 2 && rows[0]->text(0) == "?ONE.TXT  (deleted)" && rows[1]->text(0) == "?OST.TXT  (deleted)",
           QString("on: two greyed rows, %1").arg(rows.size() ? rows[0]->text(0) : QString()));
    CHECKQ(!w.shown.isEmpty() && w.shown.last() == "2 deleted files shown", "the status line: " + w.shown.value(w.shown.size() - 1));
    if (rows.size() == 2) {
        CHECKQ(rows[0]->font(0).italic() && rows[0]->foreground(0).color() == pane->palette().color(QPalette::Disabled, QPalette::Text) &&
                   rows[0]->toolTip(0) == "Deleted: it can be undeleted",
               "greyed, in italics, its tooltip: " + rows[0]->toolTip(0));
        CHECKQ(rows[1]->toolTip(0).startsWith("Deleted: it can't be undeleted: ") && rows[1]->toolTip(0).contains("now part of /SUB/TAKER.BIN"),
               "the one whose space is taken says why: " + rows[1]->toolTip(0));
        pane->clearSelection();
        rows[0]->setSelected(true);
        pane->setCurrentItem(rows[0]);
        CHECKQ(w.selectedFiles().isEmpty() && und->isEnabled(), "a deleted row selected: no file selected (Delete, Extract leave it), Undelete enabled");
        extractDeletedTests(&w, rows, gone);
        pane->clearSelection();
        rows[0]->setSelected(true);
        pane->setCurrentItem(rows[0]);
        // the dialog
        const QVector<fs::Deleted> l = w.deletedOf(0);
        CHECKQ(l.size() == 2, "deletedOf: 2");
        if (l.size() == 2) {
            ui::UndeleteDialog dlg(&w, v, l[0]);
            QLineEdit *name = dlg.findChild<QLineEdit *>();
            QPushButton *ok = nullptr;
            const auto buttons = dlg.findChildren<QPushButton *>();
            for (QPushButton *b : buttons) if (b->text() == "Undelete") ok = b;
            CHECKQ(name && ok && name->text() == "?ONE.TXT" && !ok->isEnabled() && name->selectedText() == "?",
                   "the dialog: the name with its ? selected, Undelete greyed until it is replaced");
            if (name && ok) {
                name->setText("KEEP.TXT");
                CHECKQ(ok->isEnabled() && dlg.name() == "KEEP.TXT", "a valid name: Undelete enabled (a clash is the volume's to refuse)");
                name->setText("A B.TXT");
                CHECKQ(!ok->isEnabled(), "a name FAT can't hold: greyed");
                name->setText("DONE.TXT");
                CHECKQ(ok->isEnabled() && dlg.attrs().isEmpty() && !dlg.findChild<QSpinBox *>(), "no user number for FAT");
            }
            fs::Deleted percent = l[0];
            percent.text = "/?ONE%2.TXT";
            ui::UndeleteDialog dp(&w, v, percent);
            const auto labels = dp.findChildren<QLabel *>();
            const QString restores = "Restores the deleted file /?ONE%2.TXT (" + QString::number(percent.size) + " bytes)";
            CHECKQ(!labels.isEmpty() && labels[0]->text().startsWith(restores),
                   "a name holding %2 is shown as it is");
            fs::Deleted cpm = l[0];
            cpm.askName = false;
            cpm.askUser = true;
            cpm.user = 0;
            cpm.name = "WS.COM";
            ui::UndeleteDialog du(&w, v, cpm);
            QSpinBox *user = du.findChild<QSpinBox *>();
            CHECKQ(user && user->value() == 0 && user->maximum() == 31, "a lost user number: asked, 0 offered");
            if (user) user->setValue(5);
            CHECKQ(du.attrs().value("user").toInt() == 5, "and given");
        }
        const bool before = ui::DiscWindow::autoAnswer;
        ui::DiscWindow::autoAnswer = true;
        und->trigger();
        QByteArray got;
        CHECKQ(v->read(fs::Path({"XONE.TXT"}), &got, &err) && got == gone && v->check().ok(), "Undelete: ?ONE.TXT restored as XONE.TXT, the same bytes");
        CHECKQ(w.shown.last() == "Undeleted ?ONE.TXT as /XONE.TXT" && w.selectedFiles().size() == 1 &&
                   w.selectedFiles().at(0).path == fs::Path({"XONE.TXT"}), "said, and the file selected: " + w.shown.last());
        rows = deletedRows();
        CHECKQ(rows.size() == 1 && rows[0]->text(0) == "?OST.TXT  (deleted)", "one deleted row left");
        // one that can't be restored says why, and changes nothing
        const device::Container::Snapshot snap = doc.disc().container()->snapshot();
        if (!rows.isEmpty()) { pane->clearSelection(); rows[0]->setSelected(true); pane->setCurrentItem(rows[0]); }
        und->trigger();
        CHECKQ(w.shown.last().startsWith("Undelete: ?OST.TXT can't be undeleted: ") && doc.disc().container()->snapshot() == snap,
               "?OST.TXT: refused, why said, nothing changed: " + w.shown.last());
        // the map: a deleted file's sector offers Undelete
        CHECKQ(doc.disc().transact([&](QString *e) { return v->remove(fs::Path({"KEEP.TXT"}), e); }, &err), "KEEP.TXT deleted");
        w.refresh();
        w.action(ui::DiscWindow::Act::DiscMap)->trigger();
        ui::DiscMapWindow *m = w.discMapWindow();
        int keepCell = -1, xone = -1;
        if (m)
            for (int i = 0; i < m->map().cells.size(); ++i) {
                const int o = m->map().cells[i].owner;
                if (o < 0) continue;
                if (keepCell < 0 && m->map().owners[o].path == fs::Path({"?EEP.TXT"})) keepCell = i;
                if (xone < 0 && m->map().owners[o].path == fs::Path({"XONE.TXT"})) xone = i;
            }
        CHECKQ(m && keepCell >= 0 && xone >= 0, "the map has ?EEP.TXT's sectors and XONE.TXT's");
        if (m && keepCell >= 0 && xone >= 0) {
            m->showCell(xone);
            CHECKQ(!m->undeleteShown(), "a live file's sector: no Undelete button");
            m->showCell(keepCell);
            CHECKQ(m->undeleteShown(), "a deleted file's sector: Undelete...");
            m->requestUndelete();
            CHECKQ(v->read(fs::Path({"XEEP.TXT"}), &got, &err) && got == QByteArray(3000, 'k') && w.shown.last() == "Undeleted ?EEP.TXT as /XEEP.TXT",
                   "from the map: restored as XEEP.TXT: " + w.shown.last());
            m->close();
        }
        ui::DiscWindow::autoAnswer = before;
        doc.readOnly = "test reason";
        w.updateUi();
        rows = deletedRows();
        if (!rows.isEmpty()) { pane->clearSelection(); rows[0]->setSelected(true); }
        CHECKQ(!und->isEnabled(), "read-only: Undelete greyed");
        doc.readOnly.clear();
    }
    show->trigger();
    CHECKQ(!w.showingDeleted() && deletedRows().isEmpty() && !und->isEnabled(), "off again: no deleted rows");
    memvol::MemDocument mem;
    MapWindow mw(&mem);
    mw.action(ui::DiscWindow::Act::ShowDeleted)->trigger();
    CHECKQ(mw.shown.value(mw.shown.size() - 1).startsWith("No undelete: ") && mw.shown.last().contains("keeps nothing to undelete a file from"),
           "a filesystem with no undelete says so: " + mw.shown.value(mw.shown.size() - 1));
    {
        FatDocument mixed(false, true);
        fs::Volume *fv = mixed.disc().volume(0);
        CHECKQ(mixed.disc().transact([&](QString *e) {
                  return fv->write(fs::Path(), "GONE.TXT", QByteArray(700, 'g'), {}, QDateTime(), false, e) && fv->remove(fs::Path({"GONE.TXT"}), e);
              }, &err), "a FAT file and a MemVolume beside it; the file deleted: " + err);
        MapWindow xw(&mixed);
        xw.action(ui::DiscWindow::Act::ShowDeleted)->trigger();
        CHECKQ(xw.shown.value(xw.shown.size() - 1) == "1 deleted file shown; no undelete on MEM: MEM keeps nothing to undelete a file from",
               "volumes that differ: the count, and the one with no undelete named: " + xw.shown.value(xw.shown.size() - 1));
    }

    // the outline of the sector shown: a black ring and a white one, on a white (free) cell and a black (file) one
    fs::UsageMap um;
    fs::UsageTrack t;
    for (int i = 0; i < 8; ++i) { t.ids << i; t.sizes << 256; um.cells << fs::UsageCell(); }
    um.tracks << t;
    um.cells[2].use = fs::Use::FreeBlank;
    um.cells[5].use = fs::Use::File;
    for (bool dark : {false, true}) {
        ui::DiscMapGrid g;
        QPalette pal = g.palette();
        pal.setColor(QPalette::Window, dark ? QColor(0x20, 0x20, 0x20) : Qt::white);
        pal.setColor(QPalette::Text, dark ? Qt::white : Qt::black);
        g.setPalette(pal);
        g.setMap(&um, {"V"}, {nullptr});
        g.resize(400, 80);
        for (int cell : {2, 5}) {
            g.setCurrent(cell);
            QImage img(g.size(), QImage::Format_ARGB32);
            img.fill(pal.color(QPalette::Window));
            g.render(&img);
            const QRect r = g.rectOf(cell);
            const QColor outer = img.pixelColor(r.left() + 1, r.center().y()), inner = img.pixelColor(r.left() + 3, r.center().y());
            CHECKQ(outer == QColor(Qt::black) && inner == QColor(Qt::white),
                   QString("%1 theme, %2 cell: the ring black outside (%3), white inside (%4)").arg(dark ? "dark" : "light")
                       .arg(cell == 2 ? "free (white)" : "file").arg(outer.name(), inner.name()));
        }
    }
}

static void startupTests() {
    printf("== the start-up (step 6c)\n");
    CHECK(dw::xfer::dragDirPrefix("someprogram") == QDir::temp().filePath("someprogram-drag-"), "a program's drag folders");
    const QString stale = dw::xfer::dragDirPrefix("uitestprog") + "old", fresh = dw::xfer::dragDirPrefix("uitestprog") + "new";
    QDir().mkpath(stale);
    QDir().mkpath(fresh);
#ifdef Q_OS_UNIX
    struct utimbuf t;
    t.actime = t.modtime = time(nullptr) - 3 * 24 * 3600;
    utime(QFile::encodeName(stale).constData(), &t);
#endif
    QIcon icon(QPixmap(16, 16));
    dw::ui::setUpApplication("uitestprog", "9.8.7", icon);
    CHECK(QCoreApplication::organizationName() == "uitestprog" && QCoreApplication::applicationName() == "uitestprog" &&
              QCoreApplication::applicationVersion() == "9.8.7" && QGuiApplication::desktopFileName() == "uitestprog" &&
              !QApplication::windowIcon().isNull(),
          "names, version, desktop file, icon");
    const QIcon drawn = dw::ui::drawnIcon([](int size) {
        QImage m(size, size, QImage::Format_ARGB32_Premultiplied);
        m.fill(QColor(size % 256, 1, 2));
        return m;
    });
    bool own = drawn.availableSizes().size() == 8;
    for (int s : {16, 20, 24, 32, 48, 64, 128, 256})
        own = own && drawn.pixmap(s, s).toImage().pixelColor(0, 0) == QColor(s % 256, 1, 2);
    CHECK(own, "the icon: a drawing of its own at each of 8 sizes");
#ifdef Q_OS_UNIX
    CHECK(!QFileInfo::exists(stale) && QFileInfo::exists(fresh), "drag folders older than a day removed, recent ones kept");
#endif
    QDir(stale).removeRecursively();
    QDir(fresh).removeRecursively();
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    printf("== helpers\n");
    CHECK(anyCase("*.dsk *.img") == "*.dsk *.DSK *.img *.IMG", "a file filter gets upper-case twins");
    CHECK(anyCase("*.dat *.dsk dosboot*") == "*.dat *.DAT *.dsk *.DSK dosboot* DOSBOOT*", "also a pattern that doesn't start with *.");
    CHECK(anyCase("*") == "*" && anyCase("*.IMG") == "*.IMG" && anyCase("") == "", "nothing to add for *, upper case or nothing");
    CHECK(fmtBytes(1536 * 1024) == "1.5 MB" && fmtBytes(360 * 1024) == "360.0 KB" && fmtBytes(1024 * 1024) == "1.0 MB", "MB and KB");
    CHECK(fmtBytes(512) == "0.5 KB" && fmtBytes(0) == "0.0 KB", "under 1 KB in KB, as Acorn Disk Wrangler shows it");
    CHECK(fmtBytes(300, SmallSizes::AsBytes) == "300 bytes" && fmtBytes(0, SmallSizes::AsBytes) == "0 bytes" && fmtBytes(1023, SmallSizes::AsBytes) == "1023 bytes", "under 1 KB in bytes, as CP/M Disk Wrangler shows it");
    CHECK(fmtBytes(1024, SmallSizes::AsBytes) == "1.0 KB" && fmtBytes(2 * 1024 * 1024, SmallSizes::AsBytes) == "2.0 MB", "1 KB and up are the same either way");
    CHECK(rootLabel("$", "BeebSCSI0") == "$   [BeebSCSI0]" && rootLabel("C:\\", "") == "C:\\", "root label");
    CHECK(!deleteKeys().isEmpty(), "the platform has a Delete key");

    printf("== tree columns\n");
    {
        QTreeWidget t;
        setupTreeColumns(&t, {{"Name", "", false}, {"Attr", "R/O SYS", false}, {"Size", "1048576", true}});
        CHECK(t.columnCount() == 3 && t.headerItem()->text(0) == "Name" && t.headerItem()->text(1) == "Attr" && t.headerItem()->text(2) == QString("Size") + NumPad, "headers; a number column's has the pad");
        CHECK(t.header()->sectionResizeMode(0) == QHeaderView::Interactive && t.header()->sectionResizeMode(1) == QHeaderView::Interactive && t.header()->sectionResizeMode(2) == QHeaderView::Interactive && !t.header()->stretchLastSection(), "every column can be dragged; none stretches");
        CHECK(t.columnWidth(2) > t.columnWidth(1) - 100 && t.columnWidth(1) > 0 && t.minimumWidth() > t.columnWidth(1) + t.columnWidth(2), "columns sized from the font; the tree can't be made narrower than they need");
        CHECK(t.headerItem()->textAlignment(2) & Qt::AlignRight, "numbers are right-aligned");
        CHECK(t.selectionMode() == QAbstractItemView::ExtendedSelection && t.uniformRowHeights() && t.contextMenuPolicy() == Qt::CustomContextMenu, "selection, rows, context menu");
        // The columns always fill the pane and never scroll sideways; dragging an edge moves that edge alone, the last
        // column on the right-hand edge; no column narrower than its heading; Name takes or gives the pane's changes
        // (core v1.10.0).
        auto total = [&t] { return t.columnWidth(0) + t.columnWidth(1) + t.columnWidth(2); };
        const QFontMetrics fm(t.font());
        const int attr = t.columnWidth(1), size = t.columnWidth(2);
        CHECK(t.horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff, "never a sideways scroll bar");
        t.resize(t.minimumWidth() + 200, 300);
        t.show();
        QApplication::processEvents();
        const int vw = t.viewport()->width();
        CHECK(total() == vw && t.columnWidth(1) == attr && t.columnWidth(2) == size && t.columnWidth(0) == vw - attr - size, "shown: each column its sample's width, Name the rest, the last on the right-hand edge, as before");
        const int name = t.columnWidth(0);
        t.header()->resizeSection(1, attr - 10);
        CHECK(t.columnWidth(0) == name && t.columnWidth(2) == size + 10 && total() == vw, "a narrower column: Name stays, the column after it widens");
        t.header()->resizeSection(1, attr);
        CHECK(t.columnWidth(0) == name && t.columnWidth(2) == size && total() == vw, "wider again: the column after it gives the width back");
        const int sizeMin = fm.horizontalAdvance(QString("Size") + NumPad);
        t.header()->resizeSection(1, attr + 1000);
        CHECK(t.columnWidth(0) == name && t.columnWidth(2) >= sizeMin && t.columnWidth(2) < sizeMin + 40 && total() == vw, "wider than the room: the column after it gives way down to its heading, then the drag stops");
        t.header()->resizeSection(1, attr);
        CHECK(t.columnWidth(0) == name && t.columnWidth(2) == vw - name - attr, "the width comes back to the column after it");
        t.header()->resizeSection(2, 2);
        CHECK(t.columnWidth(2) == vw - name - attr && total() == vw, "the last column can't be dragged off the right-hand edge");
        t.header()->resizeSection(1, 2);
        t.header()->resizeSection(0, 2);
        CHECK(t.columnWidth(1) > fm.horizontalAdvance("Attr") && t.columnWidth(0) > fm.horizontalAdvance("Name") && total() == vw, "no column narrower than its heading; the last still reaches the edge");
        t.header()->resizeSection(0, name);
        t.header()->resizeSection(1, attr);
        t.header()->resizeSection(2, size);
        CHECK(t.columnWidth(0) == name && t.columnWidth(1) == attr && t.columnWidth(2) == size, "back as shown");
        t.header()->resizeSection(0, name + 10);
        CHECK(t.columnWidth(0) == name + 10 && t.columnWidth(1) == attr - 10 && t.columnWidth(2) == size, "Name's edge to the right: Name widens, the column after it narrows, the rest stay put");
        t.header()->resizeSection(0, name - 20);
        CHECK(t.columnWidth(0) == name - 20 && t.columnWidth(1) == attr + 20 && t.columnWidth(2) == size, "and to the left: Name narrows, the column after it widens");
        t.header()->resizeSection(0, name + 1000);
        CHECK(t.columnWidth(1) > fm.horizontalAdvance("Attr") && t.columnWidth(1) < fm.horizontalAdvance("Attr") + 40 && t.columnWidth(2) == size && total() == vw, "past the next column's heading the drag stops; the last column doesn't move");
        t.header()->resizeSection(0, name);
        CHECK(t.columnWidth(0) == name && t.columnWidth(1) == attr && t.columnWidth(2) == size, "back as shown again");
        t.resize(t.width() + 100, 300);
        QApplication::processEvents();
        CHECK(t.viewport()->width() == vw + 100 && t.columnWidth(0) == name + 100 && t.columnWidth(1) == attr && t.columnWidth(2) == size, "a wider pane: Name takes the room");
        t.header()->resizeSection(1, attr + 150);
        t.resize(t.minimumWidth(), 300);
        QApplication::processEvents();
        CHECK(total() == t.viewport()->width() && t.columnWidth(0) >= fm.horizontalAdvance("Name") && t.columnWidth(2) >= sizeMin && t.columnWidth(1) <= attr + 150, "the narrowest pane: Name gives first, then the others, and the columns still fit");
        {   // In a window: the window's right-hand edge follows a drag (core v1.10.0)
            QMainWindow mw;
            auto *u = new QTreeWidget;
            setupTreeColumns(u, {{"Name", "", false}, {"Attr", "R/O SYS", false}, {"Size", "1048576", true}});
            mw.setCentralWidget(u);
            mw.move(0, 0);
            mw.resize(u->minimumWidth() + 100, 300);
            mw.show();
            QApplication::processEvents();
            auto cols = [u] { return QVector<int>{u->columnWidth(0), u->columnWidth(1), u->columnWidth(2)}; };
            auto fits = [u] { return u->columnWidth(0) + u->columnWidth(1) + u->columnWidth(2) == u->viewport()->width(); };
            auto drag = [u](int c, int w) { u->header()->resizeSection(c, w); QApplication::processEvents(); QApplication::processEvents(); };
            const int W = mw.width();
            const QVector<int> c0 = cols();
            CHECK(fits() && c0[1] == attr && c0[2] == size, "in a window: shown as before");
            drag(1, c0[1] + 40);
            CHECK(mw.width() == W + 40 && cols() == QVector<int>({c0[0], c0[1] + 40, c0[2]}) && fits(), "a wider column: only it changes, the window grows, the last column stays on its edge");
            drag(1, c0[1]);
            CHECK(mw.width() == W && cols() == c0 && fits(), "narrower again: the window shrinks back");
            drag(0, c0[0] + 30);
            CHECK(mw.width() == W + 30 && cols() == QVector<int>({c0[0] + 30, c0[1], c0[2]}) && fits(), "Name's edge too: the columns after it slide along");
            drag(2, c0[2] + 20);
            CHECK(mw.width() == W + 50 && cols() == QVector<int>({c0[0] + 30, c0[1], c0[2] + 20}) && fits(), "the last column's edge moves the window's");
            drag(2, c0[2]);
            drag(0, c0[0]);
            CHECK(mw.width() == W && cols() == c0, "back as shown");
            const int least = qMax(mw.minimumWidth(), mw.minimumSizeHint().width());
            CHECK(W - least >= 90 && W - least <= 110, "the test window is about 100 wider than its minimum");
            drag(0, c0[0] - (W - least) - 25);
            CHECK(mw.width() == least && cols() == QVector<int>({c0[0] - (W - least) - 25, c0[1] + 25, c0[2]}) && fits(), "at its minimum the window stops; the rest goes to the next column");
            drag(0, c0[0] - (W - least));
            drag(1, c0[1]);
            mw.resize(W, 300);
            QApplication::processEvents();
            CHECK(cols() == c0, "resized back by hand: Name takes the room");
            auto *row = new QTreeWidgetItem(u);
            row->setText(1, "a much longer attribute text than the sample");
            const int wantAttr = u->fontMetrics().horizontalAdvance(row->text(1));
            emit u->header()->sectionHandleDoubleClicked(1);
            QApplication::processEvents();
            QApplication::processEvents();
            CHECK(u->columnWidth(1) >= wantAttr && mw.width() == W + u->columnWidth(1) - c0[1] && u->columnWidth(0) == c0[0] && fits(), "a double-click on an edge fits the column to its contents; the window follows");
            delete row;
            drag(1, c0[1]);
            mw.showMaximized();
            QApplication::processEvents();
            QApplication::processEvents();
            const int M = mw.width();
            const QVector<int> m0 = cols();
            drag(1, m0[1] + 20);
            CHECK(mw.width() == M && cols() == QVector<int>({m0[0], m0[1] + 20, m0[2] - 20}) && fits(), "maximised, the window can't follow: the next column gives way");
        }
        {
            QTreeWidget u;
            setupTreeColumns(&u, {{"Name", "", false}, {"Attr", "R/O SYS", false}, {"Size", "1048576", true}});
            u.resize(50, 50);
            QApplication::processEvents();
            CHECK(u.columnWidth(1) == attr && u.columnWidth(2) == size, "not shown yet: the columns keep their widths");
        }
        setupTreeColumns(&t, {{"Name", "", false}, {"Type", "Text", false}, {"Size", "1048576", true}});
        CHECK(t.findChildren<QObject *>(TreeColumnFit::Name, Qt::FindDirectChildrenOnly).size() == 1 && t.headerItem()->text(1) == "Type", "set up again: one fitter");
        auto *it = new QTreeWidgetItem(&t);
        setNumCell(it, 2, "42");
        CHECK(it->text(2) == QString("42") + NumPad && (it->textAlignment(2) & Qt::AlignRight), "a number cell");
    }

    printf("== text views\n");
    CHECK(text::plain("a\r\nb\rc\nd") == "a\nb\nc\nd", "CR, LF and CRLF become newlines");
    CHECK(text::plain("x\ty\x01z") == "x\ty.z" && text::plain(QByteArray("end\x1A", 4)) == "end" && text::plain(QByteArray("\x1A" "end", 4)) == ".end", "tabs kept, control characters '.', a final ^Z dropped");
    CHECK(text::shown(0x60, true) == QChar(0x00A3) && text::shown(0x60, false) == '`' && text::shown(0xA9, false) == QChar(0xA9) && text::shown(0x80, false) == '.', "characters shown");
    CHECK(text::looksLikeText("Hello\r\nworld\r\n") && !text::looksLikeText(QByteArray("\x00\x01\x02\x03", 4)) && text::looksLikeText(QByteArray()), "looks like text");
    CHECK(text::hexDump("Hello, hex dump!\x01\xFF").startsWith("00000000  48 65 6C 6C 6F 2C 20 68  65 78 20 64 75 6D 70 21  |Hello, hex dump!|\n00000010  01 FF "), "hex dump layout");

    printf("== viewer registry\n");
    {
        ViewerRegistry r;
        addDefaultViewers(r);
        CHECK(r.viewers().size() == 2 && r.viewers()[0]->id() == "plain" && r.viewers()[0]->name() == "Text" && r.viewers()[1]->id() == "hex" && r.viewers()[1]->name() == "Hex dump", "Text, then Hex dump");
        CHECK(r.best("Hello\r\n", {})->id() == "plain" && r.best(QByteArray("\x00\x01", 2), {})->id() == "hex", "text opens as text, anything else as hex");
        r.add(std::make_shared<AllViewer>());
        CHECK(r.viewers().size() == 3 && r.viewers()[2]->id() == "all", "a program's own view comes after");
        CHECK(r.best("ALL of it", {})->id() == "all" && r.best("not all", {})->id() == "plain", "the best score wins");
        r.add(std::make_shared<AllViewer>());
        CHECK(r.viewers().size() == 3, "adding a view with an id already there replaces it");
        r.add(std::make_shared<MarkerViewer>());
        CHECK(r.viewers().size() == 4 && r.viewers()[0]->id() == "plain" && r.viewers()[1]->id() == "marker", "equal positions keep the order they were added in");
        r.remove("plain"); r.remove("nothing");
        CHECK(r.viewers().size() == 3 && r.viewers()[0]->id() == "marker" && !r.find("plain"), "a program replaces Text by removing it and adding its own; removing an absent id is harmless");
        ViewerRegistry none;
        CHECK(!none.best("x", {}), "no viewers, no best");
    }

    printf("== viewer dialog\n");
    {
        ViewerRegistry plainHex;
        addDefaultViewers(plainHex);
        auto *d = new ViewerDialog(plainHex, "NOTES", "Hello\r\nworld\r\n", nullptr);
        auto *combo = d->findChild<QComboBox *>();
        CHECK(d->windowTitle() == "View - NOTES" && combo->count() == 2 && combo->itemText(0) == "Text" && combo->itemText(1) == "Hex dump", "title and view menu");
        CHECK(d->viewIndex() == 0 && d->viewId() == "plain" && d->shownText() == "Hello\nworld\n", "text opens as text");
        combo->setCurrentIndex(1);
        CHECK(d->viewId() == "hex" && d->shownText().startsWith("00000000  48 65 6C 6C 6F 0D 0A"), "switching to hex");
        CHECK(box(d, "Wrap lines") && info(d)->text() == "14 bytes", "wrap check box");
        delete d;
        auto *b = new ViewerDialog(plainHex, "BIN", QByteArray("\x00\x01\x02\xFF", 4), nullptr);
        CHECK(b->viewId() == "hex", "binary opens as hex");
        delete b;

        ViewerRegistry reg;
        addDefaultViewers(reg);
        reg.remove("plain");                                    // as CP/M's own text view replaces the core's
        reg.add(std::make_shared<MarkerViewer>());
        reg.add(std::make_shared<AllViewer>());
        QByteArray t = QByteArray("one\r\ntwo\x1A") + QByteArray(20, '\x1A');
        auto *m = new ViewerDialog(reg, "T", t, nullptr, QVariantMap{{"ctx", "uk"}});
        auto *stop = box(m, "Stop at ^Z"), *nat = box(m, "National");
        CHECK(stop && nat && stop->isChecked() && !nat->isChecked(), "a view's check boxes, in their starting state");
        CHECK(m->viewId() == "marker" && stop->isEnabled() && m->shownText() == "one\ntwo[uk]", "opens on the program's view; the context reaches it; it stops at ^Z");
        CHECK(info(m)->text() == QString("%1 bytes  -  ^Z at byte 8").arg(t.size()), "byte count and the view's note");
        stop->setChecked(false);
        CHECK(m->shownText().startsWith("one\ntwo.") && m->shownText().endsWith("[uk]"), "unticking it shows the rest");
        m->findChild<QComboBox *>()->setCurrentIndex(1);
        CHECK(m->viewId() == "hex" && !stop->isEnabled() && !nat->isEnabled(), "another view: the first view's boxes are greyed");
        CHECK(box(m, "Wrap lines")->isEnabled(), "wrap stays on");
        delete m;

        QByteArray big = QByteArray("ALL") + QByteArray(1024 * 1024 + 100, 'x');
        auto *w = new ViewerDialog(reg, "BIG", big, nullptr);
        CHECK(w->viewId() == "all" && w->shownText() == QString("%1 bytes seen").arg(big.size()), "a view that wants the whole file gets it");
        CHECK(info(w)->text() == QString("%1 bytes  -  whole").arg(big.size()), "and no limit is announced");
        w->findChild<QComboBox *>()->setCurrentIndex(1);       // hex of the first MiB only
        CHECK(info(w)->text() == QString("%1 bytes  -  showing the first 1 MiB only").arg(big.size()) && w->shownText().count('\n') == 1024 * 1024 / 16, "the others get the first 1 MiB and say so");
        delete w;
    }

#ifdef Q_OS_UNIX
    printf("== handing an image to another program of the family\n");
    {
        QCoreApplication::setOrganizationName("diskwranglercore-uitest");
        QCoreApplication::setApplicationName("handoff");
        QTemporaryDir tmp;
        const QString prog = tmp.filePath("fakewrangler"), out = tmp.filePath("out.txt"), img = tmp.filePath("disc.img");
        QFile s(prog);
        openOrStop(s, QIODevice::WriteOnly);
        s.write(QString("#!/bin/sh\nprintf '%s\\n%s\\n' \"$1\" \"$DISKWRANGLER_HANDOFF\" > '%1.part' && mv '%1.part' '%1'\n").arg(out).toUtf8());
        s.close();
        s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        touch(img);
        const dw::fs::OtherApp other{"no-such-wrangler-xyz", "No Such Wrangler", "No Such Wrangler", "https://example.org"};
        QString why;
        CHECK(dw::app::findOtherApp(other).isEmpty() && !dw::app::startOtherApp(other, img, &why) && why.contains("not found"),
              "a program that isn't there: not started, and says so");
        AppSettings().setValue("otherApps/" + other.id, prog);       // the path the user set wins
        CHECK(dw::app::findOtherApp(other) == prog, "the path set in the settings is used");
        CHECK(dw::app::startOtherApp(other, img, &why), "started");
        QElapsedTimer t;
        t.start();
        while (!QFile::exists(out) && t.elapsed() < 10000) QThread::msleep(20);
        QFile o(out);
        const QStringList lines = o.open(QIODevice::ReadOnly) ? QString::fromUtf8(o.readAll()).split('\n') : QStringList();
        CHECK(lines.size() >= 2 && lines[0] == img && lines[1] == img, "it got the image, and was told in its environment that it was handed it");
        CHECK(!dw::app::handedBack(img), "this program wasn't handed the image");
        qputenv(dw::app::HandoffVariable, img.toUtf8());
        CHECK(dw::app::handedBack(img) && !dw::app::handedBack(prog), "a program started with it knows not to hand it back");
        qunsetenv(dw::app::HandoffVariable);
        AppSettings().remove("otherApps/" + other.id);
    }
#endif

    kitTests();
    openTests();
    sixcTests();
    dropOnBarsTests();
    printf("== the disc map (core v1.7.0)\n");
    discMapTests();
    printf("== undelete (core v1.8.0)\n");
    undeleteTests();
    overwriteTests();
    extensionTests();
    startupTests();

    printf(failures ? "%d FAILURES\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
