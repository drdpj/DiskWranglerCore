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
#pragma once

// What the command files (commands_*.cpp, context.cpp) and the dispatcher share. Private to the
// command-line layer: a program includes cli.h only.

#include "cli.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <memory>

#include <diskwrangler/cli/args.h>

namespace dw {
namespace cli {

using fs::NodeKind;
using fs::Path;
using xfer::Change;

struct GlobalOpts {
    bool json = false, dryRun = false, backup = false, quiet = false;
    QString vol, fs, sides, format, charset, password;
    QStringList diskdefs;
};

// ---------------------------------------------------------------------------------------------- context

struct Ctx {
    const AppInfo &app;
    GlobalOpts g;
    QString imagePath;                   // as typed
    std::unique_ptr<OpenedImage> img, srcImg;
    OpenOutcome outcome;
    QJsonArray changes, warnings;
    Error err;
    QString volLabel;                    // the mount the command acted on
    bool volSet = false;
    QMap<int, bool> checked;             // mount -> its check() found no errors (cached for the run)
    explicit Ctx(const AppInfo &a) : app(a) {}
    Backend *be() const { return app.backend; }
    void fail(int code, const QString &msg, const QString &path = QString()) { err.code = code; err.message = msg; err.path = path; }
    void warn(const QString &w) { warnings.append(w); }
    void addChanges(const QVector<Change> &v) { for (const Change &c : v) changes.append(c.json()); }
    OpenOptions openOptions() const {
        OpenOptions o;
        o.fs = g.fs; o.format = g.format; o.charset = g.charset; o.sides = g.sides; o.diskdefs = g.diskdefs; o.password = g.password;
        return o;
    }
};

typedef QJsonObject Result;

// ---------------------------------------------------------------------------------------------- volumes

struct VolRef {
    int mount = -1;
    fs::Volume *v = nullptr;
    QString label, name;
    bool readOnly = false;
    QString why;
};

// Why a mount can't be written, if it can't (docs/cli.md, "Read-only messages"), in the order the reasons are tried:
// the whole image (cpmdw: the format isn't confirmed), the container (TeleDisk), the image file, then the mount's own (resolveVol tries the check before that last one).
// `why` is empty when nothing stops a write. `ofVolume` is true only for the mount's own reason, which a message
// names the volume for; the others are about the whole image.
struct WriteBlock {
    QString why;
    bool ofVolume = false;
    bool blocked() const { return !why.isEmpty() || ofVolume; }
};

int pickMount(Ctx &c, OpenedImage *img, const QString &opt, bool preferWritable, QString *err);
WriteBlock writeBlock(OpenedImage *img, int mount, bool withMount = true);
QString readOnlyReason(OpenedImage *img, int mount, const WriteBlock &w);
bool resolveVol(Ctx &c, OpenedImage *img, const QString &opt, bool forWrite, VolRef *out);

// ---------------------------------------------------------------------------------------------- paths and entries

enum class PathUse { Read, Change };          // Read: Volume::readInstead may stand in for a path that isn't there

bool parseVolPath(Ctx &c, const VolRef &r, const QString &text, Path *out);
bool statNode(const VolRef &r, const Path &p, fs::Entry *e, QString *why);
QString notFoundText(const VolRef &r, const Path &p, const QString &typed);
bool expandPaths(Ctx &c, const VolRef &r, const QString &text, PathUse use, QVector<Path> *out);
bool isLockedEntry(const VolRef &r, const fs::Entry &e);
bool anyLockedBelow(const VolRef &r, const Path &dir);
QString attrSummary(const VolRef &r, const fs::Entry &e);
Change makeChange(const QString &op, const VolRef &r, const QString &path, const QString &from = QString(),
                  const QString &note = QString());

// ---------------------------------------------------------------------------------------------- files out and in

// unread given: a file or folder that can't be read is left out, its error noted there, and the rest is still read.
// Without it the first one is the command's failure.
bool exportItem(Ctx &c, const VolRef &r, const Path &dir, const fs::Entry &e, TransferItem *out,
                QVector<Error> *unread = nullptr);
bool exportNode(Ctx &c, const VolRef &r, const Path &p, QVector<TransferItem> *out, QVector<Error> *unread = nullptr);
bool lettersOption(Ctx &c, const Parsed &p, ImportOptions *o);
bool runImport(Ctx &c, const VolRef &dest, QVector<TransferItem> &items, const QStringList &froms, const Path &dir,
               const ImportOptions &io, Result *res);

// ---------------------------------------------------------------------------------------------- the commands

bool cmdInfo(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdCheck(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdLs(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
// info's result and its text, for a disc that could not be opened too
void fillInfo(Ctx &c, const Parsed &p, Result *res);
void infoText(Ctx &c, const Result &res);

bool cmdGet(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdPut(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdRm(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdMkdir(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdMv(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdAttr(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdUndelete(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);

bool cmdTitle(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdBoot(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdNew(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdConvert(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdCopy(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdSystem(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdMap(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);
bool cmdWipe(Ctx &c, const Parsed &p, const QStringList &pos, Result *res);

} // namespace cli
} // namespace dw
