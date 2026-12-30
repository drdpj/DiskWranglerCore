# DiskWranglerCore

The code shared by the Disk Wrangler programs, [Acorn Disk Wrangler](https://github.com/drdpj/AcornDiskWrangler),
[CP/M Disk Wrangler](https://github.com/drdpj/CPMDiskWrangler) and
[FLEX Disk Wrangler](https://github.com/drdpj/FLEXDiskWrangler): one copy instead of three that have to be kept
in step by hand. Qt 6, with Qt 5.15 still supported. GPL v3 or later, like the programs.

It holds everything the programs share: the disc and tape image files with their staged changes and checked save, the
filesystem interface and the filesystems more than one machine used (DFS, FAT), working out what a disc is, copying
files between discs and the computer with their attributes, the window, the console programs' commands, and the
scripts that build and package the programs. Each program adds its own machine's filesystems and dialogs.

**Writing a program on the core:** [docs/guide.md](docs/guide.md) shows how the pieces fit and what a program
writes itself. [docs/design.md](docs/design.md) says why things are as they are, and how each version changed them.

## Using it
Add it to a program as a git submodule named `core`, pinned to a version tag:

    git submodule add https://github.com/drdpj/DiskWranglerCore.git core
    git -C core checkout v1.20.0
    git add core .gitmodules

Clone such a program with `git clone --recurse-submodules`, or run `git submodule update --init` in a clone you
already have.

qmake (Qt 5 or 6) compiles the core's sources into the program; in its `.pro` file:

    !include(core/diskwranglercore.pri): error("core/ is empty: run 'git submodule update --init'")

CMake (Qt 6 or Qt 5) links a static library:

    add_subdirectory(core)
    target_link_libraries(myapp DiskWrangler::Core)

Headers are included as `<diskwrangler/ui/licences.h>`; everything is in `diskwrangler/<module>/`. A test or tool
that needs only the device layer (QtCore) can include `core/diskwrangler-device.pri`, or link `DiskWrangler::Device`;
the filesystem layer alone is `core/diskwrangler-fs.pri` / `DiskWrangler::Fs`; the transfer items and retro-files
are `core/diskwrangler-xfer.pri` / `DiskWrangler::Xfer`. The filesystem modules are optional:
a program takes the ones it registers, `core/diskwrangler-dfs.pri` / `DiskWrangler::Dfs` and
`core/diskwrangler-fat.pri` / `DiskWrangler::Fat`, and a program whose machine saved to cassette takes the tape
layer, `core/diskwrangler-tape.pri` / `DiskWrangler::Tape`; one that opens zip files takes
`core/diskwrangler-archive.pri` / `DiskWrangler::Archive` (each `.pri` brings what it stands on, and adds it only
once).

A program's console program (QtCore only, no display needed) has its own `.pro` beside the program's, named to end
in `dw.pro` (`acorndw.pro`, `cpmdw.pro`, `flexdw.pro`), with `QT = core` and `CONFIG += console`, including
`core/diskwrangler-cli.pri` and the filesystem modules it registers; in CMake it links `DiskWrangler::Cli` and
`Qt::Core` only. It supplies a `dw::cli::Backend` (how an image is opened, how a blank one is made, how host files
become items and back) and its `main` calls `dw::runCli`; [docs/cli.md](docs/cli.md) describes the commands and how
to write a `Backend`. The CI scripts find the `*dw.pro`, build it and ship it with the program
([docs/building.md](docs/building.md)).

## Layout
| Folder | Holds |
|---|---|
| `diskwrangler/app/` | who a program is (`appinfo.h`: `AppInfo`), the image a window shows (`document.h`: `Document`), settings (`appsettings.h`), files opened from the Finder (`fileopen.h`), the clock everything that writes a date to a disc asks (`clock.h`: `dw::now`, fixed by `SOURCE_DATE_EPOCH` in the console programs) |
| `diskwrangler/ui/` | the window kit (`discwindow.h`: `DiscWindow`, with its disc map, deleted files and clearing in `discwindow_map.cpp`, and Copy and Paste, Delete, Properties, Check, Extract and importing in `discwindow_files.cpp`; `volumepane.h`: `VolumePane`, `PaneLayout`; `importsession.h`: `ImportSession`, the windows' imports on the `Importer`), the button bar, the licences viewer, `treecolumns.h` (`setupTreeColumns`), `uihelpers.h` (`fmtBytes`, `anyCase`, `deleteKeys`, `rootLabel`), the viewer dialog, the drag-out MIME helpers |
| `diskwrangler/xfer/` | a module of its own: `TransferItem`, the retro-files reader and writer with its `HostPolicy` and `HostPlan` (the names it will write, asked about before Extract overwrites a file), `hostSafeName`, the private MIME types, the `Importer` that the command line's `put` and `copy` and the windows' imports share (QtCore only) |
| `diskwrangler/text/` | the file-viewer registry with the Plain and Hex viewers, and the text helpers (QtCore only) |
| `diskwrangler/device/` | `Container` (the image file: raw, ImageDisk, DSK / extended DSK, TeleDisk; physical and stored-bytes views; staging; `commit` and `saveAs`), `Linear` (a disc as one run of bytes, through a `SideOrder`), `SafeSave` (temporary copy, check, `.bak`, atomic replace), and files written on the computer so that a failure loses nothing (`hostfile.h`: `writeAll`, `moveOnto`, `copyOnto`, `sameFile`) (QtCore only) |
| `diskwrangler/fs/` | `Volume`, `Path`, `Entry`, `AttrSpec`, `NameRules` (`volume.h`), `Disc` with its mounts, transactions and checked save (`disc.h`), detection by tiers: `Probe`, `Candidate`, `decide` (`detection.h`), the new-disc presets registry (`presets.h`), the disc map and clearing unused space (`usage.h`) (QtCore only) |
| `diskwrangler/archive/` | zip files, read only: `ZipFile` (its entries, their extra fields, and their data unpacked and checked) (QtCore only) |
| `diskwrangler/tape/` | tape images: `TapeFile` (UEF, gzip or not, TZX / CDT, TAP; its chunks kept exactly, changes staged, the checked save), `pieces()` (the chunks read as tones, gaps and data with their codings, `chunkOf` for where a byte came from), and the encoders that make chunks (`records.h`) (QtCore only) |
| `diskwrangler/fs/dfs/`, `fs/fat/` | the optional modules: Acorn DFS (Watford 62-file catalogues, Acorn Atom DOS, `.inf` lines, addresses, directory letters copied to ADFS, Acorn Z80 CP/M's catalogue) and FAT12/16, each with its probe and its `Volume` adapter (QtCore only) |
| `diskwrangler/cli/` | the command-line layer: `Backend`, `OpenedImage` and `runCli` (`cli.h`), the argument and script parser, the JSON output and exit codes, `cli.cpp` (the command table, help, `script`, `runCli`) and the commands by what they work on: `commands_read.cpp` (info, check, ls), `commands_files.cpp` (get, put, rm, mkdir, mv, attr, undelete), `commands_disc.cpp` (new, convert, copy, title, boot, map, wipe), with what they share in `context.cpp` (`context.h` is private) (QtCore only) |
| `diskwrangler/app/handoff.h`, `ui/handoffdialog.h` | opening an image another program of the family owns: finding and starting it, the messages, and the question when two readings are equally likely |
| `ci/` | the build, licence-collecting, `.deb`, Windows installer and complete-source-archive scripts the programs' workflows run as `core/ci/...`; they also build and ship each program's console program (`AppRun.in` is the AppImage's start script for it) and its manual page (`check-manpage.sh` checks the page against the program); and the code checks (`lint.sh`: compiler warnings, clazy, functions over 100 lines), run here and in the programs' workflows |
| `tools/` | stand-alone scripts for people using the programs: `fix_imd_header.py` and `cpmseen.py` (see Tools below) |
| `docs/` | the guide to writing a program on the core (`guide.md`); the design and its amendments; building and releasing; the command-line programs (`cli.md`); the retro-files drag format |
| `tests/` | `settingstest`, `xfertest` (names, retro-files round trips, policy hooks), `uitest` (helpers, viewers, the dialog, the window kit and its import session on `tests/memvolume.h`), `devicetest` (containers, staging, `Linear`, the checked save), `volumetest` (`Volume`, `Disc` transactions, detection by tiers, on a toy filesystem), `moduletest` (the DFS and FAT modules, with their path syntax), `usagetest` (the disc map, clearing unused space and undelete, on DFS and FAT discs), `fatundelete` (`tests/fat_undelete_check.py`: FAT undelete against an independent reader and mtools), `importtest` (the `Importer`), `tapetest` (the tape layer), `ziptest` (the zip reader, on whole and damaged zips), `tapecheck` (`tests/tape_check.py` reads the same tapes independently), `tests/cpmseen_check.py CPMDW` (`tools/cpmseen.py`, run by hand: it needs a `cpmdw`) and `clitest` (argument and script parsing, paths, the `Importer`, the JSON encodings): `cmake -S . -B build && cmake --build build && ctest --test-dir build`, or the qmake `tests/*.pro` |

## Tools
`tools/fix_imd_header.py` (Python 3, nothing else needed) repairs ImageDisk files that other programs wrote slightly
wrong, so that the Disk Wrangler programs recognise them:

- a first line that isn't `IMD <version>: <date>` (early dumpfloppy writes `dumpfloppy 1: ...`); it becomes
  `IMD 1.18:` with the original date, and the old line is kept in the comment;
- empty track records with an invalid mode byte at the end of the file (HxC Floppy Emulator 2.12 writes them after the
  last real track); they are cut off.

```
python3 tools/fix_imd_header.py --dry-run *.imd   # say what would change
python3 tools/fix_imd_header.py broken.imd        # fix it, keeping the original as broken.imd.orig
```

It only changes a file that is otherwise whole ImageDisk, and leaves anything else alone with a message.

`tools/cpmseen.py` (Python 3.8 or later, and `cpmdw` from
[CP/M Disk Wrangler](https://github.com/drdpj/CPMDiskWrangler/releases)) tells you whether you already have a CP/M disc. It
keeps a database of checksums: of each image, of its sectors, and of every file on it. So it knows a disc again when it has been
imaged twice, or turned from TeleDisk into ImageDisk, and it shows which files on a disc are new to you.

```
python3 tools/cpmseen.py add ~/discs                 # remember a collection
python3 tools/cpmseen.py check ~/Downloads/new       # what of this is new?
python3 tools/cpmseen.py check --files disc.imd      # and which files on this disc?
python3 tools/cpmseen.py find WS.COM                 # where is it?
```

It never writes to an image. Running `add` again after installing a new `cpmdw` reads the discs again, as it may know more
formats. The database is only on your computer; it holds the full paths of your images. `--help` has the rest.

## Versions
Semantic-version tags; a program pins one tag through its submodule. Since 1.0.0 the interfaces are settled: a new
major version means an interface break, a minor one adds something, a patch fixes. `DW_CORE_VERSION` (`cli/cli.h`)
is raised with every tag. [docs/design.md](docs/design.md) has the detail, in its "Amendments" sections.

| Version | What it brought |
|---|---|
| 0.1 to 0.3 | the settings helper, button bar, licences viewer and CI scripts; the transfer item, retro-files and viewers; the device layer |
| 0.4, 0.5 | `Volume`, `Disc` and detection by tiers, the DFS and FAT modules; the command line |
| 0.6 to 0.15 | the window kit, the `Importer`, the one host-file reader, the presets registry; `Disc::transact` the only rollback |
| 1.0 | the interfaces settled |
| 1.1 | dragging files out works on Linux under X11 and XWayland (`VolumePane::execDragOut`) |
| 1.2, 1.3 | a track 0 with a shape of its own (`setOwnTrack0`), and `--track0` |
| 1.4 | tapes (`diskwrangler/tape/`), `Entry::label`, `Caps::ordered` |
| 1.5 | manual pages, and `COMMAND --help` lists the options |
| 1.6 | Acorn Atom DOS discs; 1.6.1: raw tracks of 256 or more sectors, skipped diskdefs reported |
| 1.7 | the disc map and clearing unused space (`Volume::usage`, `Disc::wipe`, `map`, `wipe`) |
| 1.8 | undelete (`Volume::deleted`, `undelete`, `ls --deleted`) |
| 1.9 | RISC OS HostFS names (`get --sidecars=hostfs`), for a program that opts in |
| 1.10 | the file list's column edges drag as in a spreadsheet |
| 1.11 | the head number a disc's sector IDs record (`RawLayout::idHead`) |
| 1.12 | damaged container files refused, saves follow symbolic links, `Container::ReadAhead` |
| 1.13 | the Atom's default directory is a space, `$` a real `$`; names holding `%1` to `%9` right in messages |
| 1.14 | a deleted file extracted by itself, broken links replaced, `drawnIcon` |
| 1.15 | Extract and `--manifest` never overwrite without asking (`HostPlan`, `confirmOverwrite`, `withExtension`) |
| 1.16 | `new`, `convert` and `--manifest` onto a symbolic link replace the link itself |
| 1.17 | a host file that can't be written whole is an error, and replacing one is a single step (`device/hostfile.h`) |
| 1.22 | zip files (`diskwrangler/archive/`), `Volume::sourceFsOf`; 1.21.1: files dropped on the menu bar or button bar open |
