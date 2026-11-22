//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Offline .mbtiles reader for Mesh25 (see MapTiles.h).
//

#include "MapTiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSet>
#include <QtGlobal>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QVariant>
#include <cmath>

static const char *kTileDirs[] = {
    // runtime (installed node) first, then dev-box locations
    "/.local/share/emcomm-tools/mbtileserver/tilesets",
    "/mbtiles",
    "/emcomm-tools/mbtiles",
};

MapTiles::MapTiles()
{
    const QString home = QDir::homePath();
    QStringList dirs;

    // MESH25_TILES overrides discovery entirely (same convention as
    // MESH25_KISS for the TNC): point it at one directory of .mbtiles.
    // Set it to a directory with no tilesets to exercise the "no maps"
    // path without touching the installed ones.
    const QString env = qEnvironmentVariable("MESH25_TILES");
    if (!env.isEmpty()) {
        dirs << env;
    } else {
        for (const char *d : kTileDirs) dirs << home + d;
        dirs << "/opt/emcomm-tools/mbtiles" << "/usr/share/emcomm-tools/mbtiles";
    }

    // Entries here are frequently SYMLINKS — et-firstboot / et-tile-downloader
    // seed them per-file from /etc/skel (ISO-baked) or from a USB tilesets dir.
    // A dangling link (USB pulled, skel file gone) still shows up in entryList,
    // so "directory contains *.mbtiles" is NOT proof of a usable tileset: take
    // the first directory that yields at least one tileset we can actually
    // open, otherwise a dir full of broken links masks good tiles further down.
    for (const QString &d : dirs) {
        if (!QDir(d).exists()) continue;
        const QStringList files = QDir(d).entryList({"*.mbtiles"}, QDir::Files);
        if (files.isEmpty()) continue;
        for (const QString &fn : files) {
            const QString path = d + "/" + fn;
            if (!QFileInfo::exists(path)) continue;      // dangling symlink
            const QString conn = openConn(path);
            if (conn.isEmpty()) continue;
            QSqlDatabase db = QSqlDatabase::database(conn);
            TileSet ts; ts.file = path;
            QSqlQuery q(db);
            if (q.exec("SELECT name,value FROM metadata")) {
                QHash<QString, QString> md;
                while (q.next()) md.insert(q.value(0).toString(), q.value(1).toString());
                ts.minZ = md.value("minzoom", "0").toInt();
                ts.maxZ = md.value("maxzoom", "10").toInt();
                const QStringList b = md.value("bounds").split(',');   // minLon,minLat,maxLon,maxLat
                if (b.size() == 4) {
                    ts.minLon = b[0].toDouble(); ts.minLat = b[1].toDouble();
                    ts.maxLon = b[2].toDouble(); ts.maxLat = b[3].toDouble();
                }
            }
            m_sets.append(ts);
        }
        if (!m_sets.isEmpty()) { m_dir = d; return; }    // usable tiles found here
    }
}

// Where et-firstboot and et-tile-downloader install tilesets (TILESET_DIR in
// both). Entries may be symlinks into /etc/skel or a USB tilesets dir.
QString MapTiles::canonicalDir()
{
    // Honour the override so the Tiles dialog names the directory actually
    // in use, not a path we are not reading.
    const QString env = qEnvironmentVariable("MESH25_TILES");
    if (!env.isEmpty()) return env;
    return QDir::homePath() + "/.local/share/emcomm-tools/mbtileserver/tilesets";
}

QStringList MapTiles::files() const
{
    QStringList out;
    for (const TileSet &ts : m_sets) out << ts.file;
    return out;
}

// The shared catalog both downloaders read. Absent (or unreadable) is fine —
// we then describe only what is installed.
QList<MapTiles::CatalogEntry> MapTiles::catalog() const
{
    QList<CatalogEntry> out;
    QSet<QString> seen;

    QFile f("/opt/emcomm-tools/conf/tiles.json");
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject files = root.value("files").toObject();
        for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
            const QJsonObject v = it.value().toObject();
            CatalogEntry e;
            e.filename  = it.key();
            e.label     = v.value("label").toString(it.key());
            e.size      = v.value("size").toString();
            e.mandatory = v.value("mandatory").toBool(false);
            for (const TileSet &ts : m_sets)
                if (QFileInfo(ts.file).fileName() == e.filename) { e.installed = true; break; }
            seen.insert(e.filename);
            out.append(e);
        }
    }

    // Tilesets present on the node that the catalog doesn't know about.
    for (const TileSet &ts : m_sets) {
        const QString fn = QFileInfo(ts.file).fileName();
        if (seen.contains(fn)) continue;
        CatalogEntry e;
        e.filename = fn;
        e.label = fn;
        e.size = QLocale().formattedDataSize(QFileInfo(ts.file).size());
        e.installed = true;
        out.append(e);
    }
    return out;
}

QString MapTiles::labelFor(const QString &file) const
{
    const QString fn = QFileInfo(file).fileName();
    for (const CatalogEntry &e : catalog())
        if (e.filename == fn) return e.label;
    return fn;
}

QString MapTiles::openConn(const QString &file) const
{
    auto it = m_conn.constFind(file);
    if (it != m_conn.constEnd()) return it.value();
    const QString name = "mbtiles_" + QString::number(qHash(file), 16);
    if (!QSqlDatabase::contains(name)) {
        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(file);
        db.setConnectOptions("QSQLITE_OPEN_READONLY");
        if (!db.open()) return QString();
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

MapTiles::Plan MapTiles::planFor(double minLat, double minLon, double maxLat, double maxLon,
                                 int maxTilesPerSide) const
{
    Plan p;
    if (m_sets.isEmpty()) return p;

    // Pad a degenerate (single-point) box so there's some context.
    if (maxLat - minLat < 0.02) { const double c = (minLat + maxLat) / 2; minLat = c - 0.05; maxLat = c + 0.05; }
    if (maxLon - minLon < 0.02) { const double c = (minLon + maxLon) / 2; minLon = c - 0.05; maxLon = c + 0.05; }
    const double cLat = (minLat + maxLat) / 2, cLon = (minLon + maxLon) / 2;

    // Prefer the highest-maxzoom tileset whose bounds contain the box centre;
    // fall back to any that intersects (e.g. the world set).
    const TileSet *best = nullptr;
    for (const TileSet &ts : m_sets) {
        const bool contains = cLon >= ts.minLon && cLon <= ts.maxLon && cLat >= ts.minLat && cLat <= ts.maxLat;
        if (!contains) continue;
        if (!best || ts.maxZ > best->maxZ) best = &ts;
    }
    if (!best) {
        for (const TileSet &ts : m_sets) {
            const bool overlaps = !(maxLon < ts.minLon || minLon > ts.maxLon || maxLat < ts.minLat || minLat > ts.maxLat);
            if (!overlaps) continue;
            if (!best || ts.minZ < best->minZ) best = &ts;   // world (low minzoom) covers most
        }
    }
    if (!best) return p;

    // Pick the highest zoom whose tile span fits maxTilesPerSide on each axis.
    for (int z = best->maxZ; z >= best->minZ; --z) {
        const int xMin = (int)std::floor(lonToTileX(minLon, z));
        const int xMax = (int)std::floor(lonToTileX(maxLon, z));
        const int yMin = (int)std::floor(latToTileY(maxLat, z));   // north → smaller y
        const int yMax = (int)std::floor(latToTileY(minLat, z));
        if ((xMax - xMin + 1) <= maxTilesPerSide && (yMax - yMin + 1) <= maxTilesPerSide) {
            p.ok = true; p.file = best->file; p.z = z;
            p.xMin = xMin; p.xMax = xMax; p.yMin = yMin; p.yMax = yMax;
            return p;
        }
    }
    // Didn't fit even at minzoom → use minzoom, clamp to the span anyway.
    const int z = best->minZ;
    p.ok = true; p.file = best->file; p.z = z;
    p.xMin = (int)std::floor(lonToTileX(minLon, z)); p.xMax = (int)std::floor(lonToTileX(maxLon, z));
    p.yMin = (int)std::floor(latToTileY(maxLat, z)); p.yMax = (int)std::floor(latToTileY(minLat, z));
    return p;
}

bool MapTiles::zoomRange(const QString &file, int &minZ, int &maxZ) const
{
    for (const TileSet &ts : m_sets)
        if (ts.file == file) { minZ = ts.minZ; maxZ = ts.maxZ; return true; }
    return false;
}

QImage MapTiles::tile(const QString &file, int z, int x, int y) const
{
    const QString conn = openConn(file);
    if (conn.isEmpty()) return QImage();
    QSqlDatabase db = QSqlDatabase::database(conn);
    QSqlQuery q(db);
    q.prepare("SELECT tile_data FROM tiles WHERE zoom_level=? AND tile_column=? AND tile_row=?");
    q.addBindValue(z);
    q.addBindValue(x);
    q.addBindValue((1 << z) - 1 - y);          // XYZ → TMS row flip
    if (!q.exec() || !q.next()) return QImage();
    QImage img;
    img.loadFromData(q.value(0).toByteArray());
    return img;
}
