/*
 * Discs and transactions - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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
#include "disc.h"

#include <algorithm>

namespace dw {
namespace fs {

bool Disc::reloadAll(QString *err) {
    bool ok = true;
    for (const Mount &m : std::as_const(m_mounts)) {
        QString e;
        if (m.vol && !m.vol->reload(&e)) {
            if (ok && err) *err = m.label + ": " + e;
            ok = false;
        }
    }
    return ok;
}

QString Disc::sameSidesWarning() const {
    const auto hasFiles = [](const Mount &m) {
        QVector<Entry> entries;
        QString err;
        return m.vol && m.vol->list(Path(), &entries, &err) && !entries.isEmpty();
    };
    if (!m_c || std::none_of(m_mounts.cbegin(), m_mounts.cend(), hasFiles) || !m_c->sidesAreTheSame()) return QString();
    return "both sides hold the same data: side 1 may not have been read when the image was made";
}

bool Disc::transact(const std::function<bool(QString *)> &f, QString *err) {
    if (!m_s) { *err = "no disc"; return false; }
    const std::shared_ptr<const void> before = m_s->stagedState();
    QString e;
    if (f(&e)) return true;
    m_s->restoreStaged(before);
    QString re;
    if (!reloadAll(&re)) e += " (and reading the disc again failed: " + re + ")";
    *err = e;
    return false;
}

Report Disc::validateAll(QVector<Report> *perMount) const {
    Report r = validate(false, perMount);
    const QString sides = sameSidesWarning();
    if (!sides.isEmpty()) r.info << sides;
    return r;
}

Report Disc::validateTouched(QVector<Report> *perMount) const { return validate(true, perMount); }

Report Disc::validate(bool touchedOnly, QVector<Report> *perMount) const {
    Report r;
    if (perMount) perMount->clear();
    for (const Mount &m : m_mounts) {
        const bool touched = m.touched ? m.touched() : dirty();
        if (!m.vol || (touchedOnly && !touched)) { if (perMount) perMount->append(Report()); continue; }
        const Report v = m.vol->check();
        if (perMount) perMount->append(v);
        const QString p = m_mounts.size() > 1 ? m.label + ": " : QString();
        for (const QString &s : v.errors) r.errors << p + s;
        for (const QString &s : v.warnings) r.warnings << p + s;
        for (const QString &s : v.info) r.info << p + s;
    }
    return r;
}

bool Disc::commit(device::Container::SaveOptions o, QString *err) {
    if (!m_c) { *err = "no disc"; return false; }
    const std::function<bool(QString *)> also = o.validate;
    o.validate = [this, also](QString *e) {
        const Report r = validateAll();
        if (!r.ok()) { *e = "The disc failed its check, so NOTHING was written.\n\n" + r.errors.join("\n"); return false; }
        return !also || also(e);
    };
    const bool ok = m_c->commit(o, err);
    QString re;
    if (!reloadAll(&re) && ok) { *err = "saved, but reading the disc again failed: " + re; return false; }
    return ok;
}

bool Disc::commitWith(const std::function<bool(QString *)> &save, QString *err) {
    if (!m_s) { *err = "no disc"; return false; }
    const Report r = validateAll();
    if (!r.ok()) { *err = "The disc failed its check, so NOTHING was written.\n\n" + r.errors.join("\n"); return false; }
    const bool ok = save(err);
    QString re;
    if (!reloadAll(&re) && ok) { *err = "saved, but reading the disc again failed: " + re; return false; }
    return ok;
}

void Disc::revert() {
    if (!m_s) return;
    m_s->discardPending();
    reloadAll(nullptr);
}

} // namespace fs
} // namespace dw
