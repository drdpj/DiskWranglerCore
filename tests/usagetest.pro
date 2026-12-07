# Part of DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# qmake: mkdir b && cd b && qmake ../tests/usagetest.pro && make && ./usagetest
QT = core
CONFIG += c++17 console
CONFIG -= app_bundle
TARGET = usagetest
SOURCES += usagetest.cpp
include(../diskwrangler-dfs.pri)
include(../diskwrangler-fat.pri)
