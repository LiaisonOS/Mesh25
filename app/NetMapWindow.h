//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : QtChattervox network map — a who-hears-whom graph built from
//           structured beacons. Nodes placed geographically by Maidenhead grid
//           (fallback: a ring), directed edges for "A can hear B".
//

#pragma once

#include <QDialog>
#include <QVector>
#include <QString>
#include <QStringList>
#include <QMap>
#include <QSet>
#include <QHash>
#include <QPointF>
#include <QVariant>

#include "CallsignDb.h"
#include "MapTiles.h"

class QGraphicsScene;
class QGraphicsView;
class QGraphicsItem;
class QGraphicsPixmapItem;
class QPushButton;
class QTimer;

class NetMapWindow : public QDialog
{
    Q_OBJECT
public:
    struct Node {
        QString     call;
        QString     grid;
        bool        hasPos = false;
        double      lat = 0, lon = 0;
        QStringList neighbors;   // stations this node can hear
        qint64      lastHeard = 0;
        bool        me = false;
        bool        twoHop = false;  // not heard by us: known from a neighbour's beacon
        QStringList via;             // ...these stations hear it
        bool        aprs = false;    // APRS guest (PLAN-aprs.md): map only, never mesh
        QString     note;            // APRS: symbol/comment text for the operator
    };

    explicit NetMapWindow(QWidget *parent = nullptr);
    ~NetMapWindow() override;            // final trail save
    void setData(const QVector<Node> &nodes);
    // APRS guests heard on our frequency: drawn on the MAP only (open yellow
    // diamonds), never in the graph — they are not mesh members. Their trails
    // record like anyone's. Call before setData; setData redraws.
    void setAprsStations(const QVector<Node> &guests);
    void applyTheme(bool dark);   // Dark = black canvas / light text; Light = white / black text
    // Lock the window to ONE view (field 2026-12-10: graph and map are separate
    // windows now — menu opens the graph, the main-view Map button the map).
    // Hides the Map/Graph toggle and stops the mode from touching QSettings.
    void setFixedMode(bool mapMode);
    void nodeActivated(const QString &call) { emit stationActivated(call); }  // called by a node

    // Node actions, invoked by a NodeItem.
    void requestChat(const QString &call)  { emit stationActivated(call); }
    void requestMail(const QString &call)  { emit mailRequested(call); }
    void showOperator(const QString &call);     // OFFLINE: callsign DB → ops-name bubble on the map
    void hideOperatorBubble();                   // close the operator bubble (✕ / click)
    bool isSelf(const QString &call) const;

    // Map-view hooks called by the view (pan/resize/wheel) and by node items.
    bool mapMode() const { return m_mapMode; }
    void onMapWheel(int steps);       // +in / -out → change tile zoom level
    void scheduleViewportTiles();     // coalesced: what pan/resize should call
    void showTilesetList();           // catalog list: installed / not, pick one
    void ensureViewportTiles();       // lazily render tiles covering the visible area
    void showHoverCallsign(const QString &call, const QPointF &at);  // pin hover → callsign popup
    void hideHoverCallsign();
    void showCursorPos(const QPointF &scenePos);  // live coordinate readout (map view)
    void hideCursorPos();
    // Trail dot clicked → the beacon record behind it: callsign, first name
    // (local license DB, else a QRZ.com link), timestamp, lat/lon.
    void showTrailPoint(QGraphicsItem *dot);

    // --- SAR objects (LiaisonSAR catalog): markers shared over Mesh25 -------
    void setObjects(const QVariantList &objs);      // full list from the engine
    bool placingObject() const { return m_placingObject; }
    QGraphicsItem *bubble() const { return m_bubble; }   // the view must let its clicks through
    void mapClickedForObject(const QPointF &scenePos);  // place mode: a map click
    void showObjectMarker(QGraphicsItem *it);       // marker clicked → record bubble

protected:
    // Maximize debugging (field 2026-12-10: titlebar AND showMaximized() do
    // nothing on the station): every window-state message is trapped and
    // logged to ~/.local/share/liaisonos/mesh25/window.log.
    void changeEvent(QEvent *e) override;
    // The window exists HIDDEN from app start (it records trails): the
    // opening view is decided on the first REAL show, when the viewport has
    // its true size — centred on ME (field note 2026-12-14: the old first-fit
    // ran while hidden, leaving the view far too wide and off the operator).
    void showEvent(QShowEvent *e) override;

signals:
    void refreshRequested();
    void stationActivated(const QString &call);   // double-clicked a node → DM it
    void mailRequested(const QString &call);       // context menu → compose mail to it
    // SAR objects: the operator placed / deleted one → engine command
    void objectAdded(const QString &category, const QString &type,
                     double lat, double lon, const QString &notes);
    void objectDeleted(const QString &id);

private:
    void redraw();
    void drawGraph();                                   // force-directed topology view
    void drawMap();                                     // offline .mbtiles geographic view
    void placeNodes(const QMap<QString, QPointF> &pos, bool attachedLabels = true); // dots + edges
    void placeMapLabels(const QMap<QString, QPointF> &pos); // de-overlapped labels + leader lines
    QGraphicsScene *m_scene = nullptr;
    QGraphicsView  *m_view  = nullptr;
    QVector<Node>   m_nodes;
    QVector<Node>   m_aprsNodes;         // APRS guests, kept apart from the mesh
    bool isAprsGuest(const QString &call) const;   // hover/info boxes name the system
    // ---- Trails: per-station position history from received beacons --------
    // Recorded for EVERY station with a position (cheap, session-only, capped)
    // so a trail can be switched on after the fact and the history is already
    // there. Drawn only for the selected calls, only within the time window.
    // shaky: recorded while the receiver was also emitting rejected garbage
    // (an imported GPS log said REJ within ±30 s) — drawn as a hollow amber
    // ring so a SAR debrief sees "GPS was struggling here" on the map itself.
    struct TrailPt { qint64 ms; double lat, lon; bool shaky = false; };
    QHash<QString, QVector<TrailPt>> m_trails;
    QSet<QString> m_trailShow;           // calls whose trail is drawn (persisted)
    int           m_trailWindowMin = 30; // minutes of trail visible; 0 = all session
    // Explicit time range (forensic view): when set, it replaces the rolling
    // "keep visible" window. Session-only on purpose — a stale saved range
    // would silently hide live trails on the next run.
    qint64        m_trailFromMs = 0;      // 0 = no range filter
    qint64        m_trailToMs = 0;
    void recordTrails();                 // called on every setData()
    void drawTrails(int z, int ts);      // called from drawMap()
    void showTrailsDialog();
    // ---- SAR objects: evidence markers from the engine (shared on the air) --
    QVariantList m_objects;              // [{id,category,type,lat,lon,foundBy,notes,ts}]
    bool         m_placingObject = false;
    QPushButton *m_objBtn = nullptr;     // "⌖ Object" place-mode toggle
    void drawObjects(int z, int ts);     // called from drawMap(), over the trails
    void promptNewObject(double lat, double lon);   // catalog dialog → objectAdded
    // Trails survive a restart: ~/.local/share/liaisonos/mesh25/trails.json —
    // inside the directory the et-persistence USB save already carries, so a
    // Live station keeps its tracks across reboots with no OS change. Saved
    // debounced (once a minute when dirty) and at teardown.
    void loadTrails();
    void saveTrails();
    bool    m_trailsDirty = false;
    QTimer *m_trailSaveTimer = nullptr;
    // Operator-assigned station colours (persisted): the pin AND the trail
    // wear the assigned colour; unassigned stations keep the automatic ones
    // (status colours on the pin, a stable palette pick on the trail).
    QHash<QString, QColor> m_stationColor;
    QColor stationColor(const QString &call) const;   // assigned, else palette
    void   saveStationColors();

    QMap<QString, QPointF> m_savedPos;   // operator-dragged positions, kept across redraws
    bool m_sceneIsMap = false;           // what the SCENE currently holds (lags m_mapMode
                                         // during a toggle — see the harvest in redraw())
    bool            m_firstFit = true;   // fitInView only on the first populate
    bool            m_shownOnce = false; // first real show → centre on ME
    void            centerOnMe();        // ME centred, neighbourhood zoom
    bool            m_dark = true;       // theme: affects canvas bg + node label colour

    CallsignDb      m_calls;             // offline license.csv lookup
    QGraphicsItem  *m_bubble = nullptr;  // current operator info bubble (one at a time)
    QGraphicsItem  *m_hover  = nullptr;  // transient hover callsign popup (map view)
    const Node *findNode(const QString &call) const;

    MapTiles        m_tiles;             // offline .mbtiles basemap reader
    bool            m_mapMode = false;   // false = topology graph, true = geographic map
    bool            m_fixedMode = false; // window locked to one view (toggle hidden)
    QPushButton    *m_mapBtn  = nullptr; // the Map/Graph toggle
    QPushButton    *m_tilesBtn = nullptr; // tileset list / picker
    QString         m_mapPinned;         // operator-chosen tileset ("" = automatic)
    // Map-view state (scene coords = absolute web-mercator pixels at m_mapZoom).
    QString         m_mapFile;           // chosen tileset
    int             m_mapZoom = -1;      // current tile zoom level
    int             m_mapMinZ = 0, m_mapMaxZ = 0, m_mapTs = 256;
    QSet<QString>   m_tilesShown;        // "z/x/y" tiles currently in the scene
    // Tiles are evicted once off-screen, so the scene cannot grow without
    // bound while panning. Keyed the same way as m_tilesShown.
    QHash<QString, QGraphicsPixmapItem *> m_tileItems;
    // Pan/resize fire continuously; coalesce them into one tile pass so the
    // GUI thread isn't doing SQLite + PNG decode on every scroll step.
    QTimer         *m_tileTimer = nullptr;
    bool            m_mapLabels = false; // map view: show callsign labels (persisted) vs hover-only
    QPushButton    *m_labelBtn  = nullptr;
    bool            m_mapLinks  = true;  // map view: draw who-hears-whom lines (persisted) —
                                         // OFF when tracking trails, the mesh web is noise there
    // Provider attribution overlay (required when an online-cache source
    // draws; empty and hidden for mbtiles).
    class QLabel   *m_attrib = nullptr;
    // On-demand online fetcher for the pinned cache source (phase 2): a
    // missing viewport tile is fetched and stored into the shared cache.
    class TileFetcher *m_fetch = nullptr;
    bool            m_fetchOnline = true;  // Tiles dialog checkbox (persisted)
    bool            m_forceFetch = false;  // next viewport pass re-downloads all
    // Repair mode (persisted): every tile that comes on screen is re-downloaded
    // ONCE this session (and stored), so a polluted cache heals as you pan —
    // the cached copy still draws first, the fresh one replaces it on arrival.
    bool            m_forceOnline = false;
    QSet<QString>   m_refetched;           // "z/x/y" already re-downloaded this session
    QSet<QString>   m_cacheWarned;         // cache files already reported broken (once per session)
    void  logWin(const QString &line);     // append to mesh25/window.log
    QRect m_normalRect;                    // geometry to come back to from forced-max
    bool  m_maxWarned = false;             // "WM refused" popup once per session
    // Fetch status strip (top-left of the map): problems stay red until
    // resolved, progress info fades out — "nothing downloads" is never silent.
    class QLabel   *m_fetchNote = nullptr;
    QTimer         *m_fetchNoteHide = nullptr;
    class QProgressBar *m_fetchBar = nullptr;  // batch % under the status strip

    // Offline AREA PRE-FETCH: download every tile covering the current view
    // across a zoom range, so the region works offline before SHTF. The tiles
    // are fed into m_fetch a few at a time (its queue is bounded + OSM-polite),
    // refilled on a timer as it drains.
    void downloadArea();                 // open the dialog, enumerate, start
    void feedPrefetch();                 // top up m_fetch from the pending list
    QList<QVector<int>> m_prefetchQueue; // {z,x,y} tiles still to request
    int     m_prefetchTotal = 0;         // how many were queued for this run
    class QTimer *m_prefetchTimer = nullptr;

    // --- Map furniture (field request 2026-12-10: YAAC/LiaisonSAR parity) ---
    bool            m_mapGray = false;    // grayscale tiles, overlays pop (persisted)
    int             m_gridMode = 0;       // grid: 0 off, 1 lat/lon, 2 UTM km (persisted)
    QPushButton    *m_grayBtn = nullptr;
    QPushButton    *m_gridBtn = nullptr;
    class QComboBox *m_scaleCombo = nullptr;    // the scales list: jump to a level
    QVector<QGraphicsItem *> m_gridItems;       // graticule, regenerated per tile pass
    void ensureGraticule(const QRectF &vis);    // (re)draw the grid over the view
    void ensureUtmGrid(const QRectF &vis, const QRectF &vp);  // the SAR km grid
    void applyPaperScale(double denom);         // render at a true 1:denom on screen
    void clearPaperScale();                     // wheel/fit → native 1:1, combo blank
    class QLabel *m_cursorPos = nullptr;        // live lat/lon + UTM under the mouse
    void updateScaleCombo();                    // refill after a zoom/file change
};
