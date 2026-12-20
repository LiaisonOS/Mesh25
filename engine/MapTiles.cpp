//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Shared LiaisonOS online-tile cache reader for Mesh25 (see
//           MapTiles.h).
//

#include "MapTiles.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QtGlobal>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>
#include <algorithm>
#include <cmath>

static const char *kLegacyCacheDir = "/YAAC/mapcache";

QString MapTiles::cacheDir()
{
    return QDir::homePath() + "/.local/share/liaisonos/mapcache";
}

MapTiles::MapTiles()
{
    migrateLegacy();
    discoverCaches();
}

// One-time move of the legacy ~/YAAC/mapcache into the shared LiaisonOS
// location, with a symlink left at the old path so an un-updated YAAC (or
// anything else holding the old path) keeps reading AND writing the same
// files. Idempotent: a legacy path that is already a symlink is done.
void MapTiles::migrateLegacy()
{
    const QString oldDir = QDir::homePath() + kLegacyCacheDir;
    const QString newDir = cacheDir();
    QFileInfo oldInfo(oldDir);
    if (!oldInfo.exists() || oldInfo.isSymLink()) return;
    QDir().mkpath(newDir);
    // Move every cache db that does not already exist at the new home (never
    // overwrite: if both exist, the new one is the live one, the old copy is
    // left for the operator).
    bool allMoved = true;
    const QStringList dbs = QDir(oldDir).entryList({"*.db"}, QDir::Files);
    for (const QString &fn : dbs) {
        if (QFileInfo::exists(newDir + "/" + fn)) { allMoved = false; continue; }
        if (!QFile::rename(oldDir + "/" + fn, newDir + "/" + fn)) allMoved = false;
    }
    // Replace the emptied legacy dir with a symlink to the shared location.
    if (allMoved && QDir(oldDir).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot).isEmpty()) {
        if (QDir().rmdir(oldDir))
            QFile::link(newDir, oldDir);
    }
}

void MapTiles::discoverCaches()
{
    const QString home = QDir::homePath();
    QString dir = cacheDir();
    QDir().mkpath(dir);
    QHash<QString, CacheSource> byFile;

    // Provider definitions: the LiaisonOS config first, else the legacy YAAC
    // one (it holds the operator's API keys until YAAC writes the new path).
    for (const QString &cfg : { home + "/.config/liaisonos/tile-sources.json",
                                home + "/.YAAC/tile-sources.json" }) {
        QFile f(cfg);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        for (const QJsonValue &v : root.value("sources").toArray()) {
            const QJsonObject o = v.toObject();
            CacheSource s;
            s.enabled     = o.value("enabled").toBool(true);
            s.name        = o.value("name").toString();
            s.urlTemplate = o.value("urlTemplate").toString();
            s.apiKey      = o.value("apiKey").toString();
            s.attribution = o.value("attribution").toString();
            s.minZ        = o.value("minZoom").toInt(1);
            s.maxZ        = o.value("maxZoom").toInt(19);
            QString cf    = o.value("cacheFile").toString();
            if (s.name.isEmpty() || cf.isEmpty()) continue;
            // Config may carry an absolute legacy path: keep only the file
            // name — every cache lives in the shared directory now (the
            // legacy dir is a symlink to it anyway).
            s.file = dir + "/" + QFileInfo(cf).fileName();
            if (!byFile.contains(s.file)) byFile.insert(s.file, s);
        }
        break;    // first readable config wins
    }

    // Built-in providers, the SAME defaults as the LiaisonSAR plugin, so a
    // machine with no config at all can still fetch. A config entry with the
    // same cache file wins (it may carry an API key).
    struct Def { const char *name, *url, *db, *attrib; int minZ, maxZ; };
    static const Def kDefaults[] = {
        { "OpenStreetMap",    "https://tile.openstreetmap.org/{z}/{x}/{y}.png",
          "OpenStreetMap.db",   "© OpenStreetMap contributors",     1, 19 },
        { "Tracestrack",      "https://tile.tracestrack.com/topo_fr/{z}/{x}/{y}.png?key={api_key}",
          "TracesTrack.db",     "© Tracestrack / OSM contributors", 1, 19 },
        { "Thunderforest",    "https://tile.thunderforest.com/outdoors/{z}/{x}/{y}.png?apikey={api_key}",
          "Thunderforest.db",   "© Thunderforest / OSM contributors", 1, 22 },
        { "OpenTopoMap",      "https://tile.opentopomap.org/{z}/{x}/{y}.png",
          "OpenTopoMap.db",     "© OpenTopoMap / OSM contributors", 1, 17 },
        { "Google Map",       "https://mt0.google.com/vt/lyrs=m&x={x}&y={y}&z={z}",
          "GoogleMap.db",       "© Google",                         1, 21 },
        { "Google Satellite", "https://mt0.google.com/vt/lyrs=s&x={x}&y={y}&z={z}",
          "GoogleSatellite.db", "© Google",                         1, 21 },
    };
    for (const Def &d : kDefaults) {
        const QString path = dir + "/" + QString::fromLatin1(d.db);
        if (byFile.contains(path)) continue;
        CacheSource s;
        s.name        = QString::fromLatin1(d.name);
        s.urlTemplate = QString::fromLatin1(d.url);
        s.attribution = QString::fromUtf8(d.attrib);
        s.minZ        = d.minZ;
        s.maxZ        = d.maxZ;
        s.file        = path;
        byFile.insert(path, s);
    }

    // Cache files on disk nothing mentions (e.g. copied from another machine).
    for (const QString &fn : QDir(dir).entryList({"*.db"}, QDir::Files)) {
        const QString path = dir + "/" + fn;
        if (byFile.contains(path)) continue;
        CacheSource s;
        s.name = QFileInfo(fn).completeBaseName();
        s.file = path;
        byFile.insert(path, s);
    }

    for (const CacheSource &s : byFile)
        if (QFileInfo::exists(s.file) || !s.urlTemplate.isEmpty()) m_cache.append(s);
    std::sort(m_cache.begin(), m_cache.end(),
              [](const CacheSource &a, const CacheSource &b) { return a.name < b.name; });
}

bool MapTiles::isCacheSource(const QString &file) const
{
    for (const CacheSource &s : m_cache)
        if (s.file == file) return true;
    return false;
}

QString MapTiles::attributionFor(const QString &file) const
{
    for (const CacheSource &s : m_cache)
        if (s.file == file) return s.attribution;
    return QString();
}

QString MapTiles::labelFor(const QString &file) const
{
    for (const CacheSource &s : m_cache)
        if (s.file == file) return s.name + " (shared cache)";
    return QFileInfo(file).fileName();
}

void MapTiles::reload()
{
    m_cache.clear();
    m_cacheTs.clear();
    discoverCaches();
}

// One shared config for every LiaisonOS app (the YAAC plugin reads and writes
// the same file). Unknown top-level keys of an existing config (defaultSource,
// fallbackSource...) are carried over untouched.
bool MapTiles::saveSources(const QList<CacheSource> &sources)
{
    const QString home = QDir::homePath();
    const QString path = home + "/.config/liaisonos/tile-sources.json";
    QJsonObject root;
    for (const QString &cfg : { path, home + "/.YAAC/tile-sources.json" }) {
        QFile f(cfg);
        if (!f.open(QIODevice::ReadOnly)) continue;
        root = QJsonDocument::fromJson(f.readAll()).object();
        break;
    }
    root.insert("cacheDirectory", cacheDir());
    QJsonArray arr;
    for (const CacheSource &s : sources) {
        QJsonObject o;
        o.insert("name",        s.name);
        o.insert("urlTemplate", s.urlTemplate);
        o.insert("cacheFile",   QFileInfo(s.file).fileName());
        o.insert("apiKey",      s.apiKey);
        o.insert("attribution", s.attribution);
        o.insert("minZoom",     s.minZ);
        o.insert("maxZoom",     s.maxZ);
        o.insert("enabled",     s.enabled);
        arr.append(o);
    }
    root.insert("sources", arr);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    out.close();
    reload();
    return true;
}

QString MapTiles::defaultFile() const
{
    // Predictable default: OpenStreetMap, always — unless the operator pinned
    // another provider (the caller checks the pin before asking us).
    QString first;
    for (const CacheSource &s : m_cache) {
        if (!s.enabled) continue;
        if (s.name == "OpenStreetMap") return s.file;
        if (first.isEmpty()) first = s.file;
    }
    return first;
}

int MapTiles::tileSize(const QString &file) const
{
    if (!isCacheSource(file)) return 0;
    auto it = m_cacheTs.constFind(file);
    if (it != m_cacheTs.constEnd()) return it.value();
    int size = 256;                               // the web-tile standard
    const QString conn = openConn(file);
    if (!conn.isEmpty()) {
        QSqlQuery q(QSqlDatabase::database(conn));
        if (q.exec("SELECT data FROM tiles LIMIT 1") && q.next()) {
            QImage img;
            if (img.loadFromData(q.value(0).toByteArray()) && img.width() > 0)
                size = img.width();
        }
    }
    m_cacheTs.insert(file, size);
    return size;
}

bool MapTiles::wipeCache(const QString &file, QString *err)
{
    const QString conn = openConn(file);
    if (conn.isEmpty()) {
        if (err) *err = "cannot open " + file;
        return false;
    }
    QSqlQuery q(QSqlDatabase::database(conn));
    if (!q.exec("DELETE FROM tiles")) {
        if (err) *err = q.lastError().text();
        return false;
    }
    q.exec("VACUUM");    // give the freed space back to the filesystem
    return true;
}

bool MapTiles::recreateCache(const QString &file, QString *err)
{
    // Close every connection THIS process holds on the file: our reader and
    // the fetcher's writer (same naming scheme as TileFetcher::openStore —
    // keep them in step).
    const QString hash = QString::number(qHash(file), 16);
    for (const QString &n : { "mapcache_" + hash, "tilefetch_" + hash })
        if (QSqlDatabase::contains(n)) {
            QSqlDatabase::database(n).close();
            QSqlDatabase::removeDatabase(n);
        }
    m_conn.remove(file);
    m_cacheTs.remove(file);
    const QString broken = file + ".broken-"
        + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    if (QFileInfo::exists(file) && !QFile::rename(file, broken)) {
        if (err) *err = "cannot move the broken file aside (permissions?): " + file;
        return false;
    }
    // Leftover journals belong to the broken db, not the fresh one.
    QFile::rename(file + "-wal", broken + "-wal");
    QFile::rename(file + "-journal", broken + "-journal");
    return true;
}

QString MapTiles::openConn(const QString &file) const
{
    auto it = m_conn.constFind(file);
    if (it != m_conn.constEnd()) return it.value();
    const QString name = "mapcache_" + QString::number(qHash(file), 16);
    if (!QSqlDatabase::contains(name)) {
        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(file);
        // NOT read-only: a cache that ended up in WAL journal mode is
        // unreadable to a read-only connection — the tiles pile up invisibly
        // in the -wal file while the map shows nothing (GoogleMap.db,
        // 2026-12-03). A normal connection reads WAL fine.
        if (!db.open()) return QString();
        QSqlQuery(db).exec("PRAGMA busy_timeout = 3000");
    } else {
        // A cache db that did not exist on the first try can appear later
        // (the fetcher creates it): re-open instead of staying dead.
        QSqlDatabase db = QSqlDatabase::database(name);
        if (!db.isOpen() && !db.open()) return QString();
    }
    m_conn.insert(file, name);
    return name;
}

double MapTiles::lonToTileX(double lon, int z)
{
    return (lon + 180.0) / 360.0 * std::pow(2.0, z);
}

double MapTiles::latToTileY(double lat, int z)
{
    const double r = lat * M_PI / 180.0;
    return (1.0 - std::asinh(std::tan(r)) / M_PI) / 2.0 * std::pow(2.0, z);
}

double MapTiles::tileXToLon(double x, int z)
{
    return x / std::pow(2.0, z) * 360.0 - 180.0;
}

double MapTiles::tileYToLat(double y, int z)
{
    const double n = M_PI - 2.0 * M_PI * y / std::pow(2.0, z);
    return 180.0 / M_PI * std::atan(std::sinh(n));
}

bool MapTiles::zoomRange(const QString &file, int &minZ, int &maxZ) const
{
    for (const CacheSource &s : m_cache)
        if (s.file == file) { minZ = s.minZ; maxZ = s.maxZ; return true; }
    return false;
}

QList<int> MapTiles::cachedZooms(const QString &file) const
{
    QList<int> out;
    const QString conn = openConn(file);
    if (conn.isEmpty()) return out;
    QSqlQuery q(QSqlDatabase::database(conn));
    if (q.exec("SELECT DISTINCT z FROM tiles ORDER BY z"))
        while (q.next()) out << q.value(0).toInt();
    return out;
}

QImage MapTiles::tile(const QString &file, int z, int x, int y) const
{
    const QString conn = openConn(file);
    if (conn.isEmpty()) return QImage();
    QSqlQuery q(QSqlDatabase::database(conn));
    q.prepare("SELECT data FROM tiles WHERE z=? AND x=? AND y=?");
    q.addBindValue(z);
    q.addBindValue(x);
    q.addBindValue(y);
    if (!q.exec() || !q.next()) return QImage();
    QImage img;
    img.loadFromData(q.value(0).toByteArray());
    return img;
}

bool MapTiles::hasTile(const QString &file, int z, int x, int y) const
{
    // Cheap existence check (no blob decode) — used by the area pre-fetch to
    // skip tiles the shared cache already holds.
    const QString conn = openConn(file);
    if (conn.isEmpty()) return false;
    QSqlQuery q(QSqlDatabase::database(conn));
    q.prepare("SELECT 1 FROM tiles WHERE z=? AND x=? AND y=? LIMIT 1");
    q.addBindValue(z);
    q.addBindValue(x);
    q.addBindValue(y);
    return q.exec() && q.next();
}
