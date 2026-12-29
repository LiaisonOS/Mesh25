//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : Remote-head server (PLAN-socket-protocol.md, phase 1). A WebSocket
//           listener a remote head (the Android app, a bench websocat) connects
//           to: hello/welcome handshake with a token and a protocol number,
//           then a snapshot and live events. WATCH-ONLY in this phase — the
//           only client message acted on is "ping"; everything else is ignored
//           (never an error), so a newer head survives an older station.
//           Off by default; Station ▸ Remote access… turns it on.
//

#pragma once

#include <QObject>
#include <QHash>
#include <QJsonObject>
#include <QStringList>
#include <functional>

class QWebSocketServer;
class QWebSocket;

class RemoteHead : public QObject
{
    Q_OBJECT

public:
    // The one wire-protocol number. Bump it ONLY on an incompatible change;
    // a mismatched head is refused with a message it can show the operator
    // (the Data2G v0.6-vs-1.0 lesson: silent mismatch looks like a dead link).
    static constexpr int kProto = 1;
    static constexpr quint16 kDefaultPort = 25250;

    explicit RemoteHead(QObject *parent = nullptr);

    bool start(quint16 port, bool nextFree = false);   // listen on all interfaces; false = port busy.
                                         // nextFree: if the port is taken, try the next ones (two copies on one PC)
    void stop();                          // drop every client, stop listening
    bool isListening() const;
    quint16 port() const { return m_port; }
    QString lastError() const { return m_lastError; }

    // Pairing token, persisted in QSettings ("remote/token"), created on first
    // use. Shown in the Station menu; the head sends it in its hello.
    QString token();
    QString regenerateToken();            // new token; connected heads stay, new ones need it

    int clientCount() const;              // authenticated heads
    QStringList clientList() const;       // "app ver — address", for the dialog

    // Who this station is, for the welcome. Set at the engine's "ready".
    void setIdentity(const QString &call, const QString &grid);

    // The full state a head needs on connect; MainWindow owns that state, so
    // it provides the builder and the server just asks when a head signs in.
    void setSnapshotProvider(std::function<QJsonObject()> provider);

    // Push one live event to every authenticated head: o gains {"t": type}.
    // Peers (the cluster) are NOT heads: they get sendToPeers, never this.
    void broadcast(const QString &type, QJsonObject o);

    // Whether a remote head may transmit (key the radio). Default OFF: a
    // watcher can never put the station on the air unless the operator allows
    // it (Station ▸ Remote access…). Advertised to heads in the welcome and,
    // when it changes, as a "caps" event, so the phone shows/hides its input.
    void setAllowTx(bool on);
    bool allowTx() const { return m_allowTx; }

    // --- cluster peer link (PLAN-cluster.md) ---
    // A peer is the other Mesh25 instance of this SAME station (same address,
    // the hello proves it). One side connects out; the other just listens.
    void connectPeer(const QString &host, quint16 port, const QString &token);
    void disconnectPeer();                // stop the outgoing link + its retries
    bool peerLinkUp() const;              // any authenticated peer, either way
    QString peerStatus() const;           // one line for the Cluster dialog
    void sendToPeers(const QString &type, QJsonObject o);

signals:
    void clientsChanged();                // connect/disconnect/auth — refresh the dialog
    void peersChanged();                  // the cluster link came up or went down
    void peerMessage(const QJsonObject &o);   // heard/roster from the other instance
    void headCommand(const QJsonObject &o);   // a head asked to transmit (send/sendmsg)

private slots:
    void onNewConnection();

private:
    struct Client {
        bool authed = false;
        bool peer = false;                // the other instance, not a watching head
        QString app, ver;                 // from the hello, for the dialog
    };

    void onText(QWebSocket *sock, const QString &text);
    void onGone(QWebSocket *sock);
    void refuse(QWebSocket *sock, const QString &why, const QString &say);
    void sendJson(QWebSocket *sock, const QJsonObject &o);

    QWebSocketServer *m_server = nullptr;
    QHash<QWebSocket*, Client> m_clients;     // pending + authenticated
    quint16 m_port = kDefaultPort;
    QString m_lastError;
    QString m_call, m_grid;
    bool m_allowTx = false;
    std::function<QJsonObject()> m_snapshot;

    // Outgoing peer link (the side that initiates the cluster).
    void peerRetrySoon();
    QWebSocket *m_out = nullptr;
    class QTimer *m_outRetry = nullptr;
    QString  m_outHost, m_outToken, m_outSay;  // outSay: last refuse, for the dialog
    quint16  m_outPort = 0;
    bool     m_outAuthed = false;

    // Brute-force brake: wrong tokens per address; 3 misses = refused on
    // sight for a minute, so a WAN-exposed port can't be hammered.
    struct Misses { int count = 0; qint64 lockedUntil = 0; };
    QHash<QString, Misses> m_misses;
};
