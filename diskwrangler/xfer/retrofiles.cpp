/*
 * Retro-files - part of DiskWranglerCore, used by Acorn Disk Wrangler and CP/M Disk Wrangler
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
#include "retrofiles.h"
#include "hostname.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QUrl>
#include <map>
#include <memory>
#include <vector>

#include <diskwrangler/device/hostfile.h>

namespace dw {
namespace xfer {

const char *const RetroFilesMime = "application/x-retro-files+json";

// ------------------------------------------------------------------------------ writing to the host

QString UsedNames::unique(const QString &name, bool keepExtension) {
    return uniqueAt(name, keepExtension ? name.lastIndexOf('.') : -1);
}

QString UsedNames::uniqueAt(const QString &name, int at) {
    QString n = name;
    for (int k = 2; has(n); ++k)
        n = at > 0 && at < name.size() ? name.left(at) + "_" + QString::number(k) + name.mid(at) : name + "_" + QString::number(k);
    add(n);
    return n;
}

QString HostPolicy::hostName(const TransferItem &it) const {
    return hostSafeName(it.hostName.isEmpty() ? it.name : it.hostName);
}

int HostPolicy::uniqueAt(const TransferItem &it, const QString &host) const {
    return keepExtension(it) && !it.isDir ? host.lastIndexOf('.') : -1;
}

bool HostPolicy::planNames(const QVector<TransferItem> &, const QString &, QVector<QString> *) const { return false; }

void HostPolicy::afterFile(const TransferItem &, const QString &, const QString &, const QString &, UsedNames &,
                           QStringList *, QStringList *) const {}

static QString under(const QString &relDir, const QString &name) {
    return relDir.isEmpty() ? name : relDir + "/" + name;
}

HostPlan::HostPlan(const QVector<TransferItem> &items, const QString &hostDir, const HostPolicy &policy)
    : m_items(items), m_dir(hostDir), m_policy(policy) {
    QVector<QString> planned;
    const bool havePlan = policy.planNames(m_items, hostDir, &planned) && planned.size() == m_items.size();
    m_nodes.reserve(m_items.size());
    for (int i = 0; i < m_items.size(); ++i)
        m_nodes.append(planOne(m_items[i], policy.topFolder(m_items[i]), havePlan ? &planned[i] : nullptr));
}

HostPlan::Node HostPlan::planOne(const TransferItem &x, const QString &relDir, const QString *planned) {
    UsedNames &used = m_used[relDir];
    Node n;
    n.item = &x;
    if (planned) {
        n.host = *planned;
    } else {
        const QString wanted = m_policy.hostName(x);
        n.host = used.uniqueAt(wanted, m_policy.uniqueAt(x, wanted));
    }
    if (x.isDir) {
        for (const TransferItem &k : x.kids) n.kids.append(planOne(k, under(relDir, n.host), nullptr));
        return n;
    }
    const QString sidecar = m_policy.sidecarName(x, n.host);
    if (!sidecar.isEmpty()) n.sidecar = used.unique(sidecar, false);
    return n;
}

QString HostPlan::absolute(const QString &relDir, const QString &name) const {
    return m_dir + "/" + under(relDir, name);
}

QStringList HostPlan::overwritten() const {
    QStringList out;
    for (const Node &n : m_nodes) addOverwritten(n, m_policy.topFolder(*n.item), &out);
    return out;
}

void HostPlan::addOverwritten(const Node &n, const QString &relDir, QStringList *out) const {
    for (const Node &k : n.kids) addOverwritten(k, under(relDir, n.host), out);
    if (n.item->isDir) return;
    for (const QString &name : {n.host, n.sidecar}) {
        if (name.isEmpty()) continue;
        const QString path = absolute(relDir, name);
        if (hostNameTaken(path) && !QFileInfo(path).isDir()) out->append(under(relDir, name));
    }
}

void HostPlan::write(QStringList *topLevel, QJsonArray *jsonItems, QStringList *errors) {
    QDir().mkpath(m_dir);
    QSet<QString> folders;
    for (const Node &n : std::as_const(m_nodes)) {
        const QString folder = m_policy.topFolder(*n.item);
        if (!folder.isEmpty() && !folders.contains(folder)) {
            folders.insert(folder);
            if (!makeTopFolder(folder, {topLevel, jsonItems, errors})) continue;
        }
        writeOne(n, folder, {folder.isEmpty() ? topLevel : nullptr, jsonItems, errors});
    }
}

bool HostPlan::makeTopFolder(const QString &folder, const Out &out) const {
    if (!QDir().mkpath(m_dir + "/" + folder)) {
        out.errors->append("cannot create folder " + folder);
        return false;
    }
    QJsonObject d;
    d["path"] = folder;
    d["type"] = "directory";
    d["name"] = folder;
    out.json->append(d);
    if (out.topLevel) out.topLevel->append(folder);
    return true;
}

// What the document says of an item written at rel.
static QJsonObject described(const TransferItem &x, const QString &rel, const HostPolicy &policy) {
    QJsonObject j;
    j["path"] = rel;
    j["type"] = x.isDir ? "directory" : "file";
    j["name"] = policy.listedName(x);
    if (!x.attrs.isEmpty()) {
        QJsonObject attrs;
        for (auto a = x.attrs.begin(); a != x.attrs.end(); ++a) attrs[a.key()] = a.value();
        j["attributes"] = attrs;
    }
    if (x.when.isValid()) j["modified"] = x.when.toString("yyyy-MM-ddTHH:mm:ss");
    return j;
}

void HostPlan::writeOne(const Node &n, const QString &relDir, const Out &out) {
    const TransferItem &x = *n.item;
    const QString rel = under(relDir, n.host);
    if (!x.isDir) {
        if (!writeFile(n, relDir, out)) return;
        if (!n.sidecar.isEmpty()) writeSidecar(n, relDir, out);
        const QString absDir = relDir.isEmpty() ? m_dir : m_dir + "/" + relDir;
        m_policy.afterFile(x, absDir, relDir, n.host, m_used[relDir], out.topLevel, out.errors);
        return;
    }
    const QString abs = absolute(relDir, n.host);
    if (!QDir().mkpath(abs)) {
        out.errors->append(QString("%1: cannot create folder %2").arg(m_policy.errorLabel(x), abs));
        return;
    }
    out.json->append(described(x, rel, m_policy));
    if (out.topLevel) out.topLevel->append(rel);
    for (const Node &k : n.kids) writeOne(k, rel, {nullptr, out.json, out.errors});
}

bool HostPlan::writeFile(const Node &n, const QString &relDir, const Out &out) const {
    const TransferItem &x = *n.item;
    const QString abs = absolute(relDir, n.host), rel = under(relDir, n.host);
    const QByteArray data = m_policy.content(x);
    clearBrokenLink(abs);
    const bool fresh = !QFileInfo::exists(abs);
    QFile f(abs);
    const bool opened = f.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (!opened || !writeAll(f, data)) {
        out.errors->append(QString("%1: %2").arg(m_policy.errorLabel(x), f.errorString()));
        f.close();
        if (opened && fresh) QFile::remove(abs);  // part of a file is no use
        return false;
    }
    f.close();
    if (x.when.isValid()) {                       // the file's date, as the disc records it
        QFile t(abs);
        if (t.open(QIODevice::Append)) t.setFileTime(x.when, QFileDevice::FileModificationTime);
    }
    QJsonObject j = described(x, rel, m_policy);
    j["size"] = double(data.size());
    out.json->append(j);
    if (out.topLevel) out.topLevel->append(rel);
    return true;
}

void HostPlan::writeSidecar(const Node &n, const QString &relDir, const Out &out) const {
    const QString abs = absolute(relDir, n.sidecar);
    clearBrokenLink(abs);
    QFile f(abs);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || !writeAll(f, m_policy.sidecar(*n.item)))
        out.errors->append(QString("%1: %2").arg(n.sidecar, f.errorString()));
    else if (out.topLevel)
        out.topLevel->append(under(relDir, n.sidecar));
}

void writeHost(const QVector<TransferItem> &items, const QString &hostDir, const HostPolicy &policy,
               QStringList *topLevel, QJsonArray *jsonItems, QStringList *errors) {
    QDir().mkpath(hostDir);                       // planNames may try it
    HostPlan(items, hostDir, policy).write(topLevel, jsonItems, errors);
}

QByteArray makeJson(const QJsonArray &items, const QString &hostDir, const QString &imageName, const QString &filesystem,
                    const QString &generator) {
    QJsonObject src;
    src["filesystem"] = filesystem;
    if (!imageName.isEmpty()) src["image"] = imageName;
    QJsonObject o;
    o["format"] = "retro-files";
    o["version"] = 1;
    o["generator"] = generator;
    o["source"] = src;
    o["base"] = QUrl::fromLocalFile(hostDir).toString();
    o["items"] = items;
    return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

// ------------------------------------------------------------------------------ reading a drop

namespace {

// A dropped list, checked: whose files (the filesystem), the folder they are in, and the items.
struct DropList {
    QString fs, base, canonicalBase;
    QJsonArray items;
};

bool openList(const QByteArray &json, DropList *l, QString *err) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (!doc.isObject()) { *err = "the dropped file list is not valid JSON: " + pe.errorString(); return false; }
    const QJsonObject o = doc.object();
    if (o["format"].toString() != "retro-files") { *err = "the dropped data is not a retro-files list"; return false; }
    const int version = o["version"].toInt();
    if (version != 1) { *err = QString("retro-files version %1 is not supported").arg(version); return false; }
    l->fs = o["source"].toObject().value("filesystem").toString();
    l->base = QUrl(o["base"].toString()).toLocalFile();
    if (l->base.isEmpty() || !QFileInfo(l->base).isDir()) {
        *err = "the dropped files' folder is missing";
        return false;
    }
    l->canonicalBase = QFileInfo(l->base).canonicalFilePath();
    l->items = o["items"].toArray();
    return true;
}

// The item, with its file's contents. Its path must stay inside the drop folder, links followed.
bool readItem(const DropList &l, const QJsonObject &it, const QString &path, TransferItem *x, QString *err) {
    const QStringList parts = path.split('/');
    if (path.isEmpty() || path.startsWith('/') || parts.contains("..") || parts.contains(".") || parts.contains("")) {
        *err = QString("'%1': not a path inside the drop folder").arg(path);
        return false;
    }
    x->isDir = it["type"].toString() == "directory";
    x->name = it["name"].toString().isEmpty() ? parts.last() : it["name"].toString();
    x->sourceFs = l.fs;
    x->when = QDateTime::fromString(it["modified"].toString(), "yyyy-MM-ddTHH:mm:ss");
    const QJsonObject attrs = it["attributes"].toObject();
    for (auto a = attrs.begin(); a != attrs.end(); ++a) x->attrs[a.key()] = a.value().toObject();
    const QString abs = QDir(l.base).filePath(path);
    const QString canon = QFileInfo(abs).canonicalFilePath();
    if (canon.isEmpty() || !canon.startsWith(l.canonicalBase + "/")) {
        *err = QString("'%1': the dropped file is missing or outside the drop folder").arg(path);
        return false;
    }
    if (x->isDir) return true;
    QFile f(abs);
    if (!f.open(QIODevice::ReadOnly)) { *err = QString("%1: %2").arg(path, f.errorString()); return false; }
    x->data = f.readAll();
    if (it.contains("size") && qint64(it["size"].toDouble()) != x->data.size()) {
        *err = QString("'%1': the file is not the size the list says").arg(path);
        return false;
    }
    return true;
}

// The items put in their folders, by path; one whose folder isn't listed (before it) is at the top.
class ItemTree {
public:
    void add(const QString &path, const TransferItem &x) {
        const int idx = int(m_nodes.size());
        m_nodes.push_back({x, {}});
        const QString parent = path.contains('/') ? path.left(path.lastIndexOf('/')) : QString();
        const auto p = m_byPath.find(parent);
        if (!parent.isEmpty() && p != m_byPath.end() && node(p->second).x.isDir) node(p->second).kids.push_back(idx);
        else m_roots.push_back(idx);
        m_byPath[path] = idx;
    }
    void build(QVector<TransferItem> *out) const {
        for (int r : m_roots) out->append(built(r));
    }

private:
    struct Node { TransferItem x; std::vector<int> kids; };
    Node &node(int i) { return m_nodes[size_t(i)]; }
    TransferItem built(int i) const {
        TransferItem x = m_nodes[size_t(i)].x;
        for (int k : m_nodes[size_t(i)].kids) x.kids.append(built(k));
        return x;
    }
    std::vector<Node> m_nodes;
    std::vector<int> m_roots;
    std::map<QString, int> m_byPath;
};

} // namespace

bool readJson(const QByteArray &json, QVector<TransferItem> *out, QString *err) {
    out->clear();
    DropList list;
    if (!openList(json, &list, err)) return false;
    ItemTree tree;
    for (const QJsonValue &v : std::as_const(list.items)) {
        const QJsonObject it = v.toObject();
        const QString path = it["path"].toString();
        TransferItem x;
        if (!readItem(list, it, path, &x, err)) return false;
        tree.add(path, x);
    }
    tree.build(out);
    if (out->isEmpty()) { *err = "the dropped list has no files"; return false; }
    return true;
}

// ------------------------------------------------------------------------------ temporary folders

static std::vector<std::unique_ptr<QTemporaryDir>> &dragDirs() {
    static std::vector<std::unique_ptr<QTemporaryDir>> dirs;    // removed when the program exits
    return dirs;
}

QString newDragDir(const QString &prefix, QString *err) {
    std::unique_ptr<QTemporaryDir> d(new QTemporaryDir(prefix + "XXXXXX"));
    if (!d->isValid()) { *err = "cannot create a temporary folder: " + d->errorString(); return QString(); }
    QString p = d->path();
    dragDirs().push_back(std::move(d));
    return p;
}

int cleanStale(const QString &prefix, qint64 maxAgeSecs) {
    int n = 0;
    QFileInfo pre(prefix);
    QDir tmp(pre.absolutePath());
    const auto dirs = tmp.entryInfoList({pre.fileName() + "*"}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : dirs) {
        if (fi.lastModified().secsTo(QDateTime::currentDateTime()) < maxAgeSecs) continue;
        if (QDir(fi.absoluteFilePath()).removeRecursively()) ++n;
    }
    return n;
}

QString dragDirPrefix(const QString &programId) { return QDir::temp().filePath(programId + "-drag-"); }

} // namespace xfer
} // namespace dw
