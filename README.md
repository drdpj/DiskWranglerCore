# DiskWranglerCore

The code shared by the Disk Wrangler programs, [Acorn Disk Wrangler](https://github.com/drdpj/AcornDiskWrangler),
[CP/M Disk Wrangler](https://github.com/drdpj/CPMDiskWrangler) and
[FLEX Disk Wrangler](https://github.com/drdpj/FLEXDiskWrangler): one copy instead of three that have to be kept
in step by hand. Qt 6, with Qt 5.15 still supported. GPL v3 or later, like the programs.

Version 0.1 held what both programs already had in identical copies: the settings helper, the button bar, the
macOS "open from the Finder" filter, the Help > Licences viewer, the CI scripts, the shared documents and the
settings test. Version 0.2 adds the small UI helpers, the transfer item and the retro-files reader and writer, and
the file-viewer registry with its dialog. Version 0.3 adds the device layer: the disc image containers (raw,
ImageDisk, DSK, extended DSK, TeleDisk) with staged writes, the `Linear` view of a disc in its own sector numbering
(side orders, slices), and the checked save every program uses. Version 0.4 adds the filesystem layer: the `Volume`
interface (files by path, attributes described by `AttrSpec`), `Disc` (one image, several mounted volumes,
transactions), detection by tiers with the hand-over of a disc to the program it belongs to, and the first two
optional filesystem modules, DFS (with `.inf` files) and FAT. Version 0.5 adds the command-line layer that the
console programs `acorndw` and `cpmdw` are built on (one invocation, one checked save; `--json`, `--dry-run`, a
`script` command; see [docs/cli.md](docs/cli.md)), makes the transfer items and retro-files a module of their own
that needs only QtCore, adds a clock that can be fixed for repeatable output (`SOURCE_DATE_EPOCH`), and gives
`Volume` path parsing and display in each filesystem's own syntax. Versions 0.6 to 0.13 (step 5) add the window kit
both programs' main windows are built on (`DiscWindow`, `VolumePane`, the import session, Properties and Check as
hooks, the open pipeline with Locate... for another program), the `Importer`, the one host-file reader and the
new-disc presets registry. Version 0.14 ports the programs' tests to that API and drops what was kept for them;
0.15 makes `Disc::transact` the only rollback (the filesystem classes keep no snapshot of their own). Version 1.0
moves the rest of the window code both programs wrote alike into the kit (Copy and Paste, the sorting of drops, new
windows, the start-up in `main()`), keeps a DFS disc's title byte for byte, and settles the interfaces: from 1.0 a new
major version means an interface break. Version 1.1 makes dragging files out work on Linux under X11 and XWayland
(GNOME's Files, terminals) and has the window say whether anything was copied (`VolumePane::execDragOut`); 1.1.1 adds FLEX Disk Wrangler's
installer id. Version 1.2 lets a disc give cylinder 0 a shape of its own (`setOwnTrack0`: a single-density track 0
on a double-density disc), and 1.3 gives `new` and `convert` the `--track0=own|padded` option for a program that
lists it. Version 1.4 adds the tape layer (`diskwrangler/tape/`: UEF, TZX / CDT and TAP files, their chunks kept
exactly, read as tones, gaps and data, and encoders to write them), lets a `Disc` stage its changes in a tape instead
of a container, gives entries a `label` beside their unique name, and makes `rm` remove an ordered volume's entries
last first; 1.4.1 brings these documents up to date and adds the retro-files `uef` namespace; 1.4.2 adds FLEX Disk
Wrangler to the 32-bit Windows building document. Version 1.5 gives each console program a manual page in the Linux
`.deb`, checked against the program (`ci/check-manpage.sh`), and `COMMAND --help` lists the command's options.
Version 1.6 reads and writes Acorn Atom DOS discs in the DFS module; 1.7 adds the disc map and clearing unused space
(`Volume::usage`, `Disc::wipe`, the `map` and `wipe` commands); 1.8 adds undelete (`Volume::deleted`, `undelete`,
`ls --deleted`); 1.9 adds RISC OS HostFS names (`get --sidecars=hostfs`) for a program that opts in; 1.10 makes the
file list's column edges drag as in a spreadsheet; 1.11 lets a disc's format give the head number recorded in its
sector IDs (`RawLayout::idHead`); and 1.12 checks damaged ImageDisk, DSK and TeleDisk files more closely, saves through
symbolic links and reads a raw file faster while its format is worked out (`Container::ReadAhead`). The design, and how each version changed it, is in [docs/design.md](docs/design.md).

**Writing a program on the core:** [docs/guide.md](docs/guide.md) shows how the pieces fit and what a program
writes itself.

## Using it
Add it to a program as a git submodule named `core`, pinned to a version tag:

    git submodule add https://github.com/drdpj/DiskWranglerCore.git core
    git -C core checkout v1.15.0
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
layer, `core/diskwrangler-tape.pri` / `DiskWrangler::Tape` (each `.pri` brings what it stands on, and adds it only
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
| `diskwrangler/device/` | `Container` (the image file: raw, ImageDisk, DSK / extended DSK, TeleDisk; physical and stored-bytes views; staging; `commit` and `saveAs`), `Linear` (a disc as one run of bytes, through a `SideOrder`), `SafeSave` (temporary copy, check, `.bak`, atomic replace) (QtCore only) |
| `diskwrangler/fs/` | `Volume`, `Path`, `Entry`, `AttrSpec`, `NameRules` (`volume.h`), `Disc` with its mounts, transactions and checked save (`disc.h`), detection by tiers: `Probe`, `Candidate`, `decide` (`detection.h`), the new-disc presets registry (`presets.h`) (QtCore only) |
| `diskwrangler/tape/` | tape images: `TapeFile` (UEF, gzip or not, TZX / CDT, TAP; its chunks kept exactly, changes staged, the checked save), `pieces()` (the chunks read as tones, gaps and data with their codings, `chunkOf` for where a byte came from), and the encoders that make chunks (`records.h`) (QtCore only) |
| `diskwrangler/fs/dfs/`, `fs/fat/` | the optional modules: Acorn DFS (Watford 62-file catalogues, `.inf` lines, addresses, directory letters copied to ADFS, Acorn Z80 CP/M's catalogue) and FAT12/16, each with its probe and its `Volume` adapter (QtCore only) |
| `diskwrangler/cli/` | the command-line layer: `Backend`, `OpenedImage` and `runCli` (`cli.h`), the argument and script parser, the JSON output and exit codes, `cli.cpp` (the command table, help, `script`, `runCli`) and the commands by what they work on: `commands_read.cpp` (info, check, ls), `commands_files.cpp` (get, put, rm, mkdir, mv, attr, undelete), `commands_disc.cpp` (new, convert, copy, title, boot, map, wipe), with what they share in `context.cpp` (`context.h` is private) (QtCore only) |
| `diskwrangler/app/handoff.h`, `ui/handoffdialog.h` | opening an image another program of the family owns: finding and starting it, the messages, and the question when two readings are equally likely |
| `ci/` | the build, licence-collecting, `.deb`, Windows installer and complete-source-archive scripts the programs' workflows run as `core/ci/...`; they also build and ship each program's console program (`AppRun.in` is the AppImage's start script for it) and its manual page (`check-manpage.sh` checks the page against the program); and the code checks (`lint.sh`: compiler warnings, clazy, functions over 100 lines), run here and in the programs' workflows |
| `tools/` | stand-alone scripts for people using the programs: `fix_imd_header.py` (see Tools below) |
| `docs/` | the guide to writing a program on the core (`guide.md`); the design and its amendments; building and releasing; the command-line programs (`cli.md`); the retro-files drag format |
| `tests/` | `settingstest`, `xfertest` (names, retro-files round trips, policy hooks), `uitest` (helpers, viewers, the dialog, the window kit and its import session on `tests/memvolume.h`), `devicetest` (containers, staging, `Linear`, the checked save), `volumetest` (`Volume`, `Disc` transactions, detection by tiers, on a toy filesystem) `moduletest` (the DFS and FAT modules, with their path syntax), `usagetest` (the disc map, clearing unused space and undelete, on DFS and FAT discs), `fatundelete` (`tests/fat_undelete_check.py`: FAT undelete against an independent reader and mtools), `importtest` (the `Importer`), `tapetest` (the tape
layer; `tape_check.py` reads the same tapes independently) and `clitest` (argument and script parsing, paths, the `Importer`, the JSON encodings): `cmake -S . -B build && cmake --build build && ctest --test-dir build`, or the qmake `tests/*.pro` |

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

## Versions
Semantic-version tags; a program pins one tag through its submodule. Since 1.0.0 the interfaces are settled: a new
major version means an interface break, a minor one adds something, a patch fixes. `DW_CORE_VERSION` (`cli/cli.h`)
is raised with every tag.
