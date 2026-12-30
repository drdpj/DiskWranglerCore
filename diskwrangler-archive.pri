# DiskWranglerCore - Copyright (C) 2026 Daniel Jameson
# Licensed under the GNU General Public License v3 or later (see LICENSE).
#
# qmake: the optional archive module - reading zip files. It knows no machine's files: what an entry's extra fields mean
# is the program's. QtCore only, with the tape module (its inflater) under it. In an application's .pro file:
#
#     !include(core/diskwrangler-archive.pri): error("core/ is empty: run 'git submodule update --init'")
#
# (CMake: the target DiskWrangler::Archive.)

!contains(DW_PRI_DONE, archive) {
DW_PRI_DONE += archive
include($$PWD/diskwrangler-tape.pri)

HEADERS += $$PWD/diskwrangler/archive/zipfile.h
SOURCES += $$PWD/diskwrangler/archive/zipfile.cpp
}
