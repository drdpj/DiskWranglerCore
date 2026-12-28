#!/usr/bin/env python3
# Part of DiskWranglerCore, used by Acorn Disk Wrangler, CP/M Disk Wrangler and FLEX Disk Wrangler.
# Copyright (C) 2026 Daniel Jameson. GPL v3 or later.
"""Have I seen this disc before? A database of CP/M disc images, and of the files on them, by checksum.

  cpmseen.py add PATH...       remember these images (files, folders, zips); unchanged ones are skipped next time
  cpmseen.py check PATH...     compare these with what is remembered; the database is not changed
  cpmseen.py find TEXT         look up part of a name, or the start of a checksum
  cpmseen.py forget PATH...    drop an image, or everything under a folder, from the database
  cpmseen.py stats             what the database holds

Options:
  --db=FILE      the database (default: cpmseen.sqlite in your own data folder; `stats` prints where)
  --cpmdw=FILE   the cpmdw program, from CP/M Disk Wrangler (default: $CPMDW, else the one on the PATH)
  --files        check: also list the files that are new
  --json         check: one JSON document instead of text

An image is compared in three ways, so a copy is recognised even when it is not the same file:
  the whole file; its sectors (ImageDisk and TeleDisk: header, comment and compression ignored); and each file on it.
The files need cpmdw. Without it, only the first two are compared (and only the first for TeleDisk).

check says, for each image:
  SEEN      the same file is in the database
  SECTORS   a different file with the same sectors
  FILES     every file on it is on images in the database
  PART      some of its files are
  NEW       nothing matches
  REPEAT    not in the database, but the same as an earlier one in this check

The images are only ever read. The database holds the full paths of your images: think before sharing it.
Exit status: 0, or 1 if a file could not be read, or 2 for a wrong command.
"""
import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import zipfile
from concurrent.futures import ThreadPoolExecutor

SCHEMA_VERSION = 1
SCHEMA = """
create table image(id integer primary key, path text unique not null, size int, mtime int, sha text not null,
  sectors text, format text, note text, reader text);
create table file(image int not null references image(id) on delete cascade, volume text, name text, size int,
  sha text not null);
create index image_sha on image(sha);
create index image_sectors on image(sectors);
create index file_sha on file(sha);
create index file_image on file(image);
"""
# .raw is compared as a whole file only: it is usually a dump of another image, and slow to work out.
WITH_FILES = ('.imd', '.td0', '.img', '.ima', '.dsk', '.dsd', '.ssd')
IMAGES = WITH_FILES + ('.raw', '.hfe', '.scp', '.zip')
BIGGEST = 64 << 20
FILLER = b'\x00\x1a\xe5\xff'


class Failure(Exception):
    """Something the user has to put right; the message says what."""


def digest(data):
    return hashlib.sha256(data).hexdigest()


# ---- images -----------------------------------------------------------------------------------------------------

def imd_track(data, at, out):
    """Reads one ImageDisk track record at `at` into out {(cylinder, head, id): bytes or None}; returns its end."""
    mode, cylinder, head, count, size = data[at:at + 5]
    if mode > 5 or size > 6:
        raise ValueError('not a track record')
    at += 5
    ids = data[at:at + count]
    at += count * (1 + bool(head & 0x80) + bool(head & 0x40))       # the cylinder and head maps are not compared
    length = 128 << size
    for sector in ids:
        kind = data[at]
        at += 1
        if kind > 8:
            raise ValueError('not a sector record')
        content = None
        if kind and kind % 2:
            content = data[at:at + length]
            at += length
        elif kind:
            content = data[at:at + 1] * length
            at += 1
        out[(cylinder, head & 1, sector)] = content
    return at


def sector_digest(data):
    """The checksum of an ImageDisk file's sectors, or None if it isn't one or holds no data. Any first line will do."""
    at = data.find(b'\x1a') + 1
    sectors = {}
    try:
        while 0 < at < len(data):
            at = imd_track(data, at, sectors)
    except (IndexError, ValueError):
        return None
    if at != len(data) or not any(sectors.values()):
        return None
    h = hashlib.sha256()
    for key in sorted(sectors):
        content = sectors[key]
        h.update(b'%d %d %d %d\n' % (*key, -1 if content is None else len(content)))
        h.update(content or b'')
    return h.hexdigest()


class Reader:
    """cpmdw, if there is one."""

    def __init__(self, program):
        self.program = shutil.which(program or os.environ.get('CPMDW') or 'cpmdw')
        self.version = None
        if program and not self.program:
            raise Failure('%s: no such program' % program)
        if self.program:
            r = subprocess.run([self.program, '--version'], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            self.version = r.stdout.decode('utf-8', 'replace').strip()
            if r.returncode or not self.version.startswith('cpmdw'):
                raise Failure('%s is not cpmdw' % self.program)

    def run(self, *args):
        """cpmdw's JSON answer; one with ok false if it gave none."""
        try:
            r = subprocess.run([self.program, '--json', *args], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                               timeout=300)
            return json.loads(r.stdout.decode('utf-8', 'replace'))
        except (ValueError, subprocess.TimeoutExpired) as e:
            return {'ok': False, 'error': {'message': 'cpmdw gave no answer (%s)' % type(e).__name__}, 'result': {}}

    def layout(self, image):
        """(format name or None, volumes, note)"""
        answer = self.run('info', image)
        result = answer.get('result') or {}
        app = result.get('app') or {}
        if not answer.get('ok') or app.get('kind') not in ('cpm', 'torch'):
            return None, [], 'not recognised as CP/M'
        name = (app.get('format') or {}).get('name')
        if app.get('confidence') not in ('high', 'medium'):
            return name, [], 'the layout is uncertain, so its files are not compared'
        volumes = [v['vol'] for v in result.get('volumes') or []]
        if not app.get('fromLibrary') or not name:                  # since cpmdw 1.13 never more than medium
            return 'custom', volumes, 'the layout was worked out, not a known one: its files may be wrong'
        if app['confidence'] == 'medium':
            return name, volumes, 'cpmdw is only fairly sure of the layout: its files may be wrong'
        return name, volumes, None

    def extract(self, options, image, to):
        """Extracts every file it can into to, a folder for each user; returns the names of the others."""
        if self.run(*options, 'get', image, '/', to, '--user-folders=off').get('ok'):
            return []
        # One file that can't be read stops the whole of that, so take them one at a time.
        entries = (self.run(*options, 'ls', '-R', image).get('result') or {}).get('entries') or []
        lost = []
        for number, entry in enumerate(e for e in entries if e['kind'] == 'file'):
            alone = os.path.join(to, 'alone%d' % number)
            os.mkdir(alone)
            if self.run(*options, 'get', image, entry['display'], alone).get('ok'):
                user = os.path.join(to, entry['path'][0].replace(' ', ''))
                os.makedirs(user, exist_ok=True)
                for path in list(files_under(alone)):
                    os.replace(path, os.path.join(user, os.path.basename(path).upper()))
            else:
                lost.append(entry['display'])
            shutil.rmtree(alone)
        return lost

    def files(self, image, folder):
        """(format, note, [(volume, name, size, checksum)]) of an image, using an empty folder"""
        name, volumes, note = self.layout(image)
        found = []
        for number, volume in enumerate(volumes):
            to = os.path.join(folder, 'side%d' % number)
            os.mkdir(to)
            # Not with --format to save time: that leaves out the order of the sides that was found in a raw image.
            lost = self.extract(['--vol=' + volume] if len(volumes) > 1 else [], image, to)
            if lost:
                note = '; '.join(filter(None, (note, 'not every file could be read: ' + ', '.join(lost))))
            for path in files_under(to):
                with open(path, 'rb') as f:
                    data = f.read()
                if data.strip(FILLER):                              # an empty or blank file says nothing
                    found.append((volume, os.path.relpath(path, to).replace(os.sep, '/'), len(data), digest(data)))
        found.sort()
        return name, note or same_sides(volumes, found), found


def same_sides(volumes, found):
    sides = [{f[1:] for f in found if f[0] == v} for v in volumes]
    return 'both sides hold the same files' if len(sides) == 2 and sides[0] and sides[0] == sides[1] else None


def files_under(folder):
    for where, folders, names in os.walk(folder):
        folders.sort()
        for name in sorted(names):
            path = os.path.join(where, name)
            if not os.path.islink(path):
                yield path


def read_image(path, name, data, reader, known):
    """What there is to know about one image. Its files are left out when its checksum or its sectors' is in known."""
    r = dict(path=path, size=len(data), mtime=None, sha=digest(data), sectors=sector_digest(data), format=None,
             note=None, reader=reader.version, files=[])
    ending = os.path.splitext(name.lower())[1]
    if r['sha'] in known or r['sectors'] in known:
        return r
    if not reader.program or ending not in WITH_FILES:
        return r
    with tempfile.TemporaryDirectory(prefix='cpmseen-') as folder:
        image = os.path.join(folder, 'image' + ending)
        if r['sectors'] and data[:4] != b'IMD ':                    # any first line does for us, but not for cpmdw
            data = b'IMD 1.18: 01/01/2000 00:00:00\r\n' + data[data.index(b'\x1a'):]
        with open(image, 'wb') as f:
            f.write(data)
        if ending == '.td0':
            as_imd = os.path.join(folder, 'as.imd')
            if reader.run('convert', image, as_imd, '--container=imd').get('ok'):
                with open(as_imd, 'rb') as f:
                    r['sectors'] = sector_digest(f.read())
            if r['sectors'] in known:
                return r
        files = os.path.join(folder, 'files')
        os.mkdir(files)
        r['format'], r['note'], r['files'] = reader.files(image, files)
    return r


def read_path(path, reader, known):
    """The images in one file: itself, or for a zip those inside it as well. An unreadable one has 'error'."""
    try:
        with open(path, 'rb') as f:
            data = f.read()
        found = [read_image(path, path, data, reader, known)]
        found[0]['mtime'] = os.stat(path).st_mtime_ns
        if path.lower().endswith('.zip'):
            with zipfile.ZipFile(path) as z:
                for m in z.infolist():
                    if m.filename.lower().endswith(IMAGES[:-1]) and m.file_size <= BIGGEST:
                        found.append(read_image(path + '!' + m.filename, m.filename, z.read(m), reader, known))
        return found
    except (OSError, zipfile.BadZipFile, RuntimeError, NotImplementedError) as e:
        return [dict(path=path, error=str(e))]


def read_all(todo, reader, known=frozenset()):
    with ThreadPoolExecutor(os.cpu_count() or 1) as pool:
        for found in pool.map(lambda p: read_path(p, reader, known), todo):
            yield from found


# ---- the database -----------------------------------------------------------------------------------------------

def default_database():
    home = os.path.expanduser('~')
    if sys.platform == 'win32':
        base = os.environ.get('LOCALAPPDATA') or home
    elif sys.platform == 'darwin':
        base = os.path.join(home, 'Library', 'Application Support')
    else:
        base = os.environ.get('XDG_DATA_HOME') or os.path.join(home, '.local', 'share')
    return os.path.join(base, 'cpmseen', 'cpmseen.sqlite')


def open_database(path, create):
    if not os.path.exists(path):
        if not create:
            raise Failure('there is no database at %s yet: use add first' % path)
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    db = sqlite3.connect(path)
    db.execute('pragma foreign_keys=on')
    version = db.execute('pragma user_version').fetchone()[0]
    if version == 0 and not db.execute('select 1 from sqlite_master').fetchone():
        db.executescript(SCHEMA + 'pragma user_version=%d;' % SCHEMA_VERSION)
    elif version != SCHEMA_VERSION:
        raise Failure('%s was not made by this version of cpmseen.py' % path)
    return db


def text(path):
    """A path that can be stored and printed, whatever bytes are in it."""
    return path.encode('utf-8', 'surrogateescape').decode('utf-8', 'replace')


def store(db, r):
    path = text(r['path'])
    db.execute('delete from image where path=?', (path,))
    row = db.execute('insert into image(path,size,mtime,sha,sectors,format,note,reader) values(?,?,?,?,?,?,?,?)',
                     (path, *(r[k] for k in ('size', 'mtime', 'sha', 'sectors', 'format', 'note', 'reader'))))
    db.executemany('insert into file values(?,?,?,?,?)', [(row.lastrowid, *map(clean, f)) for f in r['files']])


def clean(value):
    return text(value) if isinstance(value, str) else value


def inside(db, path):
    """The paths in the database of this file, what is in it (a zip), or what is under it (a folder)."""
    path = text(path)
    under = path.rstrip(os.sep) + os.sep
    return [p for p, in db.execute('select path from image')
            if p == path or p.startswith(under) or p.startswith(path + '!')]


# ---- commands ---------------------------------------------------------------------------------------------------

def images_in(args, problems):
    """The images named, and those in the folders named, each once."""
    seen = {}
    for arg in args:
        path = os.path.abspath(arg)
        if not os.path.exists(path):
            raise Failure('%s: not found' % arg)
        for p in ([path] if os.path.isfile(path) else files_under(path)):
            if p != path and not p.lower().endswith(IMAGES):
                continue
            if os.path.getsize(p) > BIGGEST:
                problems.append('%s: skipped, over %d MB' % (text(p), BIGGEST >> 20))
            else:
                seen[p] = True
    return list(seen)


def unchanged(db, path, reader):
    """Already stored, not changed since, and read by this cpmdw (another version may read its files differently)."""
    s = os.stat(path)
    row = db.execute('select size,mtime,reader from image where path=?', (text(path),)).fetchone()
    if row is None or row[:2] != (s.st_size, s.st_mtime_ns):
        return False
    return not reader.version or row[2] == reader.version


def add(db, args, reader, problems):
    todo = [p for p in images_in(args, problems) if not unchanged(db, p, reader)]
    count = 0
    for r in read_all(todo, reader):
        if 'error' in r:
            problems.append('%s: %s' % (text(r['path']), r['error']))
            continue
        if '!' not in r['path']:
            for old in inside(db, r['path']):
                db.execute('delete from image where path=?', (old,))
        store(db, r)
        count += 1
        if count % 200 == 0:
            db.commit()                                             # an interrupted run carries on from here
            print('%d...' % count, file=sys.stderr)
    db.commit()
    print('%d image%s added or updated.' % (count, '' if count == 1 else 's'))


class Checker:
    """Compares images with the database, leaving out the records of the images being checked themselves."""

    def __init__(self, db, todo):
        self.db = db
        self.mine = {text(p) for p in todo}
        self.earlier = {}

    def ours(self, path):
        return path in self.mine or path.split('!')[0] in self.mine

    def known(self):
        out = set()
        for path, sha, sectors in self.db.execute('select path,sha,sectors from image'):
            if not self.ours(path):
                out |= {sha, sectors}
        return out - {None}

    def matches(self, sql, value):
        rows = self.db.execute(sql, (value,)) if value else ()
        return sorted({p for p, in rows if not self.ours(p)})

    def verdict(self, r):
        """{verdict, path, note, matches: [paths]}, and for a disc compared by its files also files, seen, most (on
        the first match) and new: [(volume, name, size)]"""
        out = dict(path=text(r['path']), note=r['note'], matches=[])
        for verdict, column in (('SEEN', 'sha'), ('SECTORS', 'sectors')):
            out['matches'] = self.matches('select path from image where %s=?' % column, r[column])
            if out['matches']:
                return dict(out, verdict=verdict)
        for key in (r['sha'], r['sectors']):
            if key and key in self.earlier:
                return dict(out, verdict='REPEAT', matches=[self.earlier[key]])
        self.earlier.update({k: out['path'] for k in (r['sha'], r['sectors']) if k})
        return self.by_files(r, out) if r['files'] else dict(out, verdict='NEW')

    def by_files(self, r, out):
        files = {f[1:]: f for f in reversed(r['files'])}                 # a file on both sides counts once
        new, where = [], {}
        for f in sorted(files.values()):
            hits = self.matches('select path from file join image on image.id=file.image where file.sha=?', f[3])
            for path in hits:
                where[path] = where.get(path, 0) + 1
            if not hits:
                new.append(f[:3])
        best = sorted(where, key=lambda p: (-where[p], p))
        verdict = 'NEW' if not where else 'PART' if new else 'FILES'
        return dict(out, verdict=verdict, matches=best, files=len(files), seen=len(files) - len(new), new=new,
                    most=where[best[0]] if best else 0)


def describe(v, listing):
    """One result as text."""
    line = '%-8s %s' % (v['verdict'], v['path'])
    if 'files' in v:
        line += '\n           %d of %d files seen' % (v['seen'], v['files'])
        if v['matches']:
            line += '; %d of them on %s' % (v['most'], v['matches'][0])
    elif v['matches']:
        more = len(v['matches']) - 1
        line += '\n           = %s%s' % (v['matches'][0], ' and %d more' % more if more else '')
    if v['note']:
        line += '\n           (%s)' % v['note']
    if listing:
        line += ''.join('\n           new: %s %s, %d bytes' % tuple(f) for f in v.get('new', ()))
    return line


def check(db, args, reader, problems, listing, as_json):
    todo = images_in(args, problems)
    checker = Checker(db, todo)
    results, count = [], {}
    for r in read_all(todo, reader, checker.known()):
        if 'error' in r:
            problems.append('%s: %s' % (text(r['path']), r['error']))
            continue
        v = checker.verdict(r)
        count[v['verdict']] = count.get(v['verdict'], 0) + 1
        if as_json:
            results.append(v)
        else:
            print(describe(v, listing), flush=True)
    if as_json:
        print(json.dumps({'schema': 1, 'images': results, 'problems': problems}, indent=2))
    else:
        order = ('SEEN', 'SECTORS', 'FILES', 'PART', 'NEW', 'REPEAT')
        print('\n' + (', '.join('%s %d' % (k, count[k]) for k in order if k in count) or 'No disc images there.'))


def find(db, what):
    # (instr, not like: a name may hold % or _)
    images = """select substr(sha,1,16), coalesce(format,'-'), path from image
        where instr(lower(path),lower(?)) or instr(sha,lower(?))=1 order by path"""
    files = """select substr(f.sha,1,16), f.size, f.name, f.volume, i.path from file f join image i on i.id=f.image
        where instr(lower(f.name),lower(?)) or instr(f.sha,lower(?))=1 order by f.name, i.path"""
    print_rows(db.execute(images, (what, what)), 'image %s  %s  %s')
    print_rows(db.execute(files, (what, what)), 'file  %s  %d  %s  on %s of %s')


def print_rows(rows, how):
    for row in rows:
        print(how % row)


def forget(db, args):
    gone = {p for arg in args for p in inside(db, os.path.abspath(arg))}
    db.executemany('delete from image where path=?', [(p,) for p in gone])
    db.commit()
    print('%d forgotten.' % len(gone))


def stats(db, path, reader):
    def one(sql):
        return db.execute(sql).fetchone()[0]
    print('database: %s' % path)
    print('images:   %d (%d different)' % (
        one('select count(*) from image'), one('select count(distinct sha) from image')))
    print('files:    %d (%d different), from %d images' % (
        one('select count(*) from file'), one('select count(distinct sha) from file'),
        one('select count(distinct image) from file')))
    print('cpmdw:    %s' % (reader.version or 'not found: files on the discs are not compared'))
    print_rows(db.execute('select count(*),note from image where note is not null and note not like ? group by note '
                          'order by 1 desc', ('not every file%',)), '%6d  %s')
    damaged = one("select count(*) from image where note like 'not every file%'")
    if damaged:
        print('%6d  not every file could be read' % damaged)


# ---- the command line -------------------------------------------------------------------------------------------

def parse(argv):
    options = {'db': default_database(), 'cpmdw': None, 'files': False, 'json': False}
    words = []
    for n, a in enumerate(argv):
        name, equals, value = a[2:].partition('=')
        if a == '--':
            words += argv[n + 1:]
            break
        if not a.startswith('--'):
            words.append(a)
        elif name in ('db', 'cpmdw') and value:
            options[name] = value
        elif name in ('files', 'json') and not equals:
            options[name] = True
        else:
            raise Failure('unknown option %s (--help lists them)' % a)
    least = {'add': 1, 'check': 1, 'find': 1, 'forget': 1, 'stats': 0}
    if not words or words[0] not in least or len(words) - 1 < least[words[0]]:
        raise Failure('add, check, find, forget or stats, then what to work on (--help explains)')
    return options, words[0], words[1:]


def run(argv):
    options, command, args = parse(argv)
    problems = []
    db = open_database(options['db'], command == 'add')
    reader = Reader(options['cpmdw']) if command in ('add', 'check', 'stats') else None
    if command in ('add', 'check') and not reader.program:
        print('cpmseen.py: cpmdw not found, so the files on the discs are not compared (see --cpmdw)', file=sys.stderr)
    if command == 'add':
        add(db, args, reader, problems)
    elif command == 'check':
        check(db, args, reader, problems, options['files'], options['json'])
    elif command == 'find':
        find(db, ' '.join(args))
    elif command == 'forget':
        forget(db, args)
    else:
        stats(db, options['db'], reader)
    for p in problems:
        print('cpmseen.py: ' + p, file=sys.stderr)
    return 1 if problems else 0


def main():
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors='replace')                        # a Windows console can't show every name
    if not sys.argv[1:] or '--help' in sys.argv or '-h' in sys.argv:
        print(__doc__.strip())
        return 0
    try:
        return run(sys.argv[1:])
    except (Failure, OSError, sqlite3.Error) as e:
        print('cpmseen.py: %s' % e, file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
