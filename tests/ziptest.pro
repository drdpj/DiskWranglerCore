# Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# qmake: mkdir b && cd b && qmake ../tests/ziptest.pro && make && ./ziptest
QT = core
CONFIG += c++17 console
CONFIG -= app_bundle
TARGET = ziptest
SOURCES += ziptest.cpp
include(../diskwrangler-archive.pri)
