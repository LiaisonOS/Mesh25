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
    };

    explicit NetMapWindow(QWidget *parent = nullptr);
    void setData(const QVector<Node> &nodes);
    void applyTheme(bool dark);   // Dark = black canvas / light text; Light = white / black text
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

signals:
    void refreshRequested();
    void stationActivated(const QString &call);   // double-clicked a node → DM it
    void mailRequested(const QString &call);       // context menu → compose mail to it

private:
    void redraw();
    void drawGraph();                                   // force-directed topology view
    void drawMap();                                     // offline .mbtiles geographic view
    void placeNodes(const QMap<QString, QPointF> &pos, bool attachedLabels = true); // dots + edges
    void placeMapLabels(const QMap<QString, QPointF> &pos); // de-overlapped labels + leader lines
    QGraphicsScene *m_scene = nullptr;
    QGraphicsView  *m_view  = nullptr;
    QVector<Node>   m_nodes;
    QMap<QString, QPointF> m_savedPos;   // operator-dragged positions, kept across redraws
    bool            m_firstFit = true;   // fitInView only on the first populate
    bool            m_dark = true;       // theme: affects canvas bg + node label colour

    CallsignDb      m_calls;             // offline license.csv lookup
    QGraphicsItem  *m_bubble = nullptr;  // current operator info bubble (one at a time)
    QGraphicsItem  *m_hover  = nullptr;  // transient hover callsign popup (map view)
    const Node *findNode(const QString &call) const;

    MapTiles        m_tiles;             // offline .mbtiles basemap reader
    bool            m_mapMode = false;   // false = topology graph, true = geographic map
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
    // Provider attribution overlay (required when an online-cache source
    // draws; empty and hidden for mbtiles).
    class QLabel   *m_attrib = nullptr;
    // On-demand online fetcher for the pinned cache source (phase 2): a
    // missing viewport tile is fetched and stored into the shared cache.
    class TileFetcher *m_fetch = nullptr;
    bool            m_fetchOnline = true;  // Tiles dialog checkbox (persisted)
    bool            m_forceFetch = false;  // next viewport pass re-downloads all
    // Fetch status strip (top-left of the map): problems stay red until
    // resolved, progress info fades out — "nothing downloads" is never silent.
    class QLabel   *m_fetchNote = nullptr;
    QTimer         *m_fetchNoteHide = nullptr;
    class QProgressBar *m_fetchBar = nullptr;  // batch % under the status strip
};
