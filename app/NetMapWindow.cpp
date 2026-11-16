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
#include <QMenu>
#include <QAction>
#include <QDesktopServices>
#include <QUrl>
#include <QPen>
#include <QBrush>
#include <QPainter>
#include <QFont>
#include <QWheelEvent>
#include <QDateTime>
#include <QVector>
#include <QRandomGenerator>
#include <cmath>

// A QGraphicsView that zooms on mouse wheel, anchored under the cursor.
class ZoomView : public QGraphicsView
{
public:
    ZoomView(QGraphicsScene *s, QWidget *p = nullptr) : QGraphicsView(s, p)
    {
        setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    }
protected:
    void wheelEvent(QWheelEvent *e) override
    {
        const double f = e->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
        scale(f, f);
        e->accept();
    }
};

// ---- draggable graph items -------------------------------------------------
// Plain (non-QObject) QGraphicsItem subclasses so no moc is needed.

class EdgeItem;

class NodeItem : public QGraphicsEllipseItem
{
public:
    NodeItem(const QString &call, qreal r, NetMapWindow *owner)
        : QGraphicsEllipseItem(-r, -r, 2 * r, 2 * r), m_owner(owner)
    {
        setData(0, call);                    // read back on redraw to keep position
        setFlag(ItemIsMovable, true);
        setFlag(ItemIsSelectable, true);
        setFlag(ItemSendsGeometryChanges, true);
        setZValue(2);
        setCursor(Qt::OpenHandCursor);
        setToolTip(call + " — double-click to message · right-click for more");
    }
    void addEdge(EdgeItem *e) { m_edges.append(e); }

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent *e) override
    {
        if (m_owner) m_owner->nodeActivated(data(0).toString());   // → DM this station
        QGraphicsEllipseItem::mouseDoubleClickEvent(e);
    }
    void contextMenuEvent(QGraphicsSceneContextMenuEvent *e) override
    {
        if (!m_owner) return;
        const QString call = data(0).toString();
        const bool self = m_owner->isSelf(call);
        QMenu menu;
        QAction *aChat = menu.addAction("💬 Chat");
        QAction *aMail = menu.addAction("✉ Mail");
        menu.addSeparator();
        QAction *aQrz  = menu.addAction("🌐 QRZ lookup");
        QAction *aMap  = menu.addAction("🗺 Map (location)");
        aChat->setEnabled(!self);                     // chatting yourself is pointless
        aMap->setEnabled(m_owner->hasLocation(call)); // need a grid/position
        QAction *chosen = menu.exec(e->screenPos());
        if      (chosen == aChat) m_owner->requestChat(call);
        else if (chosen == aMail) m_owner->requestMail(call);
        else if (chosen == aQrz)  m_owner->openQrz(call);
        else if (chosen == aMap)  m_owner->openStationMap(call);
        e->accept();
    }

private:
    QVector<EdgeItem *> m_edges;
    NetMapWindow       *m_owner;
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
    return QGraphicsEllipseItem::itemChange(change, value);
}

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
    m_view = new ZoomView(m_scene, this);

    QPushButton *zout = new QPushButton("−", this);  zout->setFixedWidth(30); zout->setToolTip("Zoom out");
    QPushButton *zin  = new QPushButton("+", this);  zin->setFixedWidth(30);  zin->setToolTip("Zoom in");
    QPushButton *zfit = new QPushButton("Fit", this); zfit->setToolTip("Fit all stations");
    connect(zout, &QPushButton::clicked, this, [this]() { m_view->scale(1.0 / 1.2, 1.0 / 1.2); });
    connect(zin,  &QPushButton::clicked, this, [this]() { m_view->scale(1.2, 1.2); });
    connect(zfit, &QPushButton::clicked, this, [this]() {
        m_view->fitInView(m_scene->itemsBoundingRect().adjusted(-40, -40, 40, 40), Qt::KeepAspectRatio);
        m_view->scale(0.8, 0.8);
    });
    QPushButton *reflow = new QPushButton("Re-layout", this);
    reflow->setToolTip("Forget manual positions and auto-place by grid again");
    connect(reflow, &QPushButton::clicked, this, [this]() { m_savedPos.clear(); m_firstFit = true; redraw(); });
    QPushButton *refresh = new QPushButton("Refresh", this);
    connect(refresh, &QPushButton::clicked, this, &NetMapWindow::refreshRequested);
    bar->addWidget(zout);
    bar->addWidget(zin);
    bar->addWidget(zfit);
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

// --- Context-menu helpers ---------------------------------------------------

static QString baseCall(const QString &call)   // strip the AX.25 SSID for web lookups
{
    return call.split('-').first().trimmed().toUpper();
}

const NetMapWindow::Node *findNode(const QVector<NetMapWindow::Node> &v, const QString &call)
{
    for (const auto &n : v) if (n.call == call) return &n;
    return nullptr;
}

bool NetMapWindow::isSelf(const QString &call) const
{
    const Node *n = findNode(m_nodes, call);
    return n && n->me;
}

bool NetMapWindow::hasLocation(const QString &call) const
{
    const Node *n = findNode(m_nodes, call);
    return n && n->hasPos;
}

void NetMapWindow::openQrz(const QString &call)
{
    const QString c = baseCall(call);
    if (c.isEmpty()) return;
    QDesktopServices::openUrl(QUrl("https://www.qrz.com/db/" + c));
}

void NetMapWindow::openStationMap(const QString &call)
{
    const Node *n = findNode(m_nodes, call);
    if (!n || !n->hasPos) return;
    // Google Maps marker at the node's lat/lon (from its Maidenhead grid).
    const QString url = QString("https://maps.google.com/?q=%1,%2")
                            .arg(n->lat, 0, 'f', 5).arg(n->lon, 0, 'f', 5);
    QDesktopServices::openUrl(QUrl(url));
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
    // 1. Remember where nodes currently sit (operator may have dragged them).
    for (QGraphicsItem *it : m_scene->items()) {
        const QVariant d = it->data(0);
        if (d.isValid()) m_savedPos[d.toString()] = it->pos();
    }
    m_scene->clear();

    const int W = 560, H = 420, M = 40;
    const qreal R = 15;                 // bigger, clearly visible dots
    QMap<QString, QPointF> pos;

    const int nTot = (int) m_nodes.size();
    if (nTot == 0) {
        m_scene->setSceneRect(0, 0, W, H);
        return;
    }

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

    // Our own position (for the per-node distance label).
    bool haveSelf = false; double selfLat = 0, selfLon = 0;
    for (const Node &n : m_nodes)
        if (n.me && n.hasPos) { haveSelf = true; selfLat = n.lat; selfLon = n.lon; break; }

    // 3. Nodes (so we can wire edges to the items).
    QMap<QString, NodeItem *> items;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const Node &n : m_nodes) {
        NodeItem *node = new NodeItem(n.call, R, this);
        const qint64 ageMin = n.lastHeard ? (now - n.lastHeard) / 60000 : 0;
        QColor fill = n.me ? QColor("#4ade80")
                    : ageMin < 10 ? QColor("#6cb6ff")
                    : ageMin < 30 ? QColor("#e0a33a")
                                  : QColor("#888888");
        node->setBrush(QBrush(fill));
        node->setPen(QPen(QColor("#111")));
        node->setPos(pos[n.call]);
        m_scene->addItem(node);
        items[n.call] = node;

        // Label: callsign, plus distance from our station when both are placed.
        QString text = n.me ? (n.call + " (you)") : n.call;
        if (!n.me && haveSelf && n.hasPos) {
            const int km = (int) std::lround(Geo::distanceKm(selfLat, selfLon, n.lat, n.lon));
            text += QString("  (%1 km)").arg(km);
        }
        QGraphicsSimpleTextItem *lbl = new QGraphicsSimpleTextItem(text, node);  // child → moves with node
        lbl->setBrush(QBrush(QColor(m_dark ? "#eee" : "#141414")));
        QFont lf = lbl->font(); lf.setPointSize(11); lf.setBold(n.me); lbl->setFont(lf);
        lbl->setPos(R + 3, -R);
    }

    // 4. Edges: A→B when A lists B as a neighbor.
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
