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
// The command table, help, script, the dispatcher and runCli (docs/cli.md; the commands: commands_*.cpp).
// One invocation = one transaction = at most one save: every change is staged on the opened disc; the first error
// abandons the run (nothing is written); a run that staged something saves once through the program's OpenedImage
// after the whole disc has been checked.

#include "context.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <algorithm>
#include <cstdio>
#include <memory>

#include <diskwrangler/app/clock.h>
#include <diskwrangler/cli/args.h>
#include <diskwrangler/cli/output.h>

namespace dw {
namespace cli {

namespace {

// ---------------------------------------------------------------------------------------------- options

QVector<OptSpec> globalSpecs(const AppInfo &app) {
    QVector<OptSpec> s = {
        {"json", QChar(), false, false}, {"dry-run", QChar(), false, false}, {"vol", QChar(), true, false},
        {"fs", QChar(), true, false}, {"backup", QChar(), false, false}, {"quiet", 'q', false, false},
        {"help", 'h', false, false}, {"version", QChar(), false, false}};
    auto has = [&](const char *n) { return app.options.contains(n); };
    if (has("sides")) s.append({"sides", QChar(), true, false});
    s.append({"format", 'f', true, false});                    // cpmdw: a diskdef; acorndw: a preset id, on new only
    if (has("diskdefs")) s.append({"diskdefs", QChar(), true, true});
    if (has("charset")) s.append({"charset", QChar(), true, false});
    if (has("password")) s.append({"password", QChar(), true, false});
    return s;
}

struct CmdDef {
    QString name;
    QString synopsis;                    // after the command word, for help and usage errors
    QString summary;
    QVector<OptSpec> opts;               // the command's own options (the tool's, filtered)
    int minPos = 0, maxPos = -1;         // positionals after the image (for new: after the file)
};

QVector<CmdDef> commandTable(const AppInfo &app) {
    auto has = [&](const char *n) { return app.options.contains(n); };
    auto keep = [&](QVector<OptSpec> v, const QStringList &toolOnly) {      // drop options this tool doesn't have
        QVector<OptSpec> o;
        for (const OptSpec &s : v)
            if (!toolOnly.contains(s.name) || has(s.name.toUtf8().constData())) o << s;
        return o;
    };
    QVector<CmdDef> t;
    t << CmdDef{"info", "IMAGE", "what the image is", {}, 0, 0};
    t << CmdDef{"check", "IMAGE [--strict]", "check every filesystem on the image", {{"strict", QChar(), false, false}}, 0, 0};
    t << CmdDef{"ls", "IMAGE [PATH] [-R] [-d] [--deleted]", "list a directory (or the deleted files)",
                {{"recursive", 'R', false, false}, {"directory", 'd', false, false}, {"deleted", QChar(), false, false}}, 0, -1};
    t << CmdDef{"get", "IMAGE PATH... HOSTDIR", "extract files to the host",
                keep({{"sidecars", QChar(), true, false}, {"user-folders", QChar(), true, false}, {"trim", QChar(), false, false},
                      {"manifest", QChar(), true, false}, {"replace", QChar(), false, false}, {"skip", QChar(), false, false}},
                     {"sidecars", "user-folders", "trim"}), 2, -1};
    t << CmdDef{"put", "IMAGE HOST... DIR", "add host files and folders",
                keep({{"sidecars", QChar(), true, false}, {"retro", QChar(), true, true}, {"replace", QChar(), false, false},
                      {"skip", QChar(), false, false}, {"letters", QChar(), true, false}, {"force", QChar(), false, false},
                      {"atominpc", QChar(), false, false}},
                     {"sidecars", "atominpc"}), 1, -1};
    t << CmdDef{"rm", "IMAGE PATH... [-r] [--force]", "delete files and directories",
                {{"recursive", 'r', false, false}, {"force", QChar(), false, false}}, 1, -1};
    t << CmdDef{"mkdir", "IMAGE PATH... [-p]", "make directories", {{"parents", 'p', false, false}}, 1, -1};
    t << CmdDef{"mv", "IMAGE FROM TO", "rename or move", {}, 2, 2};
    t << CmdDef{"attr", "IMAGE PATH... [--set KEY=VALUE]...", "show or change attributes", {{"set", QChar(), true, true}}, 1, -1};
    t << CmdDef{"title", "IMAGE [TEXT]", "show or set the title or label", {}, 0, 1};
    t << CmdDef{"boot", "IMAGE [OPTION]", "show or set the boot option", {}, 0, 1};
    t << CmdDef{"new", "FILE --format=ID [...]", "make a blank image",
                keep({{"title", QChar(), true, false}, {"dosboot", QChar(), true, false}, {"container", QChar(), true, false},
                      {"stamps", QChar(), false, false}, {"label", QChar(), true, false}, {"separate-sides", QChar(), false, false},
                      {"track0", QChar(), true, false}, {"replace", QChar(), false, false}, {"list", QChar(), false, false}},
                     {"title", "dosboot", "stamps", "label", "separate-sides", "track0"}), 0, 1};
    t << CmdDef{"convert", "IMAGE [OUT] [--container=KIND] [--to-sides=ORDER]", "write the image in another container",
                keep({{"container", QChar(), true, false}, {"to-sides", QChar(), true, false}, {"track0", QChar(), true, false},
                      {"replace", QChar(), false, false}},
                     {"to-sides", "track0"}), 0, 1};
    t << CmdDef{"copy", "SRC DEST PATH... [--into=DIR] [--to-vol=NAME]", "copy between images",
                {{"into", QChar(), true, false}, {"to-vol", QChar(), true, false}, {"replace", QChar(), false, false},
                 {"skip", QChar(), false, false}, {"letters", QChar(), true, false}, {"force", QChar(), false, false}}, 1, -1};
    t << CmdDef{"map", "IMAGE [--runs|--tracks]", "show what each sector of the disc holds",
                {{"runs", QChar(), false, false}, {"tracks", QChar(), false, false}}, 0, 0};
    t << CmdDef{"wipe", "IMAGE [--fill=BYTE] [--keep-deleted]", "clear unused space (and deleted files' entries)",
                {{"fill", QChar(), true, false}, {"keep-deleted", QChar(), false, false}}, 0, 0};
    t << CmdDef{"undelete", QString("IMAGE PATH [--as=NAME]") + (has("user") ? " [--user=N]" : ""), "restore a deleted file",
                keep({{"as", QChar(), true, false}, {"user", QChar(), true, false}}, {"user"}), 1, 1};
    if (has("system"))
        t << CmdDef{"system", "IMAGE [--extract=HOSTDIR] [--archive=NAME [--note=TEXT]] [--put=NAME]",
                    "what the system tracks hold, copying it out, and putting a kept one on (--list: those kept)",
                    {{"extract", QChar(), true, false}, {"archive", QChar(), true, false},
                     {"note", QChar(), true, false}, {"put", QChar(), true, false},
                     {"list", QChar(), false, false}, {"replace", QChar(), false, false}}, 0, 0};
    t << CmdDef{"script", "IMAGE [FILE|-]", "run many commands on one image, one save", {}, 0, 1};
    return t;
}

QString toolPrefix(const Ctx &c) { return c.app.tool + ": "; }

// ---------------------------------------------------------------------------------------------- the dispatcher

bool dispatch(Ctx &c, const QString &cmd, const Parsed &p, const QStringList &pos, Result *res) {
    if (cmd == "info") return cmdInfo(c, p, pos, res);
    if (cmd == "check") return cmdCheck(c, p, pos, res);
    if (cmd == "ls") return cmdLs(c, p, pos, res);
    if (cmd == "get") return cmdGet(c, p, pos, res);
    if (cmd == "put") return cmdPut(c, p, pos, res);
    if (cmd == "rm") return cmdRm(c, p, pos, res);
    if (cmd == "mkdir") return cmdMkdir(c, p, pos, res);
    if (cmd == "mv") return cmdMv(c, p, pos, res);
    if (cmd == "attr") return cmdAttr(c, p, pos, res);
    if (cmd == "title") return cmdTitle(c, p, pos, res);
    if (cmd == "boot") return cmdBoot(c, p, pos, res);
    if (cmd == "new") return cmdNew(c, p, pos, res);
    if (cmd == "convert") return cmdConvert(c, p, pos, res);
    if (cmd == "copy") return cmdCopy(c, p, pos, res);
    if (cmd == "map") return cmdMap(c, p, pos, res);
    if (cmd == "wipe") return cmdWipe(c, p, pos, res);
    if (cmd == "undelete") return cmdUndelete(c, p, pos, res);
    if (cmd == "system") return cmdSystem(c, p, pos, res);
    c.fail(ExitUsage, "unknown command " + cmd);
    return false;
}

const CmdDef *findCmd(const QVector<CmdDef> &t, const QString &n) {
    for (const CmdDef &d : t) if (d.name == n) return &d;
    return nullptr;
}

// One option as help shows it: "-R, --recursive", "--container=VALUE", "--retro=VALUE..." (repeatable).
QString optionText(const OptSpec &o) {
    QString s = o.shortName.isNull() ? QString() : QString("-%1, ").arg(o.shortName);
    s += "--" + o.name;
    if (o.takesValue) s += "=VALUE";
    if (o.repeat) s += "...";
    return s;
}

// What COMMAND --help prints: the usage line, the summary, and the command's own options (the tool's, filtered),
// which the manual pages are checked against (core/ci/check-manpage.sh).
QString commandHelp(const AppInfo &app, const CmdDef &d) {
    QString s = QString("usage: %1 %2 %3\n  %4\n").arg(app.tool, d.name, d.synopsis, d.summary);
    if (!d.opts.isEmpty()) {
        QStringList o;
        for (const OptSpec &spec : d.opts) o << optionText(spec);
        s += "options: " + o.join("  ") + "\n";
    }
    return s;
}

QString usageText(const AppInfo &app, const QVector<CmdDef> &t) {
    QString s = QString("usage: %1 [GLOBAL OPTIONS] COMMAND [OPTIONS] ARGS...\n\ncommands:\n").arg(app.tool);
    for (const CmdDef &d : t) s += QString("  %1 %2\n      %3\n").arg(d.name, d.synopsis, d.summary);
    s += "\nglobal options: --json --dry-run --vol=NAME --fs=ID --backup -q|--quiet -h|--help --version";
    for (const char *o : {"sides", "diskdefs", "charset", "password"})
        if (app.options.contains(QString::fromLatin1(o))) s += QString(" --") + o + "=...";
    s += " -f|--format=NAME\n";
    s += QString("'%1 COMMAND --help' lists a command's options. The full reference: 'man %1' (the Linux .deb), or\n"
                 "docs/cli.md in DiskWranglerCore.\n").arg(app.tool);
    return s;
}

bool globalsFrom(const Parsed &p, GlobalOpts *g) {
    g->json = p.has("json"); g->dryRun = p.has("dry-run"); g->backup = p.has("backup"); g->quiet = p.has("quiet");
    g->vol = p.value("vol"); g->fs = p.value("fs"); g->sides = p.value("sides"); g->format = p.value("format");
    g->charset = p.value("charset"); g->password = p.value("password"); g->diskdefs = p.values("diskdefs");
    return true;
}

Parsed mergeParsed(const Parsed &a, const Parsed &b) {
    Parsed m = a;
    for (auto it = b.opts.begin(); it != b.opts.end(); ++it) m.opts[it.key()] = it.value();
    m.positional = b.positional;
    return m;
}

// ---------------------------------------------------------------------------------------------- script

struct ScriptLine {
    int line = 0;
    QString text, cmd;
    Parsed parsed;
    QStringList pos;
};

bool parseScript(Ctx &c, const QVector<CmdDef> &table, const QString &text, QVector<ScriptLine> *out) {
    static const QStringList forbidden = {"new", "convert", "script"};
    const QStringList lines = text.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        QString l = lines[i];
        if (l.endsWith('\r')) l.chop(1);
        QStringList words;
        QString err;
        if (!tokenise(l, &words, &err)) { c.fail(ExitUsage, QString("script line %1: %2").arg(i + 1).arg(err)); return false; }
        if (words.isEmpty()) continue;
        ScriptLine sl;
        sl.line = i + 1;
        sl.text = l.trimmed();
        sl.cmd = words[0];
        const CmdDef *d = findCmd(table, sl.cmd);
        if (!d) { c.fail(ExitUsage, QString("script line %1: unknown command '%2'").arg(sl.line).arg(sl.cmd)); return false; }
        if (forbidden.contains(sl.cmd)) { c.fail(ExitUsage, QString("script line %1: %2 can't be used in a script").arg(sl.line).arg(sl.cmd)); return false; }
        QVector<OptSpec> specs = d->opts;
        specs.append({"vol", QChar(), true, false});
        if (!parseArgs(words.mid(1), specs, &sl.parsed, &err)) {
            const bool glob = err.contains("--json") || err.contains("--dry-run") || err.contains("--backup") || err.contains("--fs") ||
                              err.contains("--format") || err.contains("--sides") || err.contains("--diskdefs") || err.contains("--charset");
            c.fail(ExitUsage, QString("script line %1: %2%3").arg(sl.line).arg(err, glob ? " (give it on the script command, not on a line)" : QString()));
            return false;
        }
        sl.pos = sl.parsed.positional;
        // positionals: copy SRC PATH...; everything else as on the command line without the image
        int minPos = d->minPos, maxPos = d->maxPos;
        if (sl.cmd == "put") minPos = 1;                       // HOST... DIR (or just DIR with --retro)
        if (sl.pos.size() < minPos || (maxPos >= 0 && sl.pos.size() > maxPos)) {
            c.fail(ExitUsage, QString("script line %1: usage: %2 %3").arg(sl.line).arg(d->name, d->synopsis.section(' ', 1)));
            return false;
        }
        out->append(sl);
    }
    return true;
}

bool cmdScript(Ctx &c, const Parsed &, const QStringList &pos, Result *res, const QVector<CmdDef> &table) {
    QByteArray text;
    if (pos.isEmpty() || pos[0] == "-") {
        QFile in;
        if (!in.open(stdin, QIODevice::ReadOnly)) { c.fail(ExitFailed, QString("cannot read standard input: %1").arg(in.errorString())); return false; }
        text = in.readAll();
    } else {
        QFile f(pos[0]);
        if (!f.open(QIODevice::ReadOnly)) { c.fail(ExitNotFound, QString("%1: %2").arg(pos[0], f.errorString()), pos[0]); return false; }
        text = f.readAll();
    }
    QVector<ScriptLine> lines;
    if (!parseScript(c, table, QString::fromUtf8(text), &lines)) return false;
    QJsonArray results;
    bool ok = true;
    for (const ScriptLine &sl : std::as_const(lines)) {
        QJsonArray outerChanges = c.changes, outerWarnings = c.warnings;
        c.changes = QJsonArray();
        c.warnings = QJsonArray();
        const bool volWas = c.volSet;
        Result r;
        c.err = Error();
        Parsed p = sl.parsed;
        if (!p.has("vol") && !c.g.vol.isEmpty()) p.opts["vol"] << c.g.vol;
        const bool good = dispatch(c, sl.cmd, p, sl.pos, &r);
        QJsonObject lr;
        lr["line"] = sl.line;
        lr["text"] = sl.text;
        lr["command"] = sl.cmd;
        lr["exit"] = good ? 0 : c.err.code;
        lr["result"] = r;
        lr["changes"] = c.changes;
        lr["warnings"] = c.warnings;
        if (good) lr["error"] = QJsonValue(QJsonValue::Null);
        else {
            QJsonObject e;
            e["code"] = c.err.code;
            e["kind"] = exitKind(c.err.code);
            e["message"] = c.err.message;
            e["path"] = c.err.path.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(c.err.path);
            lr["error"] = e;
        }
        results.append(lr);
        for (const QJsonValue &v : std::as_const(c.changes)) outerChanges.append(v);
        for (const QJsonValue &v : std::as_const(c.warnings)) outerWarnings.append(v);
        c.changes = outerChanges;
        c.warnings = outerWarnings;
        (void)volWas;
        if (!good) { c.err.message = QString("script line %1: %2").arg(sl.line).arg(c.err.message); ok = false; break; }
    }
    Result o;
    o["lines"] = results;
    *res = o;
    return ok;
}

} // namespace

// ---------------------------------------------------------------------------------------------- public pieces

QString OpenedImage::volName(int mount) const {
    const fs::Disc &d = const_cast<OpenedImage *>(this)->disc();
    if (mount < 0 || mount >= d.mounts().size()) return QString();
    QString s = d.mounts()[mount].label.toLower();
    s.remove(' ');
    return s;
}

bool OpenedImage::convertTo(const QString &, const ConvertOptions &, QJsonObject *, QString *err, int *exit) {
    *err = "this program can't convert images";
    *exit = ExitUnsupported;
    return false;
}

bool OpenedImage::convertSides(const QString &, QString *err, int *exit) {
    *err = "this image has no side order to change";
    *exit = ExitUnsupported;
    return false;
}

int OpenOutcome::exitCode() const {
    switch (status) {
    case Ok: return ExitOk;
    case NotFound: return ExitNotFound;
    case Failed: return ExitFailed;
    case Usage: return ExitUsage;
    case Foreign: return ExitForeign;
    case Ambiguous: return ExitAmbiguous;
    case Unrecognised: return ExitUnrecognised;
    case Unsupported: return ExitUnsupported;
    }
    return ExitFailed;
}

QString OpenOutcome::verdictName() const {
    switch (verdict.action) {
    case fs::Verdict::Open: return "open";
    case fs::Verdict::Ask: return "ask";
    case fs::Verdict::Handoff: return "handoff";
    case fs::Verdict::None: break;
    }
    return "none";
}

void resolveVerdict(const fs::Verdict &v, const QString &fsOption, OpenOutcome *out) {
    out->verdict = v;
    if (!fsOption.isEmpty()) {
        for (int i = 0; i < v.ranked.size(); ++i) {
            if (v.ranked[i].fsId != fsOption) continue;
            out->chosen = i;
            if (v.ranked[i].foreign()) {
                out->status = OpenOutcome::Foreign;
                out->message = QString("this disc belongs to %1 (%2)").arg(v.ranked[i].owner.name, v.ranked[i].owner.releases);
            } else {
                out->status = OpenOutcome::Ok;
            }
            return;
        }
        out->status = OpenOutcome::Unrecognised;
        out->message = QString("nothing read this disc as '%1'").arg(fsOption);
        return;
    }
    switch (v.action) {
    case fs::Verdict::Open:
        out->chosen = v.best;
        out->status = OpenOutcome::Ok;
        break;
    case fs::Verdict::Ask:
        out->status = OpenOutcome::Ambiguous;
        out->message = QString("this disc could equally be %1 or %2: choose with --fs=%3 or --fs=%4")
                           .arg(v.ranked[v.best].name, v.ranked[v.rival].name, v.ranked[v.best].fsId, v.ranked[v.rival].fsId);
        break;
    case fs::Verdict::Handoff:
        out->chosen = v.best;
        out->status = OpenOutcome::Foreign;
        out->message = QString("this disc belongs to %1 (%2)").arg(v.ranked[v.best].owner.name, v.ranked[v.best].owner.releases);
        break;
    case fs::Verdict::None:
        out->status = OpenOutcome::Unrecognised;
        out->message = "nothing recognised this disc (--fs=ID tries a reading anyway)";
        break;
    }
}

QJsonObject containerInfo(const QString &path, const device::Container &c) {
    QString k;
    switch (c.kind()) {
    case device::Kind::Raw: k = "raw"; break;
    case device::Kind::Imd: k = "imd"; break;
    case device::Kind::Dsk: k = "dsk"; break;
    case device::Kind::Edsk: k = "edsk"; break;
    case device::Kind::Td0: k = "td0"; break;
    case device::Kind::None: k = "none"; break;
    }
    QJsonObject o;
    o["kind"] = k;
    o["name"] = device::kindName(c.kind());
    o["size"] = double(QFileInfo(path).size());
    o["readOnly"] = c.readOnlyContainer();
    return o;
}

// The command line's words for the host reader's first error (xfer/hostread.h): what both console programs say.
bool hostReadFailed(const QVector<xfer::HostReadError> &errors, QString *err, int *exit) {
    if (errors.isEmpty()) return false;
    const xfer::HostReadError &e = errors.first();
    if (e.kind == xfer::HostReadError::NotFound) { *err = QString("%1: no such file or folder").arg(e.path); *exit = ExitNotFound; }
    else { *err = QString("%1: cannot read (%2)").arg(e.path, e.reason); *exit = ExitFailed; }
    return true;
}

} // namespace cli

// ---------------------------------------------------------------------------------------------- runCli

namespace {
using namespace cli;

QByteArray envelope(const Ctx &c, const QString &cmd, bool ok, bool saved, const Result &result, const QString &imageArg) {
    QJsonObject o;
    o["schema"] = 1;
    o["tool"] = c.app.tool;
    o["command"] = cmd;
    o["image"] = imageArg.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(imageArg);
    o["vol"] = c.volSet ? QJsonValue(c.volLabel) : QJsonValue(QJsonValue::Null);
    o["ok"] = ok;
    o["exit"] = c.err.code;
    o["dryRun"] = c.g.dryRun;
    o["saved"] = saved;
    o["result"] = result;
    o["changes"] = c.changes;
    o["warnings"] = c.warnings;
    if (ok) o["error"] = QJsonValue(QJsonValue::Null);
    else {
        QJsonObject e;
        e["code"] = c.err.code;
        e["kind"] = exitKind(c.err.code);
        e["message"] = c.err.message;
        e["path"] = c.err.path.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(c.err.path);
        o["error"] = e;
    }
    return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

// Repeatable output: the clock the programs stamp discs with.
void clockFromEnvironment() {
    bool ok = false;
    const qint64 epoch = qEnvironmentVariable("SOURCE_DATE_EPOCH").toLongLong(&ok);
    if (ok) dw::setNow(QDateTime::fromSecsSinceEpoch(epoch));
}

// One run of the program, as its arguments say.
struct Invocation {
    QString cmd;
    const CmdDef *def = nullptr;
    Parsed opts;                         // the global options and the command's own
    QString image;                       // the image argument, as typed
    QStringList pos;                     // the other arguments
};

// A mistake in the command line: said on standard error, and in the JSON where that is asked for. Exit 2.
int usageFail(Ctx &c, const QString &msg, const QString &cmd, bool json, const QString &image = QString()) {
    c.err.code = ExitUsage; c.err.message = msg;
    if (json) printf("%s", envelope(c, cmd, false, false, Result(), image).constData());
    fprintf(stderr, "%s%s\n", qPrintable(toolPrefix(c)), qPrintable(msg));
    return int(ExitUsage);
}

// Global options that don't go with this command: what is wrong, or nothing.
QString wrongGlobals(const Ctx &c, const QString &cmd) {
    const GlobalOpts &g = c.g;
    if (!g.format.isEmpty() && cmd != "new" && !c.app.options.contains("format-open"))
        return QString("%1 takes --format only on new").arg(c.app.tool);
    if (!g.sides.isEmpty() && cmd != "new" && g.sides != "auto" && g.sides != "interleaved" && g.sides != "sequential")
        return "--sides is auto, interleaved or sequential";
    if (g.vol.toLower() == "all" && cmd != "ls" && cmd != "info") return "--vol=all is only for ls and info";
    return QString();
}

// The argument count, and which argument is the image. False: too few or too many.
bool takeArguments(Invocation *in) {
    const QStringList positional = in->opts.positional;
    const bool isNew = in->cmd == "new", isCopy = in->cmd == "copy";
    int need = in->def->minPos + (isNew ? 0 : 1);
    if (isCopy) need = 2;                                      // SRC DEST [PATH...]
    const bool listOnly = in->cmd == "system" && in->opts.has("list");
    if (listOnly) return positional.isEmpty();
    if (isNew && in->opts.has("list")) need = 0;
    const int count = positional.size(), most = in->def->maxPos + (isNew ? 0 : 1) + (isCopy ? 1 : 0);
    if (count < need || (in->def->maxPos >= 0 && count > most)) return false;
    if (isNew) { in->pos = positional; in->image = positional.value(0); }
    else if (isCopy) { in->image = positional[1]; in->pos = QStringList{positional[0]} + positional.mid(2); }
    else { in->image = positional[0]; in->pos = positional.mid(1); }
    return true;
}

// Reads the command line into *in and c's global options. False: the run ends here with *exit (a usage error, or
// --help or --version, already printed).
bool parseCommandLine(Ctx &c, const QStringList &args, const QVector<CmdDef> &table, Invocation *in, int *exit) {
    const QVector<OptSpec> globals = globalSpecs(c.app);
    const bool json = args.contains("--json");                 // (what was asked for, before the options are read)
    auto fail = [&](const QString &msg) { *exit = usageFail(c, msg, in->cmd, json); return false; };
    auto print = [&](const QString &text) { printf("%s", qPrintable(text)); *exit = 0; return false; };
    Parsed lead, after;
    QStringList rest;
    QString err;
    if (!parseLeading(args, globals, &lead, &rest, &err)) return fail(err);
    if (lead.has("version"))
        return print(QString("%1 %2 (DiskWranglerCore %3)\n").arg(c.app.tool, c.app.program.version, DW_CORE_VERSION));
    if (rest.isEmpty()) {
        if (lead.has("help")) return print(usageText(c.app, table));
        fprintf(stderr, "%s", qPrintable(usageText(c.app, table)));
        return fail("no command given");
    }
    in->cmd = rest[0];
    in->def = findCmd(table, in->cmd);
    if (!in->def) return fail(QString("unknown command '%1' (try --help)").arg(in->cmd));
    if (!parseArgs(rest.mid(1), globals + in->def->opts, &after, &err)) return fail(err);
    in->opts = mergeParsed(lead, after);
    if (in->opts.has("help")) return print(commandHelp(c.app, *in->def));
    globalsFrom(in->opts, &c.g);
    return true;
}

// What the options and arguments say together. False: a usage error, already said, with *exit.
bool checkCommandLine(Ctx &c, Invocation *in, int *exit) {
    const QStringList positional = in->opts.positional;
    auto fail = [&](const QString &msg, const QString &image) {
        *exit = usageFail(c, msg, in->cmd, c.g.json, image);
        return false;
    };
    const QString wrong = wrongGlobals(c, in->cmd);
    if (!wrong.isEmpty()) return fail(wrong, QString());
    if (in->cmd == "get" && !positional.isEmpty() && positional.last() == "-" && c.g.json)
        return fail("get to '-' (stdout) can't be combined with --json", positional.value(0));
    if (!takeArguments(in))
        return fail(QString("usage: %1 %2 %3").arg(c.app.tool, in->def->name, in->def->synopsis), positional.value(0));
    return true;
}

// Loaded before anything uses the format library, so that a definition skipped is said whatever the command (new
// loads them again: no-op).
bool loadDiskdefs(Ctx &c) {
    if (c.g.diskdefs.isEmpty()) return true;
    QString why;
    QStringList warnings;
    int code = ExitFailed;
    const bool ok = c.be()->loadDiskdefs(c.g.diskdefs, &warnings, &why, &code);
    for (const QString &w : std::as_const(warnings)) c.warn(w);
    if (!ok) c.fail(code, why);
    return ok;
}

// What is known of an image that couldn't be opened: info shows all of it, any command whose disc it is or what it
// could equally be.
void describeUnopened(Ctx &c, const Invocation &in, Result *result) {
    const OpenOutcome &o = c.outcome;
    if (in.cmd == "info") {
        fillInfo(c, in.opts, result);
        if (!c.g.json && !c.g.quiet) infoText(c, *result);     // what was found, and the readings --fs chooses between
    }
    if (o.status == OpenOutcome::Foreign)
        (*result)["owner"] = o.chosen >= 0 ? QJsonValue(otherAppJson(o.verdict.ranked[o.chosen].owner))
                                           : QJsonValue(QJsonValue::Null);
    if (o.status == OpenOutcome::Ambiguous)
        (*result)["candidates"] = QJsonArray{candidateJson(o.verdict.ranked[o.verdict.best]),
                                             candidateJson(o.verdict.ranked[o.verdict.rival])};
}

bool openImage(Ctx &c, const Invocation &in, Result *result) {
    if (!QFileInfo::exists(in.image)) {
        c.fail(ExitNotFound, QString("%1: no such file").arg(in.image), in.image);
        return false;
    }
    c.outcome = c.be()->open(in.image, c.openOptions());
    if (c.outcome.status != OpenOutcome::Ok) {
        c.fail(c.outcome.exitCode(), c.outcome.message);
        describeUnopened(c, in, result);
        return false;
    }
    c.img = std::move(c.outcome.image);
    if (!c.g.charset.isEmpty()) c.img->setCharset(c.g.charset);
    return true;
}

// The run's one save: the whole disc is checked, then written (a dry run: only checked). A change of side order
// (convert without OUT) isn't checked first.
bool saveImage(Ctx &c, const QString &cmd, bool *saved) {
    if (!c.img || !c.img->dirty()) return true;
    if (cmd != "convert") {
        const fs::Report rep = c.img->disc().validateAll();
        if (!rep.ok()) {
            c.fail(ExitCheck, "the disc failed its check, so nothing was written: " + rep.errors.join("; "));
            return false;
        }
    }
    if (c.g.dryRun) return true;
    QString err;
    *saved = c.img->save(c.g.backup, &err);
    if (!*saved) c.fail(ExitSave, err);
    return *saved;
}

bool runCommand(Ctx &c, const Invocation &in, const QVector<CmdDef> &table, Result *result) {
    if (in.cmd == "script") return cmdScript(c, in.opts, in.pos, result, table);
    return dispatch(c, in.cmd, in.opts, in.pos, result);
}

// The JSON on standard output, the error and the warnings on standard error.
void report(const Ctx &c, const Invocation &in, bool ok, bool saved, const Result &result) {
    if (c.g.json) printf("%s", envelope(c, in.cmd, ok, saved, result, in.image).constData());
    if (!ok) fprintf(stderr, "%s%s\n", qPrintable(toolPrefix(c)), qPrintable(c.err.message));
    if (!c.g.json && (!c.g.quiet || !ok))
        for (const QJsonValue &w : c.warnings)
            fprintf(stderr, "%swarning: %s\n", qPrintable(toolPrefix(c)), qPrintable(w.toString()));
    fflush(stdout);
}

} // namespace

int runCli(int argc, char **argv, const cli::AppInfo &app) {
    using namespace cli;
    QStringList args;
    for (int i = 1; i < argc; ++i) args << QString::fromLocal8Bit(argv[i]);
    clockFromEnvironment();
    const QVector<CmdDef> table = commandTable(app);
    Ctx c(app);
    Invocation in;
    int exit = ExitOk;
    if (!parseCommandLine(c, args, table, &in, &exit) || !checkCommandLine(c, &in, &exit)) return exit;
    c.imagePath = in.image;

    Result result;
    const bool isNew = in.cmd == "new";                        // it makes and writes its file itself
    const bool noImage = isNew || (in.cmd == "system" && in.opts.has("list"));
    bool saved = false;
    const bool ok = loadDiskdefs(c) && (noImage || openImage(c, in, &result)) && runCommand(c, in, table, &result) &&
                    saveImage(c, in.cmd, &saved);
    if (!ok && c.img) c.img->disc().revert();
    if (isNew && ok && !c.g.dryRun) saved = true;
    report(c, in, ok, saved, result);
    return ok ? 0 : c.err.code;
}

} // namespace dw
