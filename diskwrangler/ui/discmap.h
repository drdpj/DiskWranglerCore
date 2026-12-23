/*
 * The disc map window and the dialog to clear unused space - part of DiskWranglerCore, used by Acorn, CP/M and FLEX
 * Disk Wrangler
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
#pragma once

// The disc map (core v1.7.0; fs/usage.h, docs/design.md "Disc map"): a window beside a disc's window showing what
// every sector holds, one row per track, one cell per sector, the cells stretched to the window's width; beside the
// grid, the sector clicked on: where it is, what it holds and who owns it, and its bytes in hex. And the dialog that
// clears unused space. DiscWindow opens both (Act::DiscMap, Act::ClearUnused) and keeps the map in step with the disc
// and its selection.
//
// All files are one colour; the files selected in the disc's window are picked out. A disc of more than MaxCells
// sectors (a hard disc) is drawn as a strip of runs, each cell the most significant kind in its run.

#include <QDialog>
#include <QSet>
#include <QWidget>
#include <functional>

#include <diskwrangler/fs/disc.h>
#include <diskwrangler/fs/usage.h>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class QTreeWidget;
class QPushButton;
class QScrollArea;
class QSplitter;

namespace dw {
namespace ui {

// The grid itself. Its cells widen to fill the width it is given (up to a limit); its height follows.
class DiscMapGrid : public QWidget {
    Q_OBJECT
public:
    static const int MaxCells = 20000;       // more sectors than this: runs, 64 to a row
    explicit DiscMapGrid(QWidget *parent = nullptr);
    void setMap(const fs::UsageMap *map, const QStringList &mountNames, const QVector<const fs::Volume *> &volumes);
    void setHighlight(const QSet<int> &owners);
    const QSet<int> &highlight() const { return m_lit; }
    // The sector shown beside the grid (a map cell; the run holding it in strip mode), outlined; -1 none.
    void setCurrent(int cell);
    int current() const { return m_current; }
    int rows() const { return m_rows.size(); }
    int pitch() const { return m_pitchX; }
    int stripWidth() const { return m_strip ? m_stripWidth : 0; }   // strip mode: cells to a row (0: not a strip)
    static QColor colour(fs::Use u);
    // What a cell is, as its tooltip says it.
    QString describe(int cell) const;
    int cellAt(const QPoint &p) const;       // the map cell (the first of a run) at a point, -1 if none
    QRect rectOf(int cell) const;            // where a map cell is drawn
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void ownerClicked(int owner);
    void cellClicked(int cell);              // a map cell (the first of a run in strip mode)

protected:
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    bool event(QEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    struct Row { QString label; int first = 0, count = 0; };    // in display cells
    void layoutRows();
    void fitWidth(int width);
    QRect cellRect(int row, int col) const;
    int rowOf(int dcell) const;
    fs::Use displayUse(int dcell, bool *lit) const;
    const fs::UsageMap *m_map = nullptr;
    QStringList m_mounts;
    QVector<const fs::Volume *> m_vols;
    QSet<int> m_lit;
    QVector<Row> m_rows;
    int m_per = 1;                           // map cells to a display cell (strip mode: more than 1)
    bool m_strip = false;
    int m_labelWidth = 0, m_widest = 0;
    int m_pitchX = 12, m_pitchY = 12;
    int m_current = -1;
    int m_stripWidth = 64;                   // strip mode: cells to a row, as many as the width takes
};

class DiscMapWindow : public QWidget {
    Q_OBJECT
public:
    DiscMapWindow(QWidget *parent, const QString &title);
    // Builds the map again from disc (after a change, Revert, Save As); disc must outlive the window or the next
    // rebuild / clear. The sector shown stays shown, its bytes read again.
    void rebuild(const fs::Disc &disc, const QStringList &mountNames);
    void clear(const QString &why);          // no disc
    void setHighlight(const QSet<int> &owners) { m_grid->setHighlight(owners); }
    const fs::UsageMap &map() const { return m_map; }
    void setClearEnabled(bool on);
    // The Undelete... button beside a deleted file's sector (core v1.8.0): shown when the sector shown is owned by a
    // deleted file, enabled when the disc can be changed.
    void setUndeleteEnabled(bool on);
    bool undeleteShown() const;
    void requestUndelete();                  // as a click on it
    DiscMapGrid *grid() const { return m_grid; }
    // Shows a cell beside the grid (as a click on it does); -1: none.
    void showCell(int cell);
    QString detailText() const;              // what the panel says of it
    QString hexText() const;                 // its bytes as the panel shows them
    // A disc drawn as runs (more than DiscMapGrid::MaxCells sectors) also lists its runs under the strip: one row per
    // stretch of one kind, owner and volume (fs::UsageMap::runs). A row clicked shows its first sector; a cell clicked
    // selects its row. nullptr-free: hidden for a smaller disc.
    QTreeWidget *runsList() const { return m_runsList; }
    const QVector<fs::UsageRun> &runs() const { return m_runs; }

signals:
    void ownerClicked(int owner);
    void clearRequested();
    void undeleteRequested(int owner);       // a deleted file's owner (fs::UsageOwner::deleted)

private:
    QWidget *makeMapSide();
    void makeRunsList();
    QWidget *makeSectorSide();
    void showCellInView(int cell);           // showCell, the map scrolled to it
    QString describeCell(int cell) const;
    QPushButton *m_undelete = nullptr;
    int m_undeleteOwner = -1;
    fs::UsageMap m_map;
    const fs::Disc *m_disc = nullptr;
    QStringList m_mounts;
    QVector<int> m_ownerCells;               // how many cells each owner has
    DiscMapGrid *m_grid;
    QScrollArea *m_scroll;
    QLabel *m_notes, *m_legend, *m_info;
    QPlainTextEdit *m_hex;
    QTreeWidget *m_runsList;
    QSplitter *m_vsplit;
    QVector<fs::UsageRun> m_runs;
    void fillRuns();
    void selectRunOf(int cell);
    QPushButton *m_clear;
};

// Clear unused space: the fill byte (E5 to start with) and whether deleted files' entries go too; what it will change
// (worked out by a dry run of Disc::wipe each time an option changes).
class WipeDialog : public QDialog {
    Q_OBJECT
public:
    WipeDialog(QWidget *parent, fs::Disc *disc, const std::function<bool(int, QString *)> &writable);
    fs::WipeOptions options() const;

private:
    void preview();
    fs::Disc *m_disc;
    std::function<bool(int, QString *)> m_writable;
    QLineEdit *m_fill;
    QCheckBox *m_deleted;
    QLabel *m_what;
    QPushButton *m_ok;
};

// Undelete (core v1.8.0): what the deleted file is, and what the filesystem lost that the user must give: its name
// when a character of it is lost (the '?' to be replaced: OK only for a name the volume takes), its user number (CP/M).
class UndeleteDialog : public QDialog {
    Q_OBJECT
public:
    UndeleteDialog(QWidget *parent, const fs::Volume *vol, const fs::Deleted &d);
    QString name() const;
    fs::AttrValues attrs() const;            // "user" when it was asked for

private:
    void validate();
    const fs::Volume *m_vol;
    fs::Deleted m_d;
    QLineEdit *m_name = nullptr;
    QSpinBox *m_user = nullptr;
    QLabel *m_why = nullptr;
    QPushButton *m_ok = nullptr;
};

// A hex dump: 16 bytes a line, offset, bytes, and the printable ones.
QString hexDump(const QByteArray &b);

} // namespace ui
} // namespace dw
