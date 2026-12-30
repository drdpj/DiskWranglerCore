/*
 * Test of the zip reader - part of DiskWranglerCore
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
// The zip reader (diskwrangler/archive/zipfile.h) on zips made here byte by byte, whole and damaged.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>

#include <diskwrangler/archive/zipfile.h>
#include <diskwrangler/tape/gzip.h>

#include "testfiles.h"

using dw::archive::ZipFile;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("  FAIL: %s\n", msg); ++failures; } else printf("  ok: %s\n", msg); } while (0)

static QByteArray le(quint32 v, int n) {
    QByteArray b;
    for (int i = 0; i < n; ++i, v >>= 8) b.append(char(v));
    return b;
}

struct Member {
    QByteArray name, data;
    quint16 method = 0, flags = 0;
    quint8 system = 3;
    QByteArray extra;
};

struct Made {
    QByteArray bytes;
    int directory = 0;                       // where the central directory starts
};

static Made zip(const QVector<Member> &members, const QByteArray &comment = QByteArray()) {
    Made z;
    QByteArray dir;
    for (const Member &m : members) {
        const QByteArray squeezed = dw::tape::gzip(m.data);            // a 10-byte header and an 8-byte trailer round the deflate data
        const QByteArray packed = m.method == 8 ? squeezed.mid(10, squeezed.size() - 18) : m.data;
        const QByteArray common = le(m.flags, 2) + le(m.method, 2) + le(12 << 11 | 34 << 5 | 28, 2) + le(7 << 9 | 5 << 5 | 9, 2) +
                                  le(dw::tape::crc32(m.data), 4) + le(quint32(packed.size()), 4) + le(quint32(m.data.size()), 4) +
                                  le(quint32(m.name.size()), 2);
        dir += QByteArray("PK\1\2", 4) + le(20, 1) + le(m.system, 1) + le(20, 2) + common + le(quint32(m.extra.size()), 2) +
               le(0, 2 + 2 + 2) + le(0, 4) + le(quint32(z.bytes.size()), 4) + m.name + m.extra;
        // the local header has an extra field of its own length
        z.bytes += QByteArray("PK\3\4", 4) + le(20, 2) + common + le(4, 2) + m.name + "xy" + le(0, 2) + packed;
    }
    z.directory = z.bytes.size();
    const quint32 n = quint32(members.size());
    z.bytes += dir + QByteArray("PK\5\6", 4) + le(0, 4) + le(n, 2) + le(n, 2) + le(quint32(dir.size()), 4) +
               le(quint32(z.directory), 4) + le(quint32(comment.size()), 2) + comment;
    return z;
}

static QString save(const QString &path, const QByteArray &b) {
    QFile f(path);
    openOrStop(f, QIODevice::WriteOnly | QIODevice::Truncate);
    f.write(b);
    return path;
}

static QString whyNot(const QString &path, const QByteArray &b) {
    ZipFile z;
    QString err;
    return z.open(save(path, b), &err) ? QString() : err;
}

static void wholeZips(const QString &file) {
    printf("== whole zips\n");
    const QByteArray big = QByteArray("10 PRINT \"HELLO\"\r").repeated(4000);
    const QByteArray acorn = le(0x4341, 2) + le(20, 2) + "ARC0" + le(0xFFFF1900, 4) + le(0x8023, 4) + le(3, 4) + le(0, 4);
    const Made made = zip({{"DIR/", "", 0, 0, 13, {}}, {"DIR/GAME", big, 8, 0, 13, le(1, 2) + le(2, 2) + "zz" + acorn},
                           {"empty", "", 8, 0, 3, {}}, {"plain\xE9", "abc", 0, 0, 3, {}},
                           {"\xC3\xA9", "utf", 0, 0x800, 3, {}}, {"A\\B", "dos", 0, 0, 0, {}},
                           {"secret", "x", 0, 1, 3, {}}, {"old", "x", 6, 0, 3, {}}},
                          "a comment with PK\5\6 in it");
    ZipFile z;
    QString err;
    QByteArray data;
    CHECK(z.open(save(file, made.bytes), &err) && z.entries().size() == 8, "opens, a comment and all");
    const QVector<ZipFile::Entry> &e = z.entries();
    if (e.size() != 8) return;
    CHECK(e[0].isDir && e[0].name == "DIR" && !z.read(0, &data, &err), "a folder");
    CHECK(z.read(1, &data, &err) && data == big && e[1].packed < e[1].size, "a deflated file, byte for byte");
    CHECK(e[1].extraField(0x4341, &data) && data.size() == 20 && data.startsWith("ARC0"), "an extra field, after another");
    CHECK(!e[1].extraField(0x5455, &data) && !e[2].extraField(0x4341, &data), "an extra field it hasn't got");
    ZipFile::Entry over;
    over.extra = le(0x4341, 2) + le(24, 2) + "ARC0" + QByteArray(16, 'x');
    CHECK(over.extraField(0x4341, &data) && data.size() == 20, "a last field that counts its own header in its length, as some RISC OS zips have");
    CHECK(e[1].when == QDateTime(QDate(1987, 5, 9), QTime(12, 34, 56)) && e[1].system == ZipFile::Acorn, "its date, and what made it");
    CHECK(z.read(2, &data, &err) && data.isEmpty(), "an empty file");
    CHECK(z.read(3, &data, &err) && data == "abc" && e[3].name == QString("plain") + QChar(0xE9), "a stored file; a Latin-1 name");
    CHECK(e[4].name == QString(QChar(0xE9)), "a UTF-8 name");
    CHECK(e[5].name == "A/B", "a DOS program's \\ is a folder too");
    CHECK(e[6].problem.contains("encrypted") && !z.read(6, &data, &err), "an encrypted file is listed, with why it can't be read");
    CHECK(e[7].problem.contains("method 6") && !z.read(7, &data, &err), "so is one packed another way");
    CHECK(z.open(save(file, zip({}).bytes), &err) && z.entries().isEmpty(), "an empty zip");
}

static void damagedZips(const QString &file) {
    printf("== damaged zips\n");
    const Made made = zip({{"ONE", QByteArray(500, 'a') + "b", 8, 0, 3, {}}, {"TWO", "two", 0, 0, 3, {}}});
    const QByteArray good = made.bytes;
    CHECK(whyNot(file, "not a zip") == "not a zip file", "not a zip");
    CHECK(whyNot(file, good.left(made.directory)).contains("missing"), "cut short before its directory");
    auto with = [&](int at, const QByteArray &b) { QByteArray d = good; d.replace(at, b.size(), b); return d; };
    const int end = good.size() - 22;
    CHECK(whyNot(file, with(end + 4, le(1, 2))).contains("several parts"), "a part of several");
    CHECK(whyNot(file, with(end + 16, le(0xFFFFFFFF, 4))).contains("ZIP64"), "ZIP64");
    CHECK(whyNot(file, with(end + 16, le(quint32(good.size()), 4))).contains("out of place"), "a directory past the end");
    CHECK(whyNot(file, with(made.directory, "XX")).contains("can't be read"), "a directory entry overwritten");
    CHECK(whyNot(file, with(made.directory + 28, le(0xFFF0, 2))).contains("can't be read"), "a name longer than the directory");
    ZipFile z;
    QString err;
    QByteArray data;
    CHECK(z.open(save(file, with(30 + 3 + 4 + 1, "\xFF\xFF")), &err) && !z.read(0, &data, &err) && err.contains("damaged") &&
              z.read(1, &data, &err) && data == "two", "damaged data: that file is refused, the next is read");
    CHECK(z.open(save(file, with(made.directory + 24, le(0x7FFFFFFF, 4))), &err) && !z.read(0, &data, &err) &&
              z.entries()[0].problem.contains("sizes"), "a size no deflated data could have");
    CHECK(z.open(save(file, with(made.directory + 24, le(600, 4))), &err) && z.read(0, &data, &err) && data.size() == 501,
          "a size too big for a file that is whole: the checksum decides");
    CHECK(z.open(save(file, with(made.directory + 42, le(5, 4))), &err) && !z.read(0, &data, &err), "a file that isn't where it should be");
    // every byte of the zip spoilt in turn, and every length of it: refused or read, never a crash or wrong data
    int wrong = 0;
    for (int at = 0; at < good.size(); ++at)
        for (const QByteArray &d : {with(at, QByteArray(1, char(good[at] ^ 0xFF))), good.left(at)}) {
            if (!z.open(save(file, d), &err)) continue;
            for (int i = 0; i < z.entries().size(); ++i)
                if (z.read(i, &data, &err) && data != "two" && data != QByteArray(500, 'a') + "b") ++wrong;
        }
    CHECK(wrong == 0, "each byte spoilt, and each length cut to: no wrong data given");
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    wholeZips(dir.filePath("t.zip"));
    damagedZips(dir.filePath("d.zip"));
    printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
