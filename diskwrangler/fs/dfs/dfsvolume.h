/*
 * Acorn DFS as a Volume - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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

// One side of a DFS disc as a dw::fs::Volume: an adapter over dfs::Disc. QtCore only.
//
// The list is flat. A file's path is its full name, "$.BOOT" or "A.PROG": the directory letter is part of the name
// (a name written without one goes in $). Attributes: locked, load, exec (18-bit). Volume attributes: title, boot.
// An Acorn Atom DOS disc (Disc::atom) is the same volume, fsId "dfs" too, with 16-bit load and exec and no boot option.
// Its default directory is a space (core v1.13.0): the listed path is " .PROG", shown and typed as "PROG"; "$.PROG" is a
// file with a real '$' qualifier. A copy leaves the disc as "$.PROG" from either, so .inf files and the letter rules of
// other discs are a DFS disc's, and one arriving goes in the default directory, except a real '$' file's: its item says
// so (family "atom", "qualifier": "$"), and an Atom disc keeps it.

#include <memory>

#include <diskwrangler/fs/dfs/dfs.h>
#include <diskwrangler/fs/volume.h>

namespace dw {
namespace dfs {

class NameRules : public fs::NameRules {
public:
    explicit NameRules(const Disc *disc = nullptr) : m_disc(disc) {}    // disc: for the Atom's default directory
    bool valid(const QString &name, fs::NodeKind kind, QString *why) const override;
    QString fromHost(const QString &hostName, fs::NodeKind kind) const override;    // keeps a "D." in front

private:
    const Disc *m_disc;
};

// "A.PROG" -> ('A', "PROG"); "PROG" -> ('$', "PROG"), or whatever directory a name without a letter is in
void splitName(const QString &full, QChar *dir, QString *name, QChar none = '$');

class Volume : public fs::Volume {
public:
    explicit Volume(Disc *disc);                        // the Disc must outlive the volume, and be attached
    explicit Volume(std::shared_ptr<Disc> disc);
    Disc *disc() const { return m_d.get(); }

    QString fsId() const override { return "dfs"; }
    fs::Caps caps() const override;
    QVector<fs::AttrSpec> fileAttrs() const override;
    QVector<fs::AttrSpec> volumeAttrs() const override;
    fs::AttrValues volumeValues() const override;
    const fs::NameRules &names() const override { return m_names; }
    fs::VolumeInfo info() const override;
    // "A.PROG" or "PROG" (= "$.PROG"); "", "/" and "$" are the root. displayPath: "$.PROG", the root "$". An Atom disc:
    // "PROG" or " .PROG" is the default directory, shown "PROG", the root "/".
    bool parsePath(const QString &text, fs::Path *out, QString *err) const override;
    QString displayPath(const fs::Path &p) const override;
    bool readInstead(const fs::Path &missing, fs::Path *instead, QString *note) const override;   // Atom: $.PROG -> PROG
    QString listedName(const fs::Entry &e) const override;
    QString transferName(const fs::Entry &e) const override;
    fs::Placement placeIncoming(const TransferItem &item, const fs::Path &targetDir) const override;
    // The path part an incoming file takes: letter and name as its source gives them, name made valid. On an Atom disc
    // '$' is the default directory, unless the item is a real '$' file of another Atom disc.
    QString incomingName(const TransferItem &item, QChar letter, const QString &name) const;

    bool list(const fs::Path &dir, QVector<fs::Entry> *out, QString *err) const override;
    // A name without a letter is in $ ("PROG" is "$.PROG"), as for read: the default stat compares listed names.
    bool stat(const fs::Path &node, fs::Entry *out, QString *err) const override;
    bool read(const fs::Path &file, QByteArray *out, QString *err) const override;
    bool write(const fs::Path &dir, const QString &name, const QByteArray &data, const fs::AttrValues &attrs,
               const QDateTime &when, bool replace, QString *err) override;
    bool remove(const fs::Path &node, QString *err) override;
    bool rename(const fs::Path &from, const fs::Path &to, QString *err) override;
    bool setAttrs(const fs::Path &node, const fs::AttrValues &a, QString *err) override;
    bool setVolumeAttrs(const fs::AttrValues &a, QString *err) override;
    fs::Report check() const override { return m_d->check(); }
    bool reload(QString *err) override { return m_d->reload(err); }
    // The disc map: the catalogue, the files, free space (Disc::usage); clearing erases the catalogue's slack.
    bool hasUsage() const override { return true; }
    bool usage(fs::UsageSink *sink, QString *err) const override;
    bool eraseDeleted(fs::WipeResult *result, QString *err) override;

    // retro-files "acorn": load and exec as 8 hex digits (FFFFxxxx for the I/O processor), access "L" or "WR"
    QMap<QString, QJsonObject> toRetro(const fs::Entry &e) const override;
    fs::AttrValues fromRetro(const QMap<QString, QJsonObject> &families, fs::NodeKind kind) const override;

private:
    void split(const QString &part, QChar *dir, QString *name) const { splitName(part, dir, name, m_d->defaultDir()); }
    QString said(const fs::Path &p) const;               // a path as messages name it
    bool find(const fs::Path &p, int *idx, QString *err) const;
    std::shared_ptr<Disc> m_d;
    NameRules m_names;
};

} // namespace dfs
} // namespace dw
