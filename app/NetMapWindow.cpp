//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : QtChattervox network map implementation. Draggable nodes (edges
//           follow), positions preserved across live redraws.
//

#include "NetMapWindow.h"
#include "Geo.h"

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
#include <QTimer>
#include <QMessageBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QFileInfo>
#include <QProcess>
#include <QDesktopServices>
#include <QUrl>
#include <QTcpSocket>
#include <QHostAddress>
#include <QDateTime>
#include <QVector>
#include <QRandomGenerator>
#include <cmath>
#include <algorithm>

// A QGraphicsView that zooms on mouse wheel (graph mode) or changes the tile
// zoom level (map mode), and keeps the visible map tiles loaded on pan/resize.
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
    NodeItem(const QString &call, qreal r, NetMapWindow *owner, bool pin = false)
        : m_owner(owner)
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
        setFlag(ItemIsMovable, true);
        setFlag(ItemIsSelectable, true);
        setFlag(ItemSendsGeometryChanges, true);
        setAcceptHoverEvents(true);          // map view: pop the callsign on hover
        setZValue(2);
        setCursor(Qt::OpenHandCursor);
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
        if (m_owner) m_owner->nodeActivated(data(0).toString());   // → DM this station
        QGraphicsPathItem::mouseDoubleClickEvent(e);
    }
    void contextMenuEvent(QGraphicsSceneContextMenuEvent *e) override
    {
        if (!m_owner) return;
        const QString call = data(0).toString();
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
    setWindowTitle("Mesh25 — Network map");
    resize(640, 520);
    // A real independent window — NOT a dialog. setWindowFlags() (replace, not
    // setWindowFlag toggle) clears QDialog's dialog window-type, which many WMs
    // keep pinned above the parent. Lets the operator move it / send it behind
    // on a small 7" tablet.
    setWindowFlags(Qt::Window);
    setWindowModality(Qt::NonModal);
    // Styling (buttons + themed bg/canvas) is set by applyTheme() below.

    QVBoxLayout *root = new QVBoxLayout(this);
    QHBoxLayout *bar = new QHBoxLayout();
    bar->addWidget(new QLabel("Who-hears-whom — A→B: A hears B. Drag nodes; wheel zoom; right-click a node.", this), 1);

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
        if (m_mapMode) { m_firstFit = true; redraw(); return; }
        m_view->fitInView(m_scene->itemsBoundingRect().adjusted(-40, -40, 40, 40), Qt::KeepAspectRatio);
        m_view->scale(0.8, 0.8);
    });
    // Geographic map (offline .mbtiles) vs the force-directed topology graph.
    m_mapBtn = new QPushButton("🗺 Map", this);
    m_mapBtn->setCheckable(true);
    m_mapBtn->setToolTip("Show an offline geographic map under the stations");
    // No tiles: keep the button LIVE but non-checkable, so clicking it explains
    // what is missing and offers the downloader. A dead greyed button just
    // looks broken and leaves the operator with nowhere to go.
    if (!m_tiles.available()) {
        m_mapBtn->setCheckable(false);
        m_mapBtn->setToolTip("No offline map tiles installed — click for how to get them");
        connect(m_mapBtn, &QPushButton::clicked, this, [this] { offerMapDownload(); });
    }
    connect(m_mapBtn, &QPushButton::toggled, this, [this](bool on) {
        m_mapMode = on;
        m_mapBtn->setText(on ? "🕸 Graph" : "🗺 Map");
        if (m_labelBtn) m_labelBtn->setEnabled(on);   // callsign toggle is a map-view option
        if (on) { m_mapZoom = -1; m_mapFile.clear(); }  // recompute fit/zoom for current data
        m_tilesShown.clear();
        m_tileItems.clear();
        m_firstFit = true;
        redraw();
    });
    // Map view: show callsign labels on the pins vs hover-only. Remembered.
    m_mapLabels = QSettings().value("netmap/showCallsigns", false).toBool();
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
    bar->addWidget(zout);
    bar->addWidget(zin);
    bar->addWidget(zfit);
    bar->addWidget(m_mapBtn);
    // Which tilesets this node has — same catalog the downloader shows.
    m_tilesBtn = new QPushButton("\U0001F5C2 Tiles", this);
    m_tilesBtn->setToolTip("List the offline map tilesets installed on this node");
    connect(m_tilesBtn, &QPushButton::clicked, this, [this] { showTilesetList(); });
    bar->addWidget(m_tilesBtn);
    bar->addWidget(m_labelBtn);
    bar->addWidget(reflow);
    bar->addWidget(refresh);
    root->addLayout(bar);
    m_view->setRenderHint(QPainter::Antialiasing, true);
    m_view->setDragMode(QGraphicsView::NoDrag);   // drag nodes, not the canvas
    root->addWidget(m_view, 1);
    applyTheme(m_dark);   // default dark canvas
}

void NetMapWindow::setData(const QVector<Node> &nodes)
{
    m_nodes = nodes;
    redraw();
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
    txt->setHtml(QString("<b>%1</b><br>%2").arg(call.toHtmlEscaped(), body));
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
    box->setPen(QPen(QColor("#27a85a"), 1.3));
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

void NetMapWindow::hideOperatorBubble()
{
    if (m_bubble) { delete m_bubble; m_bubble = nullptr; }
}

// Lightweight callsign popup shown while hovering a pin on the map.
void NetMapWindow::showHoverCallsign(const QString &call, const QPointF &at)
{
    hideHoverCallsign();
    QGraphicsSimpleTextItem *t = new QGraphicsSimpleTextItem(call);
    QFont f = t->font(); f.setPointSize(11); f.setBold(true); t->setFont(f);
    t->setBrush(QBrush(QColor("#10140f")));
    const QRectF r = t->boundingRect().adjusted(-4, -2, 4, 2);
    QGraphicsRectItem *pill = new QGraphicsRectItem(r);
    pill->setBrush(QBrush(QColor(255, 255, 255, 225)));
    pill->setPen(QPen(QColor("#27a85a"), 0.8));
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
        "QPushButton { background: #1f8f4a; border: none; padding: 6px 12px; color: #fff; font-weight: bold; }"
        "QPushButton:hover { background: #27a85a; }"
        "QPushButton:disabled { background: #555; color: #999; }").arg(winBg, text));
    if (m_view)
        m_view->setStyleSheet(dark ? "background:#0b0b0b; border:1px solid #222;"
                                   : "background:#ffffff; border:1px solid #cccccc;");
    redraw();   // re-render so node labels use the right text colour
}

void NetMapWindow::redraw()
{
    // Remember dragged positions — graph mode only (map mode is geographic).
    if (!m_mapMode) {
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
    const qreal R = m_mapMode ? 7.0 : 14.0;   // small point markers on the map
    for (const Node &n : m_nodes) {
        if (!pos.contains(n.call)) continue;
        NodeItem *node = new NodeItem(n.call, R, this, m_mapMode);   // push-pin on the map
        const qint64 ageMin = n.lastHeard ? (now - n.lastHeard) / 60000 : 0;
        QColor fill = n.me ? QColor("#4ade80")
                    : n.twoHop ? QColor("#b085f5")            // reached through a relay
                    : ageMin < 10 ? QColor("#6cb6ff")
                    : ageMin < 30 ? QColor("#e0a33a")
                                  : QColor("#888888");
        node->setBrush(QBrush(fill));
        node->setPen(QPen(QColor("#111")));
        node->setPos(pos[n.call]);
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
        if (m_savedPos.contains(nd.call)) {           // honor operator placement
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
    if (m_firstFit && !m_nodes.isEmpty()) {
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

    // Choose tileset + initial zoom once (kept across pans; reset on toggle/±).
    if (m_mapZoom < 0 || m_mapFile.isEmpty()) {
        const MapTiles::Plan p = m_tiles.planFor(minLat, minLon, maxLat, maxLon, 4);
        if (!p.ok) { drawGraph(); return; }
        // An operator-pinned tileset (Tiles dialog) overrides the automatic
        // choice; its own zoom range then bounds the ± / wheel steps.
        m_mapFile = m_mapPinned.isEmpty() ? p.file : m_mapPinned;
        m_mapZoom = p.z;
        if (!m_tiles.zoomRange(m_mapFile, m_mapMinZ, m_mapMaxZ)) { m_mapMinZ = 0; m_mapMaxZ = p.z; }
        m_mapZoom = std::max(m_mapMinZ, std::min(m_mapMaxZ, m_mapZoom));
    }
    const int z = m_mapZoom;

    // Probe one centre tile to learn the tile pixel size (these sets are 512).
    const double cLon = (minLon + maxLon) / 2, cLat = (minLat + maxLat) / 2;
    const QImage probe = m_tiles.tile(m_mapFile, z,
                                      (int)std::floor(MapTiles::lonToTileX(cLon, z)),
                                      (int)std::floor(MapTiles::latToTileY(cLat, z)));
    if (!probe.isNull() && probe.width() > 0) m_mapTs = probe.width();
    const int ts = m_mapTs;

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
            if (n.hasPos || !n.twoHop) continue;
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
    placeNodes(shown, /*attachedLabels=*/false);   // push-pins + edges; callsign on hover
    if (m_mapLabels) placeMapLabels(shown);        // …or always-on de-overlapped callsign labels

    // Whole world is the scene; fit the window to the node box with margin.
    const double worldPx = std::pow(2.0, z) * ts;
    m_scene->setSceneRect(0, 0, worldPx, worldPx);
    const double x0 = MapTiles::lonToTileX(minLon, z) * ts, x1 = MapTiles::lonToTileX(maxLon, z) * ts;
    const double y0 = MapTiles::latToTileY(maxLat, z) * ts, y1 = MapTiles::latToTileY(minLat, z) * ts;
    QRectF nodeRect(QPointF(x0, y0), QPointF(x1, y1));
    const double pad = std::max({ nodeRect.width(), nodeRect.height(), (double) ts }) * 0.6;
    if (m_firstFit) {
        m_view->fitInView(nodeRect.adjusted(-pad, -pad, pad, pad), Qt::KeepAspectRatio);
        m_firstFit = false;
    }

    m_tilesShown.clear();        // scene was cleared by redraw(); re-fill for the view
    ensureViewportTiles();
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

    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx) {
            // Key includes the zoom level: a stale key from another zoom must
            // never suppress a tile at the current one.
            const QString key = QString::number(z) + "/" + QString::number(tx)
                              + "/" + QString::number(ty);
            if (m_tilesShown.contains(key)) continue;
            m_tilesShown.insert(key);
            const QImage img = m_tiles.tile(m_mapFile, z, tx, ty);
            if (img.isNull()) continue;
            QGraphicsPixmapItem *pm = new QGraphicsPixmapItem(QPixmap::fromImage(img));
            pm->setPos(tx * ts, ty * ts);
            pm->setZValue(-10);
            pm->setTransformationMode(Qt::SmoothTransformation);
            m_scene->addItem(pm);
            m_tileItems.insert(key, pm);
        }
}

// The tileset list — the same catalog et-firstboot / et-tile-downloader show
// (label + size + Installed), plus which one Mesh25 is currently drawing and a
// way to pin a different one. Picking "Automatic" restores the normal choice:
// highest-detail tileset covering the stations (see MapTiles::planFor).
void NetMapWindow::showTilesetList()
{
    const QList<MapTiles::CatalogEntry> cat = m_tiles.catalog();

    QDialog dlg(this);
    dlg.setWindowTitle("Offline map tilesets");
    QVBoxLayout *lay = new QVBoxLayout(&dlg);

    QLabel *where = new QLabel(
        "<b>Installed in:</b><br><tt>" +
        (m_tiles.dir().isEmpty() ? MapTiles::canonicalDir() : m_tiles.dir()).toHtmlEscaped() +
        "</tt>", &dlg);
    where->setTextFormat(Qt::RichText);
    lay->addWidget(where);

    QListWidget *list = new QListWidget(&dlg);
    QListWidgetItem *autoItem = new QListWidgetItem("Automatic — best coverage for the stations", list);
    autoItem->setData(Qt::UserRole, QString());
    int installedCount = 0;
    for (const MapTiles::CatalogEntry &e : cat) {
        QString text = e.label;
        if (!e.size.isEmpty()) text += "   (" + e.size + ")";
        text += e.installed ? "   ✔ Installed" : "   — not installed";
        if (e.mandatory && !e.installed) text += " (required)";
        QListWidgetItem *it = new QListWidgetItem(text, list);
        if (!e.installed) {
            it->setFlags(it->flags() & ~Qt::ItemIsEnabled);   // present for reference only
            it->setData(Qt::UserRole, QString());
        } else {
            ++installedCount;
            // Store the absolute path of the installed copy.
            for (const QString &f : m_tiles.files())
                if (QFileInfo(f).fileName() == e.filename) { it->setData(Qt::UserRole, f); break; }
            if (!m_mapPinned.isEmpty() && QFileInfo(m_mapPinned).fileName() == e.filename)
                list->setCurrentItem(it);
        }
    }
    if (m_mapPinned.isEmpty()) list->setCurrentItem(autoItem);
    lay->addWidget(list);

    QLabel *inUse = new QLabel(
        m_mapFile.isEmpty() ? QString("Not drawing a map yet.")
                            : ("Currently drawing: <b>" + m_tiles.labelFor(m_mapFile).toHtmlEscaped() + "</b>"),
        &dlg);
    inUse->setTextFormat(Qt::RichText);
    lay->addWidget(inUse);
    lay->addWidget(new QLabel(QString("%1 of %2 tilesets installed.")
                              .arg(installedCount).arg(cat.size()), &dlg));

    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    QPushButton *get = bb->addButton("Get more…", QDialogButtonBox::ActionRole);
    bool wantDownloader = false;
    connect(get, &QPushButton::clicked, &dlg, [&] { wantDownloader = true; dlg.reject(); });
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(bb);

    const int rc = dlg.exec();
    if (wantDownloader) { openTileDownloader(); return; }
    if (rc != QDialog::Accepted) return;

    QListWidgetItem *sel = list->currentItem();
    const QString pick = sel ? sel->data(Qt::UserRole).toString() : QString();
    if (pick == m_mapPinned) return;
    m_mapPinned = pick;
    // Force re-selection of the tileset and a fresh fit at the new zoom range.
    m_mapZoom = -1;
    m_mapFile.clear();
    m_firstFit = true;
    if (m_mapMode) redraw();
}

// No .mbtiles on this node. Rather than a dead button, say where tiles live and
// offer to open the existing downloader — et-tile-downloader (Flask, port 5056),
// the same one et-firstboot and et-predict use. Deliberately NOT reimplementing
// the download here: the catalog, Cloudflare/SourceForge failover, USB-vs-local
// destination and symlink seeding all live in that app already.
void NetMapWindow::offerMapDownload()
{
    const QString dir = MapTiles::canonicalDir();
    QMessageBox box(this);
    box.setWindowTitle("Offline maps not installed");
    box.setTextFormat(Qt::RichText);
    box.setText("<b>No offline map tiles found on this node.</b>");
    box.setInformativeText(
        "Mesh25 draws its map from the same <tt>.mbtiles</tt> tilesets as the rest "
        "of LiaisonOS.<br><br>Expected in:<br><tt>" + dir.toHtmlEscaped() + "</tt>"
        "<br><br>Get them with the Map Downloader, or on first boot. "
        "The world tileset is about 505&nbsp;MB.");
    QPushButton *open = box.addButton("Open Map Downloader", QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Close);
    box.exec();
    if (box.clickedButton() != open) return;
    openTileDownloader();
}

// Hand off to et-tile-downloader (Flask, port 5056) — the same app et-firstboot
// and et-predict use. Started only if nothing is listening already, since
// et-predict leaves it running idle.
void NetMapWindow::openTileDownloader()
{
    const quint16 port = 5056;
    QTcpSocket probe;
    probe.connectToHost(QHostAddress::LocalHost, port);
    const bool running = probe.waitForConnected(300);
    probe.abort();
    if (!running) {
        QProcess::startDetached("python3", {
            "/opt/emcomm-tools/bin/et-flask-apps/et-tile-downloader/et-tile-downloader.py",
            "--no-browser" });
    }
    QDesktopServices::openUrl(QUrl(QString("http://127.0.0.1:%1").arg(port)));
}

// Pan and resize fire continuously; doing SQLite reads + PNG decodes inline
// stutters the GUI exactly while the operator is dragging. Coalesce into one
// pass shortly after the view settles.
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
    m_mapZoom = nz;
    m_firstFit = true;          // re-fit the nodes at the new zoom
    redraw();                   // reproject + re-tile at the new level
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
        pill->setPen(QPen(QColor("#27a85a"), 0.8));
        pill->setZValue(1);
        m_scene->addItem(pill);

        QGraphicsSimpleTextItem *txt = new QGraphicsSimpleTextItem(l.text, pill);
        txt->setBrush(QBrush(QColor("#10140f")));
        txt->setFont(font);
        txt->setPos(best.left() + 4, best.top() + 2);
    }
}
