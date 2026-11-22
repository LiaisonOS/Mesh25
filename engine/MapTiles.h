//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Mesh25 OFFLINE basemap — reads raster .mbtiles tilesets (the same
//           LiaisonOS/et-logger tiles) DIRECTLY via Qt's SQLite driver. No
//           mbtileserver, no QtWebEngine, no internet. Standard mbtiles:
//           metadata(name,value) + tiles(zoom_level,tile_column,tile_row,PNG),
//           TMS row numbering (flipped y).
//

#pragma once

#include <QString>
#include <QStringList>
#include <QList>
#include <QHash>
#include <QImage>

class MapTiles
{
public:
    MapTiles();                                  // discover tilesets
    bool available() const { return !m_sets.isEmpty(); }
    // Directory the tilesets were found in ("" if none) — the canonical
    // et-firstboot / et-tile-downloader location when it exists.
    QString dir() const { return m_dir; }
    // Where the downloaders put tiles; shown to the operator when none exist.
    static QString canonicalDir();

    // One entry of the shared catalog (/opt/emcomm-tools/conf/tiles.json) —
    // the SAME list et-firstboot and et-tile-downloader show, so labels and
    // sizes match across the apps.
    struct CatalogEntry {
        QString filename;     // tt-world-zoom0to7.mbtiles
        QString label;        // "World (zoom 0-7)"
        QString size;         // "505 MB"
        bool    mandatory = false;
        bool    installed = false;   // present AND openable on this node
    };
    // Catalog merged with what is actually installed here. Entries found on
    // the node but absent from the catalog are appended (operator-supplied).
    QList<CatalogEntry> catalog() const;

    // Installed tilesets, in discovery order: absolute file paths.
    QStringList files() const;
    // Human label for an installed file (catalog label, else the bare name).
    QString labelFor(const QString &file) const;

    // A render plan: which tileset, which zoom, and the XYZ tile range covering
    // the requested lat/lon bounding box.
    struct Plan {
        bool    ok = false;
        QString file;
        int     z = 0;
        int     xMin = 0, xMax = 0, yMin = 0, yMax = 0;
    };
    Plan planFor(double minLat, double minLon, double maxLat, double maxLon,
                 int maxTilesPerSide = 8) const;

    // One tile as a QImage (XYZ scheme; handles the mbtiles TMS flip).
    QImage tile(const QString &file, int z, int x, int y) const;

    // Min/max zoom available for a tileset (from its metadata). false if unknown.
    bool zoomRange(const QString &file, int &minZ, int &maxZ) const;

    // Web-mercator: fractional tile coordinate at a zoom level.
    static double lonToTileX(double lon, int z);
    static double latToTileY(double lat, int z);

private:
    struct TileSet {
        QString file;
        int     minZ = 0, maxZ = 0;
        double  minLon = -180, minLat = -85, maxLon = 180, maxLat = 85;
    };
    QList<TileSet>                m_sets;
    QString                       m_dir;      // directory the tilesets came from
    mutable QHash<QString, QString> m_conn;   // file → open QSqlDatabase connection name
    QString openConn(const QString &file) const;
};
