#!/usr/bin/env python3
# Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
#
# fat_undelete_check.py: an independent check of FAT undelete (core v1.8.0), sharing no code with the core. It reads a
# FAT12/16 image itself (the BPB, the first FAT, every directory reached from the root), finds the deleted file entries
# (first byte E5, before the directory's first never-used slot) and works out, as the usual DOS tools do, which can be
# restored: the clusters from the entry's start cluster on, contiguous, enough for its size, every one still free. It
# compares that with the tool's `ls --deleted --json`, and after the tool's `undelete` reads the restored file itself.
#
#   python3 -I fat_undelete_check.py compare TOOL IMAGE      the tool's list against this reader's
#   python3 -I fat_undelete_check.py real TOOL WORKDIR       mtools makes discs and deletes files on them (mdel); the
#                                                            tool undeletes them; mtools (mcopy) and this reader read
#                                                            them back the same as the originals; fsck.fat -n is clean
# TOOL is a console program of the family (acorndw, or the core's clitest, which is run as `clitest __cli`).
# Exit 0: everything agreed.
import json
import os
import random
import shutil
import subprocess
import sys

failures = 0


def fail(msg):
    global failures
    failures += 1
    print("  FAIL: " + msg)


def ok(msg):
    print("  ok: " + msg)


def u16(b, o):
    return b[o] | (b[o + 1] << 8)


def u32(b, o):
    return u16(b, o) | (u16(b, o + 2) << 16)


class Fat:
    def __init__(self, data):
        self.d = data
        b = data
        self.bps = u16(b, 11)
        self.spc = b[13]
        self.res = u16(b, 14)
        self.nfats = b[16]
        self.rootent = u16(b, 17)
        total = u16(b, 19) or u32(b, 32)
        self.spf = u16(b, 22)
        self.rootsecs = (self.rootent * 32 + self.bps - 1) // self.bps
        self.datastart = self.res + self.nfats * self.spf + self.rootsecs
        self.clusters = (total - self.datastart) // self.spc
        self.fat16 = self.clusters >= 4085
        self.fat = data[self.res * self.bps:(self.res + self.spf) * self.bps]

    def cbytes(self):
        return self.spc * self.bps

    def get(self, c):
        if self.fat16:
            return u16(self.fat, c * 2)
        o = c + c // 2
        v = u16(self.fat, o)
        return (v >> 4) if c & 1 else (v & 0xFFF)

    def eoc(self, v):
        return v >= (0xFFF8 if self.fat16 else 0xFF8)

    def coff(self, c):
        return (self.datastart + (c - 2) * self.spc) * self.bps

    def chain(self, start):
        out, c = [], start
        while 2 <= c <= self.clusters + 1 and len(out) <= self.clusters:
            out.append(c)
            n = self.get(c)
            if n == 0 or self.eoc(n):
                break
            c = n
        return out

    def dirdata(self, cluster):
        if cluster == 0:
            o = (self.res + self.nfats * self.spf) * self.bps
            return self.d[o:o + self.rootsecs * self.bps]
        return b"".join(self.d[self.coff(c):self.coff(c) + self.cbytes()] for c in self.chain(cluster))

    @staticmethod
    def name(e, first=None):
        base = bytes([first if first is not None else e[0]]) + e[1:8]
        base, ext = base.decode("latin-1").rstrip(), e[8:11].decode("latin-1").rstrip()
        return base + ("." + ext if ext else "")

    def walk(self):
        """(dir path, slot index, 32-byte entry) for every entry before each directory's end, live and deleted."""
        out, seen = [], set()

        def go(cluster, path, depth):
            if depth > 32 or cluster in seen:
                return
            seen.add(cluster)
            data = self.dirdata(cluster)
            for i in range(0, len(data) - 31, 32):
                e = data[i:i + 32]
                if e[0] == 0:
                    break
                if (e[11] & 0x0F) == 0x0F or (e[11] & 0x08):
                    continue
                out.append((path, i // 32, e))
                if e[0] != 0xE5 and (e[11] & 0x10):
                    n = self.name(e)
                    if n not in (".", "..") and u16(e, 26) >= 2:
                        go(u16(e, 26), path + "/" + n, depth + 1)
        go(0, "", 0)
        return out

    def deleted(self):
        """path -> (size, restorable, first cluster, count) for each deleted entry, as the usual tools see it."""
        res, seen = [], {}
        for path, slot, e in self.walk():
            if e[0] != 0xE5:
                continue
            name = self.name(e, ord("?"))
            p = path + "/" + name
            seen[p.upper()] = seen.get(p.upper(), 0) + 1
            if seen[p.upper()] > 1:
                p = "%s (%d)" % (p, seen[p.upper()])
            isdir = bool(e[11] & 0x10)
            size, start = u32(e, 28), u16(e, 26)
            n = 1 if isdir else (size + self.cbytes() - 1) // self.cbytes()
            okay = not isdir and not (size > 0 and start < 2) and \
                (n == 0 or (start + n - 1 <= self.clusters + 1 and all(self.get(c) == 0 for c in range(start, start + n))))
            res.append((p, 0 if isdir else size, okay, start, n))
        return res

    def readfile(self, dirpath, name):
        """A live file's bytes, by its directory path and name."""
        for path, slot, e in self.walk():
            if path == dirpath and e[0] != 0xE5 and self.name(e) == name and not (e[11] & 0x10):
                size = u32(e, 28)
                data = b"".join(self.d[self.coff(c):self.coff(c) + self.cbytes()] for c in self.chain(u16(e, 26)))
                return data[:size]
        return None


def tool_cmd(tool):
    return [tool, "__cli"] if os.path.basename(tool).startswith("clitest") else [tool]


def run(tool, *args):
    p = subprocess.run(tool_cmd(tool) + list(args), capture_output=True)
    try:
        j = json.loads(p.stdout.decode("utf-8", "replace")) if "--json" in args else None
    except ValueError:
        j = None
    return p.returncode, j, p.stdout.decode("utf-8", "replace") + p.stderr.decode("utf-8", "replace")


def compare(tool, image):
    with open(image, "rb") as f:
        fat = Fat(f.read())
    mine = {p: (size, okay) for p, size, okay, _, _ in fat.deleted()}
    code, j, out = run(tool, "--json", "ls", image, "--deleted")
    if code != 0 or j is None:
        fail("%s: ls --deleted failed: %s" % (image, out.strip()))
        return
    theirs = {e["path"]: (int(e["size"]), e["restorable"]) for e in j["result"]["entries"]}
    if mine == theirs:
        ok("%s: %d deleted file(s), %d restorable, as this reader finds" % (os.path.basename(image), len(mine),
                                                                           sum(1 for v in mine.values() if v[1])))
    else:
        fail("%s: the tool's list %s, this reader's %s" % (image, sorted(theirs.items()), sorted(mine.items())))


def mtools(*args):
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1", MTOOLS_NO_VFAT="1")
    p = subprocess.run(list(args), capture_output=True, env=env)
    if p.returncode != 0:
        raise RuntimeError("%s: %s" % (" ".join(args), (p.stdout + p.stderr).decode("utf-8", "replace").strip()))
    return p


def real(tool, work):
    for prog in ("mformat", "mcopy", "mdel", "mmd", "fsck.fat"):
        if not shutil.which(prog):
            fail("%s is needed (mtools, dosfstools)" % prog)
            return
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    rnd = random.Random(1978)
    for fmt, label in ((1440, "PC 1.44 MB"), (720, "PC 720K")):
        img = os.path.join(work, "real%d.img" % fmt)
        mtools("mformat", "-i", img, "-C", "-f", str(fmt), "::")
        files = {}
        mtools("mmd", "-i", img, "::GAMES")
        for name, size in (("README.TXT", 3000), ("PROG.COM", 12345), ("EMPTY.DAT", 0), ("GAMES/ELITE.COM", 7777),
                           ("GAMES/SCORE.DAT", 512), ("KEEP.BIN", 2048), ("LAST.TXT", 100)):
            data = bytes(rnd.randrange(256) for _ in range(size))
            host = os.path.join(work, name.replace("/", "_"))
            with open(host, "wb") as f:
                f.write(data)
            mtools("mcopy", "-i", img, host, "::" + name)
            files[name] = data
        gone = ["README.TXT", "PROG.COM", "EMPTY.DAT", "GAMES/ELITE.COM", "LAST.TXT"]
        for name in gone:
            mtools("mdel", "-i", img, "::" + name)
        print("%s: mtools deleted %s" % (label, ", ".join(gone)))
        compare(tool, img)
        for name in gone:
            d, _, n = name.rpartition("/")
            path = ("/" + d if d else "") + "/?" + n[1:]
            code, j, out = run(tool, "--json", "undelete", img, path, "--as=" + n)
            if code != 0:
                fail("%s: undelete %s: %s" % (label, path, out.strip()))
                continue
            with open(img, "rb") as f:
                mine = Fat(f.read()).readfile("/" + d if d else "", n)
            back = os.path.join(work, "back_" + n)
            if os.path.exists(back):
                os.remove(back)
            mtools("mcopy", "-i", img, "::" + name, back)
            with open(back, "rb") as f:
                theirs = f.read()
            if mine == files[name] and theirs == files[name]:
                ok("%s: %s undeleted; this reader and mtools read it back the same (%d bytes)" % (label, name, len(theirs)))
            else:
                fail("%s: %s undeleted, but it reads back differently (this reader %s, mtools %s)" %
                     (label, name, mine == files[name], theirs == files[name]))
        p = subprocess.run(["fsck.fat", "-n", img], capture_output=True)
        if p.returncode == 0:
            ok("%s: fsck.fat -n is clean afterwards" % label)
        else:
            fail("%s: fsck.fat -n: %s" % (label, (p.stdout + p.stderr).decode("utf-8", "replace").strip()))
        # space reused: mdel a file, mcopy a bigger one in a directory (so the old slot stays): refused, unchanged
        mtools("mdel", "-i", img, "::KEEP.BIN")
        host = os.path.join(work, "new.bin")
        with open(host, "wb") as f:
            f.write(bytes(rnd.randrange(256) for _ in range(30000)))
        mtools("mcopy", "-i", img, host, "::GAMES/NEW.BIN")
        compare(tool, img)
        with open(img, "rb") as f:
            before = f.read()
        code, j, out = run(tool, "--json", "undelete", img, "/?EEP.BIN", "--as=KEEP.BIN")
        with open(img, "rb") as f:
            after = f.read()
        msg = j["error"]["message"] if j and "error" in j else out
        if code == 1 and "now part of /GAMES/NEW.BIN" in msg and before == after:
            ok("%s: KEEP.BIN's space reused by NEW.BIN: refused, the image unchanged (%s)" % (label, msg))
        else:
            fail("%s: KEEP.BIN after its space was reused: exit %d, %s" % (label, code, msg))


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "compare":
        compare(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 4 and sys.argv[1] == "real":
        real(sys.argv[2], sys.argv[3])
    else:
        print(__doc__ or "usage: fat_undelete_check.py compare TOOL IMAGE | real TOOL WORKDIR")
        return 2
    print("ALL OK" if failures == 0 else "%d FAILED" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
