//
// Mesh25 ↔ ATAK/TAK bridge — desktop station.
// Mesh25 hosts a local TAK SERVER (TLS, port 18087): ATAK/WinTAK devices on the
// LAN plug into this station and see every heard Mesh25 station as a map marker
// and the room chat as GeoChat; what their operator types in All Chat Rooms goes
// on RF as this station's OWN signed chat. Pure IP adapter: it never touches RF
// framing, never sends CoT over the air.
//
// Ported from the Android station's bridge (the proven TLS TAK-server path);
// the Android-only workarounds (UDP target, chat multicast, loopback contact
// endpoint) stayed behind — on a LAN the server link carries everything.
// Author: Sylvain Deguire (VA2OPS).
//
#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QHash>
#include <QSet>
#include <QDateTime>
#include "SarCatalog.h"

class QTcpSocket;
class QSslServer;
class QTimer;
class MeshEngine;

class CotBridge : public QObject
{
    Q_OBJECT
public:
    static constexpr int kDefaultPort = 18087;   // non-standard: avoids ATAK's own 8087/8089

    explicit CotBridge(QObject *parent = nullptr);

    // Master switch: starts/stops the local TAK server (TLS, m_takPort).
    void setEnabled(bool on);
    bool enabled() const { return m_enabled; }
    void setPort(int port);                         // takes effect on the next enable
    int  port() const { return m_takPort; }
    bool isListening() const;
    int  clientCount() const { return m_takClients.size(); }

    void setStations(const QVariantList &stations); // [{call,lat,lon,grid,comment}] heard stations
    void setLocal(const QVariantMap &me);           // {call,lat,lon,grid,hasFix} — the local station
    void setObjects(const QVariantList &objs);      // SAR objects → ATAK markers
    void sendChat(const QString &sender, const QString &text);  // RF chat → TAK GeoChat
    void setEngine(MeshEngine *e) { m_engine = e; }
    void setLocalCall(const QString &call, bool valid) { m_myCall = call; m_identityValid = valid; }

signals:
    void statusChanged(const QString &s);
    void inboundNote(const QString &msg);           // operator hints (connects, relays, errors)
    void clientsChanged();

private slots:
    void refresh();                                 // re-send all markers (keepalive + on change)
    void onTakConnection();                         // a TAK device connected to our server

private:
    void sendEvent(const QString &call, double lat, double lon, int ce,
                   bool gps, const QString &remarks);
    void sendObjectEvent(const QVariantMap &o);     // one SAR object → one CoT marker
    static int ceForGrid(const QString &grid);      // locator length → CoT horizontal error (m)
    bool parseGeoChat(const QByteArray &xml, QString *sender, QString *text, QString *uid) const;
    void handleInboundCot(const QByteArray &xml);   // filter + relay one CoT event to RF
    void writeToTak(const QByteArray &xml);         // push a CoT event to connected TAK client(s)
    // Inbound markers: a point the ATAK operator PLACES becomes a Mesh25 SAR object.
    bool parseMarker(const QByteArray &xml, QString *uid, QString *cotType,
                     double *lat, double *lon, QString *name, QString *remarks,
                     QString *placer, QString *iconPath, QString *delUid) const;
    void ingestMarker(const QString &uid, const QString &cotType, double lat, double lon,
                      const QString &name, const QString &remarks, const QString &placer,
                      const QString &iconPath);
    void sendDeleteEvent(const QString &targetUid); // t-x-d-d: drop a marker in ATAK now
    const mesh25::SarCatalogData &sarCatalog();     // active object library (mtime-cached)

    QTimer     *m_timer   = nullptr;
    bool        m_enabled = false;
    QVariantList m_stations;
    QVariantMap  m_local;
    QVariantList m_objects;                         // SAR objects from the engine
    MeshEngine  *m_engine = nullptr;
    QString      m_myCall;
    bool         m_identityValid = false;           // no TX under N0CALL

    QSslServer *m_takServer = nullptr;              // TLS: ATAK forces SSL for TAK servers
    QList<QTcpSocket *> m_takClients;
    int         m_takPort = kDefaultPort;

    QString     m_inRoom = QStringLiteral("CQ");    // where TAK chat lands on RF
    int         m_inMaxChars = 200;
    QHash<QString, qint64> m_seenUids;              // uid → epoch ms (de-dup, 10 min)
    QHash<QString, qint64> m_recentSelf;            // text→ms: don't echo the operator's own line back
    bool        m_warnedProtobuf = false;
    QString     m_atakCall;                         // learned ATAK callsign (for later self-labelling)
    QHash<QString, QString> m_atakObjId;            // ATAK marker uid → the SAR object it became
    QSet<QString> m_atakIds;                        // object ids born in THIS ATAK → never echo back
    QSet<QString> m_knownObjIds;                    // last objects snapshot → detect net-wide deletes
    mesh25::SarCatalogData m_sarCat;                // cached object library (icons both ways)
    QDateTime m_sarCatSeen;                         // its file mtime when last loaded
    bool m_sarCatLoaded = false;

    // Defaults per the spec (not yet surfaced in the UI).
    int     m_staleMin  = 30;
    int     m_refreshS  = 5;                        // keepalive cadence while a client is connected
    QString m_cotType   = QStringLiteral("a-f-G-U-C");
    QString m_team      = QStringLiteral("Cyan");
    QString m_uidPrefix = QStringLiteral("MESH25-");
    bool    m_sendLocal = true;
};
