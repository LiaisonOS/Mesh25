//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : Remote-head server implementation. One JSON object per WebSocket
//           text frame. A connection gets 10 seconds to present a valid hello
//           {"t":"hello","role":"head","proto":1,"token":...} or it is closed;
//           after the welcome it receives the snapshot, then live events.
//

#include "RemoteHead.h"

#include <QWebSocketServer>
#include <QWebSocket>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QRandomGenerator>
#include <QDateTime>
#include <QTimer>

RemoteHead::RemoteHead(QObject *parent) : QObject(parent) {}

bool RemoteHead::start(quint16 port, bool nextFree)
{
    stop();
    m_server = new QWebSocketServer(QStringLiteral("Mesh25"),
                                    QWebSocketServer::NonSecureMode, this);
    bool ok = m_server->listen(QHostAddress::Any, port);
    // Two copies of Mesh25 on one PC: the second one takes the next free port.
    for (int i = 1; !ok && nextFree && i < 10 && int(port) + i < 65536; ++i) {
        if (m_server->listen(QHostAddress::Any, quint16(port + i))) { ok = true; port = quint16(port + i); }
    }
    if (!ok) {
        m_lastError = m_server->errorString();
        m_server->deleteLater();
        m_server = nullptr;
        return false;
    }
    m_port = port;
    m_lastError.clear();
    connect(m_server, &QWebSocketServer::newConnection, this, &RemoteHead::onNewConnection);
    return true;
}

void RemoteHead::stop()
{
    const auto socks = m_clients.keys();
    for (QWebSocket *s : socks) {
        s->close(QWebSocketProtocol::CloseCodeGoingAway, QStringLiteral("station closing"));
        s->deleteLater();
    }
    m_clients.clear();
    if (m_server) {
        m_server->close();
        m_server->deleteLater();
        m_server = nullptr;
    }
    emit clientsChanged();
}

bool RemoteHead::isListening() const
{
    return m_server && m_server->isListening();
}

QString RemoteHead::token()
{
    QSettings s;
    QString t = s.value("remote/token").toString();
    if (t.isEmpty()) t = regenerateToken();
    return t;
}

QString RemoteHead::regenerateToken()
{
    // 8 characters, no look-alikes (0/O, 1/I/l) — it gets read off a 7"
    // screen and typed on a phone.
    static const char set[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
    QString t;
    for (int i = 0; i < 8; ++i)
        t += QLatin1Char(set[QRandomGenerator::system()->bounded(int(sizeof(set)) - 1)]);
    QSettings().setValue("remote/token", t);
    return t;
}

int RemoteHead::clientCount() const
{
    int n = 0;
    for (const Client &c : m_clients)
        if (c.authed && !c.peer) ++n;        // heads only; the cluster peer is not a watcher
    return n;
}

QStringList RemoteHead::clientList() const
{
    QStringList out;
    for (auto it = m_clients.constBegin(); it != m_clients.constEnd(); ++it)
        if (it.value().authed)
            out << QString("%1 %2 — %3%4")
                       .arg(it.value().app.isEmpty() ? QStringLiteral("head") : it.value().app,
                            it.value().ver,
                            it.key()->peerAddress().toString(),
                            it.value().peer ? QStringLiteral("  [cluster peer]") : QString());
    return out;
}

void RemoteHead::setIdentity(const QString &call, const QString &grid)
{
    m_call = call;
    m_grid = grid;
}

void RemoteHead::setAllowTx(bool on)
{
    if (on == m_allowTx) return;
    m_allowTx = on;
    broadcast("caps", QJsonObject{ { "tx", on } });   // tell connected heads live
}

void RemoteHead::setSnapshotProvider(std::function<QJsonObject()> provider)
{
    m_snapshot = std::move(provider);
}

void RemoteHead::broadcast(const QString &type, QJsonObject o)
{
    if (m_clients.isEmpty()) return;
    o.insert(QStringLiteral("t"), type);
    const QString text = QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    for (auto it = m_clients.constBegin(); it != m_clients.constEnd(); ++it)
        if (it.value().authed && !it.value().peer)
            it.key()->sendTextMessage(text);
}

// ---- cluster peer link ------------------------------------------------------

void RemoteHead::sendToPeers(const QString &type, QJsonObject o)
{
    o.insert(QStringLiteral("t"), type);
    const QString text = QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    for (auto it = m_clients.constBegin(); it != m_clients.constEnd(); ++it)
        if (it.value().authed && it.value().peer)
            it.key()->sendTextMessage(text);
    if (m_out && m_outAuthed)
        m_out->sendTextMessage(text);
}

bool RemoteHead::peerLinkUp() const
{
    if (m_out && m_outAuthed) return true;
    for (const Client &c : m_clients)
        if (c.authed && c.peer) return true;
    return false;
}

QString RemoteHead::peerStatus() const
{
    if (peerLinkUp()) return QStringLiteral("linked");
    if (!m_outSay.isEmpty()) return m_outSay;
    if (m_out || (m_outRetry && m_outRetry->isActive()))
        return QString("connecting to %1:%2…").arg(m_outHost).arg(m_outPort);
    return QStringLiteral("off");
}

void RemoteHead::connectPeer(const QString &host, quint16 port, const QString &token)
{
    disconnectPeer();
    m_outHost = host; m_outPort = port; m_outToken = token;
    m_outSay.clear();
    m_out = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    connect(m_out, &QWebSocket::connected, this, [this]() {
        m_out->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
            { QStringLiteral("t"),     QStringLiteral("hello") },
            { QStringLiteral("role"),  QStringLiteral("peer") },
            { QStringLiteral("app"),   QStringLiteral("Mesh25") },
            { QStringLiteral("ver"),   QStringLiteral("1") },
            { QStringLiteral("proto"), kProto },
            { QStringLiteral("addr"),  m_call },
            { QStringLiteral("token"), m_outToken },
        }).toJson(QJsonDocument::Compact)));
    });
    connect(m_out, &QWebSocket::textMessageReceived, this, [this](const QString &text) {
        const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
        if (!doc.isObject()) return;
        const QJsonObject o = doc.object();
        const QString t = o.value(QStringLiteral("t")).toString();
        if (t == QLatin1String("welcome")) {
            m_outAuthed = true;
            m_outSay.clear();
            emit peersChanged();
        } else if (t == QLatin1String("refuse")) {
            // Keep the other side's sentence: the dialog shows WHY, readably.
            m_outSay = o.value(QStringLiteral("say")).toString();
            if (m_outSay.isEmpty()) m_outSay = o.value(QStringLiteral("why")).toString();
            emit peersChanged();
        } else if (t == QLatin1String("heard") || t == QLatin1String("roster")) {
            emit peerMessage(o);
        } else if (t == QLatin1String("ping")) {
            m_out->sendTextMessage(QStringLiteral("{\"t\":\"pong\"}"));
        }
    });
    connect(m_out, &QWebSocket::disconnected, this, [this]() {
        const bool was = m_outAuthed;
        m_outAuthed = false;
        if (m_out) m_out->deleteLater();
        m_out = nullptr;
        if (was) emit peersChanged();
        peerRetrySoon();                     // the link heals itself
    });
    m_out->open(QUrl(QString("ws://%1:%2").arg(host).arg(port)));
}

void RemoteHead::peerRetrySoon()
{
    if (m_outHost.isEmpty()) return;         // disconnectPeer() turned it off
    if (!m_outRetry) {
        m_outRetry = new QTimer(this);
        m_outRetry->setSingleShot(true);
        connect(m_outRetry, &QTimer::timeout, this, [this]() {
            if (!m_outHost.isEmpty() && !m_out)
                connectPeer(m_outHost, m_outPort, m_outToken);
        });
    }
    if (!m_outRetry->isActive()) m_outRetry->start(5000);
}

void RemoteHead::disconnectPeer()
{
    m_outHost.clear();                       // stops the retry loop
    if (m_outRetry) m_outRetry->stop();
    if (m_out) {
        const bool was = m_outAuthed;
        m_outAuthed = false;
        QWebSocket *s = m_out;
        m_out = nullptr;                     // the disconnected lambda sees it gone
        s->close(QWebSocketProtocol::CloseCodeGoingAway, QStringLiteral("cluster off"));
        s->deleteLater();
        if (was) emit peersChanged();
    }
    m_outSay.clear();
}

void RemoteHead::onNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QWebSocket *sock = m_server->nextPendingConnection();
        m_clients.insert(sock, Client{});
        connect(sock, &QWebSocket::textMessageReceived, this,
                [this, sock](const QString &t) { onText(sock, t); });
        connect(sock, &QWebSocket::disconnected, this, [this, sock]() { onGone(sock); });
        // No hello in 10 s (a port scanner, a stray browser) → out.
        QTimer::singleShot(10000, sock, [this, sock]() {
            if (m_clients.contains(sock) && !m_clients[sock].authed)
                refuse(sock, QStringLiteral("no-hello"),
                       QStringLiteral("no hello received — closing"));
        });
    }
}

void RemoteHead::onText(QWebSocket *sock, const QString &text)
{
    if (!m_clients.contains(sock)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
    if (!doc.isObject()) return;                       // not ours; ignore
    const QJsonObject o = doc.object();
    const QString t = o.value(QStringLiteral("t")).toString();
    Client &c = m_clients[sock];

    if (!c.authed) {
        if (t != QLatin1String("hello")) return;       // nothing counts before hello
        const QString addr = sock->peerAddress().toString();
        Misses &miss = m_misses[addr];
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (miss.lockedUntil > now) {
            refuse(sock, QStringLiteral("too-many-tries"),
                   QStringLiteral("too many wrong tokens — wait a minute"));
            return;
        }
        const int proto = o.value(QStringLiteral("proto")).toInt();
        if (proto != kProto) {
            // Readable on the head's screen; never a silent dead link.
            refuse(sock, QStringLiteral("proto"),
                   QString("station speaks protocol %1, this app speaks %2 — "
                           "update the %3").arg(kProto).arg(proto)
                       .arg(proto < kProto ? QStringLiteral("app") : QStringLiteral("station")));
            return;
        }
        const QString role = o.value(QStringLiteral("role")).toString();
        if (role != QLatin1String("head") && role != QLatin1String("peer")) {
            refuse(sock, QStringLiteral("role"),
                   QStringLiteral("unknown role — this station speaks head and peer"));
            return;
        }
        // A cluster peer is the other instance of this SAME station: the
        // address must match ours, or it's a misconfiguration, said plainly.
        if (role == QLatin1String("peer")
            && o.value(QStringLiteral("addr")).toString().toUpper() != m_call.toUpper()) {
            refuse(sock, QStringLiteral("peer-addr"),
                   QString("cluster peers must share one address — this station is %1")
                       .arg(m_call));
            return;
        }
        if (o.value(QStringLiteral("token")).toString() != token()) {
            if (++miss.count >= 3) {
                miss.lockedUntil = now + 60 * 1000;
                miss.count = 0;
            }
            refuse(sock, QStringLiteral("bad-token"),
                   QStringLiteral("wrong token — it is in Station ▸ Remote access…"));
            return;
        }
        m_misses.remove(addr);
        c.authed = true;
        c.peer = (role == QLatin1String("peer"));
        c.app = o.value(QStringLiteral("app")).toString().left(24);
        c.ver = o.value(QStringLiteral("ver")).toString().left(16);
        sendJson(sock, QJsonObject{
            { QStringLiteral("t"),     QStringLiteral("welcome") },
            { QStringLiteral("call"),  m_call },
            { QStringLiteral("grid"),  m_grid },
            { QStringLiteral("proto"), kProto },
            { QStringLiteral("tx"),    m_allowTx },     // may this head transmit?
        });
        if (!c.peer && m_snapshot) {       // a peer exchanges traffic, not GUI state
            QJsonObject snap = m_snapshot();
            snap.insert(QStringLiteral("t"), QStringLiteral("snapshot"));
            sendJson(sock, snap);
        }
        emit clientsChanged();
        if (c.peer) emit peersChanged();
        return;
    }

    // Authenticated. A peer's heard/roster go to the engine through the GUI;
    // for a head everything but ping is ignored on purpose (watch-only) —
    // unknown types are how older stations survive newer clients.
    if (t == QLatin1String("ping")) {
        sendJson(sock, QJsonObject{ { QStringLiteral("t"), QStringLiteral("pong") } });
        return;
    }
    if (c.peer) {
        if (t == QLatin1String("heard") || t == QLatin1String("roster"))
            emit peerMessage(o);
        return;
    }
    // A head asking to transmit. Honoured only when the operator has allowed
    // remote TX; otherwise it is refused with a line the phone can show, and
    // the radio is never keyed.
    if (t == QLatin1String("send") || t == QLatin1String("sendmsg")
        || t == QLatin1String("sendmail") || t == QLatin1String("beacon")) {
        if (m_allowTx) emit headCommand(o);
        else sendJson(sock, QJsonObject{
            { QStringLiteral("t"),   QStringLiteral("denied") },
            { QStringLiteral("why"), QStringLiteral("tx-off") },
            { QStringLiteral("say"), QStringLiteral("this station has remote transmit turned off") },
        });
    }
}

void RemoteHead::onGone(QWebSocket *sock)
{
    const Client c = m_clients.value(sock);
    m_clients.remove(sock);
    sock->deleteLater();
    if (c.authed) emit clientsChanged();
    if (c.authed && c.peer) emit peersChanged();
}

void RemoteHead::refuse(QWebSocket *sock, const QString &why, const QString &say)
{
    sendJson(sock, QJsonObject{
        { QStringLiteral("t"),   QStringLiteral("refuse") },
        { QStringLiteral("why"), why },
        { QStringLiteral("say"), say },
    });
    sock->close(QWebSocketProtocol::CloseCodePolicyViolated, why);
}

void RemoteHead::sendJson(QWebSocket *sock, const QJsonObject &o)
{
    sock->sendTextMessage(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
}
