# DiskWranglerCore: the design

Begun Nov 6, 2026 · Daniel

> **How to read this.** It is two things. The sections from "Summary" to "Open questions" are the design **as it was
> planned**, before any of it was built: they say why the core is shaped as it is, and are kept as written, their code
> sketches and "today" included. Two of them, "Disc map" and "Undelete", were written later and describe what is there
> now. The "Amendments" sections after them say what was **built differently**, step by step and then version by version;
> where they disagree with the plan, they are right. To write a program on the core, read [guide.md](guide.md); for what
> each class does, its header.
>
> **The plan's names against the real ones:**
>
> | In the plan | As built |
> | --- | --- |
> | `wcore/device`, `wcore/fs`, `wcore/xfer`, `wcore/text` | `diskwrangler/device/`, `fs/`, `xfer/`, `text/` |
> | `wcore/detect`, `FsFactory` | `diskwrangler/fs/detection.h`, `Probe` |
> | `wui`, `DropTree` | `diskwrangler/ui/`, `VolumePane` |
> | `wapp`, `dw::runApp(AppInfo)` | `diskwrangler/app/`, `ui/startup.h` |
> | `wcli` | `diskwrangler/cli/` |
> | a class for each container; `Mapping` | one `Container` with a `Kind`; `SideOrder` under a `Linear` |
> | `Volume::actions()`, `ImportPrompt` | the window kit's hooks |
> | `device/flux`, `Charset`, a viewer pack | not built |
> | (not planned) | `diskwrangler/tape/`, `fs/usage.h`, undelete |

## Summary

The split works. A shared **DiskWranglerCore** library can hold the disc-image containers, a filesystem interface, detection, transfer (retro-files) and the whole Qt front end. Each Wrangler app then becomes a set of filesystem plug-ins plus branding. Checked on paper against ADFS, DFS, DOS/FAT, CP/M, Torch CP/N and FLEX, the interface holds, with five changes from what either app does today:

1. **One staging model, at sector level, in the device layer.** Today Acorn stages byte extents in `Adfs::Image` and CP/M stages sectors in `Disk::Image`. Volumes stop doing their own snapshot/restore.
2. **Volumes own their logical-to-physical mapping.** The device offers both a linear view and cylinder/head/sector-ID access, because FLEX addresses sectors by (track, sector ID) and CP/M by skewed logical sector.
3. **Paths, not sector numbers, identify files.** DFS directory letters stay an attribute, mapped per destination on copy; CP/M user areas become *namespace* levels.
4. **Attributes are described by a schema per filesystem.** Columns, the Properties dialog and retro-files groups are all built from it, replacing `dfsProps` / `dosProps` and friends.
5. **Detection returns tiers, not raw scores.** CP/M's scores and Acorn's single verdict can't be compared, and each app gets a "belongs to another app" answer for free.

The repo plan from earlier stands: a separate `DiskWranglerCore` repo, used by each app as a git submodule pinned to a tag. The core ships a `.pri` file for qmake (Qt 5) and a `CMakeLists.txt` (Qt 6). Migration is six patch series, lowest risk first; the main window moves last.

## What exists today (November 2026, before the split)

About a third of each app is already the same code kept in step by hand; the rest splits into a reusable skeleton with filesystem logic wired straight in. Checked against AcornDiskWrangler `00ad2ed` and CPMDiskWrangler `311b04e`.

| Group | Files | Difference |
| --- | --- | --- |
| Identical | `appsettings.h`, `buttonbar.h`, `fileopen.h`, `licences.*`, all of `ci/`, `docs/building*.md`, `docs/retro-files-format.md`, `tests/settingstest.cpp` | none |
| Same shape, forked | `dragout.*`, `viewer.*`, `viewtext.*`, `icon.*`, `main.cpp`, `newdisc.*` | 25 to 365 lines each |
| Same job, diverged | `mainwindow.*`, `mainwindow_p.h` (plus Acorn's `mainwindow_dfs.cpp`, `mainwindow_dos.cpp`) | about 2,500 lines of diff in `mainwindow.cpp` alone |
| Device layer | Acorn `Adfs::Image` (+ `SideLayout`); CP/M `Disk::Image` (raw, IMD, DSK, EDSK, TD0) | two different models |
| Filesystems | Acorn `Adfs::Image`, `Dfs::Disc`, `Dos::Volume`; CP/M `Cpm::Volume` (Torch CP/N inside it) | each with its own API |
| Detection | Acorn `detectDisk()` returns one `DiskInfo::Kind`; CP/M `Detect::detect()` returns a ranked list of scored candidates | different shapes |

Two things in the current code drive the design:

- **The device models differ.** `Adfs::Image` is a flat byte space on a `QFile`, stages byte extents and writes in place (data, then directories, then the map). The ADFS image also hosts the other filesystems: DFS sides and the DOS Plus volume (`$.DOS.DRIVE_C`, or the second half of a 640K hybrid) read through `readFileBytes`. `Disk::Image` is cylinder/head/sector with sector IDs, bad and missing sectors and per-track shape. It holds the file in memory, stages per sector and commits by temporary file + rename.
- **Files are identified differently in each filesystem.** ADFS uses (parent directory sector, name), FAT (parent cluster, name), DFS (side, letter, name), CP/M (user, name). The main window carries a separate selection struct for each (`Sel`, `DSel`, `FSel`) and a parallel set of import/extract/props/delete functions per pane. That duplication is most of the 1,500 lines.

The apps already depend on each other. `XItem` in `mainwindow_p.h` is a hand-rolled universal file record, retro-files already groups attributes by family (`acorn`, `fat`, `cpm`), Acorn refuses `AcornCpm` and `TorchCpn` discs by name, and CP/M's `interop_adw` test compiles Acorn's sources.

## Layers and repo layout

The core has four layers, each depending only on the ones below it; an app is a list of plug-ins handed to one start-up call.

| Layer | Qt modules | Holds | Comes from |
| --- | --- | --- | --- |
| `wcore/device` | Core | Containers (raw file-backed, IMD, DSK, EDSK, TD0), sector staging, commit, linear and CHS views, sub-ranges | CP/M `Disk::Image`, Acorn `SideLayout` |
| `wcore/fs` | Core | `Volume` interface, `Path`, `Entry`, attribute schema, `Disc` (one image, several mounts), transactions | new; adapters over existing code |
| `wcore/xfer`, `wcore/detect`, `wcore/text` | Core | Retro-files read/write, host export and import, `hostSafeName`, `.inf`-style sidecar hook; probe registry; hex and plain text | `dragout`, `mainwindow_p.h`, `viewtext` |
| `wui` | Widgets | Main window, volume pane, `DropTree`, button bar, viewer, Properties dialog built from the schema, New disc frame, licences, `setupTreeColumns` | `mainwindow*`, `viewer`, `newdisc`, identical files |
| `wapp` | Widgets | `dw::runApp(AppInfo)`, icon helper, settings keys, CI and installer templates | `main.cpp`, `icon`, `ci/` |

Repo layout:

```
DiskWranglerCore/                 (new repo, tagged v0.x)
  wcore/ wui/ wcli/ wapp/           sources
  fs/dfs/ fs/fat/             optional modules: diskwrangler-dfs.pri / DiskWrangler::Dfs, diskwrangler-fat.pri / DiskWrangler::Fat
  diskwranglercore.pri            qmake: SOURCES/HEADERS/RESOURCES, compiled into the app
  CMakeLists.txt              Qt 6: static library targets
  ci/                         build.sh, make-deb.sh, installer.iss.in, collect-licences.sh, check-manpage.sh
  docs/retro-files-format.md  single copy
  example/                    skeleton app + in-memory test filesystem
  tests/                      core tests, run against the skeleton
AcornDiskWrangler/
  core/  -> submodule DiskWranglerCore @ tag
  src/fs/adfs, src/viewers/basic (DFS and FAT come from core/fs), src/main.cpp (AppInfo)
CPMDiskWrangler/
  core/  -> submodule DiskWranglerCore @ tag
  src/fs/cpm, src/fs/torch, src/detect, src/viewers/wordstar, src/main.cpp (AppInfo)
```

The qmake build compiles the core's sources straight into each app, so no library binary has to be shipped. Licence: GPL-3.0-or-later, the same as the apps, so any program that uses the core must make its source available. Each core file carries the same GPL header the apps use.

### Naming

Decided: every name an outsider sees is unique, searchable and tied to the Disk Wrangler family.

| Thing | Name | Why |
| --- | --- | --- |
| Repo | `DiskWranglerCore` | Sorts with `AcornDiskWrangler` / `CPMDiskWrangler`; "Wrangler" alone collides with other projects. "Disk" to match the repos. |
| C++ namespace | `dw`, nested `dw::fs`, `dw::device`, `dw::xfer` | One short, unique, lowercase top-level namespace; a single letter collides and can't be searched. Matches the apps' existing namespaces (`Adfs::`, `Cpm::`). |
| Include paths | `#include <diskwrangler/fs/volume.h>` | Both apps already have `viewer.h`, `viewtext.h`, `detect.h`, `dragout.h`; a prefixed folder rules out clashes. |
| Build targets | qmake `diskwranglercore.pri`, `diskwrangler-dfs.pri`, ...; CMake `DiskWrangler::Core`, `DiskWrangler::Dfs`, ... | Namespaced alias targets are the CMake convention and show which modules an app pulls in. |
| Macros | `DW_` prefix | Macros have no namespace. |
| Private MIME types | `application/x-diskwrangler-items` / `-source` / `-clip` | One family-wide name, so windows of different Wranglers can exchange items. `application/x-retro-files+json` is unchanged. |
| Settings | Each app keeps its own `QSettings` organisation and application name; core settings go in a group inside them | Users' existing settings survive. |
| Versions | Semantic-version tags, `v0.x` until the `Volume` interface settles | Apps pin a tag through the submodule; a major bump means an interface break. |

![DiskWranglerCore layers: 3 apps, 4 core layers, optional modules](layers.svg)

*DiskWranglerCore layers: 3 apps, the core's layers, optional modules (as built).*

Apps only add plug-ins and pick the optional modules they need (Acorn: DFS and FAT); everything from the window down to the image file is shared, and the highlighted filesystem layer is the contract a new app writes against.

## Block device layer

Build the device layer from CP/M's `Disk::Image`, not Acorn's `Adfs::Image`. It already models what FLEX and CP/M need (sector IDs, per-track shape, bad sectors), and Acorn's side order fits on top of it as a mapping. Three pieces:

- **`Container`**: the file. One per format: raw, IMD, DSK, EDSK, TD0 (read-only). It owns the staged writes, `snapshot()` / `restore()`, `commit()` and `saveAs()`. The raw container becomes file-backed (reads from the `QFile`, staged sectors overlaid) so a large `scsi0.dat` isn't loaded whole.
- **`Physical`**: cylinder / head / sector access to a container, addressed by index in ID order *or* by sector ID. For a raw file this exists only once someone supplies a `RawLayout` (geometry).
- **`Linear`**: a flat sector-or-byte space over either a raw file directly or a `Physical` plus a `Mapping`. Sub-ranges of it (`slice`) give the DOS Plus partition inside an ADFS file and each DFS side.

```cpp
namespace dw {

class Container {                       // one image file
public:
    virtual QString kindName() const = 0;
    virtual bool readOnly() const = 0;
    virtual Physical *physical() = 0;    // nullptr: raw file with no layout yet
    virtual Linear *rawLinear() = 0;     // raw files only: the bytes as stored
    Snapshot snapshot() const;           // staged writes
    void restore(const Snapshot &);
    bool dirty() const;
    bool commit(QString *err, bool backup = true);   // checked copy + atomic rename (see Saving)
    bool saveAs(const QString &path, Kind as, QString *err);
};

class Physical {                        // what Disk::Image's track/sector API becomes
public:
    int cylinders() const; int heads() const;
    const Track *track(int c, int h) const;              // shape, IDs, bad/missing flags
    bool read(int c, int h, int idx, QByteArray *out) const;
    bool write(int c, int h, int idx, const QByteArray &d, QString *err);
    int indexOfId(int c, int h, int sectorId) const;     // new: FLEX addresses by ID
};

struct Mapping {                        // logical sector n -> (c, h, idx)
    virtual bool locate(qint64 n, int *c, int *h, int *idx) const = 0;
    virtual qint64 sectors() const = 0;
    virtual int sectorSize() const = 0;
};
// Provided: SideOrderMapping (Acorn interleaved / sequential / side-first)
//           and CpmMapping (alt, outback, outout, altrev, skew, offset) in the CP/M plug-in.

class Linear {
public:
    qint64 size() const; int sectorSize() const;
    bool read(qint64 off, qint64 len, QByteArray *out, QString *err) const;  // byte ranges; RMW on sectors
    bool write(qint64 off, const QByteArray &d, QString *err);
    Linear slice(qint64 off, qint64 len) const;                             // DOS partition, DFS side
};
}
```

What changes for each app:

- **Acorn.** `Adfs::Image` loses its file handling, `m_pending`, `SideLayout` translation and `snapshot()`. It becomes the ADFS filesystem over a `Linear`. Side order is a `SideOrderMapping`, and Tools > Side order > Convert becomes a `saveAs` with a different mapping. The ADFS map's own consistency check stays in ADFS and runs as a commit validator.
- **CP/M.** Mostly a move. `Disk::Image` is split into the containers and `Physical`; `Format::locate` becomes `CpmMapping`. TeleDisk stays read-only (Save As only).
- **Both.** All writes are staged in the container. Commit is always a checked copy then an atomic rename, with an optional `.bak` (CP/M today), not Acorn's in-place write. There is no in-place mode, whatever the image size (see Saving below).

### Saving

No file is changed until the new contents have been checked as they will be stored, and the original survives any failure up to the final rename. `Container::commit` does:

1. Validate the staged state: every mount's `check()`; any error stops the save.
2. Stream a temporary file in the same folder: unchanged ranges copied from the original, staged sectors written over them (a large image is never held in memory).
3. Flush it to disc.
4. Re-open the temporary file with the same container and filesystem code and run the checks again. This checks the bytes, not just the in-memory model.
5. Optionally make the `.bak` (hard link to the original where the platform allows, else a copy).
6. Atomically replace the original.

`QSaveFile` provides steps 2, 3 and 6 on every platform; the core adds steps 1, 4 and 5.

- **Cost.** Every save rewrites the whole image: a second or two for a few hundred MB on an SSD, longer on SD cards and USB sticks. Check free space first and say plainly when there isn't room.
- **Image in use.** If an emulator has the image open, the replace can fail on Windows. That is the right outcome; report it as "in use by another program".
- **A symbolic link** stays a link: the file it names is what is replaced, with the `.bak` beside that file.
- **Permissions and ownership** carry over to the new file; test on each platform.
- **Damaged on open.** An image that fails its checks when opened stays read-only, as now; Save As to a new file goes through the same checks.

## Filesystem interface

A `Volume` is one filesystem on one device. It lists, reads and changes files by `Path`, and describes its own attributes so the front end never needs to know which filesystem it is showing. A `Disc` is an opened image: one container plus one or more mounted volumes.

```cpp
namespace dw {

struct Path { QStringList parts; };           // from the volume root; stable across reloads

enum class NodeKind { File, Dir, Namespace }; // Namespace: a level that isn't a directory on disc
                                              // (CP/M user area; DFS letters stay attributes)
struct Entry {
    QString name;  NodeKind kind = NodeKind::File;
    qint64 size = 0;  bool sizeExact = true;   // CP/M 2.2: record granularity
    QDateTime modified, created, accessed;      // invalid = none
    AttrValues attrs;                           // keyed by AttrSpec::key
    QString problem;                            // shown, makes the entry read-only
};

struct AttrSpec {                              // drives columns, Properties, retro-files
    QString key, label;                         // "load", "Load"
    enum Type { Bool, Hex32, Int, Choice, Text, Date } type;
    QStringList choices;  int bits = 32;        // Choice / Hex width (DFS: 18)
    bool editable = true, column = true;  QString sample;  // column width hint
    QString retroFamily, retroKey;              // "acorn", "load"
};

struct Caps {
    bool dirs, namespaces, rename, renameAcrossDirs, title, dates, settableDates;
    bool contiguousOnly;                         // DFS: free space must be one run
    int  maxEntriesPerDir = -1;                  // DFS 31/62, ADFS 47, CP/M directory size
};

struct NameRules {
    virtual bool valid(const QString &n, NodeKind, QString *why) const = 0;
    virtual QString fromHost(const QString &hostName, NodeKind) const = 0;   // sanitise
    virtual Qt::CaseSensitivity caseSensitivity() const { return Qt::CaseInsensitive; }
};

class Volume {
public:
    virtual QString fsId() const = 0;           // "adfs", "dfs", "fat", "cpm", "torch", "flex"
    virtual Caps caps() const = 0;
    virtual QVector<AttrSpec> fileAttrs() const = 0;
    virtual QVector<AttrSpec> volumeAttrs() const = 0;   // title, boot option, label, ...
    virtual const NameRules &names() const = 0;
    virtual VolumeInfo info() const = 0;        // title, total, free, largest free run, entries free

    virtual bool list(const Path &dir, QVector<Entry> *out, QString *err) const = 0;
    virtual bool read(const Path &file, QByteArray *out, QString *err) const = 0;

    // Mutations. The caller (Disc) wraps each in a Transaction: on failure the
    // container is restored and reload() called, so volumes need no rollback code.
    virtual bool write(const Path &dir, const QString &name, const QByteArray &data,
                       const AttrValues &attrs, const QDateTime &when, bool replace, QString *err) = 0;
    virtual bool mkdir(const Path &dir, const QString &name, QString *err);
    virtual bool remove(const Path &node, QString *err) = 0;           // recursive for dirs
    virtual bool rename(const Path &from, const Path &to, QString *err);
    virtual bool setAttrs(const Path &node, const AttrValues &a, QString *err) = 0;
    virtual bool setVolumeAttrs(const AttrValues &a, QString *err);

    virtual Report check() const = 0;           // also a commit validator
    virtual bool reload(QString *err) = 0;      // re-read caches after restore()

    virtual QVector<ActionSpec> actions() const { return {}; }   // fs-specific menu items
};

class Disc {                                    // replaces the per-pane state in MainWindow
public:
    Container *container();
    struct Mount { QString label; Volume *vol; bool readOnly; QString readOnlyWhy; };
    QVector<Mount> &mounts();                   // ADFS + DOS; DFS side 0 + side 2; one CP/M volume
    template<class F> bool transact(F &&f, QString *err);   // snapshot, run, restore + reload on failure
    Report validateAll() const;                 // every mount's check(); errors veto commit
    bool commit(QString *err);
};
}
```

How existing code fits: each current class gets a thin adapter (`AdfsVolume` wraps `Adfs::Image`, `DfsVolume` wraps `Dfs::Disc`, and so on). Paths resolve to the sector, cluster or (user, name) the class already takes. The filesystem code itself is not rewritten in the first pass; the adapters are thin, and real refactors (removing each class's own staging) follow once the tests pass.

Two deliberate gaps:

- **No inode or handle API.** Everything goes by path, because the main window already re-resolves (parent, name) after every change. Path lookups are cheap at these disc sizes.
- **No streaming.** Files are `QByteArray`s, as now. The largest file on any of these filesystems is a few MB.

## Disc map

(Core v1.7.0; plan `design/plan/discmap.md`.) What every sector of a disc holds, and clearing what no file uses.

- **The map** (`fs/usage.h`): `Disc::usage()` lays out one cell per sector, in tracks as the container has them (its
  physical view), or, for a raw file, in the tracks the program gives (`Disc::setMapLayout`: Acorn's raw images,
  which have no layout, and UniFLEX's, opened as one 512-byte block a track); a raw file with no layout and none given
  is drawn 16 sectors of 256 bytes a row. Each mount's `Volume::usage` reports into a `UsageSink`
  by bytes of a `Linear` (turned into stored offsets through its `SideOrder`, then into cells through the stored
  layout) or by physical sector (CP/M): system areas, directories, maps, each file's sectors (owned by its path), lost
  sectors, free space (with the bytes a wipe must keep in each free sector: FLEX's links), and the sectors a deleted
  file's entry still points at, where nothing has reused them. Free space is then read: blank (every byte the same,
  apart from the kept ones) or holding old data. Sectors the container can't give (missing, CRC errors, past the end
  of a short file) are unreadable.
- **Several mounts** (owner, 7 Dec 2026: "think about how we deal with FAT within another format"): a mount marked
  `Mount::nested` (the DOS Plus partition in ADFS's `$.DOS.DRIVE_C`) replaces what earlier mounts said of its sectors;
  otherwise a sector some mount uses is never free, whatever another says, and between two uses the first mount's
  stays (Acorn's 640K disc, ADFS and DOS Plus at once: DOS's reserved sectors are ADFS's map, root and `dosboot`).
  Within one mount a use beats free and a deleted file's data beats plain free space. Free space counts only for a
  sector a report covers whole.
- **Clearing** (`Disc::wipe`): one transaction that fills every cell the merged map calls free, in a mount that can be
  changed (the caller says which), writing only sectors whose bytes change; then, if asked, each such mount's
  `Volume::eraseDeleted`. The volumes never fill their own free space, so no volume can overwrite another's sectors.
  A volume whose disc stores its data inverted (CP/M's Sharp sds400) says so through `Volume::storedFill`: the
  byte written for a fill the filesystem reads as E5 is then 1A. A raw file with tracks of its own (CP/M's) is read
  a run of free sectors at a time, as one without tracks is.
  A dry run works everything out and puts it back (the window's dialog says what will change).
- **Deleted entries**: the filesystem's search may stop at the first never-used slot (FLEX; DOS at `00`), so a deleted
  entry before a live one keeps its deleted mark with its other bytes cleared; one after the last live entry becomes
  never used. DFS has no deleted entries, but leaves the old entries in the catalogue's slots after its file count:
  they are cleared without rewriting the catalogue.
- **Front ends**: `map` and `wipe` (docs/cli.md); in the window kit, `Act::DiscMap` (a window beside the disc's,
  `ui/discmap.h`, rebuilt at `updateUi` whenever the container's staging, path, kind, layout or mounts differ from what
  it was drawn from; the cells stretched to its width; the selected files' cells picked out; a click selects the file
  and shows the sector beside the grid, where it is, what it holds, who owns it and its bytes in hex, the arrow keys
  moving on: owner, 7 Dec 2026; a disc of more than 20,000 sectors drawn as a strip of runs as wide as the window, with
  the list of its runs under it, `UsageMap::runs`, a row and its sectors selecting each other: owner, "an RLE type map
  is more appropriate for things like hard disks"; `map` gives the same runs as text and JSON) and `Act::ClearUnused` (the
  dialog: fill byte, E5 to start with, and deleted entries, on by default). A program shows them by giving their
  texts in `actionSpec`.

## Undelete

(Core v1.8.0; plan `design/plan/discmap.md`, series `undelete`.) A filesystem that keeps enough of a deleted file
restores it; one that keeps nothing says why.

- **The interface** (`fs/volume.h`): `Volume::canUndelete(why)` (default false: "<FS> keeps nothing to undelete a file
  from"), `deleted()` (default none) and `undelete(d, name, attrs, err, where)` (default refused). A `Deleted` says where
  the file was, its name as far as it is known (`?` for a lost character), how a command line names it (`text`,
  unique on the volume), the map's owner path for its sectors (`owner`), its size, and whether it can be restored:
  every sector it needs still free and claimed by nothing else, or `why` not, naming the sectors that are gone and
  what holds them now. What the filesystem lost is asked for: the name (`askName`: FAT, FLEX), the user number
  (`askUser`: CP/M). `key` is the volume's own reference to its entries; `undelete` finds them again by it and refuses
  if they changed. All or nothing, inside `Disc::transact` as every change, so Revert undoes it and Save writes it.
- **FAT** (the core's module): a deleted entry (E5) before its directory's end, as the usual DOS tools see it: the
  clusters from its start cluster on, contiguous, enough for its size, all still free; restored by chaining them in
  the FAT and giving the entry its name. A deleted directory is listed and not restored.
- **Front ends**: `ls --deleted` and `undelete` (docs/cli.md); in the window kit, `Act::ShowDeleted` (checkable:
  each pane lists the deleted files after the files of their directory, greyed and in italics, "(deleted)" after the
  name, the tooltip saying whether it can be undeleted; such a row is no file: `PaneRow::deleted`), `Act::Undelete`
  (one deleted row: `UndeleteDialog`, in `ui/discmap.h`, asks what was lost; one that can't be restored says why), and
  the map window's Undelete... button beside a deleted file's sector. Extract takes one deleted file chosen by
  itself (core v1.14.0): `exportDeleted` undeletes it in a transaction that is always rolled back and reads it. The map's outline of the sector shown is a
  black ring with a white one inside, so it shows on every kind's colour in a light theme or a dark one.

## Detection, transfer and viewers

Detection, cross-disc copying and file viewing all become registries that plug-ins add to; the core runs them and the apps supply the knowledge.

### Detection

```cpp
struct Candidate {
    QString fsId, description;
    enum Tier { Certain, Likely, Possible, Foreign } tier;   // Foreign: "this is a CP/M disc"
    double score;                       // compared only within one factory
    QStringList evidence, notes;
    bool safeToWrite;
    std::function<bool(Disc *, QString *)> mount;          // builds mapping + volumes
};
struct FsFactory {
    virtual QString fsId() const = 0;
    virtual QVector<Candidate> probe(ProbeContext &ctx) const = 0;
    virtual QVector<NewDiscPreset> presets() const { return {}; }
    virtual QWidget *formatEditor(Disc *) const { return nullptr; }   // CP/M format dialog
};
```

The core opens the container first. For a raw file, `ProbeContext` offers the bytes as stored (`rawLinear`) and lets a factory propose a `RawLayout`. Acorn proposes layouts from its size table, CP/M from file size and diskdefs, FLEX from its System Information Record. The core then sorts by tier, then score, and takes the best:

- Two `Likely` candidates from different factories → ask the user.
- A `Foreign` candidate as the best answer → the existing "open it in the other Wrangler" message.

Each app can register a lightweight foreign recogniser for the other apps' formats without linking their filesystem code. Acorn's `AcornCpm` / `TorchCpn` refusals become this.

#### Opening an image another Wrangler owns

Decided: when the best candidate is `Foreign`, the core launches the owning Wrangler with the image and tells the user it has done so. Nothing is opened or changed in the current window.

1. Find the other app. A foreign recogniser carries the app's id (`cpmdiskwrangler`), so the core looks in, in order:
   - a path the user has set in Preferences (overrides everything);
   - the folder the current app runs from (both apps installed side by side, as the installers and `.deb` do);
   - the platform's own registration: App Paths in the Windows registry, the bundle id on macOS, the `.desktop` file on Linux, then `QStandardPaths::findExecutable`.
2. Found: `QProcess::startDetached(app, {imagePath})`, then a message: "This is a CP/M disc, so it has been opened in CP/M Disk Wrangler." with a "Don't show this again" box.
3. Not found, or the launch fails: today's message naming the app it belongs to, plus a link to that app's releases page.

The same applies to drops: a foreign image dropped onto a window opens in the other app rather than being imported as a file.

### Transfer

`XItem` becomes `dw::TransferItem`, which is a retro-files item held in memory:

```cpp
struct TransferItem {
    QString name; bool isDir; QByteArray data; QDateTime when;
    QMap<QString, QJsonObject> attrs;       // by retro-files family: "acorn", "fat", "cpm", later "flex"
    QString sourceFs;                       // "dfs", ...
    QVector<TransferItem> kids;
};
```

Each volume converts its attributes to and from families through its `AttrSpec`s (`retroFamily`, `retroKey`), plus two optional hooks for anything a key-to-key mapping can't express (DFS widening load/exec to 32 bits, ADFS deriving type and date from load/exec). The core then does all of:

- drag-out and copy,
- drops and paste between windows,
- extract to host,
- import from host.

Per-filesystem host behaviour goes in a `HostPolicy` on the factory:

- the host name for an entry,
- an optional sidecar writer and reader (Acorn `.inf`),
- content transforms offered as extract options (CP/M: trim ^Z; FLEX: expand space compression),
- a folder layout for namespaces (CP/M `userN`).

The private MIME types become `application/x-diskwrangler-items` / `-source` / `-clip`, with the app name inside the payload.

#### DFS directory letters

Decided: inside a DFS volume the letter is an attribute on a flat list (`A.BOOT` is the file's path). What the letter becomes on copy depends on the destination, through an optional `Volume::placeIncoming(TransferItem, Path targetDir) -> Path` hook. Retro-files already carries the full name (`"name": "A.BOOT"`), so the receiver always has the letter.

| Destination | `$.NAME` | `A.NAME` | Why |
| --- | --- | --- | --- |
| Host folder | `NAME` | `A.NAME` (as now; `.inf` keeps the full name) | Folders get in the way on the host |
| ADFS | `NAME` in the target directory | `NAME` in subdirectory `A` of the target, created on demand | On ADFS `A.NAME` relative to the current directory is exactly that, so `*RUN A.PROG` and `CHAIN "A.MENU"` still work |
| DFS | letter kept | letter kept | Same filesystem |
| FAT, CP/M | `NAME` | `A_NAME` or dropped, by option | No equivalent; lowest priority |

- **Default and option.** "DFS directories become ADFS directories" is on by default, a remembered setting with a "flatten" alternative, not a prompt on every copy.
- **Case.** The subdirectory keeps the letter's case (`a.PROG` goes into `a`, not `A`). ADFS names are case-insensitive, so an existing `A` is reused for `a.PROG` rather than a second directory made.
- **Via the host.** Host files that came from DFS carry the letter in their `.inf` (`A.NAME`), and adding them to ADFS places them by the same rule and the same setting, so DFS → host → ADFS gives what DFS → ADFS gives. Without an `.inf` (or with reading them turned off) a host name is just a name.
- **Round trip.** The existing `letterPolicy` (single-letter ADFS directory → DFS letter) is the reverse mapping. A test copies DFS → ADFS → DFS and expects the original catalogue back.
- **Letters ADFS can't take as directory names.** From the ROMs (ADFS 2.10, DFS 2.45): DFS 2.45 accepts any printable character as a directory letter apart from `:` and `.` (filename parser at &8103). ADFS 2.10 rejects `DEL ^ @ : $ &` inside a name component (table at &8B2D), ends a component at `.`, `"` or a control character (&8525), and refuses the wildcards `*` and `#` when creating (&8B02). So `$` maps to the target directory itself, and the letters `^ @ & * # "` fall back to a flat `X_NAME` in the target directory with a warning in the import summary.
- **Whole-disc copy.** A later DFS-to-ADFS disc copy (for hard discs and BeebSCSI) uses the same mapping.

### Viewers

```cpp
struct FileViewer {
    QString id, name;                         // "basic", "BBC BASIC"
    virtual int accepts(const Entry &, const QByteArray &, const QString &fsId) const = 0;   // 0 = no
    virtual QString render(const QByteArray &, const QVariantMap &opts, QString *err) const = 0;
};
```

The core ships Hex and Plain text. Acorn registers BBC BASIC; CP/M registers CP/M text (stop at ^Z, strip bit 7) and WordStar detection. The viewer dialog offers every viewer whose `accepts` is non-zero and opens on the highest.

## UI layer and app kit

The main window becomes one generic class that shows a `Disc`: one `VolumePane` per mount, every menu action written once against `Volume`, and the filesystem-specific parts supplied by the plug-in. A new app is then about a page of code plus its filesystem.

- **`VolumePane`**: a `DropTree` whose columns come from `fileAttrs()` via `setupTreeColumns`, with a root row from `rootLabel()`. Namespace levels show as folder rows (CP/M users) or not at all if the plug-in chooses. Mounts appear as tabs (ADFS / DOS today) or as several roots in one tree (both DFS sides today): `Mount` gets a `group` field so the plug-in picks which.
- **Generic actions**: Add files, Add folder, New directory (when `caps().dirs`), Delete, Rename, Properties, Extract, View, Copy / Paste, Check, Save, Save As, Revert, Disc properties (from `volumeAttrs()`: title, boot option, label). The current per-pane copies (`dosImportFile` / `dfsImportFile` / `importPaths` and so on) collapse into one import path through `NameRules::fromHost` and the `HostPolicy`.
- **Questions during import**: "replace / skip / all" stays in core. Filesystem-specific questions (Acorn's "single-letter ADFS directory → DFS letter?", CP/M's target user) are an `ImportPrompt` hook on the volume, which returns a question the core shows.
- **Plug-in actions**: `Volume::actions()` and `FsFactory` add menu items: Acorn's Tools > Side order, CP/M's Change format and the format dialog.
- **New disc**: the core dialog lists every factory's `presets()` (name, size, container kinds) with an optional options widget from the factory.

App kit:

```cpp
int main(int argc, char **argv) {
    dw::AppInfo app;
    app.name = "Acorn Disk Wrangler";  app.id = "acorndiskwrangler";
    app.icon = ":/icons/acorndiskwrangler.svg";  app.about = tr("...");
    app.factories = { new AdfsFactory, new DfsFactory, new DosFactory,
                      new dw::ForeignRecogniser("cpm", "CP/M Disk Wrangler") };
    app.viewers = { new BasicViewer };
    app.settings = { /* app-specific keys */ };
    return dw::runApp(argc, argv, app);
}
```

`ci/` scripts take the app id from `version.cmake` / `version.pri`. `installer.iss` and the `.desktop` file become templates filled in at build time, so a new app's CI is a copy of the workflow file.

## Command line

Decided: each app also ships a console program built from the same plug-in list, so every GUI action is scriptable. A small `wcli` layer sits beside `wui`. It uses only the QtCore layers, so it needs no display and runs on servers and in CI.

- **A separate binary per app**: `acorndw`, `cpmdw` (a FLEX app would ship `flexdw`). Each is a few lines calling `dw::runCli(argc, argv, info)` with the same `AppInfo`. It is not a `--cli` mode of the GUI program, because a Windows GUI program can't write cleanly to the console it was started from. Installers and the `.deb` put it next to the GUI app.
- **One invocation, one save.** A run opens the image, applies its operations and commits once, through the same checked copy and rename as the GUI. `script` reads several operations from a file or stdin, so a large hard-disc image isn't rewritten per file.
- **Commands** (mirroring the GUI):

| Command | Does |
| --- | --- |
| `info`, `check` | Describe the image; report problems (exit code set) |
| `ls` | List a directory or the whole tree |
| `get` / `put` | Extract to host / import from host, with sidecars and transforms per `HostPolicy` |
| `rm`, `mkdir`, `mv` | Delete, make a directory, rename or move |
| `attr`, `title`, `boot` | File attributes (load/exec, locked, user...), disc title, boot option |
| `new` | Make a blank image from the same presets as File > New |
| `convert` | Change container format or side order (`saveAs`) |
| `copy` | Copy between images, with the same DFS-letter mapping as drag and drop |
| `script` | Run several operations from a file or stdin, one save at the end |

- **Made for scripts**:
  - `--json` output on every listing and report;
  - documented exit codes;
  - `--dry-run`.
  - Every question the GUI asks becomes a flag: `--replace` / `--skip`, `--letters=dirs|flatten`, `--sidecars=inf|none`, and `--fs` / `--format` to override detection.
- **Arguments**: image and path are separate (`acorndw get scsi0.dat '$.Games.Elite' out/`), never `image:path`, because the colon clashes with Windows drive letters and ADFS `:0` drive syntax. This follows mtools and cpmtools; the CP/M app may also accept cpmtools-style options where that is cheap.
- **Foreign images**: the CLI never launches the other app. It names the Wrangler that owns the image and exits with a specific code.
- **Testing**: the CLI doubles as the test harness. Tests run commands against sample images and compare the results with stored, known-good output (golden-image tests). They are easier to write than GUI tests, run in CI, and check that GUI and CLI give the same results.

When: step 4b, straight after the `Volume` and `Disc` interfaces exist and before the main window is rebuilt. That makes the CLI the first real user of the new interface and gives step 5 a regression net.

## Shared filesystems and modules

A filesystem or format moves into the core when a second app needs it, or when other filesystems live inside it. Each one is an optional module with its own `.pri` file and CMake target, so an app compiles only what it registers and the base core holds no format code.

| Module | Status | Why it is shared | Notes |
| --- | --- | --- | --- |
| `fs/dfs` | decided, step 4 | Hosts Acorn Z80 CP/M discs (DFS-fenced) and any BBC-related Wrangler | Brings the Acorn `.inf` sidecar reader and writer and the DFS new-disc presets with it; absorbs CP/M's `acornDfsCatalogue` |
| `fs/fat` | decided, step 4 | FAT12/16 is used by the Master 512, PC, Amstrad PC1512, MSX-DOS 2, Atari ST and others | Today `Dos::Volume`; mounts on a whole disc or a `Linear` slice (DOS Plus inside ADFS) |
| `device/flux` | decided, later | Decoding FM/MFM flux to sectors is the same work whatever filesystem sits on top | HFE, SCP, WOZ as container types that present a `Physical`; every Wrangler can open them once added |
| Viewer pack | possible | Some formats cross machines: Microsoft BASIC (MBASIC), WordStar, BBC BASIC (Z80 BASIC stores lines differently and needs its own decoder) | Optional viewers registered by apps that want them |
| `Charset` | possible | 8-bit machines with their own character sets (CP/M national characters, Acorn `£` at &60, teletext) | Used by name rules and the text viewer |
| Candidate ranking | possible | The CP/M approach (try layouts, score what the directory makes of each) suits FLEX and any ambiguous geometry | The framework moves; CP/M's scoring stays in the CP/M app |

Staying in their apps for now: ADFS old map (Acorn only), CP/M and Torch CP/N (the CP/M app is that tool; revisit if another app wants to open CP/M in place), and filesystem-specific date formats.

Order matters: `Dfs::Disc::attach` takes an `Adfs::Image*` and uses `Adfs::Report` and `bootOptionName` from `adfs.h`, and `Dos::Volume` attaches through an ADFS file's start sector and length. Both have to be on `Linear` (step 3) before they can move.

## Sense check

All six filesystems fit the interface. None needs a special case in the core; the difficult parts all sit in device addressing and in a few hooks, not in `Volume` itself.

| Filesystem | Device access | Paths | Attributes (schema) | Volume attributes | Awkward bits and where they land |
| --- | --- | --- | --- | --- | --- |
| ADFS (old map) | `Linear`, 256-byte sectors, via `SideOrderMapping` on floppies | real directories, 10-char names | R W L E, load, exec, derived type and date | title, boot option | Hybrid 640K: ADFS mount read-only (`Mount::readOnly`); 47 entries a directory (`maxEntriesPerDir`) |
| DFS (+ Watford 62) | `Linear::slice` per side | flat, `D.NAME` | locked, load, exec (18-bit) | title, boot option | Letter is an attribute, mapped per destination on copy (see Transfer); contiguous free space (`contiguousOnly`, `largestFree`); 31/62 files |
| DOS Plus / FAT12/16 | `Linear::slice` of an ADFS file, or the whole disc | real directories, 8.3 | R H S A, date | label | Mount depends on ADFS: its range must not move while mounted (already true); `lostClusters` goes in the `Report` |
| CP/M 2.2 / 3 / P2DOS / ZSDOS | `Physical` + `CpmMapping` (skew, side order, offset) | user areas as `Namespace`, 8.3 | R/O SYS ARC F1-F4, created / updated / accessed | label (when allowed) | Format is a guess the user may change: `formatEditor` + re-mount; size inexact on 2.2 (`sizeExact`); national characters via `NameRules` |
| Torch CP/N | `Physical`, fixed 2 x 80 x 10 x 256 | user areas, 8.3 | as CP/M | none | Today a mode inside `Cpm::Volume` (`torch*` methods): split out into its own volume, sharing CP/M's name rules and attribute specs |
| FLEX (on paper then; built since) | `Physical` addressed by (track, sector ID) through `indexOfId` | flat, 8.3 | write, delete, read and catalog protect; random-file flag; date | label, volume number | Linked 252-byte data sectors and a free chain (FLEX's own business); track 0 often a different density (per-track shape); raw `.dsk` geometry read from the SIR (raw probe) |

What FLEX shows:

1. **The device has to be addressable by sector ID.** FLEX stores links as (track, sector) using the sector numbers on the disc, starting at 1. On double-sided discs the numbering usually continues onto side 1. `Disk::Image` addresses by index in ID order, so `indexOfId` is added and the FLEX plug-in owns its own (track, sector) → (cylinder, head, ID) mapping.
2. **Raw images need probing before their geometry is known.** A FLEX `.dsk` gives its maximum track and sector in the System Information Record on track 0. The probe reads `rawLinear` first, then proposes a `RawLayout`. Acorn and CP/M already work this way implicitly.
3. **Content transforms belong to the filesystem.** FLEX text compresses runs of spaces (a TAB byte followed by a count). Extract and view need an "expand" option, as CP/M needs "trim ^Z". Both go in `HostPolicy` and the viewers, not the core.
4. **Retro-files needs a `flex` family.** It slots in as the format doc intends.

(The FLEX layout above was from memory. It has since been read from FLEX itself: FLEX Disk Wrangler's `docs/disc-format.md`.)

Other things the check turned up:

- **Staging and caches.** Every volume keeps decoded state (ADFS `FsMap`, DFS file list, FAT copy, CP/M directory). Moving rollback into `Disc::transact` only works if every volume implements `reload()` faithfully. CP/M has it already; the Acorn classes will need it added and tested.
- **Cross-volume validation.** ADFS currently vetoes a save through `setExtraValidator` when the DOS volume is broken. This becomes `Disc::validateAll()`, which runs every mount's `check()`.
- **Detection scores aren't comparable.** CP/M scores are open-ended doubles and Acorn returns one verdict. Tiers solve the cross-factory question, and each factory keeps its own scoring.
- **Tests use internals.** `guitest`, `sidetest` and `dragtest` call `dfsTree()`, `dosTree()`, `image()` and similar. The generic window should keep those as forwarding shims until the tests have been moved to the new API.

## Migration plan (done: steps 1 to 6, November 2026)

Six patch series, each leaving both apps building and passing their tests. Behaviour changes only from step 3 on.

1. **Create DiskWranglerCore v0.1 from the identical files.** `appsettings.h`, `buttonbar.h`, `fileopen.h`, `licences.*`, `ci/`, the shared docs and `settingstest`. Add it as a submodule in both apps, delete their copies and point `.pro` / `CMakeLists.txt` at `diskwranglercore.pri` and the core targets. One series for the core, one per app.
2. **Helpers and retro-files.** `hostSafeName`, `setupTreeColumns`, `fmtBytes`, `anyCase`, `deleteKeys`, `rootLabel`, and the retro-files reader and writer from `dragout`, with `XItem` becoming `TransferItem` (`interop_adw` becomes a core test). Viewer registry with Hex and Plain; BASIC and WordStar move behind it in the apps.
3. **Device layer.** Move `Disk::Image` into core as containers, `Physical` and `Linear`; add the file-backed raw container and `indexOfId`. CP/M switches first (smallest change). Acorn's `Adfs::Image` then sits on `Linear` with `SideOrderMapping`. This is the riskiest step; Acorn's `sidetest`, `floptest`, `boottest` and `watfordtest` are its safety net.
4. **Volume interface and adapters.** `Volume`, `Disc`, `AttrSpec`, detection registry. Wrap the existing filesystem classes without rewriting them. DFS (with the .inf sidecar code) and FAT then move into core/fs as optional modules, now that they sit on Linear instead of Adfs::Image. Old and new detection run side by side, and a test asserts they agree on every test image. Then step 4b, its own series: the wcli layer and the acorndw / cpmdw console programs, with golden-image tests (see Command line).
5. **Generic main window.** CP/M first (one mount, fewer panes), then Acorn. Keep the old accessors as shims for the GUI tests. Torch is split out of `Cpm::Volume` here.
6. **Clean-up and a third app.** Remove each filesystem class's own staging. Then build a minimal FLEX app as the proof that a new Wrangler is mostly filesystem code. Flux containers (HFE, SCP, WOZ) follow as a core device module, which every app then gets without changes.

## Open questions

- [x] DFS directory letters: decided. The letter is an attribute on a flat list; each copy destination maps it (see DFS directory letters under Transfer).
- [x] Core licence: decided, GPL-3 (GPL-3.0-or-later, as the apps). Anything built on the core must publish its source.
- [x] Commit model: decided. Always a checked copy, then an atomic rename; no in-place mode (see Saving under Block device layer).
- [x] DFS in the core: decided. DFS and FAT become optional core modules in step 4 (see Shared filesystems and modules). CP/M already builds Acorn DFS catalogues (`acornDfsCatalogue`) for Acorn Z80 discs, and so does its interop test.
- [x] "Open in the other Wrangler": decided. Launch the other app with the image when it is installed and say so; otherwise the current message (see Opening an image another Wrangler owns).
- [x] Naming: decided. `DiskWranglerCore`, namespace `dw::`, headers under `<diskwrangler/…>` (see Naming under Layers and repo layout).

## Amendments from step 1

Step 1 created DiskWranglerCore v0.1.0 and moved the identical files into it. What turned out different from the design above:

1. Headers live at `diskwrangler/<module>/` (`app/`, `ui/`) with the core root as the single include path, so they are included as `<diskwrangler/app/appsettings.h>`. The layer names in the diagram are not folder names.
2. `fileopen.h` included the app's `mainwindow.h`, so it is now templated on the window class (`FileOpen::FileOpenFilter<MainWindow>`). Apps supply the template argument.
3. `licences.qrc` stays in each app; only `licences.cpp` and `licences.h` moved.
4. `ci/installer.iss` takes a `SourceRoot` define so it works from `core/ci/`. App names and GUIDs stay per app.
5. GitHub's source archives leave out submodules, which matters for GPL source offers. `ci/source-archive.sh` builds a complete archive, and the release job attaches it.
6. qmake's `include()` ignores a missing file, so every `.pro` uses `!include(core/diskwranglercore.pri): error(...)`. CMake has an equivalent guard for an empty `core/`.
7. `version.pri` and `version.cmake` stay in each app, because `git describe` has to run in the app's own repository.
8. `settingstest` checks Linux behaviour (`$APPIMAGE`) and fails on Windows.

## Amendments from step 2

Step 2 created v0.2.0: the UI helpers, `TransferItem`, the retro-files reader and writer, and the viewer registry. What turned out different from the design above:

1. **Modules.** The viewers live in `diskwrangler/text/` (QtCore only) and the dialog that shows them in `diskwrangler/ui/`. `diskwrangler/xfer/` is QtCore only, so the transfer code can be used by a command-line tool. The drag-out helpers that need `QDrag` and `QMimeData` are in `ui/dragoutmime.h`.
2. **`TransferItem` also holds `hostName` and `sourceFs`.** `hostName` is what CP/M uses when the name shown in a national character set differs from the host name. `attrs` holds each family's JSON as the document has it; turning it into a program's own attributes is still the program's job, because the `AttrSpec` hooks arrive with the filesystem interface in step 4.
3. **The apps keep `XItem` for now.** `XItem` is converted with `toTransfer`/`fromTransfer` at the drag-out boundary. Replacing it everywhere is a later step; doing it here would have rewritten both main windows. `interop_adw` could not become a core test: it needs Acorn's `adfs`, `dfs` and `dosfs` sources, which the core does not have until step 4. It stays in CP/M and now builds on the core's retro-files code; the core's `xfertest` covers `TransferItem` and the document round trips without a disc.
4. **`HostPolicy` is passed to `writeHost`, not set on a factory.** There are no filesystem factories yet. Its hooks are `hostName`, `keepExtension`, `uniqueAt` (core v1.9.0: where a clash's `_2` goes; by default before the extension when `keepExtension`, else at the end; Acorn's RISC OS HostFS names put it before `,ttt`), `listedName`, `topFolder`, `content`, `errorLabel`, `planNames`, `sidecarName` and `sidecar` (core v1.15.0), and `afterFile`. `planNames` exists because the CP/M writer resolves case clashes across all the names together, and the other writer makes each name unique as it writes. `keepExtension` is FAT's `AUTOEXEC_2.BAT`. The sidecar was written by `afterFile` until core v1.15.0; since then the policy names it and gives its bytes, and the core writes it, so that `HostPlan` (every name, worked out once, then asked about and written) knows of it. Reading sidecars stays with the app.
5. **`writeHost` takes no content-transform option.** The CP/M "trim ^Z" choice is `HostPolicy::content`, so the policy is constructed from the setting.
6. **The viewer interface changed.** `accepts(data, ctx)` takes the bytes and a context map instead of an `Entry` and a filesystem id; there is no `Entry` yet. `render` returns a `ViewResult` (text and a note) and takes the options as a map. Added: `order()` (menu position), `options()` (check boxes such as CP/M's "Ignore bit 7"), `wantsAllData()` (otherwise the dialog passes the first 1 MiB and says so) and `saveSuffix()`. The dialog lists every viewer in the registry, not just those with a non-zero score; `accepts` only picks the one it opens on. This is what both programs did already, and it kept the viewer dialog unchanged. CP/M's text viewer replaces the core's Plain (same id).
7. **The private MIME types are renamed** to `application/x-diskwrangler-items`, `-source` and `-clip` (`DW_MIME_*`). They are only used inside one run of a program, and the apps' tests pass with the new names. Both programs still read and write the retro-files document.
8. **`fmtBytes` takes `SmallSizes`.** The two programs differed below 1 KB: Acorn shows "0.5 KB", CP/M "300 bytes". Acorn only formats disc sizes; CP/M formats free space. `SmallSizes::AsKb` (default) and `AsBytes` keep both exact.
9. **`anyCase` gives every pattern an upper-case twin**, as both programs' copies did, with patterns that are already upper case or have no letters left alone.
10. **Forwarding shims.** The apps' `mainwindow_p.h` and `viewtext.h` have `using dw::...` and `#define WRANGLER_MIME_*`/`CPMDW_MIME_*` aliases so that step 2's patch stays small. The Haiku tasks in the plan remove them.


## Amendments from step 3

Step 3 created v0.3.0: the device layer (`diskwrangler/device/`, QtCore only), CP/M Disk Wrangler on it in place of
its `Disk::Image`, and Acorn Disk Wrangler's `Adfs::Image`, DFS and DOS on it. What turned out different from the
design above:

1. **One `Container` class, not one per format.** `Container` is CP/M's `Disk::Image` moved (ImageDisk, DSK and
   TeleDisk in `container_formats.cpp`, LZHUF in `lzhuf.cpp`) with a `Kind`; a class per format would only have
   split one switch. `Physical` is an interface that `Container` implements; `physical()` returns the container,
   or `nullptr` for a raw file with no `RawLayout` yet. `indexOfId` is added.
2. **Raw files are read from the file, and staged in 128-byte blocks.** A raw file without a layout has no
   sectors, and every sector size and track offset is a multiple of 128, so the staging unit of a raw file is a
   128-byte block of the file (the other containers stage per sector, as before). The file stays open read-only
   while the image is open (CP/M Disk Wrangler used to read it whole and close it).
3. **`Linear` stands on the container's stored bytes, not on `Physical` plus a sector `Mapping`.** The stored bytes
   are the disc as a raw file holds it: the file itself, or for ImageDisk, DSK and TeleDisk the tracks cylinder by
   cylinder, side 0 then side 1, sectors in ID order (this needs every track to have the same shape; otherwise
   there is no stored view and an Acorn disc doesn't open). On top of that, the side order is a byte-level track
   translation, `SideOrder` (Acorn's `SideLayout` moved), as Acorn needs it: it is about tracks, not sectors, and a
   DOS Plus 800K disc's 1024-byte sectors would not fit a 256-byte sector mapping. So there is no `Mapping`,
   `SideOrderMapping` or `CpmMapping` yet: CP/M addresses sectors directly through `Format::locate`, which the
   `Volume` work in step 4 can wrap if it needs to. FLEX's addressing by sector ID is `indexOfId`.
4. **DFS and DOS hold a pointer to the image's whole-disc `Linear`**, not a sliced copy, and keep their own offset
   arithmetic (`phys()`, `sin * 256`): a side-order conversion changes the image's `Linear` at Save, and the volumes
   must follow it. `Linear::slice` exists for step 4. `Dfs::Disc::attach` and `Dos::Volume::attach*` take a
   `Linear *`; the `Adfs::Image *` overloads forward to it, so neither depends on `Adfs::Image` any more.
5. **Saving does not use `QSaveFile`**: its temporary file can't be opened again by name before it is committed,
   so step 4 of Saving (read the copy back) would be impossible. `SafeSave` writes `<name>.dwsave-XXXXXX` beside the
   image, flushes it to the disc (`fsync` / `_commit`), lets the caller check it, makes the `.bak` (a hard link on
   POSIX, a copy on Windows), then renames it over the original (`rename(2)` / `MoveFileExW`). Permissions carry
   over; ownership only where the system allows it. `Container::commit(SaveOptions)` has `validate` (before) and
   `verify` (the written copy, opened as a `Container`); the container itself first reads back every staged write.
6. **Where each program checks.** Acorn: `Adfs::Image::commit` validates as before, then its `verify` opens the
   copy as an `Adfs::Image` and runs `validate()` and a new *reopen validator* (DOS and DFS attached to the copy and
   checked when their area changed). CP/M: `MainWindow::checkWritten` attaches each side's `Cpm::Volume` to the copy
   and checks it, for Save and Save As.
7. **Acorn keeps its staging semantics.** A raw block written with the bytes it already holds stays staged, so
   `dirty()` is what it was; through `Physical::write` an unchanged sector is dropped, as CP/M did. Acorn's refusal
   to save when sectors 0-1 changed on disc since opening stays (read through a fresh container).
8. **Side-order conversion** is staged as the whole disc laid out in the other order, then saved like any other
   change (the design said `saveAs` with another mapping; the conversion is still done at Save, to the same file).
   Only a raw file has a side order: ImageDisk, DSK and TeleDisk record where each track is.
9. **Acorn discs in other containers.** Detection runs on the stored bytes with the side order fixed as interleaved
   and adds "in an ImageDisk file" (and so on) to the description. An ImageDisk or DSK file saves back as itself;
   TeleDisk opens read-only. Acorn's Save As still copies the file, so converting between containers is CP/M Disk
   Wrangler's Save As for now.
10. **Free space** is checked against the new file's size; a `.bak` copy (Windows) needs as much again.
11. **Forwarding names for the tests:** CP/M's `src/diskimage.h` is now only `Disk::Image = dw::device::Container`
    and friends (the GUI test includes it through `mainwindow.h`); Acorn's `adfs.h` keeps `SideLayout`,
    `layoutFile` and `reorderSides` as `using`s. Tests that compile the filesystem code include
    `core/diskwrangler-device.pri` (QtCore only; CMake `DiskWrangler::Device`, which `DiskWrangler::Core` links).
12. **Not done here, as planned:** `Disc::transact`, mounts and per-class staging removal (steps 4 and 6).

## Amendments from step 4

Step 4 created v0.4.0: the filesystem layer (`diskwrangler/fs/`, QtCore only), the DFS and FAT modules, detection by
tiers in both programs, and the hand-over of a disc to the program it belongs to. What turned out different from the
design above:

1. **`detection.h`, not `detect.h`.** qmake puts every object file in one folder, and CP/M Disk Wrangler has its
   own `src/detect.cpp`; two `detect.o` would overwrite each other. Rule: a core `.cpp` file never has the name of
   an application's.
2. **Tiers are `Certain`, `Likely`, `Possible`; "foreign" is not a tier.** A candidate that belongs to another
   program has `owner` set (`OtherApp`: id, name, Windows folder, releases page) and an ordinary tier: an Acorn Z80
   CP/M or Torch CP/N disc is `Certain` for Acorn Disk Wrangler, a disc that is plainly Acorn's `Likely` for CP/M
   Disk Wrangler. `decide()` sorts by tier, keeping the probes' order and each probe's own ranking among equals;
   it asks when the best two candidates come from different probes and share a tier of `Likely` or better, and hands
   the disc over when the best has an owner. Candidates also carry `name` (for buttons) and `supported` (ADFS D/E is
   recognised, not opened).
3. **`Probe`, not `FsFactory`, and no `mount` function.** A candidate carries the probe's own result in `std::any
   data` (Acorn's `DiskInfo`, CP/M's `Detect::Result`), and the program opens the disc from it as before. Presets and
   the format editor wait for the generic window (step 5). CP/M's scored search is one probe whose single candidate
   is its best reading (`Certain` at high confidence or when the user confirmed the format, `Likely` with CP/M files,
   else `Possible`); its ranking stays inside the probe.
4. **The foreign recognisers are the old refusals.** Acorn: Torch CP/N (a probe in the app) and Acorn Z80 CP/M (in
   the DFS module, `isCpmFence`). CP/M: `Detect::otherFilesystem` (ADFS, DFS, FAT), exactly what made it say "not
   CP/M" before. CP/M Disk Wrangler's own detection is unchanged; the tiers sit on top of it (`Cpm::verdict`).
5. **Old and new detection side by side**: Acorn's `tests/legacydetect.cpp` is the old `detectDisk` unchanged,
   and `agreetest` compares every field of the result on every test image, real disc and container copy, with the
   side order detected and forced both ways (704 checks), and checks that none of them would ask.
6. **`Volume` additions**: `stat`, `volumeValues`, default `toRetro` / `fromRetro` built from the `AttrSpec`s
   (`retroFamily`, `retroKey`), and `placeIncoming` returning a `Placement` (directory, name, warning). `AttrSpec`
   has `Hex` with `bits` (not `Hex32`) and `dirs` (directories have it too). `actions()` waits for step 5.
7. **`Disc`** holds its volumes as `shared_ptr`, `Mount` has the `group` the UI section asked for, `transact` takes a
   `std::function`, and `commit` puts `validateAll()` in front of the container's checked save. Acorn's ADFS keeps
   `Adfs::Image::commit` (map checks, the changed-on-disc refusal, padding, side-order conversion), so its
   `OpenedDisc::save` runs `validateAll()` and then that.
8. **Adapters.** In the core: `dw::dfs::Volume` (a flat list; the path is the full name `A.PROG`) and
   `dw::fat::FsVolume`. In the programs: `Adfs::AdfsVolume` and `Adfs::OpenedDisc` (`src/adfsvolume.*`), and
   `Cpm::CpmVolume` (user areas as `Namespace` levels named `user 0` ... `user 15`) and `Cpm::OpenedDisc`
   (`src/cpmvolume.*`). Torch CP/N is still a mode of `Cpm::Volume` (its `fsId` is `torch`). The main windows don't
   use the adapters yet (step 5); `voltest` in each program, the core's `volumetest` and `moduletest`, and the
   command-line programs of step 4b do. The FAT and DFS classes gained `reload()` for `Disc::transact`, and
   `Adfs::Image` too (it reads the free space map again).
9. **The DFS module** also took the shared Acorn helpers: `bootOptionName`, `bcdInc`, the address helpers
   (`extendAddr`, `addrText`, `parseAddr`), the `.inf` line parser and writers (`inf.h`; finding the sidecar file is
   there too, turning it into the program's own flags stays in Acorn Disk Wrangler), `placeLetter`, and Acorn Z80
   CP/M's catalogue (`cpmFenceCatalogue`, `isCpmFence`, which CP/M Disk Wrangler's `acornDfsCatalogue` now calls).
   The DFS new-disc presets stay in Acorn's `NewDisc` until the presets registry (step 5; done in step 5m, see
   Amendments from step 5). `Adfs::Report` is
   `dw::fs::Report`; `src/dfs.h` and `src/dosfs.h` keep `Dfs::` and `Dos::` as namespace aliases for the tests.
10. **DFS letters on ADFS.** The letters ADFS can't take are decided by the target's own name rule (Acorn Disk
    Wrangler's `isValidNameChar`, which also refuses `% \ |`, so those become `X_NAME` too), and its DFS never makes
    `#`, `*` or `"` directories in the first place. The main window now copies such a file as `X_NAME` with a warning
    in the import summary (before: a directory called `_`). The "flatten" choice exists in the adapter
    (`AdfsVolume::setFlattenLetters`) but has no setting in the window yet: that comes with step 5's settings (since
    `letter-fixes` the window has the Tools > *DFS directories become ADFS directories* setting; step 5l applies it, see
    Amendments from step 5).
11. **Hand-over** (`app/handoff.h`, `ui/handoffdialog.h`): the program is looked for in the settings key
    `otherApps/<id>` (no Preferences page for it, and none was added: since step 5g the setting is stored by a Locate...
    button on the "not found" message), beside this program, then in the system's registrations;
    the started program gets `DISKWRANGLER_HANDOFF=<image>` in its environment and never hands that image back,
    so two programs that disagree can't pass an image to and fro. "Don't show this again" is `handoff/quiet/<id>`.
    When the other program isn't found, CP/M Disk Wrangler keeps its old message with its "Choose a format..."
    button and adds the releases link. The tests never start the other program (`autoAnswer`, or the detection
    alone); starting it has been checked only on Linux by hand, not on Windows or macOS.
12. **`.pri` files** are each added only once however often they are included (`DW_PRI_DONE`), so a module's
    `.pri` can include the layers it stands on.

## Amendments from step 4b

Step 4b created v0.5.0: the command-line layer (`diskwrangler/cli/`, QtCore only) and the two console programs. See
`docs/cli.md` for the reference. What turned out different from the design above:

1. **`dw::cli`, not `wcli`**, in `diskwrangler/cli/`: `args` (option parsing), `output` (the JSON pieces), `importer`
   (put and copy; moved to `diskwrangler/xfer/` as `dw::xfer::Importer` in step 5, series 5a, so the windows share
   it: see `xfer/importer.h`), `commands` (the commands and `runCli`). It needs `diskwrangler-xfer`, which is new: `retrofiles.cpp`
   was QtCore-only but sat in the widgets build, so `diskwrangler-xfer.pri` / `DiskWrangler::Xfer` now hold it and
   the widgets core links them.
2. **`Volume` gained `parsePath`, `displayPath` and `hostNameFor`** (defaults: `/` separated parts; no name), so each
   filesystem says how its paths are typed and shown. DFS and FAT override the first two.
3. **The clock.** `dw::now()` (`diskwrangler/app/clock.h`, in the device build) replaces `QDateTime::currentDateTime()`
   wherever a time is written to a disc; only `runCli` sets it, from `SOURCE_DATE_EPOCH`.
4. **Clash names follow the GUI** (`NAME~1`), not a digit-replacement scheme: the base is shortened until the volume
   accepts the name, a FAT extension and a DFS directory letter stay.
5. **`get` conflicts** use a staging folder, because `writeHost` overwrites silently: the files are written aside and
   moved in only when no name clashes (or with `--replace`).
6. **Scripts are validated before they run**: every line is parsed first, so a typo on line 40 doesn't leave 39 lines'
   work to be abandoned.

7. **`Backend::loadDiskdefs`** (default: succeeds) lets `--diskdefs` reach a backend before `new` or `open` use it;
   `cpmdw` loads the files, `acorndw` has none. A definition it skips comes back as a warning (in `--json`'s
   `warnings` too): every command loads the files first (core v1.6.1; before, a skipped one was never mentioned).
8. **`Volume::toRetroIn(dir, entry)`** (default: `toRetro(entry)`) lets a volume describe an item knowing which
   directory it is in. CP/M needs it: the user number lives in the directory, not in the entry.
9. **`get` and `copy` of the root** export its entries, not a root item (`exportNode`): `get / out` and `get 0: out`
   work. For a Namespace volume `hostNameFor` gives `userN`, so `--user-folders` makes `user0`..`user15` folders, and
   `auto` is resolved in the core: on when the items span more than one user area.
10. **`info` has a text form** (container, detection with the chosen reading and tier, the other readings, the volumes
    with free space); `--json` is unchanged.
11. **A name's own warning** (DFS "ADFS can't have a directory called '@'...") already says which name, so the
    importer doesn't prefix it again.

## Amendments from step 5

Step 5 ran as series 5a-5n, core v0.6.0 to v0.13.0 (v0.13.1 is this text and the version string; step 6 follows below). It built the window
kit, put both programs' main windows on it, and moved the transfer, import, open, save and new-disc code that the two
windows shared into the core. What turned out different from the plan above is below, in the order it was built; the
series' own records (what each one changed, what it tested, what it found) are `design/plan/history-step-5.md` and
`history-step-5f-5j.md` in the project plan. "UI layer and app kit" above is the plan; where it disagrees with this
section, this section is what was built.

**The Importer (5a, 5e, 5l).**

1. **`dw::xfer::Importer`** (`diskwrangler/xfer/importer.h`; it began in `dw::cli`, which keeps `using ImportOptions =
   xfer::ImportOptions`). It takes a conflict callback (Replace, Skip, Replace all, Skip all, Cancel), `onError` Stop
   or Continue and a directory hook whose answers are Flatten, Into, Skip and Cancel (four, not three). The command
   line passes neither callback nor hook and stops at the first error; the windows pass a callback and Continue.
   `Backend::configureTarget` and `prepareIncoming` stay in `dw::cli`.
2. **Hooks added for the windows** (5e): `PlaceHook` (where an item goes and under what name), `AttrsHook` (the
   attributes written, given the file being replaced), `ItemGuard` (one `Disc::transact` per file), and the options
   `renameRepeats` and `exactNames`; `ImportError::why` is the reason without the path. 5l added `ImportError::cause`
   and `name`, `Importer::setErrorHook` and `ImportOptions::unlockBeforeReplace` (off: the volume itself writes over a
   locked file, which matters on DFS, where every catalogue write counts the cycle number on). Every default gives
   the command line what it always gave.
3. **The guard is per file, not per run.** Under `onError = Continue` the run never fails as a whole, so a
   transaction round the run would guard nothing; a write that fails half way leaves nothing of that file, and
   nothing else is ever undone, Cancel included.
4. **`dw::ui::ImportSession`** (5e) runs the Importer for a window, and `DiscWindow::importItems(mount, dir, items,
   froms, readErrors)` is the window's one entry point: every Add files, drop, Paste, retro-files drop and the
   target side of a drop between windows reads its items into `TransferItem`s and ends there. A question or rule
   that names a filesystem (CP/M's character set, user folders and target user; Acorn's DFS letters and
   single-letter directory question) is a hook the program fills (`importHooks`, `askReplace`, `importSummary`),
   never a branch in the kit.
5. **Two command-line fixes on the way** (neither moved a golden case): `stat` on DFS finds a name written without a
   letter in `$` (a host file whose `$.NAME` existed was never seen); and "a plain file replacing a file keeps its
   attributes" now also holds when the item carries no attributes at all. `cpmdw put` and `copy` reach user areas
   16-31 of a CP/M 2.2 disc, as the window always did.

**The window kit (5c, 5f, 5g, 5i).**

6. **`dw::app::AppInfo`, `dw::app::Document`, `dw::ui::VolumePane`, `dw::ui::DiscWindow`**
   (`diskwrangler/app/`, `diskwrangler/ui/`). `dw::cli::AppInfo` keeps only the console program's extras and holds the
   program's `AppInfo` as `program`; `AppInfo` lists the programs it hands discs to (`handsTo`), any number.
   `Document` is the window's twin of `dw::cli::OpenedImage`: each program's opened-disc class (`Cpm::OpenedDisc`,
   `Adfs::OpenedDisc`) implements it and its console program saves through the same class.
7. **Hooks, not a plug-in object.** Where the plan has `appActions()` and `buildMenus()`, the kit has `actionSpec(Act)`
   (the texts, keys and tool tips of the standard actions the program wants) and the program builds its menus from
   `action(Act::...)` and its own plain `QAction`s in today's order. The status line is three hooks (`statusVariants`,
   `presentStatus`, `showMessage`), not an object. Slot names the tests call stay on each program's `MainWindow` as
   shims.
8. **`Volume::actions()` and `FsFactory` were not built** (owner, 10 Nov 2026). Every menu item they would have
   described is a volume attribute (title, label and boot option are `volumeAttrs()`), or belongs to the disc (Side
   order, Save As kinds: the document), or to the program (Format, Character set, diskdefs). A QtCore `Volume` that
   described menu items would also have put UI in the command-line build.
9. **Rows come from the program's own classes.** The plan's display keys in `Entry::attrs` were not needed and would
   have reached `ls --json`; `decorateRow(row, mount, path, entry)` reads each program's own objects while the rows
   are made and writes the cells and the legacy roles the tests use. The kit has no drag code: each program's
   `DropTree` (a `VolumePane` subclass) keeps `startDrag`, the private payload and the acceptance rules, and only the
   exporter is the kit's (`exportItems`, which gives folders with their contents).
10. **Tabs and pane differences** (5i): `paneGroups()`, `paneShown(group)` and `paneTitle(group)` are asked at every
    `refresh()`, so Acorn's tabs come and go with the disc; the kit gained `refreshChanged(mounts)` (a DOS or DFS change
    remakes only its own pane), the Delete hooks (`deleteItems`, `confirmDelete`, `deleteEachOnItsOwn`,
    `deleteItemError`), `PaneLayout::keepSelection`, `keepCurrent` and `rootsAlwaysOpen`, and `PaneHost::orderRows`
    and `listChildren`. Which pane a mount is in is the program's question, never a test in the kit.
11. **Properties, disc attributes and Check as hooks** (5f). The dialog is the program's; the change, its
    transaction and the refresh are the kit's: `propertiesEditor(items, edit)` returns `PropertyChange`s (the keys that
    change, `to` for a new name or place, `eachOnItsOwn` for Acorn's entry-by-entry application), `volumeEditor(mount,
    key, edit)` returns the values for `setVolumeAttrs`, and Check is `checkText` (the program's words) or
    `showCheck` (its own box), fed by `Disc::validateAll(&perMount)`. Both programs keep their own Properties and
    New-disc dialogs (owner, 10 Nov 2026), so the screenshots did not change.
12. **The open pipeline and Locate...** (5g). `openFile(path, force)` runs `detectImage` (the program's detection,
    a `Verdict`), the kit's question (`askWhich`) or hand-over (`handOff`, `showNotOpened`), then `openDocument` and
    `afterOpen`. Deliberate change 7: the "not found" message for a disc another Wrangler owns has a **Locate...**
    button that stores `otherApps/<id>` for whichever program `Candidate::owner` names; this is what the step-4
    amendment 11 left as "no Preferences page" and there is still none, and no Tools item.
13. **Saving.** The window's rule is "only a volume the changes touch can veto a save" (`Disc::validateTouched`,
    `Disc::Mount::touched`: DOS Plus by its region, DFS by any change; ADFS is always checked by `Image::commit`); the
    command line keeps `validateAll()` (owner, 10 Nov 2026). The saved copy's DOS and DFS volumes are read again by both
    the window and `acorndw`. `cpmdw`'s save now also refuses a file changed behind it and counts the files of the
    written copy. Save, Revert and Save As stay each window's overrides calling the document, because their messages
    are the program's own.

**Acorn's disc file, host files and new discs (5j, 5l, 5m).**

14. **Save As writes ImageDisk, DSK, extended DSK and raw** for every floppy (deliberate change 8):
    `Adfs::OpenedDisc::writeCopy` is `acorndw convert`'s code, moved to where both can call it, so the window and the
    command line write the same bytes; the filter chosen decides the kind, never the name typed. A hard disc keeps its
    same-kind copy.
15. **One host-file reader** (5l, deliberate change 9): `dw::xfer::readHost(paths, HostReadOptions, errors)`
    (`diskwrangler/xfer/hostread.h`), used by `cpmdw`, `acorndw` and both windows, replacing five walkers. It never
    stops; it returns the items and a list of errors (cannot read, too large, not found). Each program supplies its own
    per-file hook and size limit (`RetroFiles::cpmHostRead`, `acornHostRead`) and its own messages. A path the user
    names is read as what it points to; only links met inside a folder are skipped. `TransferItem::hostPath` says
    where an item was read from. (`dw::cli::readHostTree`, a forward onto the reader that step 5 left for the tests, went in
    step 6a: `clitest`'s backend calls `readHost` itself.)
16. **DFS letters on ADFS in the window** (5l). The window applies the `dfsLetterDirs` setting in its ADFS `place` hook
    (`placeLetter`'s flatten option, as `--letters` does for `acorndw`), not through
    `AdfsVolume::setFlattenLetters`: the hook replaces the volume's `placeIncoming`, so the volume's setting is never
    consulted. The effect is the same, and `dragtest` checks that the window and `acorndw put` place `.inf`-lettered
    host files alike.
17. **The presets registry** (5m): `dw::fs::Preset` and `PresetRegistry` in `diskwrangler/fs/presets.h` (the fs layer,
    so every module and console program has it), `dw::fs::presets()` the program's one registry, `Preset::source`
    saying who added each. The DFS module adds the DFS and Watford presets (`dw::dfs::addPresets`) and the FAT module
    DOS Plus 800K and the PC floppies (`dw::fat::addPresets`); Acorn adds ADFS and DOS Plus 640K, CP/M its format
    library whenever the library is made. A preset says what a disc is, not how to make it: making the blank disc is
    still the program's (`NewDisc::create`, `Cpm::makeBlank`), by preset id. Both New-disc dialogs and `new --list`
    read the registry, unchanged to the user.

**Torch CP/N (5b, `torch-case`).**

18. **Torch CP/N is its own filesystem**: `Torch::Fs` and `Cpm::TorchVolume` beside `Cpm::Volume` and `CpmVolume`, both
    behind `Cpm::Store`; `Cpm::openStore(img, fmt, err)` picks. `Cpm::Volume` still forwards a Torch format to a
    `Torch::Fs` as a facade, kept for tests until they are ported (step 6). `Torch::Fs` keeps names as the real Torch's
    filing system does (read from the MCP and CCCP ROMs; deliberate change 10).

**Tests, and what step 6 inherits.**

19. **Core tests added**: `uitest` sections for the kit, the import session, Properties / attributes / Check, the open
    pipeline and the tabs and row hooks (`tests/memvolume.h` is an in-memory volume and document to reuse),
    `importtest`, `volumetest` (`validateTouched`), `xfertest` ("the host reader") and `moduletest` (the module
    presets). Acorn gained `saveastest` and a `dragtest` check; every existing GUI test passed unchanged, through
    shims. Step 5 deliberately changed no test; the shims (`dfsTree()`, `dosTree()`, `image()`, `volume(side)`, `XItem`
    and the retro-files helpers, the roles, the Torch facade) are listed in each series' hand-over, and step 6 ports
    the tests to the new API and removes them.
20. **`DW_CORE_VERSION`** (`cli/cli.h`, printed by `--version`) said 0.5.0 from step 4b to v0.13.0; it is 0.13.1 here and
    `clitest` expects that value. It has to be raised with each tag.

## Amendments from step 6

Step 6 removes what step 5 left standing so that the programs could keep their tests: it ports the tests to the new
API and deletes the shims (series 6a, core v0.14.0), then takes each filesystem class's own staging out (series 6b,
core v0.15.0), then moves into the kit the window code both programs still wrote alike, keeps a DFS title byte for
byte, and settles the interfaces (series 6c, core **v1.0.0**). This closes the migration: the plan above, as amended
here, is what was built. FLEX and the flux containers come after it, as projects of their own.

1. **`FileOpen::FileOpenFilter<Window>`** (`diskwrangler/app/fileopen.h`) asked its window for `windows()`, `image()` and
   `openImage()` - three of the shims step 5 meant to delete - so the template, not the programs, was what kept them
   alive. It now uses the kit: `Window::all()` (cast to the program's window), `document()->isOpen()` and
   `path()`, `openFile(path)`. A window with nothing open is the one that takes a file; a file already open is
   brought forward. The behaviour (and `guitest`'s "files opened from the Finder" check) is the same.
2. **`dw::cli::readHostTree` and `HostFileFilter` are gone** (`cli/cli.h`, `cli/commands.cpp`). Nothing used them but
   `clitest`'s test backend, which now calls `dw::xfer::readHost` and `cli::hostReadFailed` itself, as `cpmdw` and
   `acorndw` do.
3. **`DW_CORE_VERSION`** is 0.14.0 (`clitest` expects it).

Series 6b (v0.15.0): the risk "Staging and caches" in the sense check above, and plan item 6's "remove each
filesystem class's own staging".

4. **`Disc::transact` is the only rollback.** Before 6b every filesystem class took a snapshot of the container's
   staging (and of its own state) around each change and put it back on failure: `DFS_TXN` in `dw::dfs::Disc`,
   `DOS_TXN` in `dw::fat::Volume`, and in the programs `Adfs::Image::snapshot()` / `restore()` with the wrappers
   round each ADFS change, and `TXN_BEGIN` in `Cpm::Volume` and `Torch::Fs`. All of it is gone. A change that fails now
   stops where it is, leaving what it staged and what it changed in memory (a free space map, a catalogue, a FAT); the
   caller's `Disc::transact` puts the staging back and has every mount reload. The classes keep only the refusal of a
   read-only disc (`canWrite`). The programs already made every change inside a transaction (the window kit, the import
   session, each window's own New directory and Rename), and the command line needs none: its first error abandons
   the run unsaved (`Disc::revert`). One gap was found and closed: **the `Importer`'s directories** (`ensureDir` and
   a folder item's `mkdir`) were made outside the item guard, so a directory that failed half way (a FAT root
   directory found full after the new directory's cluster was written) relied on the class's own snapshot. The guard
   now runs each directory the run makes as well (`importer.h`, `ItemGuard`).
5. **`reload()` must be faithful**, and is tested: after any change that succeeded, it gives exactly the state the
   change left in memory, since that is what a later failed transaction falls back to (`volume.h`). Every class
   already had one (`Disc::reload` and `Volume::reload` in the modules and `Adfs::Image::reload` since step 4; CP/M's
   and Torch's parse the directory after every change anyway). `moduletest` checks the DFS (31-file and Watford
   62-file) and FAT classes, the programs' `voltest` the ADFS, CP/M, CP/M 3 and Torch CP/N ones: after each kind of
   change the state in memory is compared with a reload of the same staging, and so are the bytes the next write
   makes from each. **One unfaithful case** was left at 6b: a DFS title with leading or trailing spaces was kept as given
   by `setTitle` but read back trimmed, so after a reload the next catalogue write padded it with zeros. 6c closed it
   (item 8: the title's bytes are kept as read).
6. **The contract, stated where the classes are:** `volume.h` (changes, `reload`), `disc.h`, and each class's header
   (`dfs.h`, `fat.h`, Acorn's `adfs.h`, CP/M's `cpmfs.h` and `cpmstore.h`): a change made outside a transaction may
   leave part of itself behind. The tests that call the classes directly are unchanged; the new checks show both
   sides (through a transaction, nothing is left; without one, the half-done change stays until the staging is put
   back and the class reloads).
7. **`DW_CORE_VERSION`** is 0.15.0 (`clitest` expects it).

Series 6c (v1.0.0): the consolidation. Nothing a user sees changes apart from item 8 (deliberate change 11).

8. **A DFS title is kept byte for byte** (deliberate change 11; the owner's decision "DFS behaviour follows DFS 2.45").
   `dw::dfs::Disc` keeps the title's 12 bytes as read (`titleBytes()`) and every catalogue write puts them back
   unchanged, as DFS 2.45 does (its catalogue writes keep the buffer's title; only `*TITLE`, command table entry
   `&898E`, zeroes the 12 bytes and stores the new characters, spaces included). `setTitle` writes the characters then
   zeros, as before; `title()` shows the bytes up to the first NUL, trimmed, as before. Saved bytes change only for a
   disc whose title is padded with spaces (or has bytes after a NUL): before, the first change wrote it back
   zero-padded. `reload()` is faithful for every title now (item 5). `moduletest` checks it on a 31-file and a Watford
   disc.
9. **The window plumbing both programs wrote alike is the kit's.** Copy and Paste's clipboard
   (`DiscWindow::publishCopy`, `clipboardUsable`, `pasteClipboard` with `PasteTo`, `clipboardPaths`: the copy kept for
   this program behind the `DW_MIME_CLIP` token, the files offered to others, the clipboard cleared at quit, Paste's
   dispatch); the sorting of drops (`VolumePane`: `setDragSource`, `sourceTag`, `fromThisProcess`, `dropRules`, the
   signals `internalDrop`, `retroFilesDropped`, `pathsDropped`; QTreeWidget's `mimeData()` calls the program's
   `makeMime`); what a window does with files dropped on it (`hostFilesDropped`: `dropOpensFiles` /
   `openDropped` / `dropSkipsFile`, else the program's `droppedOnDisc`); a new window of the program's class
   (`makeWindow<W>`, and New window's default `createWindow()`); and the start-up in `main()` (`ui/startup.h`:
   `beforeApplication`, `setUpApplication`, `runWindows<W>`; the drag folders' prefix is `xfer::dragDirPrefix(id)`).
   What differs stays the program's: which items are copied and where a paste goes, what a pane takes, the drag
   payload and `startDrag`, and the drop of disc images on an open disc (Acorn Disk Wrangler opens them in new
   windows, asking first on a hard disc; CP/M Disk Wrangler imports them: unifying it would be a deliberate change).
   A program's `createWindow` is still one line (`return makeWindow<MainWindow>();`): a default the kit could give
   without it would mean a template base class between `DiscWindow` and the program's window, more than one line saves.
10. **Tidies.** The kit's header says that a program function with a kit function's name hides the kit's overloads
    (and how to bring them back, `using`). `settingstest` runs its `$APPIMAGE` sections on Linux only (they were the
    known failure on Windows). In the programs: Acorn's `XItem` is gone (its import hooks read the `TransferItem`),
    its `hostpolicy.h` no longer includes `adfs.h` (the access flags are in `adfsflags.h`), and it has a
    `tests/run_all.sh` like CP/M Disk Wrangler's.
11. **The interfaces are settled: v1.0.0.** From here a new major version means an interface break; `docs/guide.md` is
    the recipe for a new program on the core. `DW_CORE_VERSION` is 1.0.0 (`clitest` expects it).

## Amendments after step 6

1. **Dragging out on Linux (series 6c-2, core v1.1.0).** Dragging files out of either program onto GNOME Files
   (Nautilus) or a terminal gave nothing on Ubuntu, X11 or Wayland, though the window said "Dragged out". The cause
   is in Qt's xcb drag code (`qxcbdrag.cpp`, Qt 5.15 to the current development branch), which the programs use on
   X11 and, under XWayland, on a GNOME Wayland session (`beforeApplication` chooses `xcb;wayland` there): a request
   for a format the drag doesn't have is answered with a SelectionNotify naming no target, and TARGETS isn't answered
   at all. GTK 4 asks first for its portal formats (`application/vnd.portal.filetransfer`, then `...files`), and
   mutter's XWayland bridge, which hands an X11 drag to every Wayland program on GNOME, asks first for TARGETS; both
   take only an answer naming the target they asked for, so both wait for ever and never get to `text/uri-list`.
   (GTK 3 and Qt targets ask for an offered format and were never affected; Qt on Wayland, the clipboard, Windows and
   macOS were never affected.) The kit now answers the drag's selection requests itself on X11
   (`ui/xdndsource.h`, `serveXdnd`: a native event filter, the few xcb calls looked up at run time so nothing new is
   needed to build): TARGETS with the formats offered, each offered format with its data, anything else refused as X
   expects. The files are still written only when a target asks for them. `VolumePane::execDragOut` runs the
   programs' drags and reports the outcome when it is known (`dragOutFinished`, `dragOutNothing`): on X11 the target
   asks after `QDrag::exec()` returns, so "Dragged out" used to be decided too early - missing after a drop that
   worked, and never a word after one that copied nothing. Both programs show "nothing was copied" in their own words
   (deliberate change 12). Tests: both programs' `xdragtest` drop onto a target written on xcb that asks as GTK 4
   and mutter do (`tests/xdndtarget.h`) and onto one that never asks. `DW_CORE_VERSION` is 1.1.0.
2. **FLEX Disk Wrangler's installer (core v1.1.1).** `ci/installer.iss` gives the third program of the family,
   `flexdiskwrangler`, its own AppId, so its Windows installer can be built (release tags and Run workflow). Nothing
   else changes: a program that stays on v1.1.0 builds and behaves exactly as before. `DW_CORE_VERSION` is 1.1.1.
3. **A double-density disc's single-density track 0 (series `containers`, core v1.2.0).** An ImageDisk, DSK or
   TeleDisk file whose cylinder 0 has fewer (or other-sized) sectors than the rest had no stored bytes, so nothing on a
   `Linear` could read it: FLEX's double-density discs, Research Machines' CP/M. `Container::setOwnTrack0(true)` lets
   cylinder 0's tracks share a shape of their own; the stored bytes are then laid out as a raw file with
   `RawLayout::t0sectrk` / `t0seclen` holds them (`storedLayout`), and Save As raw writes that file. Off by default
   (open and close turn it off), so Acorn and CP/M Disk Wrangler are unchanged; commit and saveAs keep it, and the copy
   read back has it. CPC DSK has no field for FM, so a single-density track 0 in a DSK file reads back as MFM (the
   data unchanged). `devicetest` covers it; samdisk reads the files it writes. `DW_CORE_VERSION` is 1.2.0.
4. **`--track0` for new and convert (core v1.3.0).** A raw image of a disc whose track 0 has a shape of its own is
   kept two ways: track 0 at its own size (as Research Machines images are), or padded to a full track so that every
   track is the same length (as some emulators and tools want). A program that offers the choice lists `"track0"` in
   `AppInfo::options`; `new` and `convert` then take `--track0=own|padded` (`NewOptions::track0`,
   `ConvertOptions::track0`; anything else is a usage error), and the program decides what each means. A program that
   doesn't list it never sees the option (a usage error, as before). `clitest` checks that. `DW_CORE_VERSION` is 1.3.0.
5. **Tape images (series `tape-1`, core v1.4.0).** A new optional module, `diskwrangler/tape/` (QtCore only;
   `diskwrangler-tape.pri`, `DiskWrangler::Tape`), so that programs can take files off cassette tape images and put
   them back, as Acorn Disk Wrangler will for the BBC Micro and Electron (owner: "get the mechanics to support the
   kansas city type tape formats into the core ... the actual beeb specific stuff should end up in Acorn Disk
   Wrangler"). Three layers, the module holding the first two:
   - **The file** (`tapefile.h`, `TapeFile`): UEF (gzip or not), TZX and CDT (the same format), the Spectrum's TAP,
     read into a list of chunks with every byte kept (unknown chunks too), written back byte for byte when unchanged.
     A damaged end is kept as it was and makes the tape read-only. Changes are a new list of chunks
     (`replaceChunks`), staged until `commit` / `saveAs` (the same checked save as a disc: temporary file, read back
     and compared, `verify`, `.bak`, rename). In a TZX file the blocks that point at others by a count (23, 26, 28) are
     corrected for blocks added or removed, and a change that would split or alter a loop is refused.
     gzip (`gzip.h`): QtCore can compress (`qCompress`) but not read gzip, so the inflater is the core's own, from
     RFC 1951 (its Huffman decoding follows the method of Mark Adler's puff.c, credited in the file and in the
     programs' notices); writing wraps `qCompress`'s deflate data. No new build dependency.
   - **The signal** (`records.h`, `pieces()`): the chunks as tones, gaps, data and the rest, each data run with its
     coding: serial (UEF: start and stop bits, Kansas City / CUTS at 1200 / 2400 Hz) or pulse width (TZX, CDT, TAP:
     Spectrum, CPC and the rest, T-states at 3.5 MHz); and the encoders that make chunks back from data. No machine's
     files: a program finds those in the data pieces.
   - **The machine** (the program's): Acorn's cassette filing system blocks in Acorn Disk Wrangler. The Spectrum's and
     the Amstrad CPC's are parked (owner, 17 Nov 2026) but have what they need here.
   Specification points settled on the way (each noted where it is used): UEF `&0112`'s gap is n / (2 * base)
   seconds (the text's 1/(2n * base) gives microseconds for the 600 and 2000 real tapes hold); `&0114`'s worked
   example contradicts its text (the text is followed; only a tone's length depends on it); TZX `CHAR[10]` is hex
   (block 35's name is 16 characters); TZX 16 and 17 (C64) give the whole block's length; an unknown TZX block is
   read by the extension rule. `&0102` (explicit bits) is read as the specification's formula; no sample has one.
   Three changes outside the module, all additions: `device::Staged` (`staged.h`), which `Container` implements and
   `fs::Disc` now runs its transactions over (`setStaged` for a tape; `commitWith` saves one after the same checks);
   `fs::Entry::label` (what to show when it differs from the entry's unique name: two files on a tape may share a
   name, so the second is named `GAME (2)` and labelled `GAME`; the window, `ls` and a copy use the label, and a copy
   takes the name as its host name, so the two don't overwrite each other) and `Caps::ordered` (a list whose order
   means something: `ls` keeps it instead of sorting). Nothing changes for a volume that sets neither. Tests:
   `tapetest` (every UEF chunk and TZX block kind, gzip, staging, saving; and real tapes given on its command line)
   and `tests/tape_check.py`, an independent reader written from the specifications that must print every tape
   exactly as `tapetest --dump` does; `clitest` and `uitest` for labels and order. `DW_CORE_VERSION` is 1.4.0.
   Added while Acorn Disk Wrangler's `cfs-1` used it (still v1.4.0, on the same branch): `Piece::ends` and
   `Piece::chunkOf(byte)` (which chunk each byte of a data run came from, so a program can say which chunks a file
   is: a run may span several data chunks), and the text `ls` shows a labelled entry by its label (the owner's
   answer: `ls` shows bare names; `clitest`'s order check moved to the JSON, where the names differ).
   Added while its `cfs-2` wrote tapes (branch `tape-2`, still v1.4.0): `rm` on an ordered volume removes the last
   entry first, since a tape's unique names follow its order (removing the first `GAME` makes `GAME (2)` the `GAME`, so
   `rm GAME 'GAME (2)' 'GAME (3)'` in the order given removed the third file and kept the second). `clitest`'s
   `x.seq.img` names its files by their place and checks it.
6. **The documents brought up to date (core v1.4.1).** The README, this guide's companions (`guide.md`,
   `building.md`, `cli.md`) and the README's layout table had stayed as they were at 1.1: they now name the three
   programs and `flexdw`, the versions to 1.4, the tape layer, `tapetest` and `importtest`, and `--track0`.
   `retro-files-format.md` gains the `uef` namespace: Acorn Disk Wrangler's tapes carry the chunks of unrecognised
   data and damaged files with them, so another tape can keep them exactly (any other receiver takes the bytes). No
   code changes; `DW_CORE_VERSION` is 1.4.1.
7. **32-bit Windows for all three (core v1.4.2).** `building-windows-32bit.md` had stayed as it was for two
   programs: it now builds, packages and credits FLEX Disk Wrangler too, says where the console programs go, and no
   longer calls itself a copy in each repository. No code changes; `DW_CORE_VERSION` is 1.4.2.
8. **Manual pages (core v1.5.0).** The owner asked for man pages for the console programs in the Linux releases.
   Each program keeps its own, `man/<tool>.1` (man(7) macros, written for its users: the three differ in paths,
   volumes, attributes and formats), and `ci/make-deb.sh` installs it gzipped in `/usr/share/man/man1`. The AppImage
   doesn't carry it: `man` can't reach into an AppImage. To keep three hand-written pages from drifting,
   `ci/check-manpage.sh` checks each against its program: groff without warnings, a `.SS` for every command, every
   option the program takes and no other. Its source of truth is the program's own help, so `COMMAND --help` now
   lists the command's options (`commandHelp`; before, only its usage line), and the global options line names both
   forms of `-q|--quiet` and `-h|--help`. `--help` ends by pointing at `man <tool>`. `DW_CORE_VERSION` is 1.5.0.
9. **Acorn Atom DOS discs (core v1.6.0, series `atom`).** The owner asked for Acorn Atom discs in Acorn Disk Wrangler:
   DFS's catalogue with a space for the default directory (the Atom's "qualifier"), sector 1 byte 4 a 13th title
   character instead of a cycle number, no boot option, and an entry's byte 6 holding the start sector's high bits
   (low nibble) and the length's (high nibble), load and exec being 16 bits (facts from the Atom DOS ROM, recorded in
   Acorn Disk Wrangler's `docs/disc-formats.md`). The DFS module reads and writes it with `dfs::Layout::atom`: the
   space is `$` above the catalogue (until v1.13.0: item 14), so paths, drags, `.inf` files and the letter rules are DFS's unchanged, and the
   volume's `fsId` stays `"dfs"`. Its probe gives the reading `"atom"`: Likely and alone when a catalogue holds a file in
   the space directory (no DFS writes one), Possible after `"dfs"` otherwise (a blank Atom disc can't be told from a
   blank DFS disc), so `--fs=atom` opens one. Presets `atom-ss40` ... `atom-ds80`. The CLI's `put` takes
   `--atominpc` for a tool that lists it (`PutOptions::atomInPc`: the host files have AtomInPC's 16-byte header; the
   program reads it). `DW_CORE_VERSION` is 1.6.0.
   (v1.6.1: a raw track may have 256 or more sectors, and `--diskdefs` says which definitions it skipped.)
10. **The disc map and clearing unused space (core v1.7.0, series `map-core`).** The owner asked for a track and
   sector view of every disc (where files lie, what is used, what deleted data is left) and for clearing unused space
   back to E5. `fs/usage.h` (the map, the sink a volume fills, `Disc::usage`, `Disc::wipe`), `Volume::hasUsage`,
   `usage` and `eraseDeleted` (defaults: none), `Disc::Mount::nested`, `Disc::setMapLayout`; the DFS module (Watford
   and Atom too) and the FAT module report and clear; the CLI's `map` and `wipe`; the kit's map window and dialog
   (`Act::DiscMap`, `Act::ClearUnused`). See "Disc map" above. Tests: `usagetest` (every wipe checked sector by
   sector: free sectors the fill byte, every other one unchanged but directories, files read the same, a clean check,
   a second wipe idle), `clitest` and `uitest` sections. Nothing a program shows changes until it gives the two
   actions their texts. `DW_CORE_VERSION` is 1.7.0.
11. **Undelete (core v1.8.0, series `undelete`).** The owner asked for deleted files to be restored where the
   filesystem leaves enough (plan `discmap.md`). `Volume::canUndelete`, `deleted`, `undelete` and `fs::Deleted`;
   FAT's undelete; `ls --deleted` and `undelete`; the kit's Show deleted files, Undelete, `UndeleteDialog` and the
   map's Undelete button; the map's outline of the sector shown (owner, 8 Dec 2026: drawn in the palette's text
   colour, it vanished on a white cell in a dark theme). See "Undelete" above. Tests: `usagetest`, `clitest` and
   `uitest` sections, `fatundelete` (`tests/fat_undelete_check.py`: an independent reader, and discs mtools makes and
   deletes files on, undeleted and read back by mtools, `fsck.fat -n` clean). `DW_CORE_VERSION` is 1.8.0.
   Between it and the next: v1.9.0 (series `hostfs`), `get --sidecars=hostfs` for a program that opts in and
   `HostPolicy::uniqueAt`; v1.10.0 (series `columns`), the file list's column edges drag as in a spreadsheet and a window
   is never narrower than its menus (`ui/treecolumns.h`).
12. **The head in the sector IDs (core v1.11.0, CP/M Disk Wrangler issue #11).** `RawLayout::idHead` (default -1:
   the physical head, as before) is the head number `createBlank`, `setRawLayout` and `reshapeTrack` record in every
   sector ID. Research Machines' disc controller and FORMAT write head 0 on side 1 too, so CP/M Disk Wrangler sets 0
   for its RM formats; an ImageDisk file then gets the head byte 0x41 and a head map of zeros (the writer already
   wrote a map whenever an ID's head differs from the track's), a DSK file H = 0. Opt-in: Acorn and FLEX Disk
   Wrangler, which never set it, see no change. Tests: `devicetest` (the head bytes and map of the file written, the
   IDs read back from ImageDisk and extended DSK, a raw layout's IDs, the default unchanged). `DW_CORE_VERSION` is
   1.11.0.
13. **A review of the code (core v1.12.0, series `review-1`).** Sanitizers and damaged files found reads past the end
   of a buffer in the container readers: an ImageDisk sector-size table, a DSK or EDSK sector list and a TeleDisk
   repeat pattern are now checked against what the file holds before they are read. `SafeSave` follows a symbolic
   link. `get` makes empty directories, and with `--dry-run` makes nothing. New: `Container::ReadAhead` holds a raw
   file of up to 8 MB in memory while a program works out its format (CP/M's detection read the same sectors half a
   million times). Tests: `devicetest` and `clitest` sections. `DW_CORE_VERSION` is 1.12.0.
14. **The Atom's default directory is a space (core v1.13.0, series `atom-2`).** v1.6.0 gave it as `$` everywhere above
   the catalogue, so `ONLINE` and a real `$.ONLINE` were one name: the check called it an error and nothing could reach
   the second. Now `dfs::File::dir` is the byte on the disc (`File::atomDollar` is gone), the volume's path part is
   `" .NAME"`, and `Disc::shownName` / `Volume::displayPath` show `NAME`. New in `fs::Volume`, each with a default that
   changes nothing: `readInstead` (reading `$.NAME` for the default directory), `listedName` (the JSON's `name`) and
   `transferName` (a copy is `$.NAME`, so the letter rules and `.inf` files are as they were); `TransferItem::listed`
   keeps the source's own name for messages. A real `$` file's item carries family `atom`, `"qualifier": "$"`. A DFS
   disc is not affected. Tests: `moduletest`; Acorn Disk Wrangler's console cases. `DW_CORE_VERSION` is 1.13.0.
15. **Tidied, and names in messages (core v1.13.1, v1.13.2, series `tidy-1`, `tidy-2`).** The code made easy for a person
   to manage: no compiler warnings, nothing from clazy level 1, `cli/commands.cpp` split by subject (`context.cpp`,
   `commands_read.cpp`, `commands_files.cpp`, `commands_disc.cpp`, `cli.cpp`), and `ci/lint.sh` to keep it so, run by
   GitHub here and for each program. A message is made with one `.arg(a, b, ...)`, never a chain, so that a file name
   holding `%1` to `%9` comes out as it is (a chain filled the name's own `%1` in with the next text).
16. **Extract: a deleted file, and broken links (core v1.14.0, series `tidy-4`).** `DiscWindow::exportDeleted` and
   `extractOneDeleted`: one deleted file chosen by itself is undeleted in memory, written out and put back.
   `hostname.h` has `hostNameTaken` (a broken symbolic link counts as there, which `QFileInfo::exists` says isn't) and
   `clearBrokenLink`, so that no file is written wherever a broken link points. `ui::drawnIcon` makes a program's icon
   from its drawing.
17. **Nothing overwritten without asking (core v1.15.0, series `tidy-5`).** `xfer::HostPlan` works out every name an
   extraction will write, sidecars included (`HostPolicy::sidecarName`, `sidecar`), says which are there
   (`overwritten`), and writes that same plan; `writeHost` is a plan made and written at once. The window asks with
   `confirmOverwrite`, and `withExtension` asks about a new image whose name had its extension added.
   `get --manifest` onto a file that is there is a conflict (exit 5) without `--replace`. `ci/lint.sh` fails on a
   function over 100 lines.
18. **`new`, `convert` and `--manifest` onto a symbolic link (core v1.16.0, series `tidy-6`)** do as `get` does: a
   broken link is a conflict without `--replace`, and with it the link itself is replaced, never what it points at (but
   for a link in `/dev`). `discwindow.cpp` is three files (`discwindow_map.cpp`, `discwindow_files.cpp`).
19. **Host files written so that nothing is lost (core v1.17.0, series `review-2`).** The review found that a small file
   written to a full disc was cut short with exit 0 (its bytes waited in memory and nobody looked at `close()`), and that
   a file replaced was deleted before the new one was moved in. `device/hostfile.h`: `writeAll` (written and handed to
   the system, or false), `moveOnto` (from `hostname.h`: one step, so a failure leaves what was there), `copyOnto` and
   `sameFile` (one file under two names). `HostPlan`, `get` to `-`, `--manifest` and the viewer's Save as text report
   such a failure. Tests: `xfertest` and `clitest` sections. `DW_CORE_VERSION` is 1.17.0.
20. **Damaged discs and bad captures (core v1.18.0, series `get-all`).** `get` and the window's Extract go past what they can't read: the readers
   they already had (`exportNode`, `DiscWindow::exportItems`) take an optional `unread` list, and without it stop at the first, as Copy, drags and
   `copy` want. `fs::Disc::sameSidesWarning` (from `Container::sidesAreTheSame`) says when side 1 is side 0 again; `validateAll` adds it to its
   info, so every program's Check disc shows it. Tests: `clitest`, `uitest` and `volumetest` sections. `DW_CORE_VERSION` is 1.18.0.
21. **Any track of a raw image may have its own shape (core v1.19.0, CP/M Disk Wrangler issue #12).** `RawLayout::own` lists tracks
   whose sector count and size aren't the usual ones, for discs with more odd system tracks than `t0sectrk` / `t0seclen` can say (the
   Epson QX-10's first two cylinders, or side 0's track 0 alone). Empty by default, and then nothing changes. `shapeOf`,
   `trackOffset` and `locate` are the only places that know how a layout's bytes are cut into tracks: `Container::locateStored` and
   `fs::locateStoredIn`, which each worked it out again, are gone (no program used the second). Only `setRawLayout` and
   `createBlank` for a raw file use `own`; `storedLayout` never gives it. Tests: a `devicetest` section, both side orders.
   `DW_CORE_VERSION` is 1.19.0.
22. **One side of a disc by itself (core v1.20.0, CP/M Disk Wrangler series `sides-apart`).** `Container::oneSide(head)` gives a copy with only that
   side's tracks, as side 0 of a one-sided disc, for looking at a disc whose sides are formatted differently (one side another machine's,
   or a disc released for two). It is for reading only: the program writes to, and saves, the container itself. A raw file is copied
   whole, as its sides are only what its layout says. Tests: a `devicetest` section. `DW_CORE_VERSION` is 1.20.0.
23. **Some of a disc's tracks, and a command for system tracks (core v1.21.0, CP/M Disk Wrangler series `system-saved`).** `Container::onlyTracks(tracks, comment)`
   gives an ImageDisk image in memory of just those tracks, exactly as they are (numbers, order, density, staged writes), to save. `system` is a command only
   for a program whose options have it; the core reads its options and hands them to `OpenedImage::systemTracks`. Tests: sections in `devicetest` and
   `clitest`. `DW_CORE_VERSION` is 1.21.0.
24. **Files dropped on the menu bar or the button bar are opened (core v1.21.1).** `DiscWindow` takes drops itself:
   files let go above the panes go to `openDropped`, whatever the program does with files dropped on a disc, so each
   opens in a new window when this one has a disc. Files dragged out of a disc window aren't taken: they are copies in
   a temporary folder. The enter is taken anywhere in the window, the moves only above the panes (Qt sends no moves to
   a widget that refused the enter). Tests: `uitest` through the window's own drag events; CP/M's `xdragtest` with the
   real pointer. `DW_CORE_VERSION` is 1.21.1.
25. **Zip files (core v1.22.0, Acorn Disk Wrangler series `acorn-zip`).** An optional module, `diskwrangler/archive/` (`diskwrangler-archive.pri`,
   `DiskWrangler::Archive`), reads zips: `ZipFile` lists the entries with their extra fields and unpacks stored and deflated ones, each checked by its
   CRC. What an extra field means, and the volume that shows the files, are the program's (Acorn's `ZipVolume`). An archive's files come from
   several filesystems, so `Volume::sourceFsOf(dir, entry)` says which each came from, for its copy's `sourceFs` (default: `fsId()`, as before).
   A last extra field that claims more than there is gives what there is (some RISC OS zips count its header), and a size that is wrong doesn't
   matter when the CRC is right: both seen in real zips. Not read: zips in several parts, ZIP64, other packings. Test: `ziptest`.
   `DW_CORE_VERSION` is 1.22.0.
26. **`--password` (core v1.23.0, Acorn Disk Wrangler series `acorn-archives`).** A global console option for a program that asks for it (`AppInfo::options`, "password"),
   passed on in `OpenOptions::password`. What it opens is the program's business (`acorndw`: Spark and ArcFS archives). `DW_CORE_VERSION` is 1.23.0.
