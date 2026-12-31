// Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
// clitest: the command-line layer (docs/cli.md) on a small FAT backend made here. The test runs itself again with
// "__cli ARGS" as the console program, so exit codes, stdout and stderr are the real ones. Covers: usage errors,
// --version, new, info/ls/check JSON (schema 1), put/get round trips, --dry-run, one transaction per run (a failing
// line leaves the image byte-identical), conflicts (--replace, --skip), the clash suffix, rm/mkdir/mv, scripts, copy,
// and SOURCE_DATE_EPOCH making two runs identical; and the text output (ls layout, info sections, read-only messages,
// exit 4 for a disc with errors). QtCore only.
#include "testfiles.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <algorithm>
#include <cstdio>
#include <unistd.h>
#include <diskwrangler/cli/cli.h>
#include <diskwrangler/cli/output.h>
#include <diskwrangler/device/linear.h>
#include <diskwrangler/fs/fat/fatprobe.h>
#include <diskwrangler/fs/fat/fatvolume.h>

using namespace dw;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("  FAIL: %s\n", qPrintable(QString(msg))); ++failures; } else printf("  ok: %s\n", qPrintable(QString(msg))); } while (0)

static QByteArray slurp(const QString &p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }
static void spit(const QString &p, const QByteArray &d) { QFile f(p); openOrStop(f, QIODevice::WriteOnly); f.write(d); }

// ------------------------------------------------------------------------------------------------ the test backend

static QByteArray blankPc720() {
    QByteArray img(737280, 0);
    const unsigned char bpb[] = {0xEB, 0x3C, 0x90, 'M', 'S', 'D', 'O', 'S', '5', '.', '0', 0x00, 0x02, 2, 1, 0, 2, 112, 0,
                                 0xA0, 0x05, 0xF9, 3, 0, 9, 0, 2, 0};
    img.replace(0, int(sizeof(bpb)), QByteArray(reinterpret_cast<const char *>(bpb), int(sizeof(bpb))));
    img[510] = char(0x55); img[511] = char(0xAA);
    for (int fat : {1, 4}) { img[fat * 512] = char(0xF9); img[fat * 512 + 1] = char(0xFF); img[fat * 512 + 2] = char(0xFF); }
    return img;
}

// A FAT volume that lists its entries in no particular order, in mixed case, with one size not exact, no dates, and
// shows its attribute letters in an order of its own: what a text listing has to sort, align and leave out.
class PlainSizeVolume;        // (below) as OddVolume, but a size known only to a record is shown as the plain number, as CP/M does
class OddVolume : public fat::FsVolume {
public:
    using fat::FsVolume::FsVolume;
    bool list(const fs::Path &dir, QVector<fs::Entry> *out, QString *err) const override {
        if (!fat::FsVolume::list(dir, out, err)) return false;
        std::reverse(out->begin(), out->end());
        for (fs::Entry &e : *out) {
            e.modified = e.created = e.accessed = QDateTime();
            if (e.name.startsWith('B')) e.name = e.name.toLower();
            if (e.name.startsWith('C')) e.sizeExact = false;
        }
        return true;
    }
    QStringList attrLetterOrder() const override { return {"archive", "system", "hidden", "readonly"}; }
};
class PlainSizeVolume : public OddVolume {
public:
    using OddVolume::OddVolume;
    bool marksInexactSizes() const override { return false; }
};
// As a tape lists its files: in an order that means something (here the reverse of FAT's), and every file labelled
// with a name it shares ("SAME"), each told apart by its own name.
class LabelVolume : public fat::FsVolume {
public:
    using fat::FsVolume::FsVolume;
    fs::Caps caps() const override { fs::Caps c = fat::FsVolume::caps(); c.ordered = true; return c; }
    bool list(const fs::Path &dir, QVector<fs::Entry> *out, QString *err) const override {
        if (!fat::FsVolume::list(dir, out, err)) return false;
        std::sort(out->begin(), out->end(), [](const fs::Entry &a, const fs::Entry &b) { return a.name > b.name; });
        for (fs::Entry &e : *out) if (!e.isDir()) e.label = "SAME";
        return true;
    }
};

// A disc with damaged files: the ones named BAD something can't be read.
class DamagedVolume : public fat::FsVolume {
public:
    using fat::FsVolume::FsVolume;
    bool read(const fs::Path &p, QByteArray *out, QString *err) const override {
        if (!p.name().startsWith("BAD")) return fat::FsVolume::read(p, out, err);
        *err = "a sector is lost";
        return false;
    }
};

// As a tape may name its files: by their place in the list (F1, F2, F3 for A.TXT, B.TXT, C.TXT), so removing one
// renames the ones after it.
class SeqVolume : public fat::FsVolume {
public:
    using fat::FsVolume::FsVolume;
    fs::Caps caps() const override { fs::Caps c = fat::FsVolume::caps(); c.ordered = true; return c; }
    bool list(const fs::Path &dir, QVector<fs::Entry> *out, QString *err) const override {
        if (!fat::FsVolume::list(dir, out, err)) return false;
        std::sort(out->begin(), out->end(), [](const fs::Entry &a, const fs::Entry &b) { return a.name < b.name; });
        for (int i = 0; i < out->size(); ++i) (*out)[i].name = QString("F%1").arg(i + 1);
        return true;
    }
    bool stat(const fs::Path &p, fs::Entry *e, QString *err) const override { return fs::Volume::stat(p, e, err); }
    bool read(const fs::Path &p, QByteArray *out, QString *err) const override { return fat::FsVolume::read(real(p), out, err); }
    bool remove(const fs::Path &p, QString *err) override { return fat::FsVolume::remove(real(p), err); }
private:
    fs::Path real(const fs::Path &p) const {
        QVector<fs::Entry> l;
        QString e;
        fat::FsVolume::list(fs::Path(), &l, &e);
        std::sort(l.begin(), l.end(), [](const fs::Entry &a, const fs::Entry &b) { return a.name < b.name; });
        const int i = p.name().mid(1).toInt() - 1;
        return i >= 0 && i < l.size() ? fs::Path({l[i].name}) : p;
    }
};

// The image's behaviour is chosen by the second suffix of its file name: x.odd.img, x.ro.img (the mount is read-only),
// x.damaged.img (files that can't be read), x.label.img and x.seq.img (a tape's ways: labels; names that follow the order), x.whole.img (the whole image is,
// with a reason that says what to do), x.sdet.img / x.sasm.img / x.sfor.img (a double-sided disc whose side order was
// detected, assumed or forced) and x.cpm.img (the app() cpmdw gives for a layout that is not in the library).
class TestImage : public cli::OpenedImage {
public:
    QString mode;
    device::Container c;
    std::unique_ptr<device::Linear> lin;
    std::shared_ptr<fat::Volume> fv;
    fs::Disc d;
    bool systemTracks(int mount, const cli::SystemOptions &o, QJsonObject *r, QStringList *text, QString *err,
        int *exit) override {
        if (o.archiveAs == "taken" && !o.replace) {
            *err = "taken: use --replace"; *exit = cli::ExitConflict;
            return false;
        }
        (*r)["asked"] = QString("%1|%2|%3|%4|%5").arg(mount).arg(o.extractTo, o.archiveAs, o.note, o.dryRun ? "dry"
            : "");
        if (!o.put.isEmpty()) {
            QString e;
            (*r)["put"] = o.put;
            return lin->write(0, QByteArray(1, char(0xEB)), &e);
        }
        *text << "line one" << "line two";
        return true;
    }
    bool open(const QString &path, QString *err) {
        if (!c.open(path, err)) return false;
        c.setRawPadding(0, 0);
        lin.reset(new device::Linear(&c));
        fv = std::make_shared<fat::Volume>();
        if (!fv->attach(lin.get(), 0, quint32(c.rawFileSize()), err)) return false;
        d.setContainer(&c);
        std::shared_ptr<fs::Volume> vol = mode == "recsize" ? std::make_shared<PlainSizeVolume>(fv) : mode == "odd" ? std::make_shared<OddVolume>(fv)
                                        : mode == "label" ? std::make_shared<LabelVolume>(fv) : mode == "seq" ? std::make_shared<SeqVolume>(fv)
                                        : mode == "damaged" ? std::make_shared<DamagedVolume>(fv)
                                        : std::make_shared<fat::FsVolume>(fv);
        const bool ro = mode == "ro" || mode == "whole" || mode == "cpm";
        d.addMount({"DOS", vol, ro, mode == "ro" ? QString("reason of the volume") : ro ? readOnlyWhy() : QString()});
        return true;
    }
    fs::Disc &disc() override { return d; }
    // the image as it is, whatever the container asked for
    bool convertTo(const QString &out, const cli::ConvertOptions &, QJsonObject *, QString *err, int *exit) override {
        *exit = cli::ExitSave;
        return c.saveAs(out, device::Kind::Raw, err, {});
    }
    bool save(bool backup, QString *err) override { return d.commit([&] { device::Container::SaveOptions o; o.backup = backup; return o; }(), err); }
    QString volumeNote(int) const override { return mode == "recsize" ? QString("detected - see info") : QString(); }
    QString readOnlyWhy() const override { return mode == "whole" || mode == "cpm" ? QString("the whole image says so; use --thing") : QString(); }
    QJsonObject app() const override {
        QJsonObject o{{"name", "clitest"}};
        if (mode == "sdet" || mode == "sasm" || mode == "sfor")
            o["sides"] = QJsonObject{{"doubleSided", true}, {"order", "interleaved"}, {"confirmed", mode == "sdet"}, {"forced", mode == "sfor"}};
        if (mode == "cpm") {
            o["format"] = QJsonObject{{"name", "detected"}, {"origin", "detected"}, {"summary", "26x128, 77 trk"},
                                      {"diskdef", "diskdef detected\n  seclen 128\nend"}};
            o["confidence"] = "low";
            o["safeToWrite"] = false;
            o["why"] = "The directory is empty.";
            o["fromLibrary"] = false;
        }
        return o;
    }
};

class TestBackend : public cli::Backend {
public:
    fs::OtherApp self() const override { return fs::OtherApp{"clitest", "CLI test", "", ""}; }
    cli::OpenOutcome open(const QString &path, const cli::OpenOptions &o) override {
        cli::OpenOutcome out;
        device::Container c;
        QString err;
        if (!c.open(path, &err)) { out.status = cli::OpenOutcome::Failed; out.message = err; return out; }
        c.setRawPadding(0, 0);
        out.container = cli::containerInfo(path, c);
        fs::ProbeContext ctx;
        ctx.path = path;
        ctx.suffix = path.section('.', -1).toLower();
        ctx.container = &c;
        fat::Probe fp;
        cli::resolveVerdict(fs::detect(ctx, {&fp}), o.fs, &out);
        if (out.status != cli::OpenOutcome::Ok) return out;
        std::unique_ptr<TestImage> img(new TestImage);
        img->mode = QFileInfo(path).completeBaseName().section('.', -1);
        if (!img->open(path, &err)) { out.status = cli::OpenOutcome::Failed; out.message = err; return out; }
        out.image = std::move(img);
        return out;
    }
    QJsonArray archivedSystems(QStringList *text) const override { *text << "one"; return QJsonArray{"one"}; }
    QJsonArray formats() const override { return QJsonArray{QJsonObject{{"id", "pc720"}, {"name", "PC 720K"}}}; }
    bool create(const QString &file, const cli::NewOptions &n, QString *err, int *exit) override {
        if (n.format != "pc720") { *err = "unknown format " + n.format; *exit = cli::ExitUsage; return false; }
        spit(file, blankPc720());
        return true;
    }
    std::shared_ptr<xfer::HostPolicy> hostPolicy(const cli::GetOptions &, QString *, int *) override { return std::make_shared<xfer::HostPolicy>(); }
    bool readHost(const QStringList &paths, const cli::PutOptions &, QVector<TransferItem> *items, QStringList *, QString *err, int *exit) override {
        QVector<xfer::HostReadError> errors;
        QVector<TransferItem> got = xfer::readHost(paths, xfer::HostReadOptions(), &errors);
        if (cli::hostReadFailed(errors, err, exit)) return false;
        *items += got;
        return true;
    }
};

static int runConsole(int argc, char **argv) {
    TestBackend be;
    cli::AppInfo app;
    app.tool = "clitest";
    app.program.name = "CLI test";
    app.program.version = "0";
    app.backend = &be;
    app.options = QStringList{"system"};
    return runCli(argc - 1, argv + 1, app);          // argv[1] was "__cli"
}

// ------------------------------------------------------------------------------------------------ the driver

struct Run { int exit = -1; QByteArray out, err; QJsonObject json; };

// (only main() sets these, before anything reads them)
static QString g_self;                  // clazy:exclude=non-pod-global-static
static QString g_cwd;                   // clazy:exclude=non-pod-global-static

static QStringList g_prefix;            // clazy:exclude=non-pod-global-static
                                        // a command that runs the program as someone else (see "read-only messages")

static Run dwcli(const QStringList &args, const QByteArray &in = QByteArray(), bool epoch = true) {
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (epoch) { env.insert("SOURCE_DATE_EPOCH", "946684800"); }
    env.insert("TZ", "UTC");
    p.setProcessEnvironment(env);
    p.setWorkingDirectory(g_cwd);
    if (g_prefix.isEmpty()) p.start(g_self, QStringList{"__cli"} + args);
    else p.start(g_prefix.first(), g_prefix.mid(1) + QStringList{g_self, "__cli"} + args);
    if (!in.isEmpty()) p.write(in);
    p.closeWriteChannel();
    p.waitForFinished(60000);
    Run r;
    r.exit = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -2;
    r.out = p.readAllStandardOutput();
    r.err = p.readAllStandardError();
    if (args.contains("--json")) r.json = QJsonDocument::fromJson(r.out).object();
    return r;
}

static QByteArray digest(const QString &p) { return QCryptographicHash::hash(slurp(p), QCryptographicHash::Sha256); }

int main(int argc, char **argv) {
    if (argc > 1 && QByteArray(argv[1]) == "__cli") {
        QCoreApplication app(argc, argv);
        return runConsole(argc, argv);
    }
    QCoreApplication app(argc, argv);
    g_self = QCoreApplication::applicationFilePath();
    QTemporaryDir tmp;
    g_cwd = tmp.path();
    const QString d = tmp.path();
    const QString img = d + "/a.img";

    printf("usage, version, new\n");
    {
        Run r = dwcli({"--version"});
        CHECK(r.exit == 0 && r.out.startsWith("clitest 0 (DiskWranglerCore 1.23.0)"), "--version: " +
              QString(r.out.trimmed()));
        r = dwcli({"--password=x", "ls", "a.img"});      // an option a tool must ask for (AppInfo::options)
        CHECK(r.exit == 2 && !dwcli({"--help"}).out.contains("--password"), "--password isn't clitest's: exit " + QString::number(r.exit));
        r = dwcli({"rm", "--help"});
        CHECK(r.exit == 0 && r.out.startsWith("usage: clitest rm IMAGE PATH...") && r.out.contains("\noptions: -r, --recursive  --force\n"),
              "rm --help lists its options: " + QString(r.out));
        r = dwcli({"new", "--help"});       // a tool's own options only: clitest has no --stamps or --track0
        CHECK(r.exit == 0 && r.out.contains("--container=VALUE") && r.out.contains("--list") && !r.out.contains("--stamps") &&
              !r.out.contains("--track0"), "new --help lists only this tool's options: " + QString(r.out));
        r = dwcli({"mv", "--help"});
        CHECK(r.exit == 0 && !r.out.contains("options:"), "a command with no options lists none");
        r = dwcli({"--help"});
        CHECK(r.exit == 0 && r.out.contains("'man clitest'"), "--help points at the manual page");
        r = dwcli({});
        CHECK(r.exit == 2, "no command: exit 2");
        r = dwcli({"frobnicate", img});
        CHECK(r.exit == 2 && r.err.contains("unknown command"), "unknown command: exit 2");
        r = dwcli({"--json", "ls"});
        CHECK(r.exit == 2 && r.json["ok"] == false && r.json["error"].toObject().value("kind") == "usage", "usage error in JSON");
        r = dwcli({"ls", d + "/nothing.img"});
        CHECK(r.exit == 3, "missing image: exit 3");
        r = dwcli({"new", "--list", "--json"});
        CHECK(r.exit == 0 && r.json["result"].toObject().value("formats").toArray().size() == 1, "new --list");
        r = dwcli({"new", img, "--format=pc720", "--json"});
        CHECK(r.exit == 0 && r.json["ok"] == true && r.json["saved"] == true && QFileInfo::exists(img), "new makes the image: " + QString(r.err));
        r = dwcli({"new", img, "--format=pc720"});
        CHECK(r.exit == 5, "new over a file: exit 5 (conflict)");
        r = dwcli({"new", img, "--format=pc720", "--replace"});
        CHECK(r.exit == 0, "new --replace");
        r = dwcli({"new", img, "--format=pc720", "--replace", "--track0=padded"});
        CHECK(r.exit == 2, "new --track0 on a tool without it: exit 2 (usage)");
        const QString dry = d + "/dry.img";
        r = dwcli({"--dry-run", "new", dry, "--format=pc720"});
        CHECK(r.exit == 0 && !QFileInfo::exists(dry), "new --dry-run writes nothing");
    }

    printf("info, ls, check: the JSON envelope\n");
    {
        Run r = dwcli({"--json", "info", img});
        const QJsonObject o = r.json;
        CHECK(r.exit == 0 && o["schema"] == 1 && o["tool"] == "clitest" && o["command"] == "info" && o["ok"] == true && o["exit"] == 0 &&
                  o["error"].isNull() && o["dryRun"] == false && o["saved"] == false && o["image"] == img, "envelope fields: " + QString(r.out.left(300)));
        CHECK(!o["result"].toObject().value("volumes").toArray().isEmpty(), "info lists the volumes");
        r = dwcli({"--json", "ls", img});
        CHECK(r.exit == 0 && r.json["result"].toObject().value("entries").toArray().isEmpty(), "an empty disc lists nothing");
        r = dwcli({"--json", "check", img});
        CHECK(r.exit == 0 && r.json["ok"] == true, "check passes");
    }

    printf("put, get, round trips\n");
    {
        QDir().mkpath(d + "/h");
        spit(d + "/h/hello.txt", "hello\r\n");
        spit(d + "/h/big.bin", QByteArray(5000, 'b'));
        QDir().mkpath(d + "/h/tree/sub");
        spit(d + "/h/tree/sub/deep.dat", "deep");
        Run r = dwcli({"--json", "put", img, d + "/h/hello.txt", d + "/h/big.bin", d + "/h/tree", "/"});
        CHECK(r.exit == 0 && r.json["saved"] == true && !r.json["changes"].toArray().isEmpty(), "put files and a folder: " + QString(r.err));
        r = dwcli({"--json", "ls", img, "-R"});
        CHECK(r.exit == 0 && r.out.contains("HELLO.TXT") && r.out.contains("DEEP.DAT"), "ls -R shows them");
        QDir().mkpath(d + "/out");
        r = dwcli({"get", img, "HELLO.TXT", "BIG.BIN", "TREE", d + "/out"});
        CHECK(r.exit == 0 && slurp(d + "/out/HELLO.TXT") == "hello\r\n" && slurp(d + "/out/BIG.BIN") == QByteArray(5000, 'b') &&
                  slurp(d + "/out/TREE/SUB/DEEP.DAT") == "deep", "get round trip is byte-identical: " + QString(r.err));
        r = dwcli({"get", img, "HELLO.TXT", "-"});
        CHECK(r.exit == 0 && r.out == "hello\r\n", "get to - writes the bytes to stdout");
        r = dwcli({"get", img, "NOPE.TXT", d + "/out"});
        CHECK(r.exit == 3, "get of a missing file: exit 3");
    }

    printf("get from a disc with files that can't be read: the others, and which weren't\n");
    {
        const QString disc = d + "/x.damaged.img", h = d + "/dmg", to = d + "/dmgout";
        QDir().mkpath(h + "/sub");
        for (const char *n : {"good.txt", "bad.txt", "more.txt", "sub/bad2.txt", "sub/fine.txt"})
            spit(h + "/" + n, QByteArray("text of ") + n);
        CHECK(dwcli({"new", disc, "--format=pc720"}).exit == 0 &&
                  dwcli({"put", disc, h + "/good.txt", h + "/bad.txt", h + "/more.txt", h + "/sub", "/"}).exit == 0,
              "a disc with five files, two of them damaged");
        Run r = dwcli({"--json", "get", disc, "*", to});
        const QJsonArray unread = r.json["result"].toObject().value("unread").toArray();
        CHECK(r.exit == 1 && r.json["ok"] == false && r.json["error"].toObject().value("message").toString() ==
                  "2 files could not be read; the rest were extracted", "exit 1, and how many: " + QString(r.err));
        CHECK(unread.size() == 2 && unread[0].toObject().value("message").toString().contains("a sector is lost") &&
                  r.json["warnings"].toArray().size() == 2, "each is named with the reason");
        CHECK(slurp(to + "/GOOD.TXT") == "text of good.txt" && slurp(to + "/MORE.TXT") == "text of more.txt" &&
                  slurp(to + "/SUB/FINE.TXT") == "text of sub/fine.txt", "the others are written, in folders too");
        CHECK(!QFileInfo::exists(to + "/BAD.TXT") && !QFileInfo::exists(to + "/SUB/BAD2.TXT"),
              "nothing is written for the damaged ones");
        r = dwcli({"get", disc, "BAD.TXT", d + "/dmgnone"});
        CHECK(r.exit == 1 && r.err.contains("a sector is lost") && !QFileInfo::exists(d + "/dmgnone"),
              "only a damaged file asked for: its own error, and no folder made");
        r = dwcli({"get", disc, "BAD.TXT", "-"});
        CHECK(r.exit == 1 && r.out.isEmpty() && r.err.contains("a sector is lost"), "nor anything to standard output");
        r = dwcli({"copy", disc, img, "*"});
        CHECK(r.exit == 1 && !dwcli({"ls", img}).out.contains("MORE.TXT"), "copy still copies all or nothing");
        r = dwcli({"--json", "get", disc, "GOOD.TXT", d + "/dmgone"});
        CHECK(r.exit == 0 && !r.json["result"].toObject().contains("unread"),
              "no word of it when every file asked for is read");
    }

#ifndef Q_OS_WIN
    printf("a file on the computer that can't be written (deliberate changes 31 and 32)\n");
    {
        // small files: their bytes wait in memory, so the write itself seems to work
        const QString to = d + "/full";
        QDir().mkpath(to);
        spit(to + "/HELLO.TXT", "mine");
        g_prefix = QStringList{"sh", "-c", "trap '' XFSZ; ulimit -f 0; exec \"$0\" \"$@\""};    // no file may grow
        Run r = dwcli({"get", img, "HELLO.TXT", to, "--replace"});
        CHECK(r.exit == 1 && !r.err.isEmpty(), "get with no room: exit 1, and the reason: " + r.err);
        CHECK(slurp(to + "/HELLO.TXT") == "mine", "get --replace with no room: the file there is as it was");
        CHECK(QDir(to).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot) == QStringList{"HELLO.TXT"},
              "and nothing else is left there");
        g_prefix = QStringList{"sh", "-c", "exec \"$0\" \"$@\" >/dev/full"};
        if (QFileInfo::exists("/dev/full")) {
            r = dwcli({"get", img, "HELLO.TXT", "-"});
            CHECK(r.exit == 1 && !r.err.isEmpty(), "get to '-' with no room: exit 1, and the reason: " + r.err);
        }
        g_prefix.clear();
        if (QFileInfo::exists("/dev/full")) {
            r = dwcli({"get", img, "HELLO.TXT", to, "--replace", "--manifest=/dev/full"});
            CHECK(r.exit == 1 && !r.err.isEmpty(), "a manifest with no room: exit 1, and the reason: " + r.err);
        }
        spit(to + "/list.json", "old");
        r = dwcli({"get", img, "HELLO.TXT", to, "--replace", "--manifest=" + to + "/list.json"});
        CHECK(r.exit == 0 && slurp(to + "/list.json").startsWith("{"), "a manifest in the place of one there: " + r.err);
        CHECK(QDir(to).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size() == 2,
              "and nothing else is left there");
    }
#endif

    printf("one transaction, one save\n");
    {
        // get --manifest onto a file that is there (deliberate change 26)
        spit(d + "/list.json", "mine");
        const QString list = "--manifest=" + d + "/list.json", into = d + "/listed";
        for (const QString &skip : {QString("--quiet"), QString("--skip"), QString("--dry-run")}) {
            const Run m = dwcli({"get", img, "HELLO.TXT", into, list, skip});
            CHECK(m.exit == 5 && slurp(d + "/list.json") == "mine" && !QFileInfo::exists(into),
                  "get --manifest onto a file that is there, " + skip + ": exit 5, nothing written: " + m.err);
        }
        const Run m = dwcli({"get", img, "HELLO.TXT", into, list, "--replace"});
        CHECK(m.exit == 0 && slurp(d + "/list.json").contains("HELLO.TXT") && QFileInfo::exists(into + "/HELLO.TXT"),
              "with --replace it is written: " + QString(m.err));
    }
    {
        const QByteArray before = digest(img);
        Run r = dwcli({"--dry-run", "put", img, d + "/h/hello.txt", "/"});
        CHECK(digest(img) == before, "--dry-run leaves the image byte-identical (put onto an existing name: " + QString::number(r.exit) + ")");
        r = dwcli({"--dry-run", "rm", img, "BIG.BIN"});
        CHECK(r.exit == 0 && digest(img) == before && r.json.isEmpty(), "--dry-run rm changes nothing");
        r = dwcli({"rm", img, "BIG.BIN", "MISSING.TXT"});
        CHECK(r.exit == 3 && digest(img) == before, "a missing second file abandons the run: the first rm isn't saved");
        r = dwcli({"put", img, d + "/h/hello.txt", "/"});
        CHECK(r.exit == 5 && digest(img) == before, "put over an existing file: exit 5, nothing written");
        r = dwcli({"put", img, d + "/h/hello.txt", "/", "--skip"});
        CHECK(r.exit == 0 && digest(img) == before, "--skip leaves the existing file and saves nothing new");
        spit(d + "/h/hello.txt", "hello again\r\n");
        r = dwcli({"put", img, d + "/h/hello.txt", "/", "--replace"});
        CHECK(r.exit == 0 && digest(img) != before, "--replace");
        r = dwcli({"get", img, "HELLO.TXT", "-"});
        CHECK(r.out == "hello again\r\n", "the new contents");
#ifdef Q_OS_UNIX
        // get: a name in the destination that is a symbolic link, to a file and to nothing (deliberate change 24)
        QDir().mkpath(d + "/links");
        spit(d + "/linked", "the file linked to");
        for (const QString &to : {QString("linked"), QString("nowhere")}) {
            const QString link = d + "/links/HELLO.TXT";
            QFile::remove(link);
            CHECK(QFile::link(d + "/" + to, link), "a link to " + to);
            r = dwcli({"get", img, "HELLO.TXT", d + "/links"});
            CHECK(r.exit == 5 && QFileInfo(link).isSymLink(), "get onto it: a conflict, as for any name there");
            r = dwcli({"get", img, "HELLO.TXT", d + "/links", "--replace"});
            QFile got(link);
            CHECK(r.exit == 0 && !QFileInfo(link).isSymLink() && got.open(QIODevice::ReadOnly) &&
                      got.readAll() == "hello again\r\n", "get --replace: the link to " + to + " is now the file");
        }
        // new, convert and get --manifest onto such a link: the same (deliberate change 28)
        const QStringList kinds = {"new", "convert", "manifest"};
        for (const QString &kind : kinds) {
            for (const QString &to : {QString("linked"), QString("nowhere")}) {
                const QString link = d + "/links/" + kind + "-" + to;
                CHECK(QFile::link(d + "/" + to, link), kind + ": a link to " + to);
                const QStringList cmd = kind == "new"       ? QStringList{"new", link, "--format=pc720"}
                                        : kind == "convert" ? QStringList{"convert", img, link, "--container=imd"}
                                                            : QStringList{"get", img, "HELLO.TXT", d + "/links/" + to,
                                                                          "--manifest=" + link};
                for (const QStringList &more : {QStringList(), QStringList{"--dry-run"}}) {
                    r = dwcli(cmd + more);
                    CHECK(r.exit == 5 && QFileInfo(link).symLinkTarget() == d + "/" + to &&
                              !QFileInfo::exists(d + "/nowhere"),
                          "without --replace: exit 5, nothing written: " + QString(r.err));
                }
                r = dwcli(cmd + QStringList{"--dry-run", "--replace"});
                CHECK(r.exit == 0 && QFileInfo(link).isSymLink() && !QFileInfo::exists(d + "/nowhere"),
                      "a dry run leaves the link");
                r = dwcli(cmd + QStringList{"--replace"});
                CHECK(r.exit == 0 && !QFileInfo(link).isSymLink() && QFileInfo(link).size() > 0,
                      "--replace: the link is now the file: " + QString(r.err));
                CHECK(!QFileInfo::exists(d + "/nowhere") && slurp(d + "/linked") == "the file linked to",
                      "nothing written where it pointed");
                QFile::remove(d + "/nowhere");             // (each kind by itself, whatever the one before did)
                spit(d + "/linked", "the file linked to");
            }
        }
        const QString self = d + "/links/self";
        CHECK(QFile::link(img, self) &&
                  dwcli({"convert", img, self, "--container=imd", "--replace"}).exit == 2 &&
                  QFileInfo(self).isSymLink(),
              "convert onto a link to the image itself: refused as before");
        const QString folder = d + "/links/folder";
        CHECK(QDir().mkpath(d + "/afolder") && QFile::link(d + "/afolder", folder), "a link to a folder");
        r = dwcli({"get", img, "HELLO.TXT", d + "/links/f", "--manifest=" + folder, "--replace"});
        CHECK(r.exit == 0 && !QFileInfo(folder).isSymLink() && QFileInfo(folder).isFile() &&
                  QDir(d + "/afolder").isEmpty(),
              "get --manifest --replace: a link to a folder is replaced too");
        QFile linked(d + "/linked");
        CHECK(linked.open(QIODevice::ReadOnly) && linked.readAll() == "the file linked to" &&
                  !QFileInfo::exists(d + "/nowhere"), "nothing written where the links pointed");
#endif
    }

    printf("mkdir, mv, rm, script\n");
    {
        Run r = dwcli({"mkdir", img, "A/B/C", "-p"});
        CHECK(r.exit == 0, "mkdir -p: " + QString(r.err));
        r = dwcli({"get", img, "A", d + "/dryget", "--dry-run"});
        CHECK(r.exit == 0 && !QFileInfo::exists(d + "/dryget"), "get --dry-run makes nothing, not even the folder: " + QString(r.err));
        r = dwcli({"get", img, "A", d + "/emptyget"});
        CHECK(r.exit == 0 && QFileInfo(d + "/emptyget/A/B/C").isDir(), "get keeps a directory with nothing in it: " + QString(r.err));
        r = dwcli({"mv", img, "HELLO.TXT", "A/HI.TXT"});
        CHECK(r.exit == 0 || r.exit == 6, "mv (FAT has no moves between directories: exit 6 is the answer there): " + QString::number(r.exit));
        r = dwcli({"mv", img, "A", "Z"});
        CHECK(r.exit == 0, "mv renames a directory: " + QString(r.err));
        r = dwcli({"rm", img, "Z"});
        CHECK(r.exit == 6, "rm of a directory needs -r (exit 6): " + QString::number(r.exit));
        r = dwcli({"rm", img, "Z", "-r"});
        CHECK(r.exit == 0, "rm -r");
        const QByteArray before = digest(img);
        const QByteArray bad = "mkdir NEW1\nrm NOPE.TXT\nmkdir NEW2\n";
        r = dwcli({"--json", "script", img, "-"}, bad);
        CHECK(r.exit == 3 && digest(img) == before, "a failing script line abandons the whole run, image untouched (exit " + QString::number(r.exit) + ")");
        CHECK(r.json["error"].toObject().value("message").toString().contains("script line 2"), "and the message names the line");
        const QByteArray good = "mkdir NEW1\n# comment\n\nmkdir NEW2\n";
        r = dwcli({"--json", "script", img, "-"}, good);
        CHECK(r.exit == 0 && r.json["saved"] == true && r.json["result"].toObject().value("lines").toArray().size() == 2, "a good script is one save");
        r = dwcli({"script", img, "-"}, "new foo\n");
        CHECK(r.exit == 2, "new can't be in a script");
    }

    printf("repeatable output: SOURCE_DATE_EPOCH\n");
    {
        const QString a = d + "/r1.img", b = d + "/r2.img";
        for (const QString &f : {a, b}) {
            dwcli({"new", f, "--format=pc720"});
            dwcli({"put", f, d + "/h/hello.txt", "/"});
        }
        CHECK(digest(a) == digest(b), "two runs on the same input give the same image");
    }

    printf("text output: the ls layout\n");
    {
        // three files of 5, 12 and 123 bytes, a directory with a file in it, and attributes in all combinations
        const QString t = d + "/txt.img";
        spit(d + "/h/a.txt", "12345");
        spit(d + "/h/b.txt", "123456789012");
        spit(d + "/h/c.txt", QByteArray(123, 'x'));
        spit(d + "/h/z.txt", "zz");
        dwcli({"new", t, "--format=pc720"});
        dwcli({"put", t, d + "/h/a.txt", d + "/h/b.txt", d + "/h/c.txt", "/"});
        Run r = dwcli({"ls", t});
        QStringList l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        const QJsonObject vi = dwcli({"--json", "info", t}).json.value("result").toObject().value("volumes").toArray().at(0).toObject().value("info").toObject();
        const qint64 total = qint64(vi["total"].toDouble()), freeB = qint64(vi["free"].toDouble());
        CHECK(r.exit == 0 && l.value(0) == QString("dos: DOS, %1 used, %2 free").arg(total - freeB).arg(freeB), "the header names the volume, its label, used and free: " + l.value(0));
        CHECK(l.size() == 4 && l[1] == "/A.TXT  A       5  2000-01-01 00:00", "no directory: no TYPE column (FAT sets the archive bit on new files): " + l.value(1));
        const QString plain = d + "/plain.img";
        QFile::copy(t, plain);
        dwcli({"attr", plain, "A.TXT", "B.TXT", "C.TXT", "--set", "archive=0"});
        r = dwcli({"ls", plain});
        l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        CHECK(l.size() == 4 && l[1] == "/A.TXT          5  2000-01-01 00:00" && l[3] == "/C.TXT        123  2000-01-01 00:00",
              "no directory and no attribute set: no TYPE column, but the ATTRIBUTES column stays (blank, as wide as the letters): " + l.value(1));

        dwcli({"mkdir", t, "DIR"});
        dwcli({"put", t, d + "/h/z.txt", "/DIR"});
        dwcli({"attr", t, "A.TXT", "--set", "readonly=1", "--set", "archive=1"});
        dwcli({"attr", t, "B.TXT", "--set", "hidden=1"});
        dwcli({"attr", t, "C.TXT", "--set", "system=1", "--set", "readonly=1", "--set", "hidden=1", "--set", "archive=1"});
        r = dwcli({"ls", t});
        l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        CHECK(l.size() == 5, "a header and four entries: " + QString::number(l.size()));
        CHECK(l.value(1) == "/A.TXT     RA      5  2000-01-01 00:00", "name, blank type, attributes in the volume's order (FAT: R H S A), size right-aligned, date: " + l.value(1));
        CHECK(l.value(2) == "/B.TXT     HA     12  2000-01-01 00:00", "hidden and archive: " + l.value(2));
        CHECK(l.value(3) == "/C.TXT     RHSA  123  2000-01-01 00:00", "all four letters: " + l.value(3));
        CHECK(l.value(4) == "/DIR    D             2000-01-01 00:00", "a directory has D, a blank size and no attributes set: " + l.value(4));
        r = dwcli({"ls", t, "-R"});
        l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        CHECK(l.size() == 6 && l.value(4).startsWith("/DIR  ") && l.value(5) == "/DIR/Z.TXT     A       2  2000-01-01 00:00",
              "-R lists a directory and then its contents, one header, names padded to the widest: " + l.value(5));
        r = dwcli({"ls", t, "-d", "DIR"});
        CHECK(r.exit == 0 && QString::fromUtf8(r.out) == "/DIR  D        2000-01-01 00:00\n", "-d: the node itself, no header, no SIZE column, the attribute column kept: " + QString(r.out));
        r = dwcli({"--quiet", "ls", t});
        CHECK(r.exit == 0 && r.out.isEmpty(), "-q: no text");
        r = dwcli({"--json", "ls", t});
        CHECK(r.exit == 0 && r.json["result"].toObject().value("entries").toArray().size() == 4 &&
                  r.json["result"].toObject().value("entries").toArray().at(0).toObject().value("attrs").toObject().value("readonly") == true, "the JSON is as before");

        // volume order is not name order, case is ignored, a size that is only to a record has ~ (counted in the width),
        // no dates, the volume's own letter order
        const QString odd = d + "/x.odd.img";
        QFile::copy(t, odd);
        r = dwcli({"ls", odd});
        l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        CHECK(l.size() == 5, "odd: a header and four entries");
        CHECK(l.value(1) == "/A.TXT     AR       5", "odd: sorted by name, the letters in the order the volume asks for (A S H R), no DATE column: " + l.value(1));
        CHECK(l.value(2) == "/b.txt     AH      12", "odd: lower case sorts with upper case: " + l.value(2));
        CHECK(l.value(3) == "/C.TXT     ASHR  ~123", "odd: ~ marks a size known only to a record, and counts in the width: " + l.value(3));
        CHECK(l.value(4) == "/DIR    D", "odd: trailing spaces are trimmed: " + l.value(4));
        const QString plainSize = d + "/x.recsize.img";
        QFile::copy(t, plainSize);
        r = dwcli({"ls", plainSize});
        l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        CHECK(l.value(3) == "/C.TXT     ASHR  123", "a volume that says so shows a size known only to a record as the plain number: " + l.value(3));
        CHECK(l.value(0).startsWith("dos: DOS (detected - see info), "), "the header carries the volume's note: " + l.value(0));
        r = dwcli({"--json", "ls", odd});
        const QJsonArray en = r.json["result"].toObject().value("entries").toArray();
        CHECK(en.size() == 4 && en[0].toObject().value("display") == "/DIR" && en[3].toObject().value("display") == "/A.TXT",
              "odd: the JSON keeps the order the volume lists them in");
    }

    printf("ordered volumes and labels (a tape's files)\n");
    {
        const QString t = d + "/x.label.img";
        QDir().mkpath(d + "/l");
        spit(d + "/l/a.txt", "aaa");
        spit(d + "/l/b.txt", "bbb");
        spit(d + "/l/c.txt", "ccc");
        dwcli({"new", t, "--format=pc720"});
        dwcli({"put", t, d + "/l/a.txt", d + "/l/b.txt", d + "/l/c.txt", "/"});
        Run r = dwcli({"ls", t});
        const QStringList l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        CHECK(r.exit == 0 && l.size() == 4 && l[1].startsWith("/SAME ") && l[2].startsWith("/SAME ") && l[3].startsWith("/SAME "),
              "ls shows each entry by its label: " + l.join(" | "));
        CHECK(l.size() == 4 && l[1].contains(" 3  ") && l[3].contains(" 3  "), "  (each with its own size)");
        r = dwcli({"--json", "ls", t});
        const QJsonArray es = r.json["result"].toObject().value("entries").toArray();
        CHECK(es.size() == 3 && es[0].toObject().value("label") == "SAME" && es[0].toObject().value("name") == "C.TXT", "JSON: the label beside the name");
        CHECK(es.size() == 3 && es[1].toObject().value("name") == "B.TXT" && es[2].toObject().value("name") == "A.TXT",
              "ls keeps the order the volume lists, not sorted (JSON names: C.TXT, B.TXT, A.TXT)");
        r = dwcli({"--json", "ls", img});
        CHECK(!r.out.contains("\"label\""), "no label key where a volume gives none");
        const QString out = d + "/lout";
        QDir().mkpath(out);
        r = dwcli({"get", t, "/", out});
        QStringList got = QDir(out).entryList(QDir::Files, QDir::Name);
        CHECK(r.exit == 0 && got == QStringList({"A.TXT", "B.TXT", "C.TXT"}) && slurp(out + "/B.TXT") == "bbb",
              "get: three files called SAME arrive under their own names: " + got.join(","));
        // names that follow the order: rm F1 F3 removes the first and the third, last first (F3 then F1), so the
        // second file is the one left; in the order given, removing F1 would make the third F2 and F3 nothing
        const QString q = d + "/x.seq.img";
        dwcli({"new", q, "--format=pc720"});
        dwcli({"put", q, d + "/l/a.txt", d + "/l/b.txt", d + "/l/c.txt", "/"});
        r = dwcli({"--json", "rm", q, "F1", "F3", "F1"});
        Run g = dwcli({"get", q, "F1", "-"});
        CHECK(r.exit == 0 && r.json["result"].toObject().value("removed").toInt() == 2 && g.out == "bbb",
              QString("rm on an ordered volume: last first (removed %1, left \"%2\")").arg(r.json["result"].toObject().value("removed").toInt())
                  .arg(QString::fromLatin1(g.out)));
    }

    printf("text output: info\n");
    {
        const QString t = d + "/txt.img";
        Run r = dwcli({"info", t});
        const QStringList l = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        const QJsonObject o = dwcli({"--json", "info", t}).json.value("result").toObject();
        const QJsonObject vi = o["volumes"].toArray().at(0).toObject().value("info").toObject();
        const qint64 total = qint64(vi["total"].toDouble()), freeB = qint64(vi["free"].toDouble());
        const QString tier = o["chosen"].toObject().value("tier").toString();
        CHECK(r.exit == 0 && l.size() == 5, "five lines: " + QString::number(l.size()));
        CHECK(l.value(0) == "container: raw, 737280 bytes", "the container: " + l.value(0));
        CHECK(l.value(1) == QString("detection: open: %1 (%2)").arg(o["chosen"].toObject().value("description").toString(), tier), "the detection: " + l.value(1));
        CHECK(l.value(2) == QString("reading: %1, safe to write").arg(tier), "the reading (no format, no sides line from a backend that has neither): " + l.value(2));
        CHECK(l.value(3) == "volume dos: DOS (fat)", "the volume: " + l.value(3));
        CHECK(l.value(4) == QString("  %1 used, %2 free, %3 bytes").arg(total - freeB).arg(freeB).arg(total), "its space: " + l.value(4));

        const QStringList sideModes{"sdet", "sasm", "sfor"};
        for (const QString &mode : sideModes) {
            const QString m = d + "/s." + mode + ".img";
            QFile::copy(t, m);
            r = dwcli({"info", m});
            const QStringList x = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
            const QString how = mode == "sdet" ? "detected" : mode == "sasm" ? "assumed" : "forced";
            CHECK(r.exit == 0 && x.value(2) == "sides: interleaved, " + how && x.value(3).startsWith("reading: "), "sides line, " + how + ": " + x.value(2));
        }

        const QString c = d + "/c.cpm.img";
        QFile::copy(t, c);
        r = dwcli({"info", c});
        QStringList x = QString::fromUtf8(r.out).split('\n', Qt::SkipEmptyParts);
        CHECK(x.value(2) == "format: custom, not in the library" && x.value(3) == "  26x128, 77 trk", "format with its origin and summary indented: " + x.value(2));
        CHECK(x.value(4) == "reading: low, read-only" && x.value(5) == "  The directory is empty." && x.value(6) == "  the whole image says so; use --thing",
              "a read-only reading: the reason, then the instruction: " + x.value(4));
        CHECK(x.value(7) == "definition:" && x.value(8) == "  diskdef detected" && x.value(10) == "  end" && x.value(11) == "  To change this disc, save the definition to a file, give it a name," && x.value(12) == "  and pass --diskdefs=FILE --format=NAME with each command.",
              "a layout that is not in the library: its definition, then what to do: " + x.value(8));
        CHECK(x.value(13) == "volume dos: DOS (fat), read-only", "the volume says it is read-only (the reading has said why): " + x.value(13));
    }

    printf("text output: read-only messages, exit 4\n");
    {
        const QString t = d + "/txt.img";
        auto msg = [](const Run &r) { return r.json["error"].toObject().value("message").toString(); };
        const QString ro = d + "/v.ro.img", whole = d + "/w.whole.img";
        QFile::copy(t, ro);
        QFile::copy(t, whole);
        Run r = dwcli({"--json", "put", ro, d + "/h/z.txt", "/"});
        CHECK(r.exit == 6 && msg(r) == "read-only: dos: reason of the volume", "a volume the disc mounts read-only: its name and its reason: " + msg(r));
        r = dwcli({"ls", ro});
        CHECK(r.exit == 0 && QString::fromUtf8(r.out).startsWith("dos: DOS") && QString::fromUtf8(r.out).section('\n', 0, 0).endsWith(", read-only"), "ls: the header says read-only: " + QString(r.out).section('\n', 0, 0));
        r = dwcli({"--json", "put", whole, d + "/h/z.txt", "/"});
        CHECK(r.exit == 6 && msg(r) == "read-only: the whole image says so; use --thing", "the whole image: the reason alone, it says what to do: " + msg(r));
        r = dwcli({"--json", "rm", whole, "A.TXT"});
        CHECK(r.exit == 6 && msg(r) == "read-only: the whole image says so; use --thing", "every command that changes the disc says so: " + msg(r));
        r = dwcli({"--json", "get", whole, "A.TXT", d + "/out"});
        CHECK(r.exit == 0, "a read command works on a read-only disc");

        // an image file that can't be written: someone else's file when this runs as root, else a file with no w bit
        const QString un = d + "/u.img";
        QFile::copy(t, un);
        QFile f(un);
        if (geteuid() == 0) {
            QFile::setPermissions(d, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadOther | QFile::ExeOther);
            f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadOther);
            g_prefix = QStringList{"setpriv", "--reuid=65534", "--regid=65534", "--clear-groups"};
        } else {
            f.setPermissions(QFile::ReadOwner);
        }
        r = dwcli({"--version"});
        if (r.exit == 0) {
            r = dwcli({"--json", "put", un, d + "/h/z.txt", "/"});
            CHECK(r.exit == 6 && msg(r) == "read-only: the image file can't be written", "the image file can't be written: " + msg(r));
            r = dwcli({"ls", un});
            CHECK(r.exit == 0 && QString::fromUtf8(r.out).section('\n', 0, 0).endsWith(", read-only"), "ls: the header says read-only: " + QString(r.out).section('\n', 0, 0));
            r = dwcli({"info", un});
            CHECK(r.exit == 0 && QString::fromUtf8(r.out).section('\n', 0, 0) == "container: raw, 737280 bytes, read-only", "info: the container is read-only: " + QString(r.out).section('\n', 0, 0));
        } else {
            printf("  skipped: the program can't be run as someone else here (%d)\n", r.exit);
        }
        g_prefix.clear();

        // a disc with errors: a file that has a size and no clusters
        const QString bad = d + "/bad.img";
        dwcli({"new", bad, "--format=pc720"});
        dwcli({"put", bad, d + "/h/a.txt", "/"});
        QByteArray raw = slurp(bad);
        const int rootDir = 7 * 512;                                 // 1 reserved sector, two FATs of 3 sectors
        const bool found = raw.mid(rootDir, 11) == "A       TXT";
        raw[rootDir + 26] = 0; raw[rootDir + 27] = 0;                // its first cluster
        spit(bad, raw);
        const QByteArray before = digest(bad);
        r = dwcli({"--json", "check", bad});
        CHECK(found && r.exit == 4, "check finds the error: exit " + QString::number(r.exit));
        r = dwcli({"--json", "put", bad, d + "/h/z.txt", "/"});
        CHECK(r.exit == 4 && r.json["error"].toObject().value("kind") == "check" && msg(r) == "dos has errors (see check), so nothing was changed" && digest(bad) == before,
              "a change to a disc with errors: exit 4 and nothing written: " + msg(r));
        r = dwcli({"ls", bad});
        CHECK(r.exit == 0 && !QString::fromUtf8(r.out).section('\n', 0, 0).endsWith(", read-only"), "a read command still works, and the disc isn't called read-only");
    }

    printf("map and wipe\n");
    {
        auto msg = [](const Run &r) { return r.json["error"].toObject().value("message").toString(); };
        const QString m = d + "/map.img";
        dwcli({"new", m, "--format=pc720"});
        QDir().mkpath(d + "/mw");
        spit(d + "/mw/keep.txt", QByteArray(3000, 'k'));
        spit(d + "/mw/gone.txt", QByteArray(2500, 'g'));
        dwcli({"put", m, d + "/mw/gone.txt", d + "/mw/keep.txt", "/"});
        Run r = dwcli({"rm", m, "/GONE.TXT"});
        CHECK(r.exit == 0, "a file put and deleted");
        r = dwcli({"--json", "map", m});
        const QJsonObject res = r.json["result"].toObject();
        const QJsonArray tracks = res["tracks"].toArray();
        QString all;
        for (const QJsonValue &t : tracks) all += t.toObject().value("use").toString();
        bool deletedOwner = false, keepOwner = false;
        const auto owners = res["owners"].toArray();
        for (const QJsonValue &o : owners) {
            deletedOwner = deletedOwner || (o.toObject().value("deleted").toBool() && o.toObject().value("path").toString() == "/?ONE.TXT");
            keepOwner = keepOwner || o.toObject().value("path").toString() == "/KEEP.TXT";
        }
        CHECK(r.exit == 0 && res["synthetic"].toBool() && tracks.size() == 180 && tracks[0].toObject().value("size").toInt() == 256 &&
                  all.size() == 2880, QString("map --json: a raw file with no layout, drawn as 180 tracks of 16 (%1 tracks)").arg(tracks.size()));
        CHECK(all.startsWith("BB") && all.contains('M') && all.contains('D') && all.count('#') == 12 && all.count('x') == 12 && keepOwner && deletedOwner,
              "boot sector, FATs, root, KEEP.TXT's 12 sectors, ?ONE.TXT's 12 deleted ones");
        CHECK(res["totals"].toObject().value("file").toObject().value("sectors").toInt() == 12 && res["units"].toArray().at(0).toObject().value("unit") == "sector", "totals and units");
        r = dwcli({"map", m});
        CHECK(r.exit == 0 && r.out.contains("(the image has no tracks of its own: drawn as tracks of 16 sectors)") &&
                  r.out.contains("\n  0/0  BB") && r.out.contains("# file") && r.out.contains("deleted file: 12 sector(s), 3072 bytes"),
              "map: the grid, the legend, the totals: " + QString(r.out.left(300)));
        // runs: the same map, a line per stretch of one kind and owner (what a hard disc gets without asking)
        r = dwcli({"--json", "map", m, "--runs"});
        const QJsonArray runs = r.json["result"].toObject().value("runs").toArray();
        int covered = 0, next = 0;
        bool joined = true, keepRun = false;
        QString prev;
        for (const QJsonValue &v : runs) {
            const QJsonObject o = v.toObject();
            joined = joined && o["first"].toInt() == next;
            next = o["first"].toInt() + o["count"].toInt();
            covered += o["count"].toInt();
            const QString key = o["use"].toString() + "/" + QString::number(o["owner"].toInt());
            joined = joined && key != prev;
            prev = key;
            if (o["use"] == "file" && o["count"].toInt() == 12) keepRun = true;
        }
        CHECK(r.exit == 0 && !r.json["result"].toObject().contains("tracks") && r.json["result"].toObject().value("sectors").toInt() == 2880 &&
                  covered == 2880 && joined && keepRun && runs[0].toObject().value("use") == "system" && runs[0].toObject().value("from") == "0/0/0",
              QString("map --runs --json: %1 runs, end to end, none like the one before").arg(runs.size()));
        r = dwcli({"map", m, "--runs"});
        CHECK(r.exit == 0 && r.out.startsWith("(2880 sectors, as runs") && r.out.contains("file") && r.out.contains("/KEEP.TXT") &&
                  r.out.contains("deleted file") && r.out.contains("?ONE.TXT (deleted)"), "map --runs: " + QString(r.out.left(400)));
        r = dwcli({"map", m, "--runs", "--tracks"});
        CHECK(r.exit == 2 && r.err.contains("give one"), "--runs and --tracks: exit 2");
        const QByteArray before = digest(m);
        r = dwcli({"--json", "--dry-run", "wipe", m});
        const int dry = r.json["result"].toObject().value("sectors").toInt();
        CHECK(r.exit == 0 && !r.json["saved"].toBool() && digest(m) == before && dry > 0 && r.json["result"].toObject().value("entries").toInt() == 1,
              QString("wipe --dry-run: %1 sectors, 1 entry, nothing written").arg(dry));
        r = dwcli({"wipe", m, "--fill=zz"});
        CHECK(r.exit == 2 && r.err.contains("--fill is a byte in hex"), "--fill=zz: exit 2");
        r = dwcli({"--json", "wipe", m, "--fill=0xE5"});
        CHECK(r.exit == 0 && r.json["saved"].toBool() && r.json["result"].toObject().value("sectors").toInt() == dry &&
                  r.json["result"].toObject().value("fill") == "E5" && r.json["changes"].toArray().size() == 1, "wipe: saved, as the dry run said");
        r = dwcli({"--json", "map", m});
        all.clear();
        const auto trackList = r.json["result"].toObject().value("tracks").toArray();
        for (const QJsonValue &t : trackList) all += t.toObject().value("use").toString();
        CHECK(!all.contains('x') && !all.contains('o') && all.count('#') == 12, "the map afterwards: no deleted file, no old data, KEEP.TXT as it was");
        QDir().mkpath(d + "/mwout");
        r = dwcli({"get", m, "/KEEP.TXT", d + "/mwout"});
        CHECK(r.exit == 0 && slurp(d + "/mwout/KEEP.TXT") == QByteArray(3000, 'k'), "KEEP.TXT reads the same");
        r = dwcli({"--json", "wipe", m});
        CHECK(r.exit == 0 && !r.json["saved"].toBool() && r.json["result"].toObject().value("sectors").toInt() == 0 &&
                  r.json["result"].toObject().value("entries").toInt() == 0, "a second wipe: nothing to do, nothing saved");
        r = dwcli({"wipe", m, "--fill=00", "--keep-deleted"});
        CHECK(r.exit == 0 && r.out.startsWith(QString("%1 sector(s) filled with 00").arg(dry).toUtf8()), "wipe --fill=00: " + QString(r.out));
        const QString ro = d + "/map.ro.img";
        QFile::copy(m, ro);
        r = dwcli({"--json", "wipe", ro});
        CHECK(r.exit == 6 && msg(r).startsWith("nothing on the disc can be cleared (DOS: reason of the volume)"), "a read-only volume: exit 6: " + msg(r));
    }

    printf("system (core v1.21.0): what it hands the program, and its usage errors\n");
    {
        const QString m = d + "/sys.img";
        dwcli({"new", m, "--format=pc720"});
        const auto asked = [](const Run &r) { return r.json["result"].toObject().value("asked").toString(); };
        Run r = dwcli({"system", m});
        CHECK(r.exit == 0 && QString::fromUtf8(r.out).split('\n').mid(0, 2) == QStringList({"line one", "line two"}),
              "its text: " + QString(r.out));
        r = dwcli({"--json", "system", m});
        CHECK(r.exit == 0 && asked(r) == "0||||" && !r.json["saved"].toBool(), "nothing asked for: " + asked(r));
        r = dwcli({"--json", "--dry-run", "system", m, "--extract=out", "--archive=a name", "--note=a note"});
        CHECK(r.exit == 0 && asked(r) == "0|out|a name|a note|dry", "everything asked for: " + asked(r));
        r = dwcli({"--json", "system", m, "--archive=taken"});
        CHECK(r.exit == 5, "a refusal has the program's exit code");
        CHECK(dwcli({"--json", "system", m, "--archive=taken", "--replace"}).exit == 0, "--replace");
        CHECK(dwcli({"system", m, "--note=x"}).exit == 2, "--note without --archive: exit 2");
        CHECK(dwcli({"system", m, "--archive= "}).exit == 2 && dwcli({"system", m, "--extract="}).exit == 2,
              "empty values: exit 2");
        CHECK(dwcli({"system", m, "--vol=nope"}).exit == 2, "no such volume: exit 2");
        CHECK(dwcli({"system", m, "--put=x", "--archive=y"}).exit == 2 && dwcli({"system", m, "--put="}).exit == 2,
              "--put goes by itself, with a name: exit 2");
        r = dwcli({"--json", "system", m, "--put=mine"});
        CHECK(r.exit == 0 && r.json["changes"].toArray().at(0).toObject().value("op") == "system", "--put is a change");
        r = dwcli({"--json", "system", "--list"});
        CHECK(r.exit == 0 && r.json["result"].toObject().value("systems").toArray().size() == 1,
              "--list, without an image");
        CHECK(dwcli({"system", m, "--list"}).exit == 2, "--list takes no image: exit 2");
    }

    printf("undelete and ls --deleted (core v1.8.0)\n");
    {
        auto msg = [](const Run &r) { return r.json["error"].toObject().value("message").toString(); };
        const QString m = d + "/und.img";
        dwcli({"new", m, "--format=pc720"});
        QDir().mkpath(d + "/ud");
        QByteArray one(5000, 0), two(1500, 0);
        for (int i = 0; i < one.size(); ++i) one[i] = char(i * 7);
        for (int i = 0; i < two.size(); ++i) two[i] = char(i * 13 + 1);
        spit(d + "/ud/one.bin", one);
        spit(d + "/ud/two.bin", two);
        spit(d + "/ud/three.bin", QByteArray(700, 't'));
        dwcli({"mkdir", m, "/SUB"});
        dwcli({"put", m, d + "/ud/one.bin", d + "/ud/two.bin", d + "/ud/three.bin", "/"});
        Run r = dwcli({"rm", m, "/ONE.BIN", "/TWO.BIN"});
        CHECK(r.exit == 0, "two files put and deleted");
        r = dwcli({"ls", m, "--deleted"});
        const QStringList lines = QString::fromUtf8(r.out).trimmed().split('\n');
        CHECK(r.exit == 0 && lines.size() == 3 && lines.value(1) == "/?NE.BIN  5000  can be undeleted" &&
                  lines.value(2) == "/?WO.BIN  1500  can be undeleted", "ls --deleted: " + QString(r.out));
        r = dwcli({"--json", "ls", m, "--deleted"});
        const QJsonArray e = r.json["result"].toObject().value("entries").toArray();
        CHECK(r.exit == 0 && e.size() == 2 && e[0].toObject().value("path") == "/?NE.BIN" && e[0].toObject().value("restorable").toBool() &&
                  e[0].toObject().value("ask").toArray() == QJsonArray{"name"} && e[0].toObject().value("size").toInt() == 5000, "ls --deleted --json");
        r = dwcli({"ls", m, "--deleted", "/"});
        CHECK(r.exit == 2, "ls --deleted takes no PATH: exit 2");
        r = dwcli({"--json", "undelete", m, "/?NE.BIN"});
        CHECK(r.exit == 2 && msg(r).contains("--as=NAME"), "the lost character must be given: exit 2: " + msg(r));
        r = dwcli({"--json", "undelete", m, "/NOPE.BIN", "--as=NOPE.BIN"});
        CHECK(r.exit == 3, "no such deleted file: exit 3");
        r = dwcli({"--json", "undelete", m, "?NE.BIN", "--as=TWO.BIN", "--user=3"});
        CHECK(r.exit == 2, "--user on a filesystem that keeps none... is a usage error here (clitest has no --user): exit 2");
        r = dwcli({"--json", "undelete", m, "?NE.BIN", "--as=THREE.BIN"});
        CHECK(r.exit == 1 && msg(r).contains("already exists") && !r.json["saved"].toBool(), "a name a live file has: exit 1, nothing saved: " + msg(r));
        r = dwcli({"--json", "--dry-run", "undelete", m, "?NE.BIN", "--as=ONE.BIN"});
        CHECK(r.exit == 0 && !r.json["saved"].toBool(), "--dry-run: not saved");
        r = dwcli({"--json", "undelete", m, "?NE.BIN", "--as=one.bin"});
        CHECK(r.exit == 0 && r.json["saved"].toBool() && r.json["result"].toObject().value("path") == "/ONE.BIN" &&
                  r.json["changes"].toArray().at(0).toObject().value("op") == "undelete", "undelete ?NE.BIN --as=one.bin: saved as /ONE.BIN");
        QDir().mkpath(d + "/udout");
        r = dwcli({"get", m, "/ONE.BIN", d + "/udout"});
        CHECK(r.exit == 0 && slurp(d + "/udout/ONE.BIN") == one, "ONE.BIN reads back the same");
        r = dwcli({"check", m});
        CHECK(r.exit == 0, "check passes afterwards");
        // TWO.BIN's space taken by a new file (in a directory, so that TWO.BIN's slot in the root stays)
        spit(d + "/ud/big.bin", QByteArray(9000, 'b'));
        dwcli({"put", m, d + "/ud/big.bin", "/SUB"});
        r = dwcli({"ls", m, "--deleted"});
        CHECK(QString::fromUtf8(r.out).contains("/?WO.BIN  1500  can't be undeleted: ") && QString::fromUtf8(r.out).contains("now part of /SUB/BIG.BIN"),
              "ls --deleted says why: " + QString(r.out));
        const QByteArray before = digest(m);
        r = dwcli({"--json", "undelete", m, "/?WO.BIN", "--as=TWO.BIN"});
        CHECK(r.exit == 1 && msg(r).contains("now part of /SUB/BIG.BIN") && digest(m) == before, "refused, naming the sectors, the image unchanged: " + msg(r));
    }

    printf("names holding %%1 to %%9 come out as they are in messages (core v1.13.2)\n");
    {
        const QString m = d + "/percent.img";
        auto msg = [](const Run &r) { return r.json["error"].toObject().value("message").toString(); };
        dwcli({"new", m, "--format=pc720"});
        Run r = dwcli({"title", m, "L%1%4"});
        CHECK(r.exit == 0, "a label: " + QString(r.err));
        r = dwcli({"--json", "check", m});
        const QString info = r.json["result"].toObject().value("info").toArray().at(0).toString();
        CHECK(info == "DOS volume 'L%1%4': 0 files, 0 directories, 713 of 713 clusters free "
                      "(FAT12, 1024-byte clusters)",
              "check: " + info);
        spit(d + "/h/N%1%3.TXT", QByteArray(800 * 1024, 'n'));
        r = dwcli({"--json", "put", m, d + "/h/N%1%3.TXT", "/"});
        CHECK(msg(r).contains("not enough free space on the DOS volume for 'N%1%3.TXT' (needs 800 KB, 713 KB free)"),
              "a file too large: " + msg(r));
        spit(d + "/h/AB%2.TXT", "one");
        spit(d + "/h/CB%2.TXT", "two");
        dwcli({"put", m, d + "/h/AB%2.TXT", d + "/h/CB%2.TXT", "/"});
        dwcli({"rm", m, "/AB%2.TXT", "/CB%2.TXT"});
        r = dwcli({"ls", m, "--deleted"});
        CHECK(r.out.contains("\n/?B%2.TXT ") && r.out.contains("\n/?B%2.TXT (2)  "), "ls --deleted: " + QString(r.out));
        dwcli({"mkdir", m, "/S1", "/S2"});
        spit(d + "/h/D%2.TXT", "three");
        for (const char *dir : {"/S1", "/S2"}) dwcli({"put", m, d + "/h/D%2.TXT", dir});
        dwcli({"rm", m, "/S1/D%2.TXT", "/S2/D%2.TXT"});
        r = dwcli({"--json", "undelete", m, "?%2.TXT", "--as=X.TXT"});
        CHECK(r.exit == 2 && msg(r) == "?%2.TXT: 2 deleted files have this name; name one as ls --deleted does",
              "a name two deleted files have: " + msg(r));
        fs::AttrSpec hex;
        hex.key = "load";
        hex.type = fs::AttrSpec::Hex;
        hex.bits = 16;
        QVariant v;
        QString why;
        CHECK(!cli::parseAttrValue(hex, "%3", &v, &why) &&
                  why == "load: '%3' is not a hexadecimal number of at most 16 bits",
              "a value that isn't hexadecimal: " + why);
    }

    printf(failures ? "\n%d FAILED\n" : "\nall ok\n", failures);
    return failures ? 1 : 0;
}
