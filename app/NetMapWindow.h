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
#include <QPointF>

class QGraphicsScene;
class QGraphicsView;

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
    };

    explicit NetMapWindow(QWidget *parent = nullptr);
    void setData(const QVector<Node> &nodes);
    void applyTheme(bool dark);   // Dark = black canvas / light text; Light = white / black text
    void nodeActivated(const QString &call) { emit stationActivated(call); }  // called by a node

    // Right-click context-menu actions, invoked by a NodeItem.
    void requestChat(const QString &call)  { emit stationActivated(call); }
    void requestMail(const QString &call)  { emit mailRequested(call); }
    void openQrz(const QString &call);          // browser → qrz.com/db/<base call>
    void openStationMap(const QString &call);   // browser → Google Maps at the node's lat/lon
    bool hasLocation(const QString &call) const;
    bool isSelf(const QString &call) const;

signals:
    void refreshRequested();
    void stationActivated(const QString &call);   // double-clicked a node → DM it
    void mailRequested(const QString &call);       // context menu → compose mail to it

private:
    void redraw();
    QGraphicsScene *m_scene = nullptr;
    QGraphicsView  *m_view  = nullptr;
    QVector<Node>   m_nodes;
    QMap<QString, QPointF> m_savedPos;   // operator-dragged positions, kept across redraws
    bool            m_firstFit = true;   // fitInView only on the first populate
    bool            m_dark = true;       // theme: affects canvas bg + node label colour
};
