/*
 * Tree column layout - part of DiskWranglerCore, used by Acorn, CP/M and FLEX Disk Wrangler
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

// Every pane is laid out by setupTreeColumns() so they look the same, in all three programs: every column is sized
// from the font (never fixed pixels - those break on scaled displays), and numbers are right-aligned, header included,
// with the same trailing pad (setNumCell) so they never touch the next column. Give a column that appears in several
// panes the same sample so it lines up across them. Header only.
//
// Dragging a column's edge works as in a spreadsheet (core v1.10.0; before, the Name column was Stretch, so dragging an
// edge moved everything to its left the other way): only the column dragged changes, the columns to its right slide
// along, and the window's right-hand edge comes with them, shrinking or growing the window, so the last column always
// meets it and nothing scrolls sideways. Where the window can't follow (it is at its minimum width, at the screen's
// edge, maximised or full screen) the width moves between the two columns beside the edge instead, the next column
// going no narrower than its heading (the drag stops there). No column goes narrower than its heading. Double-clicking
// an edge fits the column to its contents (QTreeView's own), and the window follows. When the window is resized, Name
// takes or gives the difference first. A pane opens as it always has: each column its sample's width, Name the rest;
// the pane can't be made narrower than that with about 22 characters of Name.

#include <QEvent>
#include <QFontMetrics>
#include <QHeaderView>
#include <QObject>
#include <QScreen>
#include <QStringList>
#include <QStyle>
#include <QTimer>
#include <QTreeWidget>
#include <QVector>
#include <initializer_list>

namespace dw {

struct ColSpec {
    const char *label;
    const char *sample;      // widest text the column normally shows (ignored for the Name column)
    bool numeric;
};

inline constexpr const char *NumPad = "  ";

// Keeps a tree's columns as the comment above says. It starts when the pane is first shown at a real width (before
// that the viewport's width means nothing, and the columns keep their set-up widths). A child of the tree, found again
// by its object name if the columns are set up a second time.
class TreeColumnFit : public QObject {
public:
    static constexpr const char *Name = "dw_treeColumnFit";

    TreeColumnFit(QTreeWidget *t, QVector<int> minimums) : QObject(t), m_tree(t), m_min(std::move(minimums)) {
        setObjectName(Name);
        t->viewport()->installEventFilter(this);
        connect(t->header(), &QHeaderView::sectionResized, this, [this](int i, int old, int w) { dragged(i, old, w); });
        if (t->viewport()->isVisible()) start();
    }
    int minimum(int col) const { return col >= 0 && col < m_min.size() ? m_min[col] : 0; }

protected:
    bool eventFilter(QObject *o, QEvent *e) override {
        if (o == m_tree->viewport() && (e->type() == QEvent::Show || e->type() == QEvent::Resize)) {
            if (!m_live) start();
            else if (m_resizing && m_tree->window()->width() != m_targetWindow) return false;   // on its way there
            else {
                m_resizing = false;
                if (m_busy) m_width = room();        // the window's immediate resize inside dragged(): it balances
                else if (m_tree->viewport()->width() != m_width) refit();
            }
        }
        return QObject::eventFilter(o, e);
    }

private:
    QHeaderView *header() const { return m_tree->header(); }
    int room() const { return m_tree->viewport()->width(); }
    int total() const {
        int t = 0;
        for (int i = 0; i < header()->count(); ++i) t += header()->sectionSize(i);
        return t;
    }
    void set(int i, int w) { header()->resizeSection(i, w); }
    // Takes up to `excess` from the columns listed, in that order, down to their headings; returns what is still over.
    int take(int excess, std::initializer_list<int> first, int from, int downTo) {
        auto one = [&](int i) {
            const int give = qMin(excess, header()->sectionSize(i) - minimum(i));
            if (give > 0) { set(i, header()->sectionSize(i) - give); excess -= give; }
        };
        for (int i : first) if (excess > 0) one(i);
        for (int i = from; i >= downTo && excess > 0; --i) one(i);
        return excess;
    }

    void start() {
        if (room() <= 0 || !m_tree->viewport()->isVisible()) return;
        m_live = true;
        refit();
    }
    // The pane's width changed (or it is shown for the first time): Name takes the difference, giving first when it
    // shrinks, then the others from the last.
    void refit() {
        const int n = header()->count();
        m_width = room();
        if (!n) return;
        m_busy = true;
        const int excess = total() - room();
        if (excess < 0) set(0, header()->sectionSize(0) - excess);
        else take(excess, {0}, n - 1, 1);
        m_busy = false;
    }
    // The window whose right-hand edge follows the columns, or null when it can't move (maximised, full screen, or the
    // tree is the window).
    QWidget *movableWindow() const {
        QWidget *w = m_tree->window();
        if (!w || w == m_tree || !w->isVisible() || (w->windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen)))
            return nullptr;
        return w;
    }
    // Moves the window's right-hand edge by up to `delta`, within its minimum width and the screen; returns how far.
    int moveEdge(int delta) {
        QWidget *w = movableWindow();
        if (!w || !delta) return 0;
        const int base = m_resizing ? m_targetWindow : w->width();
        int by = 0;
        if (delta > 0) {
            int room = delta;
            if (QScreen *sc = w->screen())
                room = sc->availableGeometry().right() - (w->frameGeometry().right() + base - w->width());
            by = qBound(0, delta, room);
        } else {
            const int least = qMax(w->minimumWidth(), w->minimumSizeHint().width());
            by = -qBound(0, -delta, base - least);
        }
        if (by) {
            m_resizing = true;
            m_targetWindow = base + by;
            w->resize(m_targetWindow, w->height());
            const int gen = ++m_generation;          // a window manager that never gets there: give up after a while
            QTimer::singleShot(500, this, [this, gen] {
                if (gen != m_generation || !m_resizing) return;
                m_resizing = false;
                if (m_tree->viewport()->width() != m_width) refit();
            });
        }
        return by;
    }
    // The viewport's width once the window has moved its edge where it was asked to.
    int roomToCome() const {
        QWidget *w = m_tree->window();
        return room() + (m_resizing && w ? m_targetWindow - w->width() : 0);
    }

    // A column's edge was dragged (or set by the program): only that column changes and the window's edge follows; what
    // the window can't take is traded with the next column: it widens, or narrows down to its heading and then the drag
    // stops. (The last column's own edge has no next column: it stays on the window's edge.)
    void dragged(int i, int old, int w) {
        const int n = header()->count();
        if (m_busy || i < 0 || i >= n) return;
        m_busy = true;
        if (w < minimum(i)) set(i, w = minimum(i));
        if (m_live && n > 1) {
            moveEdge(w - old);
            const int last = n - 1;
            const int excess = total() - roomToCome();
            if (excess < 0) set(i < last ? i + 1 : last, header()->sectionSize(i < last ? i + 1 : last) - excess);
            else if (excess > 0) {
                int over = excess;
                if (i < last) {
                    const int next = header()->sectionSize(i + 1), give = qMin(over, next - minimum(i + 1));
                    set(i + 1, next - give);
                    over -= give;
                }
                if (over > 0) set(i, qMax(minimum(i), header()->sectionSize(i) - over));
            }
        }
        m_busy = false;
    }

    QTreeWidget *m_tree;
    QVector<int> m_min;
    int m_width = -1;
    int m_targetWindow = 0;   // the window's width asked for while m_resizing
    int m_generation = 0;
    bool m_resizing = false;  // the window is moving its edge for a drag: its resizes are not the user's
    bool m_live = false;   // shown at a real width: the columns fill it from now on
    bool m_busy = false;
};

// The same for any list of columns with label, sample and numeric members (ColSpec, or the window kit's PaneColumn,
// whose texts are QStrings).
template <typename Columns>
inline void setupTreeColumnsFrom(QTreeWidget *t, const Columns &cols) {
    const QFontMetrics fm(t->font());
    const int margin = 2 * t->style()->pixelMetric(QStyle::PM_HeaderMargin, nullptr, t) + fm.averageCharWidth();
    QStringList labels;
    for (const auto &c : cols) labels << (c.numeric ? QString(c.label) + NumPad : QString(c.label));
    t->setColumnCount(labels.size());
    t->setHeaderLabels(labels);
    QHeaderView *h = t->header();
    h->setStretchLastSection(false);
    h->setSectionResizeMode(QHeaderView::Interactive);
    QVector<int> minimums;
    int fixed = 0, i = 0;
    for (const auto &c : cols) {
        minimums << fm.horizontalAdvance(labels[i]) + margin;
        if (i > 0) {
            QString pad = c.numeric ? NumPad : "";
            int w = qMax(fm.horizontalAdvance(QString(c.sample) + pad), fm.horizontalAdvance(labels[i])) + margin;
            t->setColumnWidth(i, w);
            fixed += w;
            if (c.numeric) t->headerItem()->setTextAlignment(i, Qt::AlignRight | Qt::AlignVCenter);
        }
        ++i;
    }
    int least = 0;
    for (int m : std::as_const(minimums)) least = least ? qMin(least, m) : m;
    h->setMinimumSectionSize(qMax(1, least));   // the drag itself stops there; TreeColumnFit holds each column to its own
    delete t->findChild<QObject *>(TreeColumnFit::Name, Qt::FindDirectChildrenOnly);   // no Q_OBJECT: found by name
    new TreeColumnFit(t, minimums);
    t->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);   // the columns always fit
    // Keep a readable Name column: the window can't be made so narrow that the columns squash it.
    int sb = t->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, t);
    t->setMinimumWidth(fixed + fm.averageCharWidth() * 22 + sb + 2 * t->frameWidth());
    t->setSelectionMode(QAbstractItemView::ExtendedSelection);
    t->setUniformRowHeights(true);
    t->setContextMenuPolicy(Qt::CustomContextMenu);
}

inline void setupTreeColumns(QTreeWidget *t, std::initializer_list<ColSpec> cols) { setupTreeColumnsFrom(t, cols); }

inline void setNumCell(QTreeWidgetItem *it, int col, const QString &text) {
    it->setText(col, text + NumPad);
    it->setTextAlignment(col, Qt::AlignRight | Qt::AlignVCenter);
}

} // namespace dw
