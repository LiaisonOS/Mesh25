//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : QtChattervox network map implementation. Draggable nodes (edges
//           follow), positions preserved across live redraws.
//

#include "Instance.h"
#include "NetMapWindow.h"
#include "Theme.h"
#include "Geo.h"
#include "SarCatalog.h"
#include "ObjectManagerDialog.h"
#include "UtmGrid.h"

#include <QFormLayout>
#include <QLineEdit>

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
#include <QGraphicsSimpleTextItem>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneHoverEvent>
#include <QGestureEvent>
#include <QPinchGesture>
#include <QGraphicsTextItem>
#include <QGraphicsPathItem>
#include <QGraphicsPixmapItem>
#include <QGraphicsRectItem>
#include <QPainterPath>
#include <QPolygonF>
#include <QPixmap>
#include <QImage>
#include <QMenu>
#include <QAction>
#include <QPen>
#include <QBrush>
#include <QPainter>
#include <QFont>
#include <QWheelEvent>
#include <QResizeEvent>
#include <QMouseEvent>
#include <QScrollBar>
#include <QFontMetrics>
#include <QSettings>
#include <QCheckBox>
#include <QDateTimeEdit>
#include <QProgressBar>
#include "TileFetcher.h"
#include "TileSourcesDialog.h"
#include <QTimer>
#include <QMessageBox>
#include <QFileDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QSpinBox>
#include <QColorDialog>
#include <QComboBox>
#include <QListWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QDesktopServices>
#include <QUrl>
#include <QTcpSocket>
#include <QHostAddress>
#include <QDateTime>
#include <QFile>
#include <QTextStream>
#include <QScreen>
#include <QVector>
#include <QRandomGenerator>
#include <cmath>
#include <utility>
#include <algorithm>

// A QGraphicsView that zooms on mouse wheel (graph mode) or changes the tile
// zoom level (map mode), and keeps the visible map tiles loaded on pan/resize.
// A layout that lets its widgets FLOW onto as many rows as the width needs,
// like words in a paragraph. THE toolbar fix (field 2026-12-10): a single
// QHBoxLayout of 12 buttons set the WINDOW's minimum width past the station
// screen — the window could not shrink, and xfwm4 silently refuses to
// maximize a window whose minimum exceeds the work area (titlebar button AND
// showMaximized() both no-ops, no error anywhere). With a flow, the minimum
// width is one button and the window behaves like any other.
class FlowLayout : public QLayout
{
public:
    explicit FlowLayout(int hSpacing = 6, int vSpacing = 4)
        : m_h(hSpacing), m_v(vSpacing) { setContentsMargins(0, 0, 0, 0); }
    ~FlowLayout() override { while (QLayoutItem *i = takeAt(0)) delete i; }
    void addItem(QLayoutItem *item) override { m_items.append(item); }
    int count() const override { return m_items.size(); }
    QLayoutItem *itemAt(int i) const override { return m_items.value(i); }
    QLayoutItem *takeAt(int i) override
    { return (i >= 0 && i < m_items.size()) ? m_items.takeAt(i) : nullptr; }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return doLayout(QRect(0, 0, w, 0), true); }
    QSize sizeHint() const override { return minimumSize(); }
    QSize minimumSize() const override
    {
        QSize s;                               // the widest single item, not the sum
        for (QLayoutItem *i : m_items) s = s.expandedTo(i->minimumSize());
        const QMargins m = contentsMargins();
        return s + QSize(m.left() + m.right(), m.top() + m.bottom());
    }
    void setGeometry(const QRect &r) override { QLayout::setGeometry(r); doLayout(r, false); }
private:
    int doLayout(const QRect &r, bool testOnly) const
    {
        const QMargins m = contentsMargins();
        const QRect eff = r.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
        int x = eff.x(), y = eff.y(), lineH = 0;
        for (QLayoutItem *it : m_items) {
            const QSize sz = it->sizeHint();
            if (x + sz.width() > eff.right() + 1 && lineH > 0) {
                x = eff.x(); y += lineH + m_v; lineH = 0;   // wrap to the next row
            }
            if (!testOnly) it->setGeometry(QRect(QPoint(x, y), sz));
            x += sz.width() + m_h;
            lineH = qMax(lineH, sz.height());
        }
        return y + lineH - r.y() + m.bottom();
    }
    QList<QLayoutItem *> m_items;
    int m_h, m_v;
};

class ZoomView : public QGraphicsView
{
public:
    ZoomView(QGraphicsScene *s, NetMapWindow *owner, QWidget *p = nullptr)
        : QGraphicsView(s, p), m_net(owner)
    {
        setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
        viewport()->grabGesture(Qt::PinchGesture);   // touchscreen pinch-to-zoom
    }
protected:
    // Pinch (touchscreen) in map mode → step the tile zoom level in/out.
    bool viewportEvent(QEvent *e) override
    {
        if (e->type() == QEvent::Gesture) {
            auto *ge = static_cast<QGestureEvent *>(e);
            if (QGesture *g = ge->gesture(Qt::PinchGesture)) {
                auto *p = static_cast<QPinchGesture *>(g);
                if (p->state() == Qt::GestureStarted) m_pinchAccum = 1.0;
                if (m_net && m_net->mapMode()) {
                    m_pinchAccum *= p->scaleFactor();
                    if      (m_pinchAccum > 1.25) { m_net->onMapWheel(+1); m_pinchAccum = 1.0; }
                    else if (m_pinchAccum < 0.80) { m_net->onMapWheel(-1); m_pinchAccum = 1.0; }
                }
                ge->accept();
                return true;
            }
        }
        return QGraphicsView::viewportEvent(e);
    }
    void wheelEvent(QWheelEvent *e) override
    {
        if (m_net && m_net->mapMode()) {
            m_net->onMapWheel(e->angleDelta().y() > 0 ? +1 : -1);   // change detail level
        } else {
            const double f = e->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
            scale(f, f);
        }
        e->accept();
    }
    void scrollContentsBy(int dx, int dy) override
    {
        QGraphicsView::scrollContentsBy(dx, dy);
        if (m_net && m_net->mapMode()) m_net->scheduleViewportTiles();
    }
    void resizeEvent(QResizeEvent *e) override
    {
        QGraphicsView::resizeEvent(e);
        if (m_net && m_net->mapMode()) m_net->scheduleViewportTiles();
    }
    // Leaflet-style drag-to-pan in map mode: dragging empty map (not a station
    // dot) scrolls the view; pressing a dot still delivers the click.
    void mousePressEvent(QMouseEvent *e) override
    {
        if (m_net && m_net->mapMode() && e->button() == Qt::LeftButton) {
            // Placing a SAR object: this click IS the spot.
            if (m_net->placingObject()) {
                m_net->mapClickedForObject(mapToScene(e->pos()));
                e->accept(); return;
            }
            // The info bubble floats above everything: a click on it (its ✕,
            // its delete link, anywhere) must reach IT — never start a pan,
            // never re-open the marker underneath it.
            if (m_net->bubble()) {
                for (QGraphicsItem *bi = itemAt(e->pos()); bi; bi = bi->parentItem())
                    if (bi == m_net->bubble()) {
                        QGraphicsView::mousePressEvent(e);
                        return;
                    }
            }
            // A marker first: trail dots and object diamonds get a tolerant
            // 12 px hit box, and a hit pops the record behind them.
            const QRect hitBox(e->pos() - QPoint(6, 6), QSize(12, 12));
            for (QGraphicsItem *ti : items(hitBox)) {      // topmost first
                if (!ti->data(0).toString().isEmpty()) break;   // a pin wins its click
                if (ti->data(1).toString() == QLatin1String("obj")) {
                    m_net->showObjectMarker(ti);
                    e->accept(); return;
                }
                if (ti->data(1).toString() == QLatin1String("trail")) {
                    m_net->showTrailPoint(ti);
                    e->accept(); return;
                }
            }
            QGraphicsItem *it = itemAt(e->pos());
            const bool onNode = it && !it->data(0).toString().isEmpty();
            if (!onNode) {
                m_panning = true; m_panStart = e->pos();
                setCursor(Qt::ClosedHandCursor);
                e->accept(); return;
            }
        }
        QGraphicsView::mousePressEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        // Live coordinate readout (map view) — the viewport has mouse
        // tracking on by default under QGraphicsView, so this fires on every
        // move, button or not.
        if (m_net && m_net->mapMode())
            m_net->showCursorPos(mapToScene(e->pos()));
        if (m_panning) {
            const QPoint d = e->pos() - m_panStart; m_panStart = e->pos();
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() - d.x());
            verticalScrollBar()->setValue(verticalScrollBar()->value() - d.y());
            e->accept(); return;
        }
        QGraphicsView::mouseMoveEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (m_panning) { m_panning = false; unsetCursor(); e->accept(); return; }
        QGraphicsView::mouseReleaseEvent(e);
    }
    void leaveEvent(QEvent *e) override
    {
        if (m_net) m_net->hideCursorPos();   // mouse left the map → no readout
        QGraphicsView::leaveEvent(e);
    }
private:
    NetMapWindow *m_net;
    bool   m_panning = false;
    QPoint m_panStart;
    double m_pinchAccum = 1.0;
};

// ---- draggable graph items -------------------------------------------------
// Plain (non-QObject) QGraphicsItem subclasses so no moc is needed.

class EdgeItem;

class NodeItem : public QGraphicsPathItem
{
public:
    // pin=false → a plain dot centred on pos() (graph view).
    // pin=true  → a map push-pin whose TIP sits on pos() (the exact location),
    //             head above, with a small white centre.
    // aprs=true → an APRS guest: same push-pin, the YELLOW colour tells it
    // apart (field 2026-12-11: a special shape was map clutter). The flag
    // still rules behaviour — no DM/chat/mail, info box says APRS.
    NodeItem(const QString &call, qreal r, NetMapWindow *owner, bool pin = false,
             bool aprs = false)
        : m_owner(owner), m_aprs(aprs)
    {
        QPainterPath path;
        if (pin) {
            const qreal rr = r, tip = r * 1.7;
            path.addEllipse(QPointF(0, -(tip + rr)), rr, rr);        // head
            QPolygonF neck;
            neck << QPointF(0, 0)                                    // tip = the point
                 << QPointF(-rr * 0.55, -tip)
                 << QPointF(rr * 0.55, -tip);
            path.addPolygon(neck);
            path.closeSubpath();
            QGraphicsEllipseItem *hole = new QGraphicsEllipseItem(-rr * 0.38, -(tip + rr) - rr * 0.38,
                                                                  rr * 0.76, rr * 0.76, this);
            hole->setBrush(QBrush(Qt::white));
            hole->setPen(Qt::NoPen);
            hole->setZValue(zValue() + 0.1);
        } else {
            path.addEllipse(-r, -r, 2 * r, 2 * r);                   // plain dot
        }
        setPath(path);
        setData(0, call);                    // read back on redraw to keep position
        // MAP pins are STATIC: a station sits where its beacon said, and only
        // the next beacon may move it — the operator's mouse must not. Graph
        // dots stay draggable, that view is the operator's own layout.
        setFlag(ItemIsMovable, !pin && !aprs);
        setFlag(ItemIsSelectable, true);
        setFlag(ItemSendsGeometryChanges, true);
        setAcceptHoverEvents(true);          // map view: pop the callsign on hover
        setZValue(2);
        setCursor(pin ? Qt::PointingHandCursor : Qt::OpenHandCursor);
        // No instructional tooltip — interactions are covered in Help.
    }
    void addEdge(EdgeItem *e) { m_edges.append(e); }

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent *e) override
    {
        if (m_owner && m_owner->mapMode()) m_owner->showHoverCallsign(data(0).toString(), scenePos());
        QGraphicsPathItem::hoverEnterEvent(e);
    }
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *e) override
    {
        if (m_owner) m_owner->hideHoverCallsign();
        QGraphicsPathItem::hoverLeaveEvent(e);
    }
    void mousePressEvent(QGraphicsSceneMouseEvent *e) override
    {
        m_pressPos = e->scenePos();
        QGraphicsPathItem::mousePressEvent(e);
    }
    void mouseReleaseEvent(QGraphicsSceneMouseEvent *e) override
    {
        QGraphicsPathItem::mouseReleaseEvent(e);
        // A click (not a drag) → show the offline operator bubble for this node.
        if (m_owner && (e->scenePos() - m_pressPos).manhattanLength() < 4)
            m_owner->showOperator(data(0).toString());
    }
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent *e) override
    {
        // No Mesh25 DM to an APRS guest — it has no Mesh25 to answer with.
        if (m_owner && !m_aprs) m_owner->nodeActivated(data(0).toString());   // → DM this station
        QGraphicsPathItem::mouseDoubleClickEvent(e);
    }
    void contextMenuEvent(QGraphicsSceneContextMenuEvent *e) override
    {
        if (!m_owner) return;
        const QString call = data(0).toString();
        if (m_aprs) {
            // Guests get the offline licence lookup; chat/mail are mesh-only
            // (APRS messaging lives in the APRS tab).
            QMenu menu;
            QAction *aInfo = menu.addAction("ℹ Operator info (APRS station)");
            if (menu.exec(e->screenPos()) == aInfo) m_owner->showOperator(call);
            e->accept();
            return;
        }
        const bool self = m_owner->isSelf(call);
        QMenu menu;
        QAction *aInfo = menu.addAction("ℹ Operator info");
        menu.addSeparator();
        QAction *aChat = menu.addAction("💬 Chat");
        QAction *aMail = menu.addAction("✉ Mail");
        aChat->setEnabled(!self);                     // chatting yourself is pointless
        QAction *chosen = menu.exec(e->screenPos());
        if      (chosen == aInfo) m_owner->showOperator(call);
        else if (chosen == aChat) m_owner->requestChat(call);
        else if (chosen == aMail) m_owner->requestMail(call);
        e->accept();
    }

private:
    QVector<EdgeItem *> m_edges;
    NetMapWindow       *m_owner;
    QPointF             m_pressPos;
    bool                m_aprs = false;
};

class EdgeItem : public QGraphicsLineItem
{
public:
    EdgeItem(NodeItem *a, NodeItem *b) : m_a(a), m_b(b)
    {
        setPen(QPen(QColor("#3a6ea5"), 1.2));
        setZValue(0);
        adjust();
    }
    void adjust() { if (m_a && m_b) setLine(QLineF(m_a->pos(), m_b->pos())); }

private:
    NodeItem *m_a, *m_b;
};

QVariant NodeItem::itemChange(GraphicsItemChange change, const QVariant &value)
{
    if (change == ItemPositionHasChanged)
        for (EdgeItem *e : m_edges) e->adjust();
    return QGraphicsPathItem::itemChange(change, value);
}

// The operator info bubble — clicking it (or its ✕) dismisses it.
class ClosableBubble : public QGraphicsPathItem
{
public:
    ClosableBubble(const QPainterPath &p, NetMapWindow *owner) : QGraphicsPathItem(p), m_owner(owner)
    {
        setAcceptedMouseButtons(Qt::LeftButton);
        setCursor(Qt::PointingHandCursor);
        setZValue(5);
    }
protected:
    void mousePressEvent(QGraphicsSceneMouseEvent *e) override
    {
        if (m_owner) m_owner->hideOperatorBubble();
        e->accept();
    }
private:
    NetMapWindow *m_owner;
};

// ---------------------------------------------------------------------------

NetMapWindow::NetMapWindow(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Mesh25 — Network map") + (mesh25::instanceName().isEmpty() ? QString() : QStringLiteral("  [") + mesh25::instanceLabel() + QStringLiteral("]")));
    resize(640, 520);
    // A real independent window — NOT a dialog. setWindowFlags() (replace, not
    // setWindowFlag toggle) clears QDialog's dialog window-type, which many WMs
    // keep pinned above the parent. Lets the operator move it / send it behind
    // on a small 7" tablet.
    // The hints are spelled out because bare Qt::Window left the WM free to
    // treat the (QDialog-classed) window as unmaximizable — the titlebar
    // maximize did nothing in the field.
    setWindowFlags(Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint
                   | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
    setWindowModality(Qt::NonModal);
    // Styling (buttons + themed bg/canvas) is set by applyTheme() below.

    QVBoxLayout *root = new QVBoxLayout(this);
    // Responsive header: the hint label WRAPS (a non-wrapping QLabel imposes
    // its full text width as the window minimum) and the buttons live in a
    // FlowLayout that folds onto more rows as the window narrows.
    QLabel *hint = new QLabel("Who-hears-whom — A→B: A hears B. Drag nodes; "
                              "wheel zoom; right-click a node.", this);
    hint->setWordWrap(true);
    root->addWidget(hint);
    FlowLayout *bar = new FlowLayout();

    m_scene = new QGraphicsScene(this);
    m_view = new ZoomView(m_scene, this, this);

    QPushButton *zout = new QPushButton("−", this);  zout->setFixedWidth(30); zout->setToolTip("Zoom out");
    QPushButton *zin  = new QPushButton("+", this);  zin->setFixedWidth(30);  zin->setToolTip("Zoom in");
    QPushButton *zfit = new QPushButton("Fit", this); zfit->setToolTip("Fit all stations");
    // In map mode ±/wheel change the tile detail level; in graph mode they scale the view.
    connect(zout, &QPushButton::clicked, this, [this]() {
        if (m_mapMode) onMapWheel(-1); else m_view->scale(1.0 / 1.2, 1.0 / 1.2);
    });
    connect(zin,  &QPushButton::clicked, this, [this]() {
        if (m_mapMode) onMapWheel(+1); else m_view->scale(1.2, 1.2);
    });
    connect(zfit, &QPushButton::clicked, this, [this]() {
        if (m_mapMode) {
            // Fit = SEE ALL STATIONS: choose the zoom LEVEL where the whole
            // station box fits the viewport with tiles at 1:1, then centre on
            // it. (Re-running the first-fit instead could leave the view "in
            // the middle of nowhere": its scale clamp undoes fitInView, so a
            // wide station box ended centred but entirely off-screen.)
            if (m_mapZoom < 0 || m_mapFile.isEmpty()) { m_firstFit = true; redraw(); return; }
            double minLat = 1e9, maxLat = -1e9, minLon = 1e9, maxLon = -1e9;
            int npos = 0;
            for (const Node &n : m_nodes)
                if (n.hasPos) {
                    minLat = std::min(minLat, n.lat); maxLat = std::max(maxLat, n.lat);
                    minLon = std::min(minLon, n.lon); maxLon = std::max(maxLon, n.lon);
                    ++npos;
                }
            if (!npos) { m_firstFit = true; redraw(); return; }
            if (maxLat - minLat < 0.02) { const double c = (minLat + maxLat) / 2; minLat = c - 0.05; maxLat = c + 0.05; }
            if (maxLon - minLon < 0.02) { const double c = (minLon + maxLon) / 2; minLon = c - 0.05; maxLon = c + 0.05; }
            const QSizeF vp = m_view->viewport()->size();
            const int ts = std::max(1, m_mapTs);
            int best = m_mapMinZ;
            for (int z = m_mapMaxZ; z >= m_mapMinZ; --z) {
                const double w = (MapTiles::lonToTileX(maxLon, z) - MapTiles::lonToTileX(minLon, z)) * ts;
                const double h = (MapTiles::latToTileY(minLat, z) - MapTiles::latToTileY(maxLat, z)) * ts;
                if (w <= vp.width() * 0.8 && h <= vp.height() * 0.8) { best = z; break; }
            }
            m_mapZoom = best;
            redraw();
            m_view->setTransform(QTransform());   // tiles exactly 1:1
            clearPaperScale();                    // Fit leaves the scales list blank
            m_view->centerOn(MapTiles::lonToTileX((minLon + maxLon) / 2, best) * ts,
                             MapTiles::latToTileY((minLat + maxLat) / 2, best) * ts);
            scheduleViewportTiles();              // the new viewport needs its tiles
            return;
        }
        m_view->fitInView(m_scene->itemsBoundingRect().adjusted(-40, -40, 40, 40), Qt::KeepAspectRatio);
        m_view->scale(0.8, 0.8);
    });
    // Trails: pick the stations whose track to draw, and the time window.
    loadTrails();                                // yesterday's walks still draw
    for (const QString &e : QSettings().value("netmap/stationColors").toStringList()) {
        const int eq = e.indexOf('=');
        if (eq > 0) {
            const QColor c(e.mid(eq + 1));
            if (c.isValid()) m_stationColor.insert(e.left(eq), c);
        }
    }
    m_trailWindowMin = QSettings().value("netmap/trailMin", 30).toInt();
    for (const QString &c : QSettings().value("netmap/trailCalls").toString()
                                .split(',', Qt::SkipEmptyParts))
        m_trailShow.insert(c);
    QPushButton *trailBtn = new QPushButton("🛤 Trails", this);
    trailBtn->setToolTip("Draw the movement trail of selected stations from their "
                         "received beacons (map view)");
    trailBtn->setEnabled(false);                 // enabled when map view is on
    trailBtn->setCheckable(true);                // orange while any trail is drawn
    trailBtn->setChecked(!m_trailShow.isEmpty());
    connect(trailBtn, &QPushButton::clicked, this, [this, trailBtn] {
        showTrailsDialog();                      // modal — state is right after it
        trailBtn->setChecked(!m_trailShow.isEmpty());
    });

    // SAR objects: place an evidence marker (the LiaisonSAR catalog) on the
    // map. Click the button, then click the spot; the catalog dialog does the
    // rest. The object goes out over Mesh25 and, when the bridge is on, to ATAK.
    m_objBtn = new QPushButton("⌖ Object", this);
    m_objBtn->setCheckable(true);
    m_objBtn->setEnabled(false);                 // enabled when map view is on
    m_objBtn->setToolTip("Place a SAR object: click here, then click the spot on the map.\n"
                         "The object is broadcast over Mesh25 (and to ATAK when the bridge is on).");
    connect(m_objBtn, &QPushButton::toggled, this, [this](bool on) {
        m_placingObject = on && m_mapMode;
        if (m_view)
            m_view->viewport()->setCursor(m_placingObject ? Qt::CrossCursor
                                                          : Qt::ArrowCursor);
    });

    // Map view: the who-hears-whom lines, on/off. Essential when tracking
    // trails — the mesh web over a moving track is noise. Graph mode is the
    // topology view, so there the lines always draw.
    QPushButton *linkBtn = new QPushButton("🔗 Links", this);
    linkBtn->setCheckable(true);
    linkBtn->setChecked(m_mapLinks);
    linkBtn->setEnabled(false);                  // enabled when map view is on
    linkBtn->setToolTip("Map view: draw the who-hears-whom lines between stations");
    connect(linkBtn, &QPushButton::toggled, this, [this](bool on) {
        m_mapLinks = on;
        QSettings().setValue("netmap/showLinks", on);
        if (m_mapMode) redraw();
    });

    // Map mode: jump home — centre the view on this station.
    QPushButton *meBtn = new QPushButton("📍 ME", this);
    meBtn->setToolTip("Centre the map on this station");
    meBtn->setEnabled(false);                    // enabled when map view is on
    connect(meBtn, &QPushButton::clicked, this, [this] {
        if (!m_mapMode) return;
        for (const Node &n : m_nodes)
            if (n.me && n.hasPos) {
                m_view->centerOn(MapTiles::lonToTileX(n.lon, m_mapZoom) * m_mapTs,
                                 MapTiles::latToTileY(n.lat, m_mapZoom) * m_mapTs);
                scheduleViewportTiles();         // the recentred viewport needs tiles
                return;
            }
    });
    // Map furniture — YAAC/LiaisonSAR parity (field request 2026-12-10):
    // grid lines, grayscale basemap, and a scales list.
    m_gridMode = QSettings().value("netmap/gridMode", 0).toInt();
    if (m_gridMode < 0 || m_gridMode > 2) m_gridMode = 0;
    m_mapGray = QSettings().value("netmap/mapGray", false).toBool();
    m_gridBtn = new QPushButton(this);
    m_gridBtn->setEnabled(false);                // enabled when map view is on
    m_gridBtn->setToolTip("Map view: cycle the grid — off, latitude/longitude "
                          "lines, or the UTM kilometre grid (SAR)");
    m_gridBtn->setCheckable(true);               // orange while a grid is shown
    const auto gridBtnText = [this] {
        m_gridBtn->setText(m_gridMode == 1 ? "⌗ Grid: L/L"
                         : m_gridMode == 2 ? "⌗ Grid: UTM" : "⌗ Grid: off");
        m_gridBtn->setChecked(m_gridMode != 0);
    };
    gridBtnText();
    connect(m_gridBtn, &QPushButton::clicked, this, [this, gridBtnText] {
        m_gridMode = (m_gridMode + 1) % 3;       // off → lat/lon → UTM → off
        QSettings().setValue("netmap/gridMode", m_gridMode);
        gridBtnText();
        if (m_mapMode) scheduleViewportTiles();  // the tile pass (re)draws the grid
    });
    m_grayBtn = new QPushButton("◧ Gray", this);
    m_grayBtn->setCheckable(true);
    m_grayBtn->setChecked(m_mapGray);
    m_grayBtn->setEnabled(false);                // enabled when map view is on
    m_grayBtn->setToolTip("Map view: draw the basemap in grayscale so trails and "
                          "objects stand out");
    connect(m_grayBtn, &QPushButton::toggled, this, [this](bool on) {
        m_mapGray = on;
        QSettings().setValue("netmap/mapGray", on);
        if (m_mapMode) {                         // re-decode every visible tile
            m_tilesShown.clear();
            m_tileItems.clear();
            m_gridItems.clear();
            redraw();
        }
    });
    m_scaleCombo = new QComboBox(this);
    m_scaleCombo->setEnabled(false);             // enabled when map view is on
    m_scaleCombo->setPlaceholderText("scale");   // blank = free zoom (wheel/±)
    m_scaleCombo->setToolTip("Map view: render the map at a true paper scale on this "
                             "screen (1:25 000 = 1 cm on screen is 250 m on the ground).\n"
                             "The wheel and ± go back to free tile zoom.");
    connect(m_scaleCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int ix) {
        applyPaperScale(m_scaleCombo->itemData(ix).toDouble());
    });

    // Geographic map (offline .mbtiles) vs the force-directed topology graph.
    m_mapBtn = new QPushButton("🗺 Map", this);
    m_mapBtn->setCheckable(true);
    m_mapBtn->setToolTip("Show an offline geographic map under the stations");
    connect(m_mapBtn, &QPushButton::toggled, this, [this, meBtn, trailBtn, linkBtn, hint](bool on) {
        m_mapMode = on;
        if (!m_fixedMode)                             // a locked window never writes the pref
            QSettings().setValue("netmap/mapMode", on);   // the chosen view is remembered
        m_mapBtn->setText(on ? "🕸 Graph" : "🗺 Map");
        // No header line over the map (field 2026-12-10: every pixel is map);
        // the who-hears-whom wording belongs to the graph view only.
        hint->setVisible(!on);
        if (m_labelBtn) m_labelBtn->setEnabled(on);   // callsign toggle is a map-view option
        meBtn->setEnabled(on);                        // ME jump is map-view only
        trailBtn->setEnabled(on);                     // trails are a map-view option
        linkBtn->setEnabled(on);                      // link lines are a map-view option
        if (m_objBtn) {                               // object placing is map-view only
            m_objBtn->setEnabled(on);
            if (!on) m_objBtn->setChecked(false);
        }
        if (m_gridBtn)    m_gridBtn->setEnabled(on);  // grid lines are map-view only
        if (m_grayBtn)    m_grayBtn->setEnabled(on);  // grayscale is map-view only
        if (m_scaleCombo) m_scaleCombo->setEnabled(on);
        // A window LOCKED to the graph hides the map tools outright — greyed
        // buttons that can never work are clutter (windows split 2026-12-10).
        const bool mapTools = on || !m_fixedMode;
        meBtn->setVisible(mapTools);
        trailBtn->setVisible(mapTools);
        linkBtn->setVisible(mapTools);
        if (m_objBtn)     m_objBtn->setVisible(mapTools);
        if (m_gridBtn)    m_gridBtn->setVisible(mapTools);
        if (m_grayBtn)    m_grayBtn->setVisible(mapTools);
        if (m_scaleCombo) m_scaleCombo->setVisible(mapTools);
        if (m_labelBtn)   m_labelBtn->setVisible(mapTools);
        if (m_tilesBtn)   m_tilesBtn->setVisible(mapTools);
        if (!on) hideCursorPos();                     // no coordinates on the graph
        if (!on) clearPaperScale();                   // graph wheel scales freely again
        if (on) { m_mapZoom = -1; m_mapFile.clear(); }  // recompute fit/zoom for current data
        m_tilesShown.clear();
        m_tileItems.clear();
        m_gridItems.clear();
        m_firstFit = true;
        redraw();
    });
    // Map view: show callsign labels on the pins vs hover-only. Remembered.
    // Callsign labels ON by default: a wide net (stations tens of km apart)
    // fit to the window is unreadable specks without the name pills — "little
    // dots lost in the galaxy". Hover-only remains a choice, not the default.
    m_mapLabels = QSettings().value("netmap/showCallsigns", true).toBool();
    m_fetchOnline = QSettings().value("netmap/fetchMissing", true).toBool();
    m_forceOnline = QSettings().value("netmap/forceOnline", false).toBool();
    m_mapLinks    = QSettings().value("netmap/showLinks", true).toBool();
    m_labelBtn = new QPushButton("🏷 Calls", this);
    m_labelBtn->setCheckable(true);
    m_labelBtn->setChecked(m_mapLabels);
    m_labelBtn->setEnabled(false);               // enabled when map view is on
    m_labelBtn->setToolTip("Map view: always show callsigns (vs show on hover)");
    connect(m_labelBtn, &QPushButton::toggled, this, [this](bool on) {
        m_mapLabels = on;
        QSettings().setValue("netmap/showCallsigns", on);   // persist the preference
        if (m_mapMode) redraw();
    });
    QPushButton *reflow = new QPushButton("Re-layout", this);
    reflow->setToolTip("Forget manual positions and auto-place by grid again");
    connect(reflow, &QPushButton::clicked, this, [this]() { m_savedPos.clear(); m_firstFit = true; redraw(); });
    QPushButton *refresh = new QPushButton("Refresh", this);
    connect(refresh, &QPushButton::clicked, this, &NetMapWindow::refreshRequested);
    // ⛶ — ENFORCED maximize/restore. Asks the WM first; 300 ms later checks
    // whether the window actually grew, and if the WM ignored the request
    // (the field case: titlebar AND showMaximized() both dead) it sets the
    // screen geometry itself — which nothing can refuse. Every step lands in
    // mesh25/window.log so the station can tell us WHY.
    QPushButton *maxBtn = new QPushButton("⛶", this);
    maxBtn->setFixedWidth(30);
    maxBtn->setToolTip("Maximize / restore — forced if the window manager refuses "
                       "(steps logged to " + QString(mesh25::dataDir()).replace(QDir::homePath(), "~") + "/window.log)");
    connect(maxBtn, &QPushButton::clicked, this, [this]() {
        const QRect scr = screen() ? screen()->availableGeometry() : QRect();
        logWin(QString("⛶ clicked: state=%1 geom=%2x%3 screen=%4x%5")
               .arg(int(windowState())).arg(width()).arg(height())
               .arg(scr.width()).arg(scr.height()));
        const bool looksMax = scr.isValid()
            && width() >= scr.width() - 8 && height() >= scr.height() - 48;
        if (isMaximized() || looksMax) {                       // → restore
            if (!m_normalRect.isValid())
                m_normalRect = QRect(scr.x() + 40, scr.y() + 40, 640, 520);
            setWindowState(windowState() & ~Qt::WindowMaximized);
            setGeometry(m_normalRect);
            logWin(QString("restored -> %1x%2").arg(width()).arg(height()));
            return;
        }
        m_normalRect = geometry();                             // to come back to
        setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowMaximized);
        QTimer::singleShot(300, this, [this, scr]() {
            logWin(QString("300ms after request: state=%1 geom=%2x%3")
                   .arg(int(windowState())).arg(width()).arg(height()));
            if (!scr.isValid()) return;
            if (width() < scr.width() - 8 || height() < scr.height() - 48) {
                // The WM ignored the state change. Do it the blunt way.
                setWindowState(windowState() & ~Qt::WindowMaximized);
                setGeometry(scr);
                logWin(QString("WM REFUSED -> forced geom %1x%2")
                       .arg(scr.width()).arg(scr.height()));
                if (!m_maxWarned) {
                    m_maxWarned = true;
                    QMessageBox::information(this, "Window manager refused",
                        "The window manager ignored the maximize request, so the "
                        "window was resized to fill the screen by force.\n\n"
                        "The trace is in " + QString(mesh25::dataDir()).replace(QDir::homePath(), "~") + "/window.log "
                        "— send that file back so the real cause gets fixed.");
                }
            }
        });
    });
    bar->addWidget(zout);
    bar->addWidget(zin);
    bar->addWidget(zfit);
    bar->addWidget(m_scaleCombo);
    bar->addWidget(meBtn);
    bar->addWidget(trailBtn);
    bar->addWidget(m_objBtn);
    bar->addWidget(linkBtn);
    bar->addWidget(m_gridBtn);
    bar->addWidget(m_grayBtn);
    bar->addWidget(m_mapBtn);
    // Which tilesets this node has — same catalog the downloader shows.
    m_tilesBtn = new QPushButton("\U0001F5C2 Tiles", this);
    m_tilesBtn->setToolTip("List the offline map tilesets installed on this node");
    m_tilesBtn->setCheckable(true);              // orange while a tileset is pinned
    connect(m_tilesBtn, &QPushButton::clicked, this, [this] {
        showTilesetList();                       // modal — state is right after it
        m_tilesBtn->setChecked(!m_mapPinned.isEmpty());
    });
    bar->addWidget(m_tilesBtn);
    QPushButton *dlAreaBtn = new QPushButton("⬇ Area", this);
    dlAreaBtn->setToolTip("Download this area's map tiles for offline use (SHTF prep): "
                          "the current view, zoomed in to the depth you choose.");
    connect(dlAreaBtn, &QPushButton::clicked, this, [this]{ downloadArea(); });
    bar->addWidget(dlAreaBtn);
    bar->addWidget(m_labelBtn);
    bar->addWidget(reflow);
    bar->addWidget(refresh);
    bar->addWidget(maxBtn);
    root->addLayout(bar);
    // THE MAP IS THE DEFAULT VIEW: stations at their true positions is what a
    // net is, the force-directed diagram is the specialist tool. No positions
    // yet? drawMap() falls back to the graph by itself. The operator's last
    // choice wins on the next start. (Fired here, with every toolbar button
    // built, so the toggle lambda can enable Calls/ME correctly.)
    if (QSettings().value("netmap/mapMode", true).toBool())
        m_mapBtn->setChecked(true);
    m_view->setRenderHint(QPainter::Antialiasing, true);
    m_view->setDragMode(QGraphicsView::NoDrag);   // drag nodes, not the canvas
    root->addWidget(m_view, 1);
    applyTheme(m_dark);   // default dark canvas
}

// ---- maximize debugging (field 2026-12-10) ---------------------------------
// The titlebar maximize button did nothing on the station — and neither did a
// plain showMaximized(). Trap every window-state message so the log shows
// whether the WM answers at all, refuses, or snaps the state back.
void NetMapWindow::logWin(const QString &line)
{
    const QString dir = mesh25::dataDir();
    QDir().mkpath(dir);
    QFile f(dir + "/window.log");
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream ts(&f);
        ts << QDateTime::currentDateTime().toString("HH:mm:ss.zzz")
           << "  " << line << "\n";
    }
}

void NetMapWindow::changeEvent(QEvent *e)
{
    if (e->type() == QEvent::WindowStateChange) {
        auto *se = static_cast<QWindowStateChangeEvent *>(e);
        logWin(QString("STATE %1 -> %2   geom %3x%4 at %5,%6")
               .arg(int(se->oldState())).arg(int(windowState()))
               .arg(width()).arg(height()).arg(x()).arg(y()));
    }
    QDialog::changeEvent(e);
}

void NetMapWindow::setData(const QVector<Node> &nodes)
{
    m_nodes = nodes;
    recordTrails();
    redraw();
}

void NetMapWindow::setAprsStations(const QVector<Node> &guests)
{
    m_aprsNodes = guests;
    recordTrails();          // their tracks record like anyone's
}

bool NetMapWindow::isAprsGuest(const QString &call) const
{
    for (const Node &g : m_aprsNodes)
        if (g.call.compare(call, Qt::CaseInsensitive) == 0) return true;
    return false;
}

// Append a trail point for every station whose position moved. ~10 m minimum
// spacing filters grid jitter; 2000 points cap a runaway (at smart-beacon
// density that is a full day of driving).
void NetMapWindow::recordTrails()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QVector<Node> all = m_nodes + m_aprsNodes;   // guests track too
    for (const Node &n : all) {
        if (!n.hasPos) continue;
        QVector<TrailPt> &v = m_trails[n.call];
        if (!v.isEmpty()) {
            const TrailPt &last = v.last();
            if (Geo::distanceKm(last.lat, last.lon, n.lat, n.lon) * 1000.0 < 10.0)
                continue;                                  // hasn't moved
        }
        v.append(TrailPt{ now, n.lat, n.lon });
        if (v.size() > 2000) v.remove(0, v.size() - 2000);
        m_trailsDirty = true;
    }
    if (m_trailsDirty && !m_trailSaveTimer) {
        m_trailSaveTimer = new QTimer(this);
        m_trailSaveTimer->setInterval(60000);              // once a minute is plenty
        connect(m_trailSaveTimer, &QTimer::timeout, this, [this] {
            if (m_trailsDirty) saveTrails();
        });
        m_trailSaveTimer->start();
    }
}

NetMapWindow::~NetMapWindow()
{
    if (m_trailsDirty) saveTrails();     // the last minute of walking counts too
}

// Open the map ON the operator: ME centred at a readable neighbourhood zoom
// (~3 km across), not a whole-net fit that can land zoomed way out with ME
// off-centre (field note 2026-12-14). Falls back silently when ME has no
// position yet — the normal first-fit then handles the next populate.
void NetMapWindow::centerOnMe()
{
    if (!m_mapMode || m_mapFile.isEmpty()) return;
    const Node *me = nullptr;
    for (const Node &n : m_nodes)
        if (n.me && n.hasPos) { me = &n; break; }
    if (!me) return;
    const double minLat = me->lat - 0.015, maxLat = me->lat + 0.015;
    const double minLon = me->lon - 0.015, maxLon = me->lon + 0.015;
    const QSizeF vp = m_view->viewport()->size();
    const int ts = std::max(1, m_mapTs);
    int best = m_mapMinZ;
    for (int z = m_mapMaxZ; z >= m_mapMinZ; --z) {
        const double w = (MapTiles::lonToTileX(maxLon, z) - MapTiles::lonToTileX(minLon, z)) * ts;
        const double h = (MapTiles::latToTileY(minLat, z) - MapTiles::latToTileY(maxLat, z)) * ts;
        if (w <= vp.width() * 0.8 && h <= vp.height() * 0.8) { best = z; break; }
    }
    m_mapZoom = best;
    redraw();
    m_view->setTransform(QTransform());   // tiles exactly 1:1
    clearPaperScale();
    m_view->centerOn(MapTiles::lonToTileX(me->lon, best) * ts,
                     MapTiles::latToTileY(me->lat, best) * ts);
    scheduleViewportTiles();
    m_firstFit = false;                   // the opening view is decided
}

void NetMapWindow::showEvent(QShowEvent *e)
{
    QDialog::showEvent(e);
    if (m_shownOnce) return;              // reopening keeps the operator's view
    m_shownOnce = true;
    // After the event loop settles the real viewport size.
    QTimer::singleShot(0, this, [this] { centerOnMe(); });
}

static QString trailsPath()
{
    return mesh25::dataDir() + "/trails.json";
}

// The station's colour: operator-assigned when set, else a stable palette
// pick (same call → same colour, every session, no bookkeeping).
QColor NetMapWindow::stationColor(const QString &call) const
{
    const auto it = m_stationColor.constFind(call);
    if (it != m_stationColor.constEnd()) return it.value();
    static const QColor kPalette[] = {
        QColor("#e23b3b"), QColor("#2b7de9"), QColor("#1f8f4a"), QColor("#e07c24"),
        QColor("#8e44ad"), QColor("#0097a7"), QColor("#c2185b"), QColor("#7a6a1f"),
    };
    return kPalette[qHash(call) % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

void NetMapWindow::saveStationColors()
{
    QStringList out;
    for (auto it = m_stationColor.constBegin(); it != m_stationColor.constEnd(); ++it)
        out << it.key() + "=" + it.value().name();
    QSettings().setValue("netmap/stationColors", out);
}

// { "VA2OPS-7": [[ms,lat,lon], ...], ... } — compact, one array per station.
void NetMapWindow::saveTrails()
{
    QJsonObject root;
    for (auto it = m_trails.constBegin(); it != m_trails.constEnd(); ++it) {
        QJsonArray pts;
        for (const TrailPt &p : it.value())
            pts.append(p.shaky ? QJsonArray{ (double) p.ms, p.lat, p.lon, 1 }
                               : QJsonArray{ (double) p.ms, p.lat, p.lon });
        if (!pts.isEmpty()) root.insert(it.key(), pts);
    }
    QDir().mkpath(QFileInfo(trailsPath()).absolutePath());
    QFile f(trailsPath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    f.close();
    m_trailsDirty = false;
}

void NetMapWindow::loadTrails()
{
    QFile f(trailsPath());
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        QVector<TrailPt> v;
        for (const QJsonValue &pv : it.value().toArray()) {
            const QJsonArray a = pv.toArray();
            if (a.size() >= 3)
                v.append(TrailPt{ (qint64) a[0].toDouble(), a[1].toDouble(),
                                  a[2].toDouble(),
                                  a.size() >= 4 && a[3].toInt() != 0 });
        }
        if (!v.isEmpty()) m_trails.insert(it.key(), v);
    }
}

// The track lines, drawn UNDER the pins (tiles -10 < trails -5 < nodes).
// Cosmetic pens: constant screen width at every zoom. Colour is stable per
// callsign so a station keeps its trail colour across redraws and sessions.
void NetMapWindow::drawTrails(int z, int ts)
{
    if (m_trailShow.isEmpty()) return;
    // An explicit from/to range (forensic view) replaces the rolling window.
    const bool ranged = m_trailFromMs > 0 && m_trailToMs > m_trailFromMs;
    const qint64 cutoff = ranged ? m_trailFromMs
        : (m_trailWindowMin > 0
           ? QDateTime::currentMSecsSinceEpoch() - (qint64) m_trailWindowMin * 60000
           : 0);
    for (const QString &call : m_trailShow) {
        const QVector<TrailPt> all = m_trails.value(call);
        QVector<QPointF> pts;
        QVector<TrailPt> kept;                     // parallel: the record behind each dot
        for (const TrailPt &p : all) {
            if (p.ms < cutoff) continue;
            if (ranged && p.ms > m_trailToMs) continue;
            pts.append(QPointF(MapTiles::lonToTileX(p.lon, z) * ts,
                               MapTiles::latToTileY(p.lat, z) * ts));
            kept.append(p);
        }
        if (pts.size() < 2) continue;
        QPainterPath path(pts.first());
        for (int i = 1; i < pts.size(); ++i) path.lineTo(pts[i]);
        QColor col = stationColor(call);
        col.setAlpha(200);
        QPen pen(col, 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        pen.setCosmetic(true);                     // same width at every zoom
        QGraphicsPathItem *it = new QGraphicsPathItem(path);
        it->setPen(pen);
        it->setZValue(-5);
        m_scene->addItem(it);
        // A small dot per beacon point: the trail also shows WHERE each
        // report arrived, not just the line between them. Each dot CARRIES
        // its beacon record — a click pops it up (see showTrailPoint).
        for (int i = 0; i < pts.size(); ++i) {
            const QPointF &p = pts.at(i);
            const bool shaky = kept.at(i).shaky;
            // A shaky point (GPS was rejecting garbage around it) draws as a
            // hollow amber ring: visibly "handle with care", still clickable.
            QGraphicsEllipseItem *d = shaky
                ? new QGraphicsEllipseItem(p.x() - 3, p.y() - 3, 6, 6)
                : new QGraphicsEllipseItem(p.x() - 2, p.y() - 2, 4, 4);
            if (shaky) {
                d->setBrush(Qt::NoBrush);
                QPen wp(QColor(Mesh25Theme::accent()), 1.6);
                wp.setCosmetic(true);
                d->setPen(wp);
            } else {
                d->setBrush(QBrush(col));
                d->setPen(Qt::NoPen);
            }
            d->setZValue(-4.5);
            d->setData(1, QStringLiteral("trail"));
            d->setData(2, call);
            d->setData(3, (qlonglong) kept.at(i).ms);
            d->setData(4, kept.at(i).lat);
            d->setData(5, kept.at(i).lon);
            d->setData(6, shaky);
            m_scene->addItem(d);
        }
    }
}

// --- SAR objects on the map ---------------------------------------------------
// Evidence markers from the engine: everyone's objects, placed by anyone on the
// net (or by this operator through the ⌖ Object button). The engine owns the
// store and the radio side; this draws what it is given.

void NetMapWindow::setObjects(const QVariantList &objs)
{
    m_objects = objs;
    if (isVisible() && m_mapMode) redraw();
}

void NetMapWindow::drawObjects(int z, int ts)
{
    for (const QVariant &v : m_objects) {
        const QVariantMap o = v.toMap();
        const double lat = o.value("lat").toDouble(), lon = o.value("lon").toDouble();
        if (lat == 0.0 && lon == 0.0) continue;
        const QPointF p(MapTiles::lonToTileX(lon, z) * ts,
                        MapTiles::latToTileY(lat, z) * ts);
        // Orange diamond — distinct from round station pins and trail dots.
        QPolygonF dia;
        dia << QPointF(p.x(), p.y() - 7) << QPointF(p.x() + 7, p.y())
            << QPointF(p.x(), p.y() + 7) << QPointF(p.x() - 7, p.y());
        QGraphicsPolygonItem *d = new QGraphicsPolygonItem(dia);
        d->setBrush(QBrush(QColor(Mesh25Theme::accent())));
        d->setPen(QPen(m_dark ? QColor("#14161A") : QColor("#ffffff"), 1.2));
        d->setZValue(-1.0);                       // over trails, under the pins
        d->setData(1, QStringLiteral("obj"));
        d->setData(2, o.value("id").toString());
        d->setCursor(Qt::PointingHandCursor);
        m_scene->addItem(d);
        // The object type under the diamond, in a small pill.
        QGraphicsSimpleTextItem *t = new QGraphicsSimpleTextItem(o.value("type").toString());
        QFont f = t->font(); f.setPointSize(9); f.setBold(true); t->setFont(f);
        t->setBrush(QBrush(QColor("#10140f")));
        const QRectF r = t->boundingRect().adjusted(-3, -1, 3, 1);
        QGraphicsRectItem *pill = new QGraphicsRectItem(r);
        pill->setBrush(QBrush(QColor(255, 213, 128, 230)));
        pill->setPen(QPen(QColor(Mesh25Theme::accent()), 0.8));
        pill->setZValue(-1.0);
        t->setParentItem(pill);
        pill->setPos(p.x() - r.center().x(), p.y() + 10 - r.top());
        m_scene->addItem(pill);
    }
}

// Place mode: the operator clicked the spot — turn the click back into lat/lon
// and open the catalog dialog.
void NetMapWindow::mapClickedForObject(const QPointF &scenePos)
{
    m_placingObject = false;
    if (m_objBtn) m_objBtn->setChecked(false);    // resets the cursor too
    if (m_mapZoom < 0 || m_mapTs <= 0) return;
    const double lon = MapTiles::tileXToLon(scenePos.x() / m_mapTs, m_mapZoom);
    const double lat = MapTiles::tileYToLat(scenePos.y() / m_mapTs, m_mapZoom);
    promptNewObject(lat, lon);
}

void NetMapWindow::promptNewObject(double lat, double lon)
{
    QDialog dlg(this);
    dlg.setWindowTitle("Place SAR object");
    dlg.setStyleSheet("QComboBox, QLineEdit { border: 1px solid #888; border-radius: 3px;"
                      " padding: 3px; }"
                      " QComboBox:focus, QLineEdit:focus { border: 1px solid " + Mesh25Theme::accent() + "; }");
    QVBoxLayout *v = new QVBoxLayout(&dlg);
    QLabel *where = new QLabel(QString("Position: %1, %2")
        .arg(QString::number(lat, 'f', 5), QString::number(lon, 'f', 5)), &dlg);
    v->addWidget(where);
    QFormLayout *form = new QFormLayout();
    QComboBox *cat = new QComboBox(&dlg);
    QComboBox *typ = new QComboBox(&dlg);
    // The ACTIVE library: the organization's objects-catalog.json when present,
    // else the built-in LiaisonSAR list. Re-read on every open — the Object
    // Library manager may have just changed it.
    const mesh25::SarCatalogData cdata =
        mesh25::sarLoadCatalog(ObjectManagerDialog::catalogPath());
    for (const mesh25::SarCategory &c : cdata.categories) cat->addItem(c.name);
    auto fillTypes = [typ, cat, cdata] {
        typ->clear();
        if (cat->currentIndex() >= 0 && cat->currentIndex() < cdata.categories.size())
            for (const mesh25::SarType &t : cdata.categories.at(cat->currentIndex()).types)
                typ->addItem(t.name);
    };
    fillTypes();
    QObject::connect(cat, &QComboBox::currentIndexChanged, &dlg, fillTypes);
    QLineEdit *notes = new QLineEdit(&dlg);
    notes->setMaxLength(120);
    notes->setPlaceholderText("notes (optional) — colour, condition, context…");
    form->addRow("Category:", cat);
    form->addRow("Object:", typ);
    form->addRow("Notes:", notes);
    v->addLayout(form);
    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    v->addWidget(bb);
    if (dlg.exec() != QDialog::Accepted || typ->currentText().isEmpty()) return;
    emit objectAdded(cat->currentText(), typ->currentText(), lat, lon, notes->text());
}

// An object diamond was clicked: pop its record — what, who found it (first
// name from the local license DB when on file), when, where, notes — with a
// net-wide delete link.
void NetMapWindow::showObjectMarker(QGraphicsItem *it)
{
    if (!it) return;
    const QString id = it->data(2).toString();
    QVariantMap o;
    for (const QVariant &v : m_objects) {
        const QVariantMap m = v.toMap();
        if (m.value("id").toString() == id) { o = m; break; }
    }
    if (o.isEmpty()) return;
    if (m_bubble) { delete m_bubble; m_bubble = nullptr; }

    const QString foundBy = o.value("foundBy").toString();
    const CallsignInfo info = m_calls.lookup(foundBy);
    QString who = foundBy.toHtmlEscaped();
    if (info.found && !info.name.isEmpty())
        who += " (" + info.name.section(' ', 0, 0).toHtmlEscaped() + ")";
    const QString when = QDateTime::fromMSecsSinceEpoch(o.value("ts").toLongLong())
                             .toString("yyyy-MM-dd HH:mm:ss");
    const QString where = QString("%1, %2")
        .arg(QString::number(o.value("lat").toDouble(), 'f', 5),
             QString::number(o.value("lon").toDouble(), 'f', 5));
    QString html = QString("<b>%1</b> — %2<br>found by %3<br>%4<br>%5")
        .arg(o.value("type").toString().toHtmlEscaped(),
             o.value("category").toString().toHtmlEscaped(),
             who, when.toHtmlEscaped(), where.toHtmlEscaped());
    const QString notes = o.value("notes").toString();
    if (!notes.isEmpty()) html += "<br><i>" + notes.toHtmlEscaped() + "</i>";
    html += QString("<br><a style=\"color:#f87171\" href=\"mesh25-objdel:%1\">"
                    "delete this object</a>").arg(id);

    QGraphicsTextItem *txt = new QGraphicsTextItem;
    txt->setHtml(html);
    QFont tf = txt->font(); tf.setPointSize(10); txt->setFont(tf);
    txt->setDefaultTextColor(m_dark ? QColor("#e8f5ee") : QColor("#141414"));
    // TextSelectableByMouse is REQUIRED for the link to be clickable here:
    // with LinksAccessibleByMouse alone the text control IGNORES the mouse
    // press, the ClosableBubble underneath grabs it (and closes), and the
    // release never reaches the link — linkActivated can never fire.
    txt->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::TextSelectableByMouse);
    QObject::connect(txt, &QGraphicsTextItem::linkActivated, this, [this](const QString &u) {
        const QString pre = QStringLiteral("mesh25-objdel:");
        if (u.startsWith(pre)) {
            const QString oid = u.mid(pre.size());
            if (QMessageBox::question(this, "Delete object",
                    "Delete this object for EVERY station on the net?") == QMessageBox::Yes) {
                hideOperatorBubble();
                emit objectDeleted(oid);
            }
            return;
        }
        QDesktopServices::openUrl(QUrl(u));
    });

    const QRectF tb = txt->boundingRect();
    const qreal pad = 8;
    const qreal closeW = 16;
    const qreal boxW = tb.width() + 2 * pad + closeW;
    const qreal boxH = tb.height() + 2 * pad;
    QPainterPath path;
    path.addRoundedRect(QRectF(0, 0, boxW, boxH), 7, 7);
    ClosableBubble *box = new ClosableBubble(path, this);     // click anywhere → close
    box->setBrush(QBrush(m_dark ? QColor(18, 28, 22, 242) : QColor(255, 255, 255, 242)));
    box->setPen(QPen(QColor(Mesh25Theme::accent()), 1.3));                // objects wear orange
    txt->setParentItem(box);
    txt->setPos(pad, pad);

    QGraphicsSimpleTextItem *x = new QGraphicsSimpleTextItem("✕", box);
    QFont xf = x->font(); xf.setPointSize(10); xf.setBold(true); x->setFont(xf);
    x->setBrush(QBrush(m_dark ? QColor("#9dbfad") : QColor("#5a6b60")));
    x->setPos(boxW - closeW, 3);

    const QPointF at = it->sceneBoundingRect().center();
    box->setPos(at.x() + 12, at.y() - boxH - 8);
    m_scene->addItem(box);
    m_bubble = box;
}

// --- Node helpers -----------------------------------------------------------

const NetMapWindow::Node *NetMapWindow::findNode(const QString &call) const
{
    for (const auto &n : m_nodes) if (n.call == call) return &n;
    return nullptr;
}

bool NetMapWindow::isSelf(const QString &call) const
{
    const Node *n = findNode(call);
    return n && n->me;
}

// OFFLINE operator lookup → a floating info bubble next to the node. No internet,
// no QRZ: reads LiaisonOS's own license database (CallsignDb).
void NetMapWindow::showOperator(const QString &call)
{
    // One bubble at a time.
    if (m_bubble) { delete m_bubble; m_bubble = nullptr; }

    const CallsignInfo info = m_calls.lookup(call);
    QString body;
    if (info.found) {
        body = info.name.isEmpty() ? "(no name on file)" : info.name;
        if (!info.location.isEmpty()) body += "<br>" + info.location.toHtmlEscaped();
    } else {
        body = m_calls.available() ? "not in callsign database"
                                   : "callsign database not installed";
    }

    QGraphicsTextItem *txt = new QGraphicsTextItem;
    // The info box names the system (field 2026-12-11): a click must tell
    // which radio a station used — unsigned APRS guest or Mesh25 member.
    const QString kind = isAprsGuest(call)
        ? QStringLiteral("APRS station — unsigned")
        : QStringLiteral("Mesh25 station");
    txt->setHtml(QString("<b>%1</b> <i>· %2</i><br>%3")
                     .arg(call.toHtmlEscaped(), kind, body));
    QFont tf = txt->font(); tf.setPointSize(10); txt->setFont(tf);
    txt->setDefaultTextColor(m_dark ? QColor("#e8f5ee") : QColor("#141414"));

    const QRectF tb = txt->boundingRect();
    const qreal pad = 8;
    const qreal closeW = 16;                 // room for the ✕ at the top-right
    const qreal boxW = tb.width() + 2 * pad + closeW;
    const qreal boxH = tb.height() + 2 * pad;
    QPainterPath path;
    path.addRoundedRect(QRectF(0, 0, boxW, boxH), 7, 7);
    ClosableBubble *box = new ClosableBubble(path, this);     // click anywhere → close
    box->setBrush(QBrush(m_dark ? QColor(18, 28, 22, 242) : QColor(255, 255, 255, 242)));
    box->setPen(QPen(QColor(Mesh25Theme::accent()), 1.3));
    txt->setParentItem(box);
    txt->setPos(pad, pad);

    // ✕ close affordance, top-right.
    QGraphicsSimpleTextItem *x = new QGraphicsSimpleTextItem("✕", box);
    QFont xf = x->font(); xf.setPointSize(10); xf.setBold(true); x->setFont(xf);
    x->setBrush(QBrush(m_dark ? QColor("#9dbfad") : QColor("#5a6b60")));
    x->setPos(boxW - closeW, 3);

    // Place it just up-and-right of the node (fall back to scene centre).
    QPointF at = m_scene->sceneRect().center();
    for (QGraphicsItem *it : m_scene->items()) {
        if (it->data(0).toString() == call) { at = it->pos(); break; }
    }
    box->setPos(at.x() + 18, at.y() - boxH - 10);

    m_scene->addItem(box);
    m_bubble = box;
}

// A trail dot was clicked: pop the beacon record it carries — callsign, the
// operator's first name (local license DB, the same files et-logger reads;
// not on file → a QRZ.com link, the online fallback), timestamp, lat/lon.
void NetMapWindow::showTrailPoint(QGraphicsItem *dot)
{
    if (!dot) return;
    const QString call = dot->data(2).toString();
    const qint64  ms   = dot->data(3).toLongLong();
    const double  lat  = dot->data(4).toDouble();
    const double  lon  = dot->data(5).toDouble();
    if (call.isEmpty() || !ms) return;

    if (m_bubble) { delete m_bubble; m_bubble = nullptr; }

    const CallsignInfo info = m_calls.lookup(call);
    QString who;
    if (info.found && !info.name.isEmpty()) {
        who = info.name.section(' ', 0, 0).toHtmlEscaped();   // the first name
    } else {
        const QString base = call.section('-', 0, 0).toUpper();   // QRZ wants no SSID
        who = QString("<a style=\"color:" + Mesh25Theme::accent() + "\" href=\"https://www.qrz.com/db/%1\">"
                      "look up on QRZ.com</a>").arg(base);
    }
    const QString when = QDateTime::fromMSecsSinceEpoch(ms)
                             .toString("yyyy-MM-dd HH:mm:ss");
    const QString where = QString("%1, %2")
        .arg(QString::number(lat, 'f', 5), QString::number(lon, 'f', 5));

    QGraphicsTextItem *txt = new QGraphicsTextItem;
    QString html = QString("<b>%1</b><br>%2<br>%3<br>%4")
                 .arg(call.toHtmlEscaped(), who, when.toHtmlEscaped(),
                      where.toHtmlEscaped());
    if (dot->data(6).toBool())
        html += Mesh25Theme::themed(QStringLiteral("<br><span style=\"color:#FFA500\">⚠ GPS was "
                               "struggling here — position may be off</span>"));
    txt->setHtml(html);
    QFont tf = txt->font(); tf.setPointSize(10); txt->setFont(tf);
    txt->setDefaultTextColor(m_dark ? QColor("#e8f5ee") : QColor("#141414"));
    // Same as the object bubble: without TextSelectableByMouse the press is
    // ignored, the bubble grabs it, and the link can never activate.
    txt->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::TextSelectableByMouse);
    QObject::connect(txt, &QGraphicsTextItem::linkActivated,
                     [](const QString &u) { QDesktopServices::openUrl(QUrl(u)); });

    const QRectF tb = txt->boundingRect();
    const qreal pad = 8;
    const qreal closeW = 16;
    const qreal boxW = tb.width() + 2 * pad + closeW;
    const qreal boxH = tb.height() + 2 * pad;
    QPainterPath path;
    path.addRoundedRect(QRectF(0, 0, boxW, boxH), 7, 7);
    ClosableBubble *box = new ClosableBubble(path, this);     // click anywhere → close
    box->setBrush(QBrush(m_dark ? QColor(18, 28, 22, 242) : QColor(255, 255, 255, 242)));
    box->setPen(QPen(stationColor(call), 1.3));               // wears the trail colour
    txt->setParentItem(box);
    txt->setPos(pad, pad);

    QGraphicsSimpleTextItem *x = new QGraphicsSimpleTextItem("✕", box);
    QFont xf = x->font(); xf.setPointSize(10); xf.setBold(true); x->setFont(xf);
    x->setBrush(QBrush(m_dark ? QColor("#9dbfad") : QColor("#5a6b60")));
    x->setPos(boxW - closeW, 3);

    const QPointF at = dot->sceneBoundingRect().center();
    box->setPos(at.x() + 12, at.y() - boxH - 8);
    m_scene->addItem(box);
    m_bubble = box;
}

void NetMapWindow::hideOperatorBubble()
{
    if (m_bubble) { delete m_bubble; m_bubble = nullptr; }
}

// Lightweight callsign popup shown while hovering a pin on the map.
void NetMapWindow::showHoverCallsign(const QString &call, const QPointF &at)
{
    hideHoverCallsign();
    // The hover names the system too: one glance says what radio is behind it.
    QGraphicsSimpleTextItem *t = new QGraphicsSimpleTextItem(
        isAprsGuest(call) ? call + QStringLiteral(" · APRS") : call);
    QFont f = t->font(); f.setPointSize(11); f.setBold(true); t->setFont(f);
    t->setBrush(QBrush(QColor("#10140f")));
    const QRectF r = t->boundingRect().adjusted(-4, -2, 4, 2);
    QGraphicsRectItem *pill = new QGraphicsRectItem(r);
    pill->setBrush(QBrush(QColor(255, 255, 255, 225)));
    pill->setPen(QPen(QColor(Mesh25Theme::accent()), 0.8));
    pill->setZValue(6);
    pill->setPos(at.x() + 10, at.y() - r.height() - 10);
    t->setParentItem(pill);
    t->setPos(r.left() + 4, r.top() + 2);
    m_scene->addItem(pill);
    m_hover = pill;
}

void NetMapWindow::hideHoverCallsign()
{
    if (m_hover) { delete m_hover; m_hover = nullptr; }
}

void NetMapWindow::applyTheme(bool dark)
{
    m_dark = dark;
    // The window owns its whole look: themed window bg/text, a themed canvas,
    // and ALWAYS-green buttons (base + hover), so they're visible on both themes.
    const QString winBg = dark ? "#111111" : "#f2f2f2";
    const QString text  = dark ? "#eeeeee" : "#141414";
    setStyleSheet(QString(
        "QDialog, QWidget { background: %1; color: %2; }"
        "QLabel { background: transparent; color: %2; }"
        "QPushButton { background: " + Mesh25Theme::mid() + "; border: none; padding: 6px 12px; color: #fff; font-weight: bold; }"
        "QPushButton:hover { background: " + Mesh25Theme::accent() + "; }"
        // An ACTIVE toggle wears the accent (field 2026-12-10): green = off,
        // orange = this tool is on right now.
        "QPushButton:checked { background: " + Mesh25Theme::accent() + "; color: #14161A; }"
        "QPushButton:checked:hover { background: #ffb733; }"
        "QPushButton:disabled { background: #555; color: #999; }").arg(winBg, text));
    if (m_view)
        m_view->setStyleSheet(dark ? "background:#0b0b0b; border:1px solid #222;"
                                   : "background:#ffffff; border:1px solid #cccccc;");
    redraw();   // re-render so node labels use the right text colour
}

// Lock this window to one view: the graph window (Network ▸ Network map) and
// the map window (main-view Map button) are separate windows since 2026-12-10.
void NetMapWindow::setFixedMode(bool mapMode)
{
    m_fixedMode = true;
    setWindowTitle(QString(mapMode ? "Mesh25 — Map" : "Mesh25 — Network graph") + (mesh25::instanceName().isEmpty() ? QString() : QStringLiteral("  [") + mesh25::instanceLabel() + QStringLiteral("]")));
    if (m_mapBtn) {
        // The toggled lambda does the whole mode switch (tool visibility
        // included) and must run at least once AFTER m_fixedMode is set —
        // force a transition even when the state already matches.
        if (m_mapBtn->isChecked() == mapMode)
            m_mapBtn->setChecked(!mapMode);
        m_mapBtn->setChecked(mapMode);
        m_mapBtn->hide();                // no toggling a locked window
    }
}

void NetMapWindow::redraw()
{
    // Remember dragged positions — graph mode only (map mode is geographic).
    // Check what the SCENE holds, not just the mode flag: on a map→graph
    // toggle the flag flips BEFORE this redraw, and harvesting the still-map
    // scene pinned every station at web-mercator coordinates (millions of
    // pixels) — the graph then fit a galactic box and showed dust.
    if (!m_mapMode && !m_sceneIsMap) {
        for (QGraphicsItem *it : m_scene->items()) {
            const QVariant d = it->data(0);
            if (d.isValid()) m_savedPos[d.toString()] = it->pos();
        }
    }
    m_scene->clear();
    m_bubble = nullptr;   // was owned by the scene; cleared above
    m_hover  = nullptr;
    // Tile pixmaps were owned by the scene too — drop the bookkeeping with
    // them or m_tileItems is left holding dangling pointers.
    m_tileItems.clear();
    m_tilesShown.clear();
    m_gridItems.clear();  // graticule items were scene-owned too

    if (m_nodes.isEmpty()) { m_scene->setSceneRect(0, 0, 560, 420); return; }

    if (m_mapMode && m_tiles.available())
        drawMap();
    else
        drawGraph();
}

// Nodes + edges, shared by both views (pos is in scene coordinates). Stations
// absent from `pos` are skipped (map view omits gridless ones).
void NetMapWindow::placeNodes(const QMap<QString, QPointF> &pos, bool attachedLabels)
{
    bool haveSelf = false; double selfLat = 0, selfLon = 0;
    for (const Node &n : m_nodes)
        if (n.me && n.hasPos) { haveSelf = true; selfLat = n.lat; selfLon = n.lon; break; }

    QMap<QString, NodeItem *> items;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qreal R = m_mapMode ? 9.0 : 14.0;   // point markers on the map (screen-sized:
                                              // they ignore the view transform, so they
                                              // stay this size however wide the fit)
    for (const Node &n : m_nodes) {
        if (!pos.contains(n.call)) continue;
        NodeItem *node = new NodeItem(n.call, R, this, m_mapMode);   // push-pin on the map
        const qint64 ageMin = n.lastHeard ? (now - n.lastHeard) / 60000 : 0;
        QColor fill = n.me ? QColor(Mesh25Theme::accent())
                    : n.twoHop ? QColor("#b085f5")            // reached through a relay
                    : ageMin < 10 ? QColor("#6cb6ff")
                    : ageMin < 30 ? QColor("#e0a33a")
                                  : QColor("#888888");
        // An operator-assigned colour wins: the pin matches the trail, the
        // station is identifiable at a glance across the whole ops picture.
        if (m_stationColor.contains(n.call)) fill = m_stationColor.value(n.call);
        node->setBrush(QBrush(fill));
        node->setPen(QPen(QColor("#111")));
        node->setPos(pos[n.call]);
        // Map view: a pin keeps the SAME size on screen whatever the zoom or
        // the first-fit scale — scene-sized pins vanished when the view fit a
        // wide area. The tip stays exactly on the location.
        if (m_mapMode) node->setFlag(QGraphicsItem::ItemIgnoresTransformations, true);
        m_scene->addItem(node);
        items[n.call] = node;

        // Graph view attaches a label to the node; map view draws de-overlapped
        // labels with leader lines separately (placeMapLabels).
        if (attachedLabels) {
            QString text = n.me ? (n.call + " (you)") : n.call;
            if (!n.me && haveSelf && n.hasPos) {
                const int km = (int) std::lround(Geo::distanceKm(selfLat, selfLon, n.lat, n.lon));
                text += QString("  (%1 km)").arg(km);
            }
            if (n.twoHop && !n.via.isEmpty()) text += "  via " + n.via.join(", ");
            QGraphicsSimpleTextItem *lbl = new QGraphicsSimpleTextItem(text, node);
            lbl->setBrush(QBrush(QColor(m_dark ? "#eee" : "#141414")));
            QFont lf = lbl->font(); lf.setPointSize(11); lf.setBold(n.me); lbl->setFont(lf);
            lbl->setPos(R + 3, -R);
        }
    }

    // Who-hears-whom lines. In map view the operator can turn them off —
    // over a trail the mesh web is noise; the graph view IS the topology, so
    // there they always draw.
    if (m_mapMode && !m_mapLinks) return;
    for (const Node &n : m_nodes) {
        NodeItem *a = items.value(n.call, nullptr);
        if (!a) continue;
        for (const QString &nb : n.neighbors) {
            NodeItem *b = items.value(nb, nullptr);
            if (!b) continue;
            EdgeItem *e = new EdgeItem(a, b);
            m_scene->addItem(e);
            a->addEdge(e);
            b->addEdge(e);
        }
    }
}

void NetMapWindow::drawGraph()
{
    m_sceneIsMap = false;               // the scene now holds graph-canvas coordinates
    if (m_attrib) m_attrib->hide();     // attribution applies to the map view only
    if (m_fetchNote) m_fetchNote->hide();
    if (m_fetchBar) m_fetchBar->hide();
    const int W = 560, H = 420, M = 40;
    QMap<QString, QPointF> pos;

    const int nTot = (int) m_nodes.size();

    // 2. Seed, then relax with a force-directed pass.
    //    Operator-dragged nodes are PINNED. Others are seeded geographically
    //    (Maidenhead grid → lat/lon) when any node has a grid, else on a ring,
    //    then spread by a spring layout so stations sharing a grid square (same
    //    lat/lon) or lacking one don't stack on a single pixel.
    QVector<int> withPos;
    for (int i = 0; i < nTot; ++i) if (m_nodes[i].hasPos) withPos.append(i);

    double minLat = 1e9, maxLat = -1e9, minLon = 1e9, maxLon = -1e9;
    for (int i : withPos) {
        minLat = std::min(minLat, m_nodes[i].lat); maxLat = std::max(maxLat, m_nodes[i].lat);
        minLon = std::min(minLon, m_nodes[i].lon); maxLon = std::max(maxLon, m_nodes[i].lon);
    }
    const double latSpan = std::max(0.01, maxLat - minLat);
    const double lonSpan = std::max(0.01, maxLon - minLon);

    QRandomGenerator *rng = QRandomGenerator::global();
    QVector<QPointF> P(nTot);
    QVector<bool>    pin(nTot, false);
    for (int i = 0; i < nTot; ++i) {
        const Node &nd = m_nodes[i];
        // Honor operator placement — but only positions that belong to THIS
        // canvas: a saved point far outside it is map-coordinate residue from
        // an earlier session's bug, not a human choice. Drop it, re-seed.
        if (m_savedPos.contains(nd.call)
            && QRectF(-W, -H, 3 * W, 3 * H).contains(m_savedPos[nd.call])) {
            P[i] = m_savedPos[nd.call];
            pin[i] = true;
        } else if (nd.hasPos && !withPos.isEmpty()) { // geographic seed + jitter
            double x = M + (nd.lon - minLon) / lonSpan * (W - 2 * M);
            double y = M + (maxLat - nd.lat) / latSpan * (H - 2 * M);   // north up
            x += rng->bounded(-10, 11); y += rng->bounded(-10, 11);     // split same-grid stacks
            P[i] = QPointF(x, y);
        } else {                                       // no grid → ring seed
            double a = (2 * M_PI * i) / nTot;
            P[i] = QPointF(W / 2.0 + (std::min(W, H) / 2.0 - M) * std::cos(a),
                           H / 2.0 + (std::min(W, H) / 2.0 - M) * std::sin(a));
        }
    }

    // Undirected edge index pairs from the neighbor lists (springs).
    QMap<QString, int> indexOf;
    for (int i = 0; i < nTot; ++i) indexOf[m_nodes[i].call] = i;
    QVector<QPair<int, int>> edges;
    for (int i = 0; i < nTot; ++i)
        for (const QString &nb : m_nodes[i].neighbors) {
            int j = indexOf.value(nb, -1);
            if (j >= 0 && j != i) edges.append(qMakePair(i, j));
        }

    // Fruchterman-Reingold: all-pairs repulsion + edge attraction + mild gravity.
    const double k = std::sqrt((double) W * H / std::max(1, nTot)) * 0.85;  // ideal spacing
    const QPointF centre(W / 2.0, H / 2.0);
    double temp = W / 8.0;
    const int ITERS = 300;
    QVector<QPointF> disp(nTot);
    for (int it = 0; it < ITERS; ++it) {
        for (int i = 0; i < nTot; ++i) disp[i] = QPointF(0, 0);
        for (int i = 0; i < nTot; ++i)
            for (int j = i + 1; j < nTot; ++j) {
                QPointF d = P[i] - P[j];
                double len = std::hypot(d.x(), d.y());
                if (len < 0.01) {                       // coincident → nudge apart
                    d = QPointF(rng->bounded(2.0) - 1.0, rng->bounded(2.0) - 1.0);
                    len = std::hypot(d.x(), d.y()) + 0.01;
                }
                const QPointF u = d / len;
                const double f = (k * k) / len;
                disp[i] += u * f; disp[j] -= u * f;
            }
        for (const auto &e : edges) {
            QPointF d = P[e.first] - P[e.second];
            double len = std::hypot(d.x(), d.y());
            if (len < 0.01) continue;
            const QPointF u = d / len;
            const double f = (len * len) / k;
            disp[e.first] -= u * f; disp[e.second] += u * f;
        }
        for (int i = 0; i < nTot; ++i) disp[i] += (centre - P[i]) * 0.012;   // keep loners in frame
        for (int i = 0; i < nTot; ++i) {
            if (pin[i]) continue;
            double len = std::hypot(disp[i].x(), disp[i].y());
            if (len > 0.01) P[i] += disp[i] / len * std::min(len, temp);
        }
        temp *= 0.97;   // cool
    }

    for (int i = 0; i < nTot; ++i) pos[m_nodes[i].call] = P[i];

    placeNodes(pos);

    m_scene->setSceneRect(m_scene->itemsBoundingRect().adjusted(-40, -40, 40, 40));
    if (m_firstFit && isVisible() && !m_nodes.isEmpty()) {
        m_view->fitInView(m_scene->sceneRect(), Qt::KeepAspectRatio);
        // Don't let a tiny/clustered net blow nodes up huge, nor a wide net make
        // them microscopic — clamp the transform to a readable range.
        double s = m_view->transform().m11();
        if (s > 1.6)  m_view->scale(1.6 / s, 1.6 / s);   // cap zoom-in
        if (s < 0.45) m_view->scale(0.45 / s, 0.45 / s); // floor zoom-out (stay visible)
        m_firstFit = false;
    }
}

// --- Map view: offline .mbtiles basemap, nodes at true lat/lon --------------
// Map view. Scene coordinates are ABSOLUTE web-mercator pixels at m_mapZoom, so
// the whole world is one coordinate space: nodes sit at their true lat/lon and
// tiles are lazily rendered for whatever the window currently shows (pan/zoom
// load more). The tileset + initial zoom are chosen once per data/toggle.
void NetMapWindow::drawMap()
{
    double minLat = 1e9, maxLat = -1e9, minLon = 1e9, maxLon = -1e9;
    int npos = 0;
    for (const Node &n : m_nodes)
        if (n.hasPos) {
            minLat = std::min(minLat, n.lat); maxLat = std::max(maxLat, n.lat);
            minLon = std::min(minLon, n.lon); maxLon = std::max(maxLon, n.lon);
            ++npos;
        }
    if (npos == 0) { drawGraph(); return; }
    m_sceneIsMap = true;                // the scene now holds web-mercator coordinates

    // Alone, or a tight cluster: pad the box so the opening view shows real
    // map around the station, not a 200 m square of one street.
    if (maxLat - minLat < 0.02) { const double c = (minLat + maxLat) / 2; minLat = c - 0.05; maxLat = c + 0.05; }
    if (maxLon - minLon < 0.02) { const double c = (minLon + maxLon) / 2; minLon = c - 0.05; maxLon = c + 0.05; }

    // Choose the provider + initial zoom once (kept across pans; reset on
    // toggle/±). Pinned source wins; else OpenStreetMap.
    if (m_mapZoom < 0 || m_mapFile.isEmpty()) {
        m_mapFile = m_mapPinned.isEmpty() ? m_tiles.defaultFile() : m_mapPinned;
        if (m_mapFile.isEmpty()) { drawGraph(); return; }
        // Fit the stations (4 tiles/side), then open THREE levels wider and
        // never above z12: a zoomed-out opening shows context, needs only a
        // handful of tiles (fast even on a cold cache), and the operator can
        // always zoom in.
        const int kOpenMaxZ = 12;
        int zmin = 1, zmax = 19;
        m_tiles.zoomRange(m_mapFile, zmin, zmax);
        m_mapZoom = zmin;
        for (int z = zmax; z >= zmin; --z)
            if ((int)std::floor(MapTiles::lonToTileX(maxLon, z)) - (int)std::floor(MapTiles::lonToTileX(minLon, z)) < 4
             && (int)std::floor(MapTiles::latToTileY(minLat, z)) - (int)std::floor(MapTiles::latToTileY(maxLat, z)) < 4) {
                m_mapZoom = z;
                break;
            }
        m_mapZoom = std::max(zmin, std::min(m_mapZoom - 3, kOpenMaxZ));
        m_mapMinZ = zmin;
        m_mapMaxZ = zmax;

        // Probe the tile pixel size ONCE per chosen file, here with the file.
        // m_mapTs is the scale of the whole coordinate space: probing on every
        // redraw let a cache with mixed-size tiles (an old polluted one)
        // answer 256 on one redraw and 512 on the next, re-projecting the
        // entire map between two zoom steps.
        const double pLon = (minLon + maxLon) / 2, pLat = (minLat + maxLat) / 2;
        const QImage probe = m_tiles.tile(m_mapFile, m_mapZoom,
                                          (int)std::floor(MapTiles::lonToTileX(pLon, m_mapZoom)),
                                          (int)std::floor(MapTiles::latToTileY(pLat, m_mapZoom)));
        if (!probe.isNull() && probe.width() > 0) m_mapTs = probe.width();
        else if (const int cts = m_tiles.tileSize(m_mapFile)) m_mapTs = cts;
        else m_mapTs = 256;
    }
    const int z = m_mapZoom;
    const int ts = m_mapTs;
    updateScaleCombo();   // the scales list mirrors the chosen tileset + zoom

    // Project nodes to absolute world pixels at z, then draw nodes/edges.
    QMap<QString, QPointF> pos;
    for (const Node &n : m_nodes)
        if (n.hasPos)
            pos[n.call] = QPointF(MapTiles::lonToTileX(n.lon, z) * ts,
                                  MapTiles::latToTileY(n.lat, z) * ts);
    // A second-hop station with no grid of its own: pin it beside the station
    // that hears it (spread around it), linked to it - so the net shows whole.
    {
        QMap<QString, int> around;
        for (const Node &n : m_nodes) {
            // Also a roster station heard only through a relay (no beacon from
            // it reaches us, so no grid): same treatment, beside who hears it.
            if (n.hasPos || n.via.isEmpty()) continue;
            for (const QString &v : n.via)
                if (pos.contains(v)) {
                    const int k = around[v]++;
                    const double ang = 0.6 + k * 1.1;
                    pos[n.call] = pos[v] + QPointF(std::cos(ang) * 60.0, std::sin(ang) * 60.0);
                    break;
                }
        }
    }
    // Worst case: stations almost on top of each other. Spread the pin tips so no
    // pin hides another, springing back toward the true point; for any pin pushed
    // off its spot, drop a small marker on the true location + a leader line.
    QVector<QString> calls; QVector<QPointF> tp, dp;
    for (auto it = pos.constBegin(); it != pos.constEnd(); ++it) { calls << it.key(); tp << it.value(); dp << it.value(); }
    const double minSep = 24.0;   // px between tips so heads don't overlap
    for (int iter = 0; iter < 120; ++iter) {
        QVector<QPointF> d(dp.size(), QPointF(0, 0));
        for (int i = 0; i < dp.size(); ++i)
            for (int j = i + 1; j < dp.size(); ++j) {
                QPointF v = dp[i] - dp[j];
                double len = std::hypot(v.x(), v.y());
                if (len >= minSep) continue;
                if (len < 0.01) { v = QPointF(std::cos(i * 2.2), std::sin(i * 2.2)); len = 1; }
                const QPointF u = v / len;
                const double push = (minSep - len) / 2.0;
                d[i] += u * push; d[j] -= u * push;
            }
        for (int i = 0; i < dp.size(); ++i) d[i] += (tp[i] - dp[i]) * 0.05;   // spring to true point
        for (int i = 0; i < dp.size(); ++i) dp[i] += d[i];
    }
    QMap<QString, QPointF> shown;
    for (int i = 0; i < calls.size(); ++i) {
        shown[calls[i]] = dp[i];
        if ((dp[i] - tp[i]).manhattanLength() > 3.0) {   // pin was moved off its spot
            QGraphicsLineItem *ln = new QGraphicsLineItem(QLineF(tp[i], dp[i]));
            ln->setPen(QPen(QColor(30, 30, 30, 150), 1.0)); ln->setZValue(-0.5);
            m_scene->addItem(ln);
            QGraphicsEllipseItem *dot = new QGraphicsEllipseItem(tp[i].x() - 2, tp[i].y() - 2, 4, 4);
            dot->setBrush(QBrush(QColor(30, 30, 30, 200))); dot->setPen(Qt::NoPen); dot->setZValue(-0.4);
            m_scene->addItem(dot);
        }
    }
    drawTrails(z, ts);                             // tracks under the pins
    drawObjects(z, ts);                            // SAR objects over the tracks
    placeNodes(shown, /*attachedLabels=*/false);   // push-pins + edges; callsign on hover
    if (m_mapLabels) placeMapLabels(shown);        // …or always-on de-overlapped callsign labels

    // APRS guests (PLAN-aprs.md): the same push-pin as everyone, in APRS
    // YELLOW — the colour is the tell, the info box says the rest. No label
    // (hover pops the callsign), no edges; an operator-assigned colour wins,
    // same rule as mesh pins.
    for (const Node &g : m_aprsNodes) {
        if (!g.hasPos) continue;
        NodeItem *it = new NodeItem(g.call, 9.0, this, /*pin=*/true, /*aprs=*/true);
        it->setBrush(QBrush(m_stationColor.value(g.call, QColor("#FFD60A"))));
        it->setPen(QPen(QColor("#111")));
        it->setPos(QPointF(MapTiles::lonToTileX(g.lon, z) * ts,
                           MapTiles::latToTileY(g.lat, z) * ts));
        it->setFlag(QGraphicsItem::ItemIgnoresTransformations, true);
        m_scene->addItem(it);
    }

    // Whole world is the scene; fit the window to the node box with margin.
    const double worldPx = std::pow(2.0, z) * ts;
    m_scene->setSceneRect(0, 0, worldPx, worldPx);
    const double x0 = MapTiles::lonToTileX(minLon, z) * ts, x1 = MapTiles::lonToTileX(maxLon, z) * ts;
    const double y0 = MapTiles::latToTileY(maxLat, z) * ts, y1 = MapTiles::latToTileY(minLat, z) * ts;
    QRectF nodeRect(QPointF(x0, y0), QPointF(x1, y1));
    const double pad = std::max({ nodeRect.width(), nodeRect.height(), (double) ts }) * 0.6;
    if (m_firstFit && isVisible()) {
        m_view->fitInView(nodeRect.adjusted(-pad, -pad, pad, pad), Qt::KeepAspectRatio);
        // Tiles are meant to show near 1:1 on screen. Fitting a wide box at a
        // high zoom level would otherwise land on a microscopic scale: the
        // viewport then spans hundreds of tiles (the 400-tile clamp blanks
        // everything but the centre) and fetching crawls. Clamp the scale —
        // the viewport is then always a handful of tiles, at every zoom —
        // and keep the stations centred.
        const double s = m_view->transform().m11();
        if (s < 0.75 || s > 1.6) {
            const double want = s < 0.75 ? 0.75 : 1.6;
            m_view->scale(want / s, want / s);
            m_view->centerOn(nodeRect.center());
        }
        m_firstFit = false;
    }

    m_tilesShown.clear();        // scene was cleared by redraw(); re-fill for the view
    ensureViewportTiles();

    // Provider attribution — required whenever an online-cache source draws.
    const QString att = m_tiles.attributionFor(m_mapFile);
    if (!m_attrib) {
        // Parent to the VIEWPORT, not the view: view coordinates include the
        // scrollbars/frame, which pushed the label partly out of sight.
        m_attrib = new QLabel(m_view->viewport());
        m_attrib->setStyleSheet("background: rgba(255,255,255,180); color:#222;"
                                "padding:1px 4px; font-size:10px;");
        m_attrib->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    m_attrib->setText(att);
    m_attrib->setVisible(!att.isEmpty());
    if (!att.isEmpty()) {
        m_attrib->adjustSize();
        m_attrib->move(m_view->viewport()->width() - m_attrib->width() - 4,
                       m_view->viewport()->height() - m_attrib->height() - 4);
        m_attrib->raise();
    }
}

// Render the raster tiles covering the currently-visible scene area (+margin).
// Called on first draw and whenever the view pans / resizes / zooms.
void NetMapWindow::ensureViewportTiles()
{
    if (!m_mapMode || m_mapFile.isEmpty()) return;
    const int z = m_mapZoom, ts = m_mapTs;
    QRectF vis = m_view->mapToScene(m_view->viewport()->rect()).boundingRect();
    const double m = ts * 0.5;
    vis.adjust(-m, -m, m, m);

    const int maxIdx = (1 << z) - 1;
    int x0 = std::max(0, (int)std::floor(vis.left()   / ts));
    int x1 = std::min(maxIdx, (int)std::floor(vis.right()  / ts));
    int y0 = std::max(0, (int)std::floor(vis.top()    / ts));
    int y1 = std::min(maxIdx, (int)std::floor(vis.bottom() / ts));
    if (x1 < x0 || y1 < y0) return;

    // Too many tiles to draw at once (zoomed way out): shrink the range around
    // the view centre rather than drawing NOTHING — a blank map reads as a
    // broken app. We still render the middle of what the operator is looking at.
    const int kMaxTiles = 400;
    if ((qint64)(x1 - x0 + 1) * (y1 - y0 + 1) > kMaxTiles) {
        const int side = std::max(1, (int)std::floor(std::sqrt((double)kMaxTiles)));
        const int cx = (int)std::floor(vis.center().x() / ts);
        const int cy = (int)std::floor(vis.center().y() / ts);
        const int half = side / 2;
        x0 = std::max(x0, cx - half); x1 = std::min(x1, x0 + side - 1);
        y0 = std::max(y0, cy - half); y1 = std::min(y1, y0 + side - 1);
    }

    // Pinned online-cache source + fetching allowed: stand the fetcher up so
    // missing viewport tiles below can be pulled and stored on the fly.
    const bool wantFetch = m_fetchOnline && m_tiles.isCacheSource(m_mapFile);
    {
        // Log the gate once per state change — the first thing to read in
        // tilefetch.log when "it does not even try".
        static QString lastGate;
        const QString gate = QString("gate: file=%1 fetchOnline=%2 isCacheSource=%3 force=%4 -> %5")
                .arg(m_mapFile).arg(m_fetchOnline).arg(m_tiles.isCacheSource(m_mapFile))
                .arg(m_forceFetch).arg(wantFetch ? "FETCHING ALLOWED" : "FETCHING BLOCKED");
        if (gate != lastGate) { lastGate = gate; TileFetcher::log(gate); }
    }
    if (wantFetch) {
        if (!m_fetch) {
            m_fetch = new TileFetcher(this);
            connect(m_fetch, &TileFetcher::tileStored, this, [this](int fz, int fx, int fy) {
                // The miss was recorded in m_tilesShown; forget it so the
                // coalesced re-pass actually draws the tile just stored. A
                // re-downloaded tile may already be on screen: drop the old
                // pixmap so the fresh one takes its place (not stacks on it).
                const QString k = QString::number(fz) + "/" + QString::number(fx)
                                + "/" + QString::number(fy);
                m_tilesShown.remove(k);
                auto it = m_tileItems.find(k);
                if (it != m_tileItems.end()) {
                    m_scene->removeItem(it.value());
                    delete it.value();
                    m_tileItems.erase(it);
                }
                scheduleViewportTiles();
            });
            connect(m_fetch, &TileFetcher::cacheTrouble, this,
                    [this](const QString &file, const QString &why) {
                // A cache that cannot be written: say it ONCE, in the
                // operator's face, with a decision — never again a silent
                // "0% and nothing happens" afternoon.
                if (m_cacheWarned.contains(file)) return;
                m_cacheWarned.insert(file);
                const QString label = m_tiles.labelFor(file);
                const auto r = QMessageBox::warning(this, "Map cache problem",
                    label + " cannot save downloaded tiles:\n\n" + why +
                    "\n\nFile: " + file +
                    "\n\nStart a FRESH cache for this provider now? The broken "
                    "file is kept beside it (renamed .broken-…), nothing is "
                    "deleted — and tiles re-download as you pan while online.",
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
                if (r != QMessageBox::Yes) return;
                QString err;
                if (!m_tiles.recreateCache(file, &err)) {
                    QMessageBox::warning(this, "Map cache",
                                         "Could not recreate it: " + err);
                    return;
                }
                m_cacheWarned.remove(file);      // the fresh db earns a fresh warning
                if (m_fetch) m_fetch->reopenStore();
                m_tilesShown.clear();
                m_refetched.clear();
                if (m_mapMode) { redraw(); scheduleViewportTiles(); }
            });
            connect(m_fetch, &TileFetcher::resumed, this, [this] {
                // Back from the offline back-off: the fetch queue was dropped,
                // so forget recorded misses and re-request the viewport.
                m_tilesShown.clear();
                scheduleViewportTiles();
            });
            connect(m_fetch, &TileFetcher::status, this, [this](const QString &msg, bool problem) {
                if (!m_fetchNote) {
                    m_fetchNote = new QLabel(m_view->viewport());
                    m_fetchNote->setAttribute(Qt::WA_TransparentForMouseEvents);
                    m_fetchNoteHide = new QTimer(this);
                    m_fetchNoteHide->setSingleShot(true);
                    connect(m_fetchNoteHide, &QTimer::timeout, m_fetchNote, &QWidget::hide);
                }
                m_fetchNote->setStyleSheet(problem
                    ? "background:#5c1a1a; color:#ffd6d6; border:1px solid #cc4444;"
                      "border-radius:4px; padding:2px 6px;"
                    : "background:rgba(20,20,20,160); color:#dddddd;"
                      "border-radius:4px; padding:2px 6px;");
                m_fetchNote->setText(msg);
                m_fetchNote->adjustSize();
                m_fetchNote->move(8, 8);
                m_fetchNote->show();
                m_fetchNote->raise();
                if (problem) m_fetchNoteHide->stop();   // red stays until it works again
                else m_fetchNoteHide->start(3000);      // progress info fades out
            });
            connect(m_fetch, &TileFetcher::progress, this, [this](int done, int total) {
                if (!m_fetchBar) {
                    m_fetchBar = new QProgressBar(m_view->viewport());
                    m_fetchBar->setFixedSize(220, 15);
                    m_fetchBar->setAlignment(Qt::AlignCenter);
                    m_fetchBar->setFormat("%p%  (%v / %m tiles)");
                    m_fetchBar->setStyleSheet(
                        "QProgressBar { background: rgba(20,20,20,160); color: #ffffff;"
                        "               border: 1px solid #666666; border-radius: 3px;"
                        "               font-size: 10px; }"
                        "QProgressBar::chunk { background: " + Mesh25Theme::accent() + "; border-radius: 2px; }");
                    m_fetchBar->setAttribute(Qt::WA_TransparentForMouseEvents);
                }
                m_fetchBar->setMaximum(qMax(1, total));
                m_fetchBar->setValue(qMin(done, total));
                const bool active = total > 0 && done < total && m_mapMode;
                m_fetchBar->setVisible(active);
                if (active) {
                    m_fetchBar->move(8, (m_fetchNote && m_fetchNote->isVisible())
                                            ? m_fetchNote->height() + 12 : 8);
                    m_fetchBar->raise();
                }
            });
        }
        for (const MapTiles::CacheSource &s : m_tiles.cacheSources())
            if (s.file == m_mapFile) { m_fetch->setSource(s); break; }
    }

    // Evict tiles that have scrolled out of the (margined) view, so panning
    // around does not accumulate decoded pixmaps forever.
    for (auto it = m_tileItems.begin(); it != m_tileItems.end(); ) {
        const QRectF r(it.value()->pos(), QSizeF(ts, ts));
        if (vis.intersects(r)) { ++it; continue; }
        m_scene->removeItem(it.value());
        delete it.value();
        m_tilesShown.remove(it.key());
        it = m_tileItems.erase(it);
    }

    // Keep the attribution glued to the bottom-right of the VISIBLE area —
    // this runs on every pan/resize pass, so a window resize can never leave
    // it stranded half outside the view.
    if (m_attrib && m_attrib->isVisible())
        m_attrib->move(m_view->viewport()->width() - m_attrib->width() - 4,
                       m_view->viewport()->height() - m_attrib->height() - 4);

    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx) {
            // Key includes the zoom level: a stale key from another zoom must
            // never suppress a tile at the current one.
            const QString key = QString::number(z) + "/" + QString::number(tx)
                              + "/" + QString::number(ty);
            // Repair mode: whatever the cache holds for this tile, fetch the
            // online copy once this session — it is stored and replaces the
            // drawn one on arrival. The cached tile still draws first below,
            // so the map never goes blank while it heals.
            if (m_forceOnline && wantFetch && m_fetch->canFetch()
                && !m_refetched.contains(key)) {
                m_refetched.insert(key);
                m_fetch->request(z, tx, ty, true);
            }
            if (m_tilesShown.contains(key)) continue;
            m_tilesShown.insert(key);
            const QImage img = m_tiles.tile(m_mapFile, z, tx, ty);
            // Force pass ("Re-download view"): re-fetch even tiles the cache
            // already holds — the stored copy may be wrong (polluted cache).
            if (m_forceFetch && wantFetch && m_fetch->canFetch())
                m_fetch->request(z, tx, ty, true);
            if (img.isNull()) {
                if (wantFetch && m_fetch->canFetch()) m_fetch->request(z, tx, ty);
                continue;
            }
            QImage draw = img;
            if (m_mapGray)                       // ◧ Gray: basemap in grayscale
                draw = draw.convertToFormat(QImage::Format_Grayscale8);
            // Render every tile ONE PIXEL oversize so neighbours overlap.
            // Two birds: a stored tile of another pixel size (a polluted
            // cache mixing 256 and 512 tiles) lands exactly in its cell, and
            // the hairline on every tile border is gone — at a fractional
            // desktop scale (HiDPI) or on a scaled tile, smooth edge sampling
            // blended each border with the EMPTY scene behind it (field
            // 2026-12-10: "a very thin line on all tiles").
            if (draw.width() != ts + 1)
                draw = draw.scaled(ts + 1, ts + 1,
                                   Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            QGraphicsPixmapItem *pm = new QGraphicsPixmapItem(QPixmap::fromImage(draw));
            pm->setPos(tx * ts, ty * ts);
            pm->setZValue(-10);
            pm->setTransformationMode(Qt::SmoothTransformation);
            m_scene->addItem(pm);
            m_tileItems.insert(key, pm);
        }
    m_forceFetch = false;        // one forced pass per "Re-download view" click

    // Map furniture rides the same pass: it must follow every pan/zoom/resize.
    ensureGraticule(vis);
}

// Grid over the visible map ("Lines vert./horiz." from the YAAC days), two
// flavours: a lat/lon graticule, or the UTM kilometre grid SAR teams navigate
// by. Regenerated on every tile pass so it follows pan and zoom. Lines span
// the margined tile area; labels stay pinned to the viewport edges.
void NetMapWindow::ensureGraticule(const QRectF &vis)
{
    for (QGraphicsItem *it : std::as_const(m_gridItems)) {
        m_scene->removeItem(it);
        delete it;
    }
    m_gridItems.clear();
    if (!m_gridMode || !m_mapMode || m_mapZoom < 0) return;
    const int z = m_mapZoom, ts = m_mapTs;
    const QRectF vp = m_view->mapToScene(m_view->viewport()->rect()).boundingRect();
    if (m_gridMode == 2) { ensureUtmGrid(vis, vp); return; }   // ⌗ Grid: UTM
    const double lon0 = MapTiles::tileXToLon(vis.left()   / ts, z);
    const double lon1 = MapTiles::tileXToLon(vis.right()  / ts, z);
    const double lat0 = MapTiles::tileYToLat(vis.bottom() / ts, z);  // bottom = south
    const double lat1 = MapTiles::tileYToLat(vis.top()    / ts, z);
    if (lon1 <= lon0 || lat1 <= lat0) return;
    // A step from a 1-2.5-5 ladder giving at least 3 lines across the wider span.
    const double span = std::max(lon1 - lon0, lat1 - lat0);
    double step = 45.0;
    static const double ladder[] = { 30, 15, 10, 5, 2, 1, 0.5, 0.25, 0.1, 0.05,
                                     0.025, 0.01, 0.005, 0.0025, 0.001, 0.0005 };
    for (double s : ladder)
        if (span / s >= 3.0) { step = s; break; }
    // Field 2026-12-10: "so thin I can barely see it", then "impossible to
    // read" — solid line colour, 1.4 px width, and every number sits on its
    // own solid plate (an outline alone drowns on a busy map).
    const QColor lc = m_dark ? QColor(150, 190, 240, 200) : QColor(30, 70, 130, 190);
    QFont lf; lf.setPointSize(10); lf.setBold(true);
    auto label = [&](const QString &s, const QPointF &at) {
        QGraphicsSimpleTextItem *t = new QGraphicsSimpleTextItem(s);
        t->setFont(lf);
        t->setBrush(m_dark ? QColor("#eaf3ff") : QColor("#10263f"));
        QGraphicsRectItem *bg =
            new QGraphicsRectItem(t->boundingRect().adjusted(-3, -1, 3, 1));
        bg->setBrush(m_dark ? QColor(10, 16, 24, 205) : QColor(255, 255, 255, 215));
        bg->setPen(Qt::NoPen);
        bg->setZValue(-9.4);
        bg->setPos(at);
        t->setParentItem(bg);                     // dies with its plate
        m_scene->addItem(bg);
        m_gridItems << bg;
        return bg;
    };
    const int dec = step >= 1.0 ? 0
                  : std::min(4, (int)std::ceil(-std::log10(step) - 1e-9));
    auto fmt = [dec](double v, QChar pos, QChar neg) {
        return QString::number(std::abs(v), 'f', dec) + QChar(0x00B0)
               + (v >= 0 ? pos : neg);
    };
    QPen pen(lc, 1.4);
    pen.setCosmetic(true);                        // same width at any view scale
    for (double lon = std::ceil(lon0 / step) * step; lon <= lon1 + 1e-12; lon += step) {
        const double x = MapTiles::lonToTileX(lon, z) * ts;
        QGraphicsLineItem *ln = new QGraphicsLineItem(x, vis.top(), x, vis.bottom());
        ln->setPen(pen); ln->setZValue(-9.5);     // above tiles, under trails
        m_scene->addItem(ln); m_gridItems << ln;
        label(fmt(lon, 'E', 'W'), QPointF(x + 3, vp.top() + 3));
    }
    for (double lat = std::ceil(lat0 / step) * step; lat <= lat1 + 1e-12; lat += step) {
        const double y = MapTiles::latToTileY(lat, z) * ts;
        QGraphicsLineItem *ln = new QGraphicsLineItem(vis.left(), y, vis.right(), y);
        ln->setPen(pen); ln->setZValue(-9.5);
        m_scene->addItem(ln); m_gridItems << ln;
        label(fmt(lat, 'N', 'S'), QPointF(vp.left() + 3, y + 3));
    }
}

// The UTM kilometre grid (⌗ Grid: UTM) — what a SAR team actually navigates
// by. One zone: the one under the view centre; near a zone boundary the next
// zone's grid differs by design, exactly like the seam on paper topo maps.
// Lines are drawn as short polylines because a UTM gridline is slightly
// rotated and curved on a web-mercator screen. Conversion: UtmGrid.h (WGS84,
// verified against PROJ to sub-millimetre).
void NetMapWindow::ensureUtmGrid(const QRectF &vis, const QRectF &vp)
{
    const int z = m_mapZoom, ts = m_mapTs;
    const QPointF cc = vp.center();
    const double clat = MapTiles::tileYToLat(cc.y() / ts, z);
    const double clon = MapTiles::tileXToLon(cc.x() / ts, z);
    if (clat < -80.0 || clat > 84.0) return;      // UTM is undefined there
    const int zone = mesh25::utmZone(clon);
    const bool south = clat < 0.0;
    // The easting/northing box covering the margined view: its four corners.
    double e0 = 1e18, e1 = -1e18, n0 = 1e18, n1 = -1e18;
    const QPointF corners[4] = { vis.topLeft(), vis.topRight(),
                                 vis.bottomLeft(), vis.bottomRight() };
    for (const QPointF &p : corners) {
        const mesh25::UtmPt u = mesh25::utmFromLatLon(
            MapTiles::tileYToLat(p.y() / ts, z),
            MapTiles::tileXToLon(p.x() / ts, z), zone, south);
        e0 = std::min(e0, u.e); e1 = std::max(e1, u.e);
        n0 = std::min(n0, u.n); n1 = std::max(n1, u.n);
    }
    if (e1 <= e0 || n1 <= n0) return;
    // At least 3 lines across the wider span, from a metric ladder.
    double step = 100000.0;
    static const double mladder[] = { 100000, 50000, 25000, 10000, 5000,
                                      2500, 1000, 500, 250, 100 };
    for (double s : mladder)
        if (std::max(e1 - e0, n1 - n0) / s >= 3.0) { step = s; break; }
    const QColor lc = m_dark ? QColor(150, 190, 240, 200) : QColor(30, 70, 130, 190);
    QFont lf; lf.setPointSize(10); lf.setBold(true);
    QPen pen(lc, 1.4);
    pen.setCosmetic(true);                        // same width at any view scale
    auto scenePt = [&](double E, double N) {
        double la, lo;
        mesh25::utmToLatLon(E, N, zone, south, &la, &lo);
        return QPointF(MapTiles::lonToTileX(lo, z) * ts,
                       MapTiles::latToTileY(la, z) * ts);
    };
    auto label = [&](const QString &s, const QPointF &at) {
        // Text on a solid plate — an outline alone drowns on a busy map.
        QGraphicsSimpleTextItem *t = new QGraphicsSimpleTextItem(s);
        t->setFont(lf);
        t->setBrush(m_dark ? QColor("#eaf3ff") : QColor("#10263f"));
        QGraphicsRectItem *bg =
            new QGraphicsRectItem(t->boundingRect().adjusted(-3, -1, 3, 1));
        bg->setBrush(m_dark ? QColor(10, 16, 24, 205) : QColor(255, 255, 255, 215));
        bg->setPen(Qt::NoPen);
        bg->setZValue(-9.4);
        bg->setPos(at);
        t->setParentItem(bg);                     // dies with its plate
        m_scene->addItem(bg);
        m_gridItems << bg;
        return bg;
    };
    auto km = [step](double v) {                  // the grid value in km: "548", "548.5"
        return QString::number(v / 1000.0, 'f', step >= 1000.0 ? 0 : 1);
    };
    const int kSeg = 8;
    for (double E = std::ceil(e0 / step) * step; E <= e1; E += step) {
        QPainterPath pp;
        for (int i = 0; i <= kSeg; ++i) {
            const QPointF q = scenePt(E, n0 + (n1 - n0) * i / kSeg);
            if (i == 0) pp.moveTo(q); else pp.lineTo(q);
        }
        QGraphicsPathItem *ln = new QGraphicsPathItem(pp);
        ln->setPen(pen); ln->setZValue(-9.5);     // above tiles, under trails
        m_scene->addItem(ln); m_gridItems << ln;
        // Easting label where the (near-vertical) line meets the top edge.
        label(km(E), QPointF(scenePt(E, n1).x() + 2, vp.top() + 2));
    }
    for (double N = std::ceil(n0 / step) * step; N <= n1; N += step) {
        QPainterPath pp;
        for (int i = 0; i <= kSeg; ++i) {
            const QPointF q = scenePt(e0 + (e1 - e0) * i / kSeg, N);
            if (i == 0) pp.moveTo(q); else pp.lineTo(q);
        }
        QGraphicsPathItem *ln = new QGraphicsPathItem(pp);
        ln->setPen(pen); ln->setZValue(-9.5);
        m_scene->addItem(ln); m_gridItems << ln;
        label(km(N), QPointF(vp.left() + 2, scenePt(e0, N).y() + 2));
    }
    // Zone badge, top-right: zone/band + the square size, so a position read
    // off this grid is complete ("UTM 18T · 1 km grid").
    const QString st = step >= 1000.0 ? QString::number(step / 1000.0) + " km"
                                      : QString::number(step) + " m";
    QGraphicsRectItem *badge = label(
        QString("UTM %1%2 · %3 grid")
            .arg(zone).arg(mesh25::utmBand(clat)).arg(st),
        QPointF(0, 0));
    badge->setPos(vp.right() - badge->boundingRect().width() - 6, vp.top() + 2);
}

// The scales list: TRUE paper scales (field request: like the YAAC widget,
// whose ladder is 1-2-5 per decade — read out of ZoomControl$Scale — merged
// with the 1:25k/1:50k/1:250k topo standards SAR works on). The list is
// fixed; blank selection = free tile zoom.
void NetMapWindow::updateScaleCombo()
{
    if (!m_scaleCombo || m_scaleCombo->count() > 0) return;
    const QSignalBlocker block(m_scaleCombo);
    static const double dens[] = { 5000, 10000, 20000, 25000, 50000, 100000,
                                   250000, 500000, 1000000, 2000000 };
    for (double d : dens) {
        QString g = QString::number((qint64)d);   // thousands groups: 1:25 000
        for (int i = g.size() - 3; i > 0; i -= 3) g.insert(i, QChar(0x202F));
        m_scaleCombo->addItem("1:" + g, d);
    }
    m_scaleCombo->setCurrentIndex(-1);            // free zoom until one is picked
}

// Render the map at a true 1:denom on THIS screen: pick the tile zoom whose
// ground resolution is nearest (log space), then bridge the remaining factor
// with the view transform. 1 cm on the glass is then exactly denom cm of
// ground — the SAR habit of reading distance with a ruler works again.
void NetMapWindow::applyPaperScale(double denom)
{
    if (!m_mapMode || m_mapZoom < 0 || denom <= 0) return;
    const QScreen *scr = screen();
    const double dpi = (scr && scr->physicalDotsPerInch() > 30.0)
                           ? scr->physicalDotsPerInch() : 96.0;
    const double wantMpp = denom * 0.0254 / dpi;  // ground metres per screen px
    const QPointF c = m_view->mapToScene(m_view->viewport()->rect().center());
    const double lat = MapTiles::tileYToLat(c.y() / m_mapTs, m_mapZoom);
    const double lon = MapTiles::tileXToLon(c.x() / m_mapTs, m_mapZoom);
    const double coslat = std::cos(lat * M_PI / 180.0);
    int bestZ = m_mapMinZ;
    double bestErr = 1e18;
    for (int zz = m_mapMinZ; zz <= m_mapMaxZ; ++zz) {
        const double mpp = 40075016.686 * coslat / ((double)(1 << zz) * m_mapTs);
        const double err = std::fabs(std::log(mpp / wantMpp));
        if (err < bestErr) { bestErr = err; bestZ = zz; }
    }
    const double mppZ = 40075016.686 * coslat / ((double)(1 << bestZ) * m_mapTs);
    if (bestZ != m_mapZoom) {
        m_mapZoom = bestZ;
        redraw();
    }
    m_view->setTransform(QTransform::fromScale(mppZ / wantMpp, mppZ / wantMpp));
    m_view->centerOn(MapTiles::lonToTileX(lon, bestZ) * m_mapTs,
                     MapTiles::latToTileY(lat, bestZ) * m_mapTs);
    scheduleViewportTiles();
}

// Back to free tile zoom (wheel, ±, Fit): tiles exactly 1:1, scales list blank.
void NetMapWindow::clearPaperScale()
{
    if (m_view) m_view->setTransform(QTransform());
    if (m_scaleCombo) {
        const QSignalBlocker block(m_scaleCombo);
        m_scaleCombo->setCurrentIndex(-1);
    }
}

// Live coordinate readout, top-centre of the map: lat/lon plus the UTM
// position — the form a position is read over the radio in SAR.
void NetMapWindow::showCursorPos(const QPointF &scenePos)
{
    if (!m_mapMode || m_mapZoom < 0) { hideCursorPos(); return; }
    const double lon = MapTiles::tileXToLon(scenePos.x() / m_mapTs, m_mapZoom);
    const double lat = MapTiles::tileYToLat(scenePos.y() / m_mapTs, m_mapZoom);
    if (lat < -85.0 || lat > 85.0 || lon < -180.0 || lon > 180.0) {
        hideCursorPos();
        return;
    }
    QString txt = QString::number(lat, 'f', 5) + ", " + QString::number(lon, 'f', 5);
    if (lat >= -80.0 && lat <= 84.0) {            // UTM is undefined at the poles
        const int zone = mesh25::utmZone(lon);
        const mesh25::UtmPt u = mesh25::utmFromLatLon(lat, lon, zone, lat < 0);
        txt += QString("  ·  UTM %1%2 %3E %4N")
                   .arg(zone).arg(mesh25::utmBand(lat))
                   .arg(qRound64(u.e)).arg(qRound64(u.n));
    }
    if (!m_cursorPos) {
        m_cursorPos = new QLabel(m_view->viewport());
        m_cursorPos->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_cursorPos->setStyleSheet(
            "QLabel { background: rgba(20,20,20,170); color: #ffffff;"
            "         border-radius: 3px; padding: 2px 8px; font-size: 11px; }");
    }
    m_cursorPos->setText(txt);
    m_cursorPos->adjustSize();
    // Sits BELOW the grid's top-edge numbers, never over them.
    m_cursorPos->move((m_view->viewport()->width() - m_cursorPos->width()) / 2, 28);
    m_cursorPos->show();
    m_cursorPos->raise();
}

void NetMapWindow::hideCursorPos()
{
    if (m_cursorPos) m_cursorPos->hide();
}

// Trails — which stations draw their track, and how far back it stays visible.
// History is recorded for EVERY station from the moment the map runs, so a
// trail can be switched on after the fact and the past is already there.
void NetMapWindow::showTrailsDialog()
{
    QDialog dlg(this);
    dlg.setWindowTitle("Station trails");
    QVBoxLayout *lay = new QVBoxLayout(&dlg);

    QLabel *info = new QLabel(
        "Draw the movement of selected stations from their received beacons — "
        "a line between reports, a dot where each arrived.", &dlg);
    info->setWordWrap(true);
    lay->addWidget(info);

    // Every station we know a position for, with how much history it has.
    QListWidget *list = new QListWidget(&dlg);
    QStringList calls;
    for (const Node &n : m_nodes) if (n.hasPos) calls << n.call;
    for (auto it = m_trails.constBegin(); it != m_trails.constEnd(); ++it)
        if (!calls.contains(it.key())) calls << it.key();
    calls.sort();
    auto swatch = [this](const QString &call) {
        QPixmap px(16, 16);
        px.fill(stationColor(call));
        return QIcon(px);
    };
    for (const QString &c : calls) {
        const int np = m_trails.value(c).size();
        QListWidgetItem *it = new QListWidgetItem(
            c + (np > 1 ? QString("   (%1 points recorded)").arg(np)
                        : QString("   (no movement yet)")), list);
        it->setData(Qt::UserRole, c);
        it->setIcon(swatch(c));
        it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
        it->setCheckState(m_trailShow.contains(c) ? Qt::Checked : Qt::Unchecked);
    }
    lay->addWidget(list);

    // Station colour: the pin and the trail wear it, everywhere.
    QHBoxLayout *colRow = new QHBoxLayout();
    QPushButton *pick = new QPushButton("Set colour…", &dlg);
    pick->setToolTip("Assign a colour to the selected station — its pin and trail use it");
    QPushButton *autoCol = new QPushButton("Auto colour", &dlg);
    autoCol->setToolTip("Back to the automatic colours for the selected station");
    colRow->addWidget(pick);
    colRow->addWidget(autoCol);
    colRow->addStretch(1);
    lay->addLayout(colRow);
    connect(pick, &QPushButton::clicked, &dlg, [this, list, swatch] {
        QListWidgetItem *it = list->currentItem();
        if (!it) return;
        const QString call = it->data(Qt::UserRole).toString();
        const QColor c = QColorDialog::getColor(stationColor(call), list,
                                                "Colour for " + call);
        if (!c.isValid()) return;
        m_stationColor.insert(call, c);
        saveStationColors();
        it->setIcon(swatch(call));
        if (m_mapMode) redraw();
    });
    connect(autoCol, &QPushButton::clicked, &dlg, [this, list, swatch] {
        QListWidgetItem *it = list->currentItem();
        if (!it) return;
        const QString call = it->data(Qt::UserRole).toString();
        m_stationColor.remove(call);
        saveStationColors();
        it->setIcon(swatch(call));
        if (m_mapMode) redraw();
    });

    QHBoxLayout *winRow = new QHBoxLayout();
    winRow->addWidget(new QLabel("Keep visible:", &dlg));
    QComboBox *win = new QComboBox(&dlg);
    win->addItem("15 min", 15);
    win->addItem("30 min", 30);
    win->addItem("1 hour", 60);
    win->addItem("3 hours", 180);
    win->addItem("all session", 0);
    win->setCurrentIndex(std::max(0, win->findData(m_trailWindowMin)));
    winRow->addWidget(win, 1);
    lay->addLayout(winRow);

    // Forensic time range: show only the trail between two moments (an
    // imported walk, one operational period). Overrides "Keep visible" while
    // checked; deliberately NOT persisted across runs.
    QHBoxLayout *rangeRow = new QHBoxLayout();
    QCheckBox *rangeOn = new QCheckBox("Only between:", &dlg);
    rangeOn->setToolTip("Show only trail points inside this time range "
                        "(replaces \"Keep visible\" while checked)");
    QDateTimeEdit *fromEd = new QDateTimeEdit(&dlg);
    QDateTimeEdit *toEd   = new QDateTimeEdit(&dlg);
    for (QDateTimeEdit *e : { fromEd, toEd }) {
        e->setDisplayFormat("yyyy-MM-dd HH:mm");
        e->setCalendarPopup(true);
        // The app themes frame no edit fields: explicit border on both
        // themes, LiaisonOS orange when focused (same as the other dialogs).
        e->setStyleSheet(
            "QDateTimeEdit { border: 1px solid #888; border-radius: 3px;"
            "                padding: 2px 4px; }"
            "QDateTimeEdit:focus { border: 1px solid " + Mesh25Theme::accent() + "; }"
            "QDateTimeEdit:disabled { border: 1px solid #555; }");
    }
    const bool rangeActive = m_trailFromMs > 0 && m_trailToMs > m_trailFromMs;
    fromEd->setDateTime(rangeActive
        ? QDateTime::fromMSecsSinceEpoch(m_trailFromMs)
        : QDateTime(QDate::currentDate(), QTime(0, 0)));
    toEd->setDateTime(rangeActive
        ? QDateTime::fromMSecsSinceEpoch(m_trailToMs)
        : QDateTime::currentDateTime());
    rangeOn->setChecked(rangeActive);
    fromEd->setEnabled(rangeActive);
    toEd->setEnabled(rangeActive);
    connect(rangeOn, &QCheckBox::toggled, &dlg, [fromEd, toEd](bool on) {
        fromEd->setEnabled(on);
        toEd->setEnabled(on);
    });
    rangeRow->addWidget(rangeOn);
    rangeRow->addWidget(fromEd, 1);
    rangeRow->addWidget(new QLabel("and", &dlg));
    rangeRow->addWidget(toEd, 1);
    lay->addLayout(rangeRow);

    QDialogButtonBox *bb = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    QPushButton *clear = bb->addButton("Clear history", QDialogButtonBox::ActionRole);
    clear->setToolTip("Forget every recorded trail point (recording restarts at once)");
    // Every recorded beacon position of the selected station, as a table:
    // when each report arrived, where, and how far it moved — the raw truth
    // behind the trail (and the evidence when a walk beacons too little).
    QPushButton *hist = bb->addButton("Show history", QDialogButtonBox::ActionRole);
    hist->setToolTip("List the recorded beacon positions of the selected station");
    // The Android station logs EVERY GPS fix and TX/no-TX decision to a CSV
    // (exported from its Beacon menu). Importing it here replaces the sparse
    // on-air trail with the full true track — every accepted fix, not just
    // the beacons that made it over RF (field request 2026-12-11).
    QPushButton *imp = bb->addButton("Import GPS log…", QDialogButtonBox::ActionRole);
    imp->setToolTip("Load a mesh25-gpslog CSV exported from the Android station — "
                    "the full GPS track, or only the beacons it transmitted");
    connect(imp, &QPushButton::clicked, &dlg, [this, list] {
        const QString path = QFileDialog::getOpenFileName(list->window(),
            "Import GPS log", QDir::homePath(),
            "GPS log (*.csv);;All files (*)");
        if (path.isEmpty()) return;
        // Two honest views of one outing (field request 2026-12-13): the full
        // track (every accepted fix — where the station REALLY went, dense)
        // or only the TX lines (what the net received — the clean trail).
        QMessageBox mode(list->window());
        mode.setWindowTitle("Import GPS log");
        mode.setText("Import which positions?");
        mode.setInformativeText(
            "Full track — every accepted GPS fix: the true path, dense.\n"
            "Beacons only — just the transmitted positions: what the net saw.");
        QPushButton *fullBtn = mode.addButton("Full track", QMessageBox::AcceptRole);
        QPushButton *bcnBtn  = mode.addButton("Beacons only", QMessageBox::AcceptRole);
        mode.addButton(QMessageBox::Cancel);
        mode.exec();
        if (mode.clickedButton() != fullBtn && mode.clickedButton() != bcnBtn)
            return;
        const bool beaconsOnly = (mode.clickedButton() == bcnBtn);
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QMessageBox::warning(list->window(), "Import GPS log",
                                 "Could not read:\n" + path);
            return;
        }
        QString call;
        QVector<TrailPt> in;
        double klat = 0, klon = 0;  // last kept point (beacons-only 10 m dedupe)
        bool   kOk = false;
        QVector<qint64> rejMs;      // when the receiver emitted rejected garbage
        QVector<qint64> mildMs;     // 50-100 m claims: noise alone, a tell in clusters
        int rejected = 0;
        while (!f.atEnd()) {
            const QString line = QString::fromUtf8(f.readLine()).trimmed();
            if (line.startsWith("# Mesh25 GPS log")) {       // day-file header
                call = line.mid(16).trimmed().toUpper();
                continue;
            }
            if (line.isEmpty() || line.startsWith('#') || line.startsWith("ms,"))
                continue;
            const QStringList c = line.split(',');
            if (c.size() < 6) continue;
            const QString ev = c.at(5);
            if (ev.startsWith("REJ")) {                           // GPS garbage
                ++rejected;
                // Only SEVERE garbage marks the trail as shaky: an impossible
                // jump, or a ghost claiming >=100 m. Mild accuracy rejections
                // (50-100 m) are constant pocket-carry noise — flagging ±30 s
                // around each would amber half of a normal walk.
                const double racc = c.at(4).toDouble();
                bool okR = false;
                const qint64 rms = c.at(0).toLongLong(&okR);
                if (okR) {
                    if (ev == QLatin1String("REJ-JUMP") || racc >= 100.0)
                        rejMs.append(rms);
                    // A LONE mild rejection stays noise, but a CLUSTER of
                    // them is a tell: walk 2026-12-14 06:50-06:52 dragged two
                    // beacons ~15 m off-track with ghosts of only 51-94 m —
                    // under the severe bar, four of them in two minutes.
                    else if (racc >= 50.0)
                        mildMs.append(rms);
                }
                continue;
            }
            if (beaconsOnly && ev != QLatin1String("TX"))
                continue;
            bool okMs = false, okLa = false, okLo = false;
            const qint64 ms  = c.at(0).toLongLong(&okMs);
            const double la  = c.at(2).toDouble(&okLa);
            const double lo  = c.at(3).toDouble(&okLo);
            if (!okMs || !okLa || !okLo || (la == 0.0 && lo == 0.0))
                continue;                                     // grid-only TX etc.
            if (beaconsOnly) {
                // Parked repeats restate the same spot every 5 min: collapse
                // anything under the live recorder's 10 m minimum, so this
                // trail matches what on-air recording would have held.
                if (kOk && Geo::distanceKm(klat, klon, la, lo) * 1000.0 < 10.0)
                    continue;
                klat = la; klon = lo; kOk = true;
            }
            in.append(TrailPt{ ms, la, lo });
        }
        // 2026-12-12 walk: a 20 m multipath drag beaconed with a false 9 m
        // accuracy claim while the SAME receiver spat 135-199 m ghosts seconds
        // around it. The ghosts are the tell — mark every accepted point
        // within 30 s of a rejected fix so the SAR question ("why is that dot
        // off?") is answered by the map: GPS was struggling there.
        if (!rejMs.isEmpty() || !mildMs.isEmpty()) {
            std::sort(rejMs.begin(), rejMs.end());
            std::sort(mildMs.begin(), mildMs.end());
            for (TrailPt &p : in) {
                const auto it = std::lower_bound(rejMs.constBegin(),
                                                 rejMs.constEnd(), p.ms);
                if ((it != rejMs.constEnd() && *it - p.ms <= 30000)
                    || (it != rejMs.constBegin() && p.ms - *(it - 1) <= 30000)) {
                    p.shaky = true;
                    continue;
                }
                // Mild-ghost CLUSTER: two or more 50-100 m rejections within
                // ±45 s of this point — one is pocket noise, a cluster means
                // the receiver was fighting multipath right here.
                const auto lo = std::lower_bound(mildMs.constBegin(),
                                                 mildMs.constEnd(), p.ms - 45000);
                int n = 0;
                for (auto m = lo; m != mildMs.constEnd() && *m <= p.ms + 45000; ++m)
                    ++n;
                if (n >= 2) p.shaky = true;
            }
        }
        if (call.isEmpty() && list->currentItem())
            call = list->currentItem()->data(Qt::UserRole).toString();
        if (call.isEmpty() || in.isEmpty()) {
            QMessageBox::warning(list->window(), "Import GPS log",
                in.isEmpty() ? "No usable positions in this file — is it a "
                               "mesh25-gpslog CSV from the Android station?"
                             : "The file names no callsign and none is "
                               "selected in the list — select the station "
                               "this log belongs to, then import again.");
            return;
        }
        // Merge with what the air already gave us: sort by time, one point
        // per timestamp, newest 2000 kept (same cap as live recording).
        QVector<TrailPt> &v = m_trails[call];
        v += in;
        std::sort(v.begin(), v.end(),
                  [](const TrailPt &a, const TrailPt &b) { return a.ms < b.ms; });
        QVector<TrailPt> out;
        out.reserve(v.size());
        for (const TrailPt &p : v)
            if (out.isEmpty() || p.ms != out.last().ms) out.append(p);
        if (out.size() > 2000) out.remove(0, out.size() - 2000);
        v = out;
        m_trailShow.insert(call);
        m_trailsDirty = true;
        saveTrails();
        for (int i = 0; i < list->count(); ++i) {
            QListWidgetItem *it = list->item(i);
            if (it->data(Qt::UserRole).toString() == call) {
                it->setText(call + QString("   (%1 points recorded)").arg(v.size()));
                it->setCheckState(Qt::Checked);
            }
        }
        if (m_mapMode) redraw();
        QMessageBox::information(list->window(), "Import GPS log",
            QString("%1: %2 positions imported (%3 GPS rejects skipped) — "
                    "the trail now shows %4.")
                .arg(call).arg(in.size()).arg(rejected)
                .arg(beaconsOnly ? QStringLiteral("only the transmitted beacons")
                                 : QStringLiteral("the full track")));
    });
    connect(hist, &QPushButton::clicked, &dlg, [this, list] {
        QListWidgetItem *sel = list->currentItem();
        if (!sel) return;
        const QString call = sel->data(Qt::UserRole).toString();
        const QVector<TrailPt> pts = m_trails.value(call);
        QDialog h(list->window());
        h.setWindowTitle("Beacon history — " + call);
        QVBoxLayout *hl = new QVBoxLayout(&h);
        QLabel *head = new QLabel(pts.isEmpty()
            ? "No movement recorded for " + call + " yet."
            : QString("%1 recorded positions — newest first.").arg(pts.size()), &h);
        head->setWordWrap(true);
        hl->addWidget(head);
        QTableWidget *t = new QTableWidget(pts.size(), 4, &h);
        t->setHorizontalHeaderLabels({"Time", "Latitude", "Longitude", "Moved"});
        t->setEditTriggers(QAbstractItemView::NoEditTriggers);
        t->setSelectionBehavior(QAbstractItemView::SelectRows);
        t->verticalHeader()->setVisible(false);
        for (int i = 0; i < pts.size(); ++i) {
            const int k = pts.size() - 1 - i;            // newest first
            const TrailPt &p = pts.at(k);
            t->setItem(i, 0, new QTableWidgetItem(QDateTime::fromMSecsSinceEpoch(p.ms)
                                                  .toString("yyyy-MM-dd HH:mm:ss")));
            t->setItem(i, 1, new QTableWidgetItem(QString::number(p.lat, 'f', 5)));
            t->setItem(i, 2, new QTableWidgetItem(QString::number(p.lon, 'f', 5)));
            QString moved = QStringLiteral("—");         // the oldest: nothing before it
            if (k > 0) {
                const TrailPt &prev = pts.at(k - 1);
                moved = QString("%1 m").arg(qRound(
                    Geo::distanceKm(prev.lat, prev.lon, p.lat, p.lon) * 1000.0));
            }
            t->setItem(i, 3, new QTableWidgetItem(moved));
        }
        t->horizontalHeader()->setStretchLastSection(true);
        t->resizeColumnsToContents();
        hl->addWidget(t, 1);
        QDialogButtonBox *hb = new QDialogButtonBox(QDialogButtonBox::Close, &h);
        connect(hb, &QDialogButtonBox::rejected, &h, &QDialog::reject);
        hl->addWidget(hb);
        h.resize(520, 560);
        h.exec();
    });
    connect(clear, &QPushButton::clicked, &dlg, [this, list] {
        m_trails.clear();
        m_trailsDirty = true;
        saveTrails();                    // the cleared state is the saved state
        for (int i = 0; i < list->count(); ++i) {
            QListWidgetItem *it = list->item(i);
            it->setText(it->data(Qt::UserRole).toString() + "   (no movement yet)");
        }
    });
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(bb);

    if (dlg.exec() != QDialog::Accepted) return;

    m_trailShow.clear();
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked)
            m_trailShow.insert(list->item(i)->data(Qt::UserRole).toString());
    m_trailWindowMin = win->currentData().toInt();
    if (rangeOn->isChecked() && toEd->dateTime() > fromEd->dateTime()) {
        m_trailFromMs = fromEd->dateTime().toMSecsSinceEpoch();
        m_trailToMs   = toEd->dateTime().toMSecsSinceEpoch();
    } else {
        m_trailFromMs = 0;                 // back to the rolling window
        m_trailToMs   = 0;
    }
    QSettings s;
    s.setValue("netmap/trailMin", m_trailWindowMin);
    s.setValue("netmap/trailCalls", QStringList(m_trailShow.values()).join(','));
    if (m_mapMode) redraw();
}

// The provider list — the shared LiaisonOS tile caches (one db per provider,
// grown on demand while online, shared with YAAC), which one Mesh25 is
// currently drawing, and a way to pin a different one. Picking "Automatic"
// restores the normal choice: OpenStreetMap.
void NetMapWindow::showTilesetList()
{
    QDialog dlg(this);
    dlg.setWindowTitle("Map providers (shared cache)");
    QVBoxLayout *lay = new QVBoxLayout(&dlg);

    QLabel *where = new QLabel(
        "<b>Shared tile cache</b> (grown on demand while online, used by every "
        "LiaisonOS app):<br><tt>" + MapTiles::cacheDir().toHtmlEscaped() + "</tt>", &dlg);
    where->setTextFormat(Qt::RichText);
    where->setWordWrap(true);
    lay->addWidget(where);

    QListWidget *list = new QListWidget(&dlg);
    QListWidgetItem *autoItem = new QListWidgetItem(
        "Automatic — OpenStreetMap (unless you pin another)", list);
    autoItem->setData(Qt::UserRole, QString());
    for (const MapTiles::CacheSource &s : m_tiles.cacheSources()) {
        if (!s.enabled) continue;              // the editor still shows them
        QString text = "🌐 " + s.name;
        const qint64 sz = QFileInfo(s.file).size();
        if (sz > 4096) text += "   (" + QLocale().formattedDataSize(sz) + " cached)";
        else           text += "   (empty — fills as you pan online)";
        if (s.urlTemplate.contains("{api_key}") && s.apiKey.isEmpty())
            text += "   — needs an API key";
        QListWidgetItem *it = new QListWidgetItem(text, list);
        it->setData(Qt::UserRole, s.file);
        if (m_mapPinned == s.file) list->setCurrentItem(it);
    }
    if (m_mapPinned.isEmpty()) list->setCurrentItem(autoItem);
    lay->addWidget(list);

    QCheckBox *fetchBox = new QCheckBox(
        "Fetch missing tiles online (build the shared cache on demand)", &dlg);
    fetchBox->setToolTip("With an online cache pinned: a tile not in the cache is "
                         "downloaded from the provider and stored for ever — the same "
                         "cache YAAC uses. Offline, the map shows what the cache holds.");
    fetchBox->setChecked(m_fetchOnline);
    lay->addWidget(fetchBox);

    QCheckBox *repairBox = new QCheckBox(
        "Repair mode — don't trust the cache: re-download every tile shown "
        "(once per session), store and use the fresh copy", &dlg);
    repairBox->setToolTip("For a polluted cache: the stored tile still draws first so the "
                          "map never goes blank, and the online copy replaces it the moment "
                          "it arrives — the cache heals as you pan. Turn it off once the "
                          "map looks right everywhere (it re-downloads tiles you already have).");
    repairBox->setChecked(m_forceOnline);
    lay->addWidget(repairBox);

    QLabel *inUse = new QLabel(
        m_mapFile.isEmpty() ? QString("Not drawing a map yet.")
                            : ("Currently drawing: <b>" + m_tiles.labelFor(m_mapFile).toHtmlEscaped() + "</b>"),
        &dlg);
    inUse->setTextFormat(Qt::RichText);
    lay->addWidget(inUse);

    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    QPushButton *edit = bb->addButton("Edit sources…", QDialogButtonBox::ActionRole);
    edit->setToolTip("Providers, URL templates and API keys — saved in the shared "
                     "LiaisonOS config, used by YAAC too.");
    bool wantEdit = false;
    connect(edit, &QPushButton::clicked, &dlg, [&] { wantEdit = true; dlg.reject(); });
    QPushButton *redl = bb->addButton("Re-download view", QDialogButtonBox::ActionRole);
    redl->setToolTip("Online cache only: fetch every tile in the current view again and "
                     "replace what the cache holds — repairs a polluted or corrupt area.");
    bool wantRedl = false;
    connect(redl, &QPushButton::clicked, &dlg, [&] { wantRedl = true; dlg.accept(); });
    QPushButton *wipe = bb->addButton("Erase cache…", QDialogButtonBox::ActionRole);
    wipe->setToolTip("Delete every stored tile of the provider selected above and start "
                     "fresh — the heavy cure for a corrupt cache. The file stays (YAAC "
                     "keeps working); tiles re-download as you pan while online.");
    connect(wipe, &QPushButton::clicked, &dlg, [&] {
        QListWidgetItem *sel = list->currentItem();
        const QString f = sel ? sel->data(Qt::UserRole).toString() : QString();
        if (f.isEmpty()) {
            QMessageBox::information(&dlg, "Erase cache",
                                     "Select a provider in the list first (not Automatic).");
            return;
        }
        const QString label = m_tiles.labelFor(f);
        const qint64 sz = QFileInfo(f).size();
        if (QMessageBox::question(&dlg, "Erase cache",
                QString("Delete ALL stored tiles of <b>%1</b> (%2)?<br><br>"
                        "This cache is shared with YAAC/LiaisonSAR — they lose these "
                        "tiles too. While online, tiles re-download as you pan.")
                    .arg(label.toHtmlEscaped(), QLocale().formattedDataSize(sz)),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        QString err;
        if (!m_tiles.wipeCache(f, &err)) {
            QMessageBox::warning(&dlg, "Erase cache", "Failed: " + err.toHtmlEscaped());
            return;
        }
        m_refetched.clear();          // repair mode starts over on a fresh cache
        m_tilesShown.clear();
        if (m_mapMode) redraw();
        QMessageBox::information(&dlg, "Erase cache",
                                 label + " is empty — pan the map while online to refill it.");
    });
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(bb);

    const int rc = dlg.exec();
    if (wantEdit) {
        TileSourcesDialog ed(&m_tiles, this);
        if (ed.exec() == QDialog::Accepted) {
            // An edited URL or a fresh API key must reach a live fetcher.
            if (m_fetch)
                for (const MapTiles::CacheSource &s : m_tiles.cacheSources())
                    if (s.file == m_mapFile) { m_fetch->setSource(s); break; }
            m_tilesShown.clear();
            if (m_mapMode) scheduleViewportTiles();
        }
        showTilesetList();     // back to the provider list, freshly rebuilt
        return;
    }
    if (rc != QDialog::Accepted) return;

    if (fetchBox->isChecked() != m_fetchOnline) {
        m_fetchOnline = fetchBox->isChecked();
        QSettings().setValue("netmap/fetchMissing", m_fetchOnline);
        // Newly enabled: forget recorded misses so the next pass requests them.
        if (m_fetchOnline) { m_tilesShown.clear(); if (m_mapMode) scheduleViewportTiles(); }
    }
    if (repairBox->isChecked() != m_forceOnline) {
        m_forceOnline = repairBox->isChecked();
        QSettings().setValue("netmap/forceOnline", m_forceOnline);
        m_refetched.clear();          // a fresh toggle starts a fresh pass
        if (m_forceOnline) { m_tilesShown.clear(); if (m_mapMode) scheduleViewportTiles(); }
    }
    QListWidgetItem *sel = list->currentItem();
    const QString pick = sel ? sel->data(Qt::UserRole).toString() : QString();
    if (pick != m_mapPinned) {
        m_mapPinned = pick;
        // Force re-selection of the tileset and a fresh fit at the new zoom range.
        m_mapZoom = -1;
        m_mapFile.clear();
        m_firstFit = true;
        if (m_mapMode) redraw();
    }
    // "Re-download view": re-fetch every tile of the visible area of the
    // pinned online cache and overwrite the stored copies.
    if (wantRedl && m_tiles.isCacheSource(m_mapPinned.isEmpty() ? m_mapFile : m_mapPinned)) {
        m_forceFetch = true;
        m_tilesShown.clear();
        if (m_mapMode) scheduleViewportTiles();
    }
}

// No .mbtiles on this node. Rather than a dead button, say where tiles live and
// Pan and resize fire continuously; doing SQLite reads + PNG decodes inline
// stutters the GUI exactly while the operator is dragging. Coalesce into one
// pass shortly after the view settles.
// --------------------------------------------------------------------------
// Offline AREA PRE-FETCH — pick the current view + a zoom depth, download every
// covering tile into the shared cache (SHTF prep). Tiles are fed into the
// bounded, OSM-polite fetcher a few at a time, refilled on a timer as it drains.
// --------------------------------------------------------------------------
void NetMapWindow::downloadArea()
{
    if (!m_mapMode || m_mapZoom < 0 || m_mapFile.isEmpty()) {
        QMessageBox::information(this, tr("Download area"),
            tr("Open the map on a tileset first.")); return;
    }
    if (!m_fetch || !m_fetch->canFetch()) {
        QMessageBox::warning(this, tr("Download area"),
            tr("No online tile source is available (check the Tiles dialog), "
               "so this area can't be downloaded.")); return;
    }
    const int ts = m_mapTs, z0 = m_mapZoom;
    const QRectF vp = m_view->mapToScene(m_view->viewport()->rect()).boundingRect();
    const double lonW = MapTiles::tileXToLon(vp.left()   / ts, z0);
    const double lonE = MapTiles::tileXToLon(vp.right()  / ts, z0);
    const double latN = MapTiles::tileYToLat(vp.top()    / ts, z0);   // north/top
    const double latS = MapTiles::tileYToLat(vp.bottom() / ts, z0);   // south/bottom
    if (lonE <= lonW || latN <= latS) {
        QMessageBox::information(this, tr("Download area"),
            tr("The current view is empty — pan to the area first.")); return;
    }
    const int zMaxCap = qBound(z0, m_mapMaxZ > 0 ? m_mapMaxZ : 19, 19);

    auto countTiles = [&](int zmax) {
        long long total = 0;
        for (int z = z0; z <= zmax; ++z) {
            const int n = 1 << z;
            const int x0 = qBound(0, (int)std::floor(MapTiles::lonToTileX(lonW, z)), n - 1);
            const int x1 = qBound(0, (int)std::floor(MapTiles::lonToTileX(lonE, z)), n - 1);
            const int y0 = qBound(0, (int)std::floor(MapTiles::latToTileY(latN, z)), n - 1);
            const int y1 = qBound(0, (int)std::floor(MapTiles::latToTileY(latS, z)), n - 1);
            total += (long long)(x1 - x0 + 1) * (y1 - y0 + 1);
        }
        return total;
    };

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Download this area for offline use"));
    QVBoxLayout *v = new QVBoxLayout(&dlg);
    v->addWidget(new QLabel(
        tr("Downloads every tile covering the current map view, from the\n"
           "current zoom (%1) in to the depth you choose, into the offline cache.").arg(z0), &dlg));
    QHBoxLayout *zr = new QHBoxLayout;
    zr->addWidget(new QLabel(tr("Zoom in to level:"), &dlg));
    QSpinBox *zspin = new QSpinBox(&dlg);
    zspin->setRange(z0, zMaxCap);
    zspin->setValue(qMin(z0 + 4, zMaxCap));
    zr->addWidget(zspin); zr->addStretch(1);
    v->addLayout(zr);
    QLabel *est = new QLabel(&dlg);
    v->addWidget(est);
    auto refresh = [&]{
        const long long n = countTiles(zspin->value());
        const int secs = (int)(n / 2);   // ~2 tiles/s, OSM etiquette
        const QString t = secs >= 90 ? tr("~%1 min").arg((secs + 59) / 60)
                                     : tr("~%1 sec").arg(qMax(1, secs));
        est->setText(tr("≈ %1 tiles  (%2 at 2 tiles/sec)").arg(n).arg(t));
        est->setStyleSheet(n > 20000 ? "color:#e0a33a; font-weight:bold;" : "");
    };
    connect(zspin, &QSpinBox::valueChanged, &dlg, [&](int){ refresh(); });
    refresh();
    QDialogButtonBox *bb = new QDialogButtonBox(&dlg);
    bb->addButton(tr("Download"), QDialogButtonBox::AcceptRole);
    bb->addButton(QDialogButtonBox::Cancel);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;

    const int zmax = zspin->value();
    m_prefetchQueue.clear();
    for (int z = z0; z <= zmax; ++z) {
        const int n = 1 << z;
        const int x0 = qBound(0, (int)std::floor(MapTiles::lonToTileX(lonW, z)), n - 1);
        const int x1 = qBound(0, (int)std::floor(MapTiles::lonToTileX(lonE, z)), n - 1);
        const int y0 = qBound(0, (int)std::floor(MapTiles::latToTileY(latN, z)), n - 1);
        const int y1 = qBound(0, (int)std::floor(MapTiles::latToTileY(latS, z)), n - 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                if (!m_tiles.hasTile(m_mapFile, z, x, y))     // skip what's already cached
                    m_prefetchQueue.append(QVector<int>{z, x, y});
    }
    m_prefetchTotal = m_prefetchQueue.size();
    if (m_prefetchTotal == 0) {
        QMessageBox::information(this, tr("Download area"),
            tr("This area is already fully cached down to that zoom.")); return;
    }
    if (!m_prefetchTimer) {
        m_prefetchTimer = new QTimer(this);
        connect(m_prefetchTimer, &QTimer::timeout, this, &NetMapWindow::feedPrefetch);
    }
    m_prefetchTimer->start(350);
    feedPrefetch();   // prime it; the fetcher's own progress bar shows the rest
}

void NetMapWindow::feedPrefetch()
{
    if (!m_fetch) { if (m_prefetchTimer) m_prefetchTimer->stop(); return; }
    // Top the fetcher up without overrunning its bounded queue (kMaxQueue=600).
    while (!m_prefetchQueue.isEmpty() && m_fetch->pending() < 400) {
        const QVector<int> t = m_prefetchQueue.takeFirst();
        m_fetch->request(t[0], t[1], t[2]);
    }
    if (m_prefetchQueue.isEmpty() && m_fetch->pending() == 0) {
        if (m_prefetchTimer) m_prefetchTimer->stop();
        if (m_fetchNote) {   // reuse the fetcher's toast for a done message
            m_fetchNote->setStyleSheet("background:rgba(20,20,20,160); color:#dddddd;"
                                       "border-radius:4px; padding:2px 6px;");
            m_fetchNote->setText(tr("Offline area cached: %1 tiles.").arg(m_prefetchTotal));
            m_fetchNote->adjustSize(); m_fetchNote->move(8, 8);
            m_fetchNote->show(); m_fetchNote->raise();
            if (m_fetchNoteHide) m_fetchNoteHide->start(5000);
        }
    }
}

void NetMapWindow::scheduleViewportTiles()
{
    if (!m_mapMode) return;
    if (!m_tileTimer) {
        m_tileTimer = new QTimer(this);
        m_tileTimer->setSingleShot(true);
        m_tileTimer->setInterval(50);
        connect(m_tileTimer, &QTimer::timeout, this, [this] { ensureViewportTiles(); });
    }
    m_tileTimer->start();
}

// Mouse-wheel / ± in map mode changes the tile zoom level (real detail), not
// just the view scale.
void NetMapWindow::onMapWheel(int steps)
{
    if (!m_mapMode) return;
    const int nz = std::max(m_mapMinZ, std::min(m_mapMaxZ, m_mapZoom + steps));
    if (nz == m_mapZoom) return;
    // Zooming changes DETAIL, never where the operator is looking: keep the
    // geographic point at the view centre. (The old re-fit snapped back to
    // the stations' bounding box on every step — the map "jumped" each zoom.)
    const QPointF c = m_view->mapToScene(m_view->viewport()->rect().center());
    const double lon = MapTiles::tileXToLon(c.x() / m_mapTs, m_mapZoom);
    const double lat = MapTiles::tileYToLat(c.y() / m_mapTs, m_mapZoom);
    clearPaperScale();          // wheel = free tile zoom, 1:1 again
    m_mapZoom = nz;
    redraw();                   // reproject + re-tile at the new level
    m_view->centerOn(MapTiles::lonToTileX(lon, nz) * m_mapTs,
                     MapTiles::latToTileY(lat, nz) * m_mapTs);
    scheduleViewportTiles();    // the recentred viewport needs its tiles
}

// Map-view labels: the dot stays on the exact geographic point; the callsign
// pill is pushed away so close/overlapping stations stay readable, with a thin
// leader line back to its point.
void NetMapWindow::placeMapLabels(const QMap<QString, QPointF> &pos)
{
    bool haveSelf = false; double selfLat = 0, selfLon = 0;
    for (const Node &n : m_nodes)
        if (n.me && n.hasPos) { haveSelf = true; selfLat = n.lat; selfLon = n.lon; break; }

    QFont font; font.setPointSize(11); font.setBold(true);
    const QFontMetricsF fm(font);

    struct L { QString call, text; QPointF anchor; double w, h; };
    QVector<L> labels;
    for (const Node &n : m_nodes) {
        if (!pos.contains(n.call)) continue;
        QString text = n.me ? (n.call + " (you)") : n.call;
        if (!n.me && haveSelf && n.hasPos) {
            const int km = (int) std::lround(Geo::distanceKm(selfLat, selfLon, n.lat, n.lon));
            text += QString("  (%1 km)").arg(km);
        }
        if (n.twoHop && !n.via.isEmpty()) text += "  via " + n.via.join(", ");
        L l; l.call = n.call; l.text = text; l.anchor = pos[n.call];
        l.w = fm.horizontalAdvance(text) + 8.0; l.h = fm.height() + 4.0;
        labels.append(l);
    }
    if (labels.isEmpty()) return;

    // Place centre labels first (they're the most constrained), left-to-right as a
    // tiebreak, so outer labels flow around them.
    QPointF mid(0, 0);
    for (const L &l : labels) mid += l.anchor;
    mid /= labels.size();
    std::sort(labels.begin(), labels.end(), [&](const L &a, const L &b) {
        const double da = QLineF(a.anchor, mid).length(), db = QLineF(b.anchor, mid).length();
        return da != db ? da < db : a.anchor.x() < b.anchor.x();
    });

    // Greedy placement: each label tries positions fanning out around its pin and
    // takes the first clear spot, avoiding placed labels AND the pins themselves.
    QVector<QRectF> obstacles;                        // pin bodies (head sits above the tip)
    for (const L &l : labels)
        obstacles << QRectF(l.anchor.x() - 9, l.anchor.y() - 26, 18, 28);

    // Candidate offsets ordered by preference: up-right first, then out in rings.
    static const QPointF DIRS[8] = { {1,-1},{1,0},{0,-1},{1,1},{-1,-1},{-1,0},{0,1},{-1,1} };
    static const double  RINGS[] = { 16, 26, 40, 58, 80, 108, 140 };
    QVector<QPointF> cands;
    for (double d : RINGS)
        for (int k = 0; k < 8; ++k) {
            QPointF u = DIRS[k];
            u /= std::hypot(u.x(), u.y());
            cands << u * d;
        }

    auto overlap = [](const QRectF &r, const QVector<QRectF> &v) {
        double s = 0;
        for (const QRectF &o : v) { const QRectF i = r.intersected(o); s += i.width() * i.height(); }
        return s;
    };

    QVector<QRectF> placed;
    for (const L &l : labels) {
        QRectF best; double bestScore = 1e30;
        for (const QPointF &off : cands) {
            const QPointF c = l.anchor + off + QPointF(off.x() >= 0 ? l.w / 2 : -l.w / 2, 0);
            const QRectF r(c.x() - l.w / 2, c.y() - l.h / 2, l.w, l.h);
            const double score = overlap(r, placed) + overlap(r, obstacles);
            if (score <= 0.0) { best = r; bestScore = 0; break; }   // first clear spot wins
            if (score < bestScore) { bestScore = score; best = r; }
        }
        placed << best;

        QGraphicsLineItem *ln = new QGraphicsLineItem(QLineF(l.anchor, best.center()));
        ln->setPen(QPen(QColor(30, 30, 30, 170), 1.0));
        ln->setZValue(0.4);
        m_scene->addItem(ln);

        QGraphicsRectItem *pill = new QGraphicsRectItem(best);
        pill->setBrush(QBrush(QColor(255, 255, 255, 215)));
        pill->setPen(QPen(QColor(Mesh25Theme::accent()), 0.8));
        pill->setZValue(1);
        m_scene->addItem(pill);

        QGraphicsSimpleTextItem *txt = new QGraphicsSimpleTextItem(l.text, pill);
        txt->setBrush(QBrush(QColor("#10140f")));
        txt->setFont(font);
        txt->setPos(best.left() + 4, best.top() + 2);
    }
}
