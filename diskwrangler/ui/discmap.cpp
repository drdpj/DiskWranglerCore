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
#include "discmap.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSplitter>
#include <QTextDocument>
#include <QHeaderView>
#include <QTreeWidget>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QSpinBox>
#include <QToolTip>
#include <QVBoxLayout>

namespace dw {
namespace ui {

namespace {
const int Margin = 6, StripMin = 16, StripPitch = 14, MinPitch = 12, MaxPitchX = 56, MaxPitchY = 22;

QString sizeText(qint64 b) {
    if (b < 10 * 1024) return QString("%1 bytes").arg(b);
    if (b < 10 * 1024 * 1024) return QString("%1 KB").arg((b + 512) / 1024);
    return QString("%1 MB").arg((b + 512 * 1024) / (1024 * 1024));
}

fs::Use useOf(const fs::UsageCell &c) { return c.bad ? fs::Use::Unreadable : c.use; }
} // namespace

QString hexDump(const QByteArray &b) {
    QStringList lines;
    for (int off = 0; off < b.size(); off += 16) {
        QString hex, text;
        for (int i = 0; i < 16; ++i) {
            if (i == 8) hex += ' ';
            if (off + i < b.size()) {
                const quint8 c = quint8(b[off + i]);
                hex += QString("%1 ").arg(c, 2, 16, QChar('0')).toUpper();
                text += c >= 0x20 && c < 0x7F ? QChar(c) : QChar('.');
            } else hex += "   ";
        }
        lines << QString("%1  %2 %3").arg(off, 4, 16, QChar('0')).toUpper().arg(hex, text);
    }
    return lines.join('\n');
}

// ------------------------------------------------------------------------------------------------ the grid

DiscMapGrid::DiscMapGrid(QWidget *parent) : QWidget(parent) {
    setBackgroundRole(QPalette::Base);
    setAutoFillBackground(true);
    setFocusPolicy(Qt::StrongFocus);
}

QColor DiscMapGrid::colour(fs::Use u) {
    switch (u) {
    case fs::Use::Outside: return QColor(0xc8, 0xc8, 0xc8);
    case fs::Use::FreeBlank: return QColor(0xf4, 0xf4, 0xf4);
    case fs::Use::FreeData: return QColor(0xf2, 0xc1, 0x4e);
    case fs::Use::Deleted: return QColor(0xe4, 0x57, 0x2e);
    case fs::Use::Lost: return QColor(0xa0, 0x5f, 0xc8);
    case fs::Use::System: return QColor(0x6c, 0x75, 0x7d);
    case fs::Use::Directory: return QColor(0x2a, 0x9d, 0x8f);
    case fs::Use::Map: return QColor(0x26, 0x46, 0x53);
    case fs::Use::File: return QColor(0x3a, 0x86, 0xff);
    case fs::Use::Unreadable: return QColor(0x10, 0x10, 0x10);
    }
    return Qt::white;
}

void DiscMapGrid::setMap(const fs::UsageMap *map, const QStringList &mountNames, const QVector<const fs::Volume *> &volumes) {
    m_map = map;
    m_mounts = mountNames;
    m_vols = volumes;
    if (m_current >= (map ? map->cells.size() : 0)) m_current = -1;
    layoutRows();
    fitWidth(width());
    updateGeometry();
    update();
}

void DiscMapGrid::setHighlight(const QSet<int> &owners) {
    if (owners == m_lit) return;
    m_lit = owners;
    update();
}

void DiscMapGrid::setCurrent(int cell) {
    if (cell == m_current) return;
    m_current = cell;
    update();
}

void DiscMapGrid::layoutRows() {
    m_rows.clear();
    m_widest = 0;
    if (!m_map) return;
    const int n = m_map->cells.size();
    m_strip = n > MaxCells;
    m_per = m_strip ? (n + MaxCells - 1) / MaxCells : 1;
    if (m_strip) {
        const int shown = (n + m_per - 1) / m_per;
        for (int f = 0; f < shown; f += m_stripWidth) {
            Row r;
            r.first = f;
            r.count = qMin(m_stripWidth, shown - f);
            r.label = QString::number(qint64(f) * m_per);
            m_rows.append(r);
        }
    } else {
        for (const fs::UsageTrack &t : m_map->tracks) {
            Row r;
            r.first = t.first;
            r.count = t.ids.size();
            r.label = QString("%1/%2").arg(t.cyl).arg(t.head);
            m_rows.append(r);
        }
    }
    m_labelWidth = 0;
    const QFontMetrics fm(font());
    for (const Row &r : std::as_const(m_rows)) {
        m_labelWidth = qMax(m_labelWidth, fm.horizontalAdvance(r.label));
        m_widest = qMax(m_widest, r.count);
    }
    m_labelWidth += 8;
}

// The cells as wide as the width allows (between MinPitch and MaxPitchX), as tall as wide up to MaxPitchY.
void DiscMapGrid::fitWidth(int width) {
    if (m_strip && width > 0) {                   // a strip's rows are as long as the width allows
        const int cols = qMax(StripMin, (width - 2 * Margin - m_labelWidth) / StripPitch);
        if (cols != m_stripWidth) {
            const int current = m_current;
            m_stripWidth = cols;
            layoutRows();
            m_current = current;
        }
    }
    const int avail = width - 2 * Margin - m_labelWidth;
    m_pitchX = qBound(MinPitch, m_widest > 0 ? avail / m_widest : MinPitch, MaxPitchX);
    m_pitchY = qBound(MinPitch, m_pitchX, qMax(MaxPitchY, QFontMetrics(font()).height() + 2));
    const int h = 2 * Margin + m_rows.size() * m_pitchY;
    if (minimumHeight() != h) setMinimumHeight(h);
}

void DiscMapGrid::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    fitWidth(width());
}

QSize DiscMapGrid::sizeHint() const {
    return QSize(2 * Margin + m_labelWidth + m_widest * 28, 2 * Margin + m_rows.size() * m_pitchY);
}

QSize DiscMapGrid::minimumSizeHint() const {
    return QSize(2 * Margin + m_labelWidth + (m_strip ? StripMin : m_widest) * MinPitch, 2 * Margin + m_rows.size() * m_pitchY);
}

QRect DiscMapGrid::cellRect(int row, int col) const {
    const int gap = m_pitchX >= 18 ? 2 : 1;
    return QRect(Margin + m_labelWidth + col * m_pitchX, Margin + row * m_pitchY, m_pitchX - gap, m_pitchY - gap);
}

int DiscMapGrid::rowOf(int d) const {
    int lo = 0, hi = m_rows.size() - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (m_rows[mid].first <= d) lo = mid + 1; else hi = mid - 1;
    }
    return hi;
}

fs::Use DiscMapGrid::displayUse(int d, bool *lit) const {
    *lit = false;
    if (!m_strip) {
        const fs::UsageCell &c = m_map->cells[d];
        *lit = c.owner >= 0 && m_lit.contains(c.owner);
        return useOf(c);
    }
    fs::Use best = fs::Use::Outside;
    const int end = qMin(m_map->cells.size(), (d + 1) * m_per);
    for (int i = d * m_per; i < end; ++i) {
        const fs::UsageCell &c = m_map->cells[i];
        if (int(useOf(c)) > int(best)) best = useOf(c);
        if (c.owner >= 0 && m_lit.contains(c.owner)) *lit = true;
    }
    return best;
}

int DiscMapGrid::cellAt(const QPoint &p) const {
    if (p.y() < Margin || p.x() < Margin + m_labelWidth) return -1;
    const int row = (p.y() - Margin) / m_pitchY, col = (p.x() - Margin - m_labelWidth) / m_pitchX;
    if (row < 0 || row >= m_rows.size() || col < 0 || col >= m_rows[row].count) return -1;
    if (!cellRect(row, col).contains(p)) return -1;
    return (m_rows[row].first + col) * m_per;
}

void DiscMapGrid::paintEvent(QPaintEvent *e) {
    QPainter p(this);
    if (!m_map) return;
    const QRect clip = e->rect();
    const int firstRow = qMax(0, (clip.top() - Margin) / m_pitchY), lastRow = qMin(m_rows.size() - 1, (clip.bottom() - Margin) / m_pitchY);
    const QColor litColour(0xff, 0x00, 0x6e);        // not near any kind's colour (deleted is red-orange)
    const int current = m_current >= 0 ? m_current / m_per : -1;
    for (int r = firstRow; r <= lastRow; ++r) {
        const Row &row = m_rows[r];
        const QRect first = cellRect(r, 0);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(QRect(Margin, first.top() - 2, m_labelWidth - 6, first.height() + 4), Qt::AlignRight | Qt::AlignVCenter, row.label);
        for (int i = 0; i < row.count; ++i) {
            bool lit = false;
            const fs::Use u = displayUse(row.first + i, &lit);
            const QRect cell = cellRect(r, i);
            p.fillRect(cell, lit ? litColour : colour(u));
            if (u == fs::Use::FreeBlank && !lit) {
                p.setPen(QColor(0xc8, 0xc8, 0xc8));
                p.drawRect(cell.adjusted(0, 0, -1, -1));
            }
            if (row.first + i == current) {
                // the sector shown: a black ring with a white one inside it, so it shows on every kind's colour (white
                // free cells, black files), in a light theme or a dark one (core v1.8.0; it was the palette's text
                // colour alone, which a dark theme makes white)
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(Qt::black, 2, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
                p.drawRect(QRectF(cell).adjusted(1, 1, -1, -1));
                p.setPen(QPen(Qt::white, 2, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
                p.drawRect(QRectF(cell).adjusted(3, 3, -3, -3));
            }
        }
    }
}

QString DiscMapGrid::describe(int cell) const {
    if (!m_map || cell < 0 || cell >= m_map->cells.size()) return QString();
    auto ownerText = [&](int o) {
        const fs::UsageOwner &w = m_map->owners[o];
        const fs::Volume *v = m_vols.value(w.mount);
        QString name = !w.label.isEmpty() ? w.label : v ? v->displayPath(w.path) : w.path.toString();
        if (m_mounts.size() > 1) name = m_mounts.value(w.mount) + ": " + name;
        return name;
    };
    if (m_strip) {
        const int end = qMin(m_map->cells.size(), cell + m_per);
        QMap<int, int> kinds;
        QStringList names;
        int lastOwner = -1;
        for (int i = cell; i < end; ++i) {
            const fs::UsageCell &c = m_map->cells[i];
            ++kinds[int(useOf(c))];
            if (c.owner >= 0 && c.owner != lastOwner && names.size() < 4) { names << ownerText(c.owner); lastOwner = c.owner; }
        }
        QStringList lines{QString("Sectors %1 to %2").arg(cell).arg(end - 1)};
        for (auto it = kinds.begin(); it != kinds.end(); ++it) lines << QString("%1: %2").arg(fs::useName(fs::Use(it.key()))).arg(it.value());
        if (!names.isEmpty()) lines << names.join(", ") + (names.size() == 4 ? ", ..." : "");
        return lines.join('\n');
    }
    const int t = m_map->trackOf(cell);
    const fs::UsageTrack &tr = m_map->tracks[t];
    const int i = cell - tr.first;
    const fs::UsageCell &c = m_map->cells[cell];
    QStringList lines;
    lines << QString("Cylinder %1, side %2, sector ID %3 (%4 bytes)").arg(tr.cyl).arg(tr.head).arg(tr.ids[i]).arg(tr.sizes[i]);
    QString what = fs::useName(c.use);
    if (c.bad) what = "unreadable" + (c.use != fs::Use::Outside ? " (" + fs::useName(c.use) + ")" : QString());
    if (c.mount >= 0 && m_mounts.size() > 1) what += " - " + m_mounts.value(c.mount);
    lines << what.left(1).toUpper() + what.mid(1);
    if (c.owner >= 0) lines << ownerText(c.owner) + (c.nth >= 0 ? QString(", its sector %1").arg(c.nth + 1) : QString());
    if (c.unit >= 0 && c.mount >= 0) lines << QString("%1 %2").arg(m_map->units.value(c.mount, "sector")).arg(c.unit);
    return lines.join('\n');
}

bool DiscMapGrid::event(QEvent *e) {
    if (e->type() == QEvent::ToolTip) {
        auto *h = static_cast<QHelpEvent *>(e);
        const QString t = describe(cellAt(h->pos()));
        if (t.isEmpty()) QToolTip::hideText(); else QToolTip::showText(h->globalPos(), t, this);
        return true;
    }
    return QWidget::event(e);
}

void DiscMapGrid::mousePressEvent(QMouseEvent *e) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPoint pos = e->position().toPoint();
#else
    const QPoint pos = e->pos();
#endif
    const int cell = cellAt(pos);
    if (cell < 0 || !m_map) return;
    setFocus();
    setCurrent(cell);
    emit cellClicked(cell);
    const int end = qMin(m_map->cells.size(), cell + m_per);
    for (int i = cell; i < end; ++i)
        if (m_map->cells[i].owner >= 0) { emit ownerClicked(m_map->cells[i].owner); return; }
}

// The arrow keys move the sector shown: left and right along the disc, up and down a track.
void DiscMapGrid::keyPressEvent(QKeyEvent *e) {
    if (!m_map || m_rows.isEmpty()) { QWidget::keyPressEvent(e); return; }
    const int shown = (m_map->cells.size() + m_per - 1) / m_per;
    int d = m_current >= 0 ? m_current / m_per : -1;
    const int row = d >= 0 ? rowOf(d) : 0, col = d >= 0 ? d - m_rows[row].first : 0;
    switch (e->key()) {
    case Qt::Key_Left: d = qMax(0, d - 1); break;
    case Qt::Key_Right: d = qMin(shown - 1, d + 1); break;
    case Qt::Key_Up: if (row > 0) d = m_rows[row - 1].first + qMin(col, m_rows[row - 1].count - 1); else d = qMax(d, 0); break;
    case Qt::Key_Down: if (row + 1 < m_rows.size()) d = m_rows[row + 1].first + qMin(col, m_rows[row + 1].count - 1); else d = qMax(d, 0); break;
    case Qt::Key_Home: d = 0; break;
    case Qt::Key_End: d = shown - 1; break;
    default: QWidget::keyPressEvent(e); return;
    }
    setCurrent(d * m_per);
    emit cellClicked(d * m_per);
}

QRect DiscMapGrid::rectOf(int cell) const {
    if (!m_map || cell < 0) return QRect();
    const int d = cell / m_per, r = rowOf(d);
    return r < 0 ? QRect() : cellRect(r, d - m_rows[r].first);
}

// ------------------------------------------------------------------------------------------------ the window

DiscMapWindow::DiscMapWindow(QWidget *parent, const QString &title) : QWidget(parent, Qt::Window) {
    setWindowTitle(title);
    auto *v = new QVBoxLayout(this);
    auto *split = new QSplitter(Qt::Horizontal);
    split->addWidget(makeMapSide());
    split->addWidget(makeSectorSide());
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    split->setChildrenCollapsible(false);
    v->addWidget(split, 1);

    auto *buttons = new QHBoxLayout;
    m_clear = new QPushButton("Clear unused space...");
    auto *close = new QPushButton("Close");
    buttons->addWidget(m_clear);
    buttons->addStretch(1);
    buttons->addWidget(close);
    v->addLayout(buttons);
    connect(m_clear, &QPushButton::clicked, this, &DiscMapWindow::clearRequested);
    connect(close, &QPushButton::clicked, this, &QWidget::close);
    connect(m_grid, &DiscMapGrid::ownerClicked, this, &DiscMapWindow::ownerClicked);
    connect(m_grid, &DiscMapGrid::cellClicked, this, &DiscMapWindow::showCellInView);
    showCell(-1);
    resize(1100, 640);
}

// The left side: the notes, the map, the list of runs (shown when asked for) and the legend.
QWidget *DiscMapWindow::makeMapSide() {
    auto *left = new QWidget;
    auto *v = new QVBoxLayout(left);
    v->setContentsMargins(0, 0, 0, 0);
    m_notes = new QLabel;
    m_notes->setWordWrap(true);
    m_notes->hide();
    v->addWidget(m_notes);
    m_grid = new DiscMapGrid;
    m_scroll = new QScrollArea;
    m_scroll->setWidget(m_grid);
    m_scroll->setWidgetResizable(true);
    makeRunsList();
    m_vsplit = new QSplitter(Qt::Vertical);
    m_vsplit->addWidget(m_scroll);
    m_vsplit->addWidget(m_runsList);
    m_vsplit->setStretchFactor(0, 3);
    m_vsplit->setStretchFactor(1, 2);
    m_vsplit->setChildrenCollapsible(false);
    v->addWidget(m_vsplit, 1);
    m_legend = new QLabel;
    m_legend->setWordWrap(true);
    m_legend->setTextFormat(Qt::RichText);
    v->addWidget(m_legend);
    return left;
}

void DiscMapWindow::makeRunsList() {
    m_runsList = new QTreeWidget;
    m_runsList->setRootIsDecorated(false);
    m_runsList->setUniformRowHeights(true);
    m_runsList->setAllColumnsShowFocus(true);
    m_runsList->setHeaderLabels({"Sectors", "Count", "What", "Numbers", "Owner"});
    m_runsList->header()->setStretchLastSection(true);
    m_runsList->hide();
    connect(m_runsList, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *it) {
        if (!it) return;
        const int r = it->data(0, Qt::UserRole).toInt();
        if (r < 0 || r >= m_runs.size()) return;
        if (m_grid->current() != m_runs[r].first) showCellInView(m_runs[r].first);
    });
}

// The right side: what the chosen sector is, Undelete for a deleted file's, and its bytes.
QWidget *DiscMapWindow::makeSectorSide() {
    auto *right = new QWidget;
    auto *v = new QVBoxLayout(right);
    v->setContentsMargins(0, 0, 0, 0);
    m_info = new QLabel;
    m_info->setWordWrap(true);
    m_info->setTextFormat(Qt::RichText);
    m_info->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_info->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    v->addWidget(m_info);
    m_undelete = new QPushButton("Undelete...");
    m_undelete->setToolTip("Restore this deleted file, if every sector it needs is still free");
    m_undelete->hide();
    auto *row = new QHBoxLayout;
    row->addWidget(m_undelete);
    row->addStretch(1);
    v->addLayout(row);
    connect(m_undelete, &QPushButton::clicked, this, &DiscMapWindow::requestUndelete);
    m_hex = new QPlainTextEdit;
    m_hex->setReadOnly(true);
    m_hex->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_hex->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const QFontMetrics hm(m_hex->font());
    const int hexWidth = hm.horizontalAdvance(QString(74, '0')) + m_hex->verticalScrollBar()->sizeHint().width() + 16;
    m_hex->setMinimumWidth(hexWidth);
    right->setMaximumWidth(hexWidth + 40);
    v->addWidget(m_hex, 1);
    return right;
}

void DiscMapWindow::showCellInView(int cell) {
    showCell(cell);
    const QRect r = m_grid->rectOf(cell);
    if (r.isValid()) m_scroll->ensureVisible(r.center().x(), r.center().y(), r.width(), r.height());
}

void DiscMapWindow::setClearEnabled(bool on) { m_clear->setEnabled(on); }
void DiscMapWindow::setUndeleteEnabled(bool on) { m_undelete->setEnabled(on); }
bool DiscMapWindow::undeleteShown() const { return !m_undelete->isHidden(); }
void DiscMapWindow::requestUndelete() { if (m_undeleteOwner >= 0) emit undeleteRequested(m_undeleteOwner); }

QString DiscMapWindow::detailText() const {
    QTextDocument d;
    d.setHtml(m_info->text());
    return d.toPlainText();
}
QString DiscMapWindow::hexText() const { return m_hex->toPlainText(); }

QString DiscMapWindow::describeCell(int cell) const {
    const int t = m_map.trackOf(cell);
    if (t < 0) return QString();
    const fs::UsageTrack &tr = m_map.tracks[t];
    const int i = cell - tr.first;
    const fs::UsageCell &c = m_map.cells[cell];
    QVector<QPair<QString, QString>> rows;
    rows << qMakePair(QString("Where"), QString("cylinder %1, side %2, sector ID %3").arg(tr.cyl).arg(tr.head).arg(tr.ids[i]));
    rows << qMakePair(QString("Size"), QString("%1 bytes").arg(tr.sizes[i]));
    rows << qMakePair(QString("Place"), QString("sector %1 of %2 on the disc, %3 of %4 on its track")
                                            .arg(cell).arg(m_map.cells.size()).arg(i + 1).arg(tr.ids.size()));
    if (m_map.cells.size() > DiscMapGrid::MaxCells)
        rows << qMakePair(QString(), QString("the first of the %1 sectors its cell stands for")
                                         .arg((m_map.cells.size() + DiscMapGrid::MaxCells - 1) / DiscMapGrid::MaxCells));
    const device::Container *ct = m_disc ? m_disc->container() : nullptr;
    if (!m_map.synthetic && ct && ct->hasPhysical()) {
        if (const device::Sector *s = ct->sector(tr.cyl, tr.head, i)) {
            QStringList rec;
            if (s->c != tr.cyl || s->h != tr.head) rec << QString("its ID field says cylinder %1, head %2").arg(s->c).arg(s->h);
            if (s->crcError) rec << "data error (CRC)";
            if (s->deleted) rec << "deleted-data mark";
            if (s->missing) rec << "no data recorded";
            if (!rec.isEmpty()) rows << qMakePair(QString("Recorded"), rec.join("; "));
        }
    }
    QString what = c.bad ? QString("unreadable") : fs::useName(c.use);
    if (c.mount >= 0 && m_mounts.size() > 1) what += " (" + m_mounts.value(c.mount) + ")";
    rows << qMakePair(QString("Holds"), what);
    if (c.owner >= 0) {
        const fs::UsageOwner &w = m_map.owners[c.owner];
        const fs::Volume *v = m_disc ? m_disc->volume(w.mount) : nullptr;
        const QString name = !w.label.isEmpty() ? w.label : v ? v->displayPath(w.path) : w.path.toString();
        rows << qMakePair(QString(w.deleted ? "Deleted file" : "Owner"), name);
        rows << qMakePair(QString(), QString("its sector %1 of %2").arg(c.nth + 1).arg(m_ownerCells.value(c.owner)));
    }
    if (c.unit >= 0 && c.mount >= 0) {
        const QString unit = m_map.units.value(c.mount, "sector");
        rows << qMakePair(unit.left(1).toUpper() + unit.mid(1), QString::number(c.unit));
    }
    if (c.keep >= 0 && fs::useIsFree(c.use)) {
        QStringList k;
        for (const auto &r : m_map.keeps[c.keep]) k << (r.second - r.first == 1 ? QString::number(r.first) : QString("%1-%2").arg(r.first).arg(r.second - 1));
        rows << qMakePair(QString("Kept"), "bytes " + k.join(", ") + " stay when clearing (the filesystem's)");
    }
    QString html = "<table cellspacing=\"0\" cellpadding=\"1\">";
    for (const auto &r : std::as_const(rows))
        html += QString("<tr><td style=\"padding-right:10px\"><b>%1</b></td><td>%2</td></tr>").arg(r.first.toHtmlEscaped(), r.second.toHtmlEscaped());
    return html + "</table>";
}

void DiscMapWindow::fillRuns() {
    m_runsList->clear();
    const bool strip = m_map.cells.size() > DiscMapGrid::MaxCells;
    m_runs = strip ? m_map.runs() : QVector<fs::UsageRun>();
    if (strip && !m_runsList->isVisibleTo(this)) {
        const int h = qMax(300, m_vsplit->height());
        m_vsplit->setSizes({h * 3 / 5, h * 2 / 5});
    }
    m_runsList->setVisible(strip);
    if (!strip) return;
    QList<QTreeWidgetItem *> rows;
    rows.reserve(m_runs.size());
    for (int r = 0; r < m_runs.size(); ++r) {
        const fs::UsageRun &x = m_runs[r];
        auto *it = new QTreeWidgetItem;
        it->setData(0, Qt::UserRole, r);
        it->setText(0, x.count == 1 ? QString::number(x.first) : QString("%1-%2").arg(x.first).arg(x.first + x.count - 1));
        it->setText(1, QString::number(x.count));
        it->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        QString what = fs::useName(x.use);
        if (x.mount >= 0 && m_mounts.size() > 1) what += " (" + m_mounts.value(x.mount) + ")";
        it->setText(2, what);
        it->setIcon(2, [&] { QPixmap p(10, 10); p.fill(DiscMapGrid::colour(x.use)); return QIcon(p); }());
        if (x.unit >= 0 && x.mount >= 0)
            it->setText(3, m_map.units.value(x.mount, "sector") + " " +
                               (x.lastUnit != x.unit ? QString("%1-%2").arg(x.unit).arg(x.lastUnit) : QString::number(x.unit)));
        if (x.owner >= 0) {
            const fs::UsageOwner &w = m_map.owners[x.owner];
            const fs::Volume *v = m_disc ? m_disc->volume(w.mount) : nullptr;
            it->setText(4, !w.label.isEmpty() ? w.label : v ? v->displayPath(w.path) : w.path.toString());
        }
        rows << it;
    }
    m_runsList->addTopLevelItems(rows);
    for (int c = 0; c < 4; ++c) m_runsList->resizeColumnToContents(c);
}

// The list's row holding a cell, selected without moving the cell shown.
void DiscMapWindow::selectRunOf(int cell) {
    if (m_runs.isEmpty()) return;
    const int r = cell < 0 ? -1 : m_map.runOf(m_runs, cell);
    QTreeWidgetItem *it = r >= 0 ? m_runsList->topLevelItem(r) : nullptr;
    const QSignalBlocker block(m_runsList);
    m_runsList->setCurrentItem(it);
    if (it) m_runsList->scrollToItem(it);
}

void DiscMapWindow::showCell(int cell) {
    m_grid->setCurrent(cell);
    selectRunOf(cell);
    m_undeleteOwner = -1;
    if (cell >= 0 && cell < m_map.cells.size()) {
        const int o = m_map.cells[cell].owner;
        if (o >= 0 && o < m_map.owners.size() && m_map.owners[o].deleted) m_undeleteOwner = o;
    }
    m_undelete->setVisible(m_undeleteOwner >= 0);
    if (cell < 0 || cell >= m_map.cells.size()) {
        m_info->setText(m_map.cells.isEmpty() ? QString() : "Click a sector to see what it holds (the arrow keys move on).");
        m_hex->clear();
        return;
    }
    m_info->setText(describeCell(cell));
    QByteArray b;
    if (m_disc && m_disc->sectorBytes(m_map, cell, &b)) m_hex->setPlainText(hexDump(b));
    else m_hex->setPlainText("(no data: the sector can't be read)");
}

void DiscMapWindow::clear(const QString &why) {
    m_map = fs::UsageMap();
    m_disc = nullptr;
    m_mounts.clear();
    m_ownerCells.clear();
    m_grid->setMap(&m_map, {}, {});
    m_notes->setText(why);
    m_notes->setVisible(!why.isEmpty());
    m_legend->clear();
    fillRuns();
    showCell(-1);
}

void DiscMapWindow::rebuild(const fs::Disc &disc, const QStringList &mountNames) {
    QString err;
    if (!disc.usage(&m_map, &err)) m_map = fs::UsageMap();
    m_disc = &disc;
    m_mounts = mountNames;
    m_ownerCells = QVector<int>(m_map.owners.size(), 0);
    for (const fs::UsageCell &c : std::as_const(m_map.cells)) if (c.owner >= 0) ++m_ownerCells[c.owner];
    QVector<const fs::Volume *> vols;
    for (int i = 0; i < disc.mounts().size(); ++i) vols << disc.volume(i);
    const int current = m_grid->current();
    m_grid->setMap(&m_map, mountNames, vols);
    fillRuns();
    QStringList notes = m_map.notes;
    if (!err.isEmpty()) notes.prepend(err);
    if (m_map.synthetic && !m_map.tracks.isEmpty())
        notes.prepend(QString("The image has no tracks of its own: drawn as tracks of %1 sectors.").arg(m_map.tracks[0].ids.size()));
    if (m_map.cells.size() > DiscMapGrid::MaxCells)
        notes.prepend(QString("%1 sectors: each cell is a run of them.").arg(m_map.cells.size()));
    if (m_map.conflicts) notes << QString("%1 sector(s) are claimed twice (see Check).").arg(m_map.conflicts);
    m_notes->setText(notes.join("\n"));
    m_notes->setVisible(!notes.isEmpty());
    const QVector<fs::UsageMap::Total> tot = m_map.totals();
    QStringList items;
    for (int u = 0; u < tot.size(); ++u) {
        if (!tot[u].sectors) continue;
        const QString c = DiscMapGrid::colour(fs::Use(u)).name();
        const QString glyph = fs::Use(u) == fs::Use::FreeBlank ? QString("color:#a0a0a0\">&#9633;")      // drawn outlined
                                                               : QString("color:%1\">&#9632;").arg(c);    // a glyph, not a background: lines keep their gap
        items << QString("<span style=\"white-space:nowrap\"><span style=\"font-size:x-large; %1</span>&nbsp;%2 %3 (%4)</span>")
                     .arg(glyph, fs::useName(fs::Use(u)).toHtmlEscaped())
                     .arg(tot[u].sectors).arg(sizeText(tot[u].bytes));
    }
    items << QString("<span style=\"white-space:nowrap\"><span style=\"font-size:x-large; color:%1\">&#9632;</span>&nbsp;selected</span>")
                 .arg(QColor(0xff, 0x00, 0x6e).name());
    m_legend->setText(items.join("&nbsp;&nbsp; "));      // each item kept whole; a line breaks only between them
    showCell(current < m_map.cells.size() ? current : -1);
}

// ------------------------------------------------------------------------------------------------ the dialog

UndeleteDialog::UndeleteDialog(QWidget *parent, const fs::Volume *vol, const fs::Deleted &d)
    : QDialog(parent), m_vol(vol), m_d(d) {
    setWindowTitle("Undelete");
    auto *v = new QVBoxLayout(this);
    v->setSizeConstraint(QLayout::SetFixedSize);
    QString what = QString("Restores the deleted file %1 (%2 bytes)").arg(d.text, QString::number(d.size));
    what += d.dir.isRoot() || d.askUser ? QString(".") : QString(" in %1.").arg(vol->displayPath(d.dir));
    what += " Every sector it needs is still free.";
    auto *intro = new QLabel(what);
    intro->setWordWrap(true);
    intro->setMinimumWidth(QFontMetrics(intro->font()).averageCharWidth() * 56);
    v->addWidget(intro);
    auto *form = new QFormLayout;
    if (d.askName) {
        auto *l = new QLabel("The first character of its name was lost when it was deleted: give the whole name.");
        l->setWordWrap(true);
        v->addWidget(l);
    }
    m_name = new QLineEdit(d.name);
    form->addRow("Name:", m_name);
    if (d.askUser) {
        m_user = new QSpinBox;
        m_user->setRange(0, 31);
        m_user->setValue(d.user);
        form->addRow("User number:", m_user);
    }
    v->addLayout(form);
    if (d.askUser) {
        auto *l = new QLabel("CP/M keeps no user number for a deleted file: choose the user area it goes back to.");
        l->setWordWrap(true);
        v->addWidget(l);
    }
    m_why = new QLabel;
    m_why->setWordWrap(true);
    v->addWidget(m_why);
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
    m_ok = bb->addButton("Undelete", QDialogButtonBox::AcceptRole);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_name, &QLineEdit::textChanged, this, &UndeleteDialog::validate);
    if (d.askName) {
        m_name->setFocus();
        m_name->setSelection(int(d.name.indexOf('?')), 1);
    }
    validate();
}

QString UndeleteDialog::name() const { return m_name->text().trimmed(); }

fs::AttrValues UndeleteDialog::attrs() const {
    fs::AttrValues a;
    if (m_user) a["user"] = m_user->value();
    return a;
}

void UndeleteDialog::validate() {
    const QString n = name();
    QString why;
    if (n.contains('?')) why = "Replace the ? with the character the name had.";
    else if (!m_vol->names().valid(n, fs::NodeKind::File, &why)) why = why.isEmpty() ? QString("Not a valid name.") : why;
    m_why->setText(why);
    m_why->setVisible(!why.isEmpty());
    m_ok->setEnabled(why.isEmpty());
}

WipeDialog::WipeDialog(QWidget *parent, fs::Disc *disc, const std::function<bool(int, QString *)> &writable)
    : QDialog(parent), m_disc(disc), m_writable(writable) {
    setWindowTitle("Clear unused space");
    auto *v = new QVBoxLayout(this);
    v->setSizeConstraint(QLayout::SetFixedSize);     // as small as its text: it never needs more
    auto *intro = new QLabel("Fills every free sector of the disc with one byte, so nothing of old or deleted files is "
                             "left in it. The files on the disc are not changed.");
    intro->setWordWrap(true);
    intro->setMinimumWidth(QFontMetrics(intro->font()).averageCharWidth() * 56);
    v->addWidget(intro);
    auto *form = new QFormLayout;
    m_fill = new QLineEdit("E5");
    m_fill->setMaxLength(2);
    m_fill->setValidator(new QRegularExpressionValidator(QRegularExpression("[0-9A-Fa-f]{1,2}"), m_fill));
    m_fill->setMaximumWidth(60);
    form->addRow("Fill with byte (hex):", m_fill);
    m_deleted = new QCheckBox("Erase deleted files' directory entries too");
    m_deleted->setChecked(true);
    form->addRow(QString(), m_deleted);
    v->addLayout(form);
    m_what = new QLabel;
    m_what->setWordWrap(true);
    v->addWidget(m_what);
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
    m_ok = bb->addButton("Clear", QDialogButtonBox::AcceptRole);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_fill, &QLineEdit::editingFinished, this, &WipeDialog::preview);
    connect(m_fill, &QLineEdit::textChanged, this, [this] { m_ok->setEnabled(!m_fill->text().isEmpty()); });
    connect(m_deleted, &QCheckBox::toggled, this, &WipeDialog::preview);
    preview();
}

fs::WipeOptions WipeDialog::options() const {
    fs::WipeOptions o;
    bool ok = false;
    const uint v = m_fill->text().toUInt(&ok, 16);
    o.fill = quint8(ok ? v : 0xE5);
    o.deletedEntries = m_deleted->isChecked();
    return o;
}

void WipeDialog::preview() {
    fs::WipeResult r;
    QString err;
    const fs::WipeOptions o = options();
    if (!m_disc->wipe(o, &r, &err, true, m_writable)) {
        m_what->setText("Nothing can be cleared: " + err);
        m_ok->setEnabled(false);
        return;
    }
    QStringList lines;
    if (!r.sectors && !r.entries) lines << "Nothing to change: the free space is already clear.";
    else {
        lines << QString("%1 sector(s) will be filled with %2.").arg(r.sectors).arg(QString("%1").arg(o.fill, 2, 16, QChar('0')).toUpper());
        if (o.deletedEntries) lines << QString("%1 deleted entr%2 will be erased.").arg(r.entries).arg(r.entries == 1 ? "y" : "ies");
        if (r.entries) lines << "Deleted files can't be undeleted afterwards.";
        lines << "The change is made when you save the disc.";
    }
    for (const QString &s : std::as_const(r.skipped)) lines << "Left alone: " + s;
    m_what->setText(lines.join("\n"));
    m_ok->setEnabled(r.sectors || r.entries);
}

} // namespace ui
} // namespace dw
