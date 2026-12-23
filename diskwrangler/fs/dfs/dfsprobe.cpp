/*
 * Acorn DFS detection - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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
#include "dfsprobe.h"

namespace dw {
namespace dfs {

QString sizeText(quint64 bytes) {
    if (bytes >= 1024 * 1024 && bytes % (1024 * 1024) == 0) return QString("%1M").arg(bytes / (1024 * 1024));
    if (bytes >= 8 * 1024 * 1024) return QString("%1M").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    return QString("%1K").arg(bytes / 1024);
}

static bool catalogueAt(const fs::ProbeContext &ctx, qint64 at) {
    return plausibleCatalogue(ctx.stored(at, 256), ctx.stored(at + 256, 256), nullptr);
}

// The disc is CP/M: editing it as DFS (or writing on side 1, which has no catalogue) would destroy it.
static fs::Candidate cpmDisc() {
    fs::Candidate c;
    c.fsId = "acorn-cpm";
    c.name = "Acorn Z80 CP/M";
    c.description = "Acorn Z80 CP/M disc";
    c.tier = fs::Tier::Certain;
    c.owner = fs::cpmDiskWrangler();
    c.evidence << "its DFS catalogue holds only $.CPMDISC, a locked file that keeps DFS off the CP/M files";
    return c;
}

// The sides and their order, and the full size of the disc. sec: a side's sectors.
// Each side has its own catalogue on its own track 0, so the second catalogue's position (file sector 10 if
// interleaved, file sector <sectors per side> if sequential) settles the side order.
static Found shapeOf(const fs::ProbeContext &ctx, quint32 sec, bool watford) {
    const quint64 size = quint64(ctx.size());
    const int hint = ctx.suffix == "dsd" ? 2 : (ctx.suffix == "ssd" ? 1 : 0);
    const bool il = catalogueAt(ctx, 10 * 256);
    const bool seq = size >= quint64(sec) * 256 + 512 && catalogueAt(ctx, qint64(sec) * 256);
    const bool dsd = hint == 2 || (hint == 0 && (il || seq) && size > quint64(sec) * 256);
    Found f;
    f.watford = watford;
    f.layout.sectorsPerSide = sec;
    f.layout.doubleSided = dsd;
    f.layout.interleaved = true;
    if (dsd) {
        f.sides.trackBytes = 10 * 256;
        f.sides.cylinders = (sec + 9) / 10;
        f.sides.sequential = ctx.forceSequential >= 0 ? ctx.forceSequential == 1 : (!il && seq);
        f.sides.sideFirst = false;
    }
    f.fullSize = qMax(size, quint64(sec) * 256 * (dsd ? 2 : 1));
    if (size < f.fullSize)
        f.notes << QString("the image file is %1 bytes shorter than a full disc (blank tracks were trimmed); "
                           "it will be padded with zeros when saved").arg(f.fullSize - size);
    return f;
}

// An Atom disc: a file in its default directory on either side (side 1 where the image holds one).
static bool holdsAtomFiles(const fs::ProbeContext &ctx, const Found &f) {
    if (f.watford) return false;
    if (atomCatalogue(ctx.stored(0, 256), ctx.stored(256, 256))) return true;
    if (!f.layout.doubleSided) return false;
    // only a catalogue there (read in the wrong side order, side 1's place holds file data)
    const qint64 s1 = f.sides.sequential ? qint64(f.layout.sectorsPerSide) * 256 : 10 * 256;
    return catalogueAt(ctx, s1) && atomCatalogue(ctx.stored(s1, 256), ctx.stored(s1 + 256, 256));
}

static QString describe(const QString &what, const Found &f) {
    const quint32 sec = f.layout.sectorsPerSide;
    QString d = QString("%1 %2 %3-track (%4 per side)%5")
                    .arg(what, f.layout.doubleSided ? "double-sided" : "single-sided").arg(sec / 10)
                    .arg(sizeText(quint64(sec) * 256), f.watford ? QString(", Watford 62-file catalogue") : QString());
    if (f.sides.doubleSided() && f.sides.sequential) d += ", sequential sides";
    return d;
}

static fs::Candidate asDfs(const Found &f) {
    fs::Candidate c;
    c.fsId = "dfs";
    c.name = "DFS";
    c.description = describe("DFS", f);
    c.tier = fs::Tier::Likely;
    c.notes = f.notes;
    c.evidence << (f.watford ? "a Watford 62-file catalogue in sectors 0-3" : "a DFS catalogue in sectors 0-1");
    c.data = f;
    return c;
}

// likely: its catalogue holds files only an Atom disc has.
static fs::Candidate asAtom(Found f, bool likely) {
    fs::Candidate c;
    f.atom = f.layout.atom = true;
    c.fsId = "atom";
    c.name = "Atom DOS";
    c.description = describe("Acorn Atom DOS", f);
    c.tier = likely ? fs::Tier::Likely : fs::Tier::Possible;
    c.notes = f.notes;
    c.evidence << (likely ? "files in the Atom DOS's default directory (a space) in its catalogue in sectors 0-1"
                          : "a DFS catalogue in sectors 0-1, which the Acorn Atom's DOS writes too");
    c.data = f;
    return c;
}

// A Watford 62-file disc may lower the first catalogue's disc size: its true size, which places side 1 of a sequential
// image, is the larger of the two catalogues' claims.
QVector<fs::Candidate> Probe::probe(const fs::ProbeContext &ctx) const {
    if (ctx.size() < 512) return {};
    quint32 sec = 0;
    const bool watford = watfordCatalogue(ctx.stored(0, 1024), &sec);
    if (!watford && !plausibleCatalogue(ctx.stored(0, 256), ctx.stored(256, 256), &sec)) return {};
    if (isCpmFence(ctx.stored(0, 512))) return {cpmDisc()};
    const Found f = shapeOf(ctx, sec, watford);
    const bool atom = holdsAtomFiles(ctx, f);
    QVector<fs::Candidate> out;
    if (!atom) out << asDfs(f);
    if (!watford) out << asAtom(f, atom);
    return out;
}

} // namespace dfs
} // namespace dw
