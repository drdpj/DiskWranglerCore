#!/usr/bin/env python3
# Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
#
# cpmseen_check.py: tests tools/cpmseen.py on discs it makes with cpmdw, in a temporary folder with its own database.
#
#   python3 cpmseen_check.py CPMDW        exit 0: all as expected
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools', 'cpmseen.py')
failures = 0


def expect(what, got, wanted):
    global failures
    if got != wanted:
        failures += 1
        print('FAIL %s: got %r, expected %r' % (what, got, wanted))


class Bench:
    def __init__(self, cpmdw, folder):
        self.cpmdw, self.folder = cpmdw, folder

    def at(self, *names):
        path = os.path.join(self.folder, *names)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        return path

    def tool(self, *args, status=0, cpmdw=None):
        r = subprocess.run([sys.executable, '-I', TOOL, '--db=' + self.at('db', 'seen.sqlite'),
                            '--cpmdw=' + (cpmdw or self.cpmdw), *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        expect('exit status of ' + ' '.join(args[:1]), r.returncode, status)
        return r.stdout.decode(), r.stderr.decode()

    def check(self, *paths, status=0):
        images = json.loads(self.tool('check', '--json', *paths, status=status)[0])['images']
        return {os.path.basename(i['path']): i for i in images}

    def disc(self, path, files, form='--format=rm-sd'):
        subprocess.run([self.cpmdw, 'new', path, form], check=True, stdout=subprocess.DEVNULL)
        for name, data in files.items():
            host = self.at('host', name)
            with open(host, 'wb') as f:
                f.write(data)
            subprocess.run([self.cpmdw, 'put', path, form, host, '/'], check=True, stdout=subprocess.DEVNULL)
        return path


def write(path, data):
    with open(path, 'wb') as f:
        f.write(data)


def read(path):
    with open(path, 'rb') as f:
        return f.read()


def make(b):
    """have/: a disc of A and B. new/: that disc in other guises, and discs of other files."""
    one, two, three = b'first file\r\n' * 40, b'second file\r\n' * 50, b'third file\r\n' * 60
    have = b.disc(b.at('have', 'a%b.imd'), {'ONE.TXT': one, 'TWO.TXT': two})
    shutil.copy(have, b.at('new', 'copy.imd'))
    data = read(have)
    end = data.index(b'\x1a')
    write(b.at('new', 'comment.imd'), data[:end] + b'another comment' + data[end:])
    write(b.at('new', 'dumpfloppy.imd'), b'dumpfloppy 1: 18/01/2013 19:10:22\r\n' + data[end:])
    b.disc(b.at('new', 'moved.imd'), {'TWO.TXT': two, 'ONE.TXT': one})
    b.disc(b.at('new', 'part.imd'), {'ONE.TXT': one, 'THREE.TXT': three})
    b.disc(b.at('new', 'other.imd'), {'THREE.TXT': three})
    shutil.copy(b.at('new', 'other.imd'), b.at('new', 'other2.imd'))
    whole = b'\x01' + (three + two)[:128]                            # a sector of THREE.TXT, recorded as lost
    write(b.at('new', 'lost.imd'), read(b.at('new', 'part.imd')).replace(whole, b'\x00', 1))
    b.disc(b.at('new', 'blank.imd'), {})
    write(b.at('new', 'junk.imd'), b'not a disc at all')
    write(b.at('new', 'broken.zip'), b'not a zip')
    write(b.at('new', 'readme.txt'), one)
    with zipfile.ZipFile(b.at('new', 'discs.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
        z.write(have, 'inside/z.imd')


def test_verdicts(b):
    got = b.check(b.at('new'), status=1)                            # 1: broken.zip can't be read
    wanted = {'copy.imd': 'SEEN', 'comment.imd': 'SECTORS', 'dumpfloppy.imd': 'SECTORS', 'moved.imd': 'FILES',
              'part.imd': 'PART', 'other.imd': 'NEW', 'other2.imd': 'REPEAT', 'blank.imd': 'NEW', 'junk.imd': 'NEW',
              'lost.imd': 'FILES', 'discs.zip': 'NEW', 'z.imd': 'SEEN'}
    expect('verdicts', {k: v['verdict'] for k, v in got.items()}, wanted)
    part = got['part.imd']
    expect('part', (part['files'], part['seen'], [n[1] for n in part['new']]), (2, 1, ['user0/THREE.TXT']))
    lost = got['lost.imd']
    expect('the files beside a lost one', (lost['files'], lost['seen']), (1, 1))
    expect('the lost one named', '0:THREE.TXT' in (lost['note'] or ''), True)
    shown = b.tool('check', '--files', b.at('new', 'part.imd'))[0]
    expect('listing', 'new:' in shown and 'THREE.TXT' in shown and '1 of 2 files seen' in shown, True)


def test_side_order(b):
    """A raw image with side 1 after side 0, which only detection can tell: the files must still be found."""
    files = {'F%d.TXT' % n: b'file %d\r\n' % n * 60 for n in range(12)}
    mixed = b.disc(b.at('sides', 'mixed.dsd'), files, '--format=acorn-z80')
    data, track = read(mixed), 10 * 256
    tracks = [data[i:i + track] for i in range(0, len(data), track)]
    write(b.at('sides', 'after.dsd'), b''.join(tracks[0::2] + tracks[1::2]))
    got = b.check(b.at('sides'))
    expect('files, either side order', [got[n].get('files') for n in ('mixed.dsd', 'after.dsd')], [12, 12])


def test_worked_out_layout(b):
    """A layout that isn't in the library is never certain: its files are compared all the same, and the doubt is said."""
    own = b.at('host', 'own.def')
    write(own, b'diskdef odd\n  seclen 512\n  tracks 40\n  sectrk 9\n  blocksize 1024\n  maxdir 48\n  skew 1\n'
               b'  boottrk 5\n  os 2.2\nend\n')
    disc, form = b.at('odd', 'odd.imd'), ('--diskdefs=' + own, '--format=odd')
    hosts = [b.at('host', 'ODD%d.TXT' % n) for n in range(12)]
    for n, host in enumerate(hosts):
        write(host, b'this is file %d of the odd disc\r\n' % n * (30 + 30 * n))
    subprocess.run([b.cpmdw, 'new', disc, *form], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([b.cpmdw, 'put', disc, *form, *hosts, '/'], check=True, stdout=subprocess.DEVNULL)
    got = b.check(disc)['odd.imd']
    expect('files, worked-out layout', got.get('files'), 12)
    expect('and the doubt', 'worked out' in (got['note'] or ''), True)


def test_database(b):
    before = {p: read(os.path.join(b.at('new', ''), p)) for p in os.listdir(b.at('new', ''))}
    expect('nothing to do again', b.tool('add', b.at('have'))[0], '0 images added or updated.\n')
    expect('a disc never matches itself', b.check(b.at('have'))['a%b.imd']['verdict'], 'NEW')
    expect('find, not a pattern', len(b.tool('find', 'a%b')[0].splitlines()), 1)
    expect('find a file', 'TWO.TXT' in b.tool('find', 'two.txt')[0], True)
    b.tool('add', b.at('new'), status=1)
    expect('a zip checked against itself', b.check(b.at('new', 'discs.zip'))['z.imd']['verdict'], 'SEEN')
    expect('images left alone', {p: read(os.path.join(b.at('new', ''), p)) for p in before}, before)
    expect('forget', b.tool('forget', b.at('new', 'discs.zip'))[0], '2 forgotten.\n')
    b.tool('forget', b.at('new'))
    expect('forgotten', b.check(b.at('new', 'other.imd'))['other.imd']['verdict'], 'NEW')


def test_new_reader(b):
    """Another version of cpmdw reads everything again."""
    other = b.at('bin', 'cpmdw')
    write(other, ('#!/bin/sh\n[ "$1" = --version ] && echo "cpmdw v99" && exit\nexec "%s" "$@"\n' % b.cpmdw).encode())
    os.chmod(other, 0o755)
    expect('read again', b.tool('add', b.at('have'), cpmdw=other)[0], '1 image added or updated.\n')
    expect('then not', b.tool('add', b.at('have'), cpmdw=other)[0], '0 images added or updated.\n')


def test_mistakes(b):
    b.tool('check', b.at('nothere'), status=2)
    b.tool('check', status=2)
    b.tool('add', '--wrong', b.at('have'), status=2)
    b.tool('check', b.at('have'), cpmdw='/bin/true', status=2)
    r = subprocess.run([sys.executable, '-I', TOOL, '--db=' + b.at('no', 'db'), 'stats'], stderr=subprocess.PIPE)
    expect('no database', (r.returncode, bool(re.search(b'use add first', r.stderr))), (2, True))
    expect('and none made', os.path.exists(b.at('no', 'db')), False)


def main():
    if len(sys.argv) != 2:
        sys.exit('usage: cpmseen_check.py CPMDW')
    with tempfile.TemporaryDirectory() as folder:
        b = Bench(shutil.which(sys.argv[1]) or sys.exit('no such program'), folder)
        make(b)
        expect('add', b.tool('add', b.at('have'))[0], '1 image added or updated.\n')
        test_verdicts(b)
        test_side_order(b)
        test_worked_out_layout(b)
        test_database(b)
        if os.name == 'posix':
            test_new_reader(b)
        test_mistakes(b)
    print('cpmseen: %s' % ('%d failed' % failures if failures else 'all as expected'))
    sys.exit(1 if failures else 0)


main()
