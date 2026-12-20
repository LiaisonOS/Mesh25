//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Mesh25 basemap — the shared LiaisonOS online-tile caches: one
//           SQLite file per provider (tiles(z,x,y,data,...), slippy XYZ),
//           grown on demand while online, shared with YAAC (LiaisonSAR).
//           Mesh25 no longer reads the country/continent .mbtiles sets —
//           those stay with the other LiaisonOS apps.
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
    MapTiles();                  // migrate the legacy dir once, discover providers

    // The shared cache directory: ~/.local/share/liaisonos/mapcache. The
    // legacy ~/YAAC/mapcache is moved here on first run, a symlink left
    // behind so older software keeps working.
    static QString cacheDir();

    bool available() const { return !m_cache.isEmpty(); }

    // One online tile provider and its cache file. Sources come from
    // ~/.config/liaisonos/tile-sources.json, else the legacy
    // ~/.YAAC/tile-sources.json (API keys!), else built-in defaults.
    struct CacheSource {
        QString name;         // "OpenTopoMap"
        QString file;         // absolute .db path (the pin/draw key)
        QString urlTemplate;  // for the on-demand fetcher ({z}/{x}/{y}/{api_key})
        QString apiKey;       // some providers need one; empty otherwise
        QString attribution;  // shown on the map when this source draws
        int     minZ = 1, maxZ = 19;
        bool    enabled = true;  // disabled sources are kept for the editor
    };
    // Every known source, disabled ones included (the editor needs them);
    // pickers filter on .enabled.
    QList<CacheSource> cacheSources() const { return m_cache; }
    // Write the shared config (~/.config/liaisonos/tile-sources.json) in the
    // same shape the YAAC plugin reads/writes, then re-discover.
    bool saveSources(const QList<CacheSource> &sources);
    void reload();
    bool isCacheSource(const QString &file) const;
    QString attributionFor(const QString &file) const;
    QString labelFor(const QString &file) const;
    // What to draw when the operator pinned nothing: OpenStreetMap.
    QString defaultFile() const;
    // Tile pixel size (probed from any stored tile, 256 by default).
    int tileSize(const QString &file) const;

    // One tile as a QImage (slippy XYZ), null when the cache has no such tile.
    QImage tile(const QString &file, int z, int x, int y) const;
    // Cheap "is this tile already cached" test (no blob decode).
    bool hasTile(const QString &file, int z, int x, int y) const;

    // OPERATOR-ordered repair: delete every stored tile of one provider's
    // cache (the file stays, YAAC's open handles stay valid). This is the
    // only way tiles ever leave a cache — there is no automatic expiry.
    bool wipeCache(const QString &file, QString *err = nullptr);

    // OPERATOR-ordered recovery for a cache that cannot be written (corrupt,
    // unopenable): the broken file is RENAMED aside (.broken-<timestamp>),
    // never deleted — the operator decides its fate — and a fresh db is
    // created by the fetcher on its next store.
    bool recreateCache(const QString &file, QString *err = nullptr);

    // Zoom range of a provider. false if the file is unknown.
    bool zoomRange(const QString &file, int &minZ, int &maxZ) const;
    // Zoom levels this cache actually holds tiles for (ascending; empty when
    // the cache is empty) — lets the map open on imagery that exists.
    QList<int> cachedZooms(const QString &file) const;

    // Web-mercator: fractional tile coordinate at a zoom level.
    static double lonToTileX(double lon, int z);
    static double latToTileY(double lat, int z);
    // ... and back: geographic position of a fractional tile coordinate.
    static double tileXToLon(double x, int z);
    static double tileYToLat(double y, int z);

private:
    QList<CacheSource>              m_cache;
    mutable QHash<QString, int>     m_cacheTs;  // cache db → probed tile size
    mutable QHash<QString, QString> m_conn;     // file → open connection name
    QString openConn(const QString &file) const;
    void migrateLegacy();
    void discoverCaches();
};
