// Protocol test for the remote-head server (PLAN-socket-protocol.md phase 1)
// and the cluster peer link (PLAN-cluster.md transport):
//   - wrong token  -> refuse "bad-token"
//   - wrong proto  -> refuse "proto" with a readable "say"
//   - good hello   -> welcome, then the snapshot
//   - watch-only   -> "ping" answered, a "send" ignored without error
//   - broadcast    -> a live event reaches the authenticated head
//   - peer link    -> same-address peer joins, messages cross both ways,
//                     a different address is refused readably
//   - new token    -> the old one stops working
//   - 3 misses     -> the address is refused on sight ("too-many-tries")
// No radio, no GUI, no station settings touched (its own QSettings scope).

#include "RemoteHead.h"

#include <QCoreApplication>
#include <QWebSocket>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QElapsedTimer>
#include <QSettings>
#include <cstdio>

static int g_fail = 0;
#define CHECK(cond, what) do { \
    if (cond) printf("ok    %s\n", what); \
    else { printf("FAIL  %s\n", what); ++g_fail; } } while (0)

// Collects every text frame a socket receives; take() polls the real
// condition (a frame is here) instead of sleeping blind.
struct Rx {
    QList<QJsonObject> q;
    explicit Rx(QWebSocket &ws) {
        QObject::connect(&ws, &QWebSocket::textMessageReceived, [this](const QString &t) {
            q.append(QJsonDocument::fromJson(t.toUtf8()).object());
        });
    }
    QJsonObject take(int ms = 3000) {
        QElapsedTimer el; el.start();
        while (q.isEmpty() && el.elapsed() < ms)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        return q.isEmpty() ? QJsonObject() : q.takeFirst();
    }
};

static bool openSock(QWebSocket &ws, quint16 port, int ms = 3000)
{
    bool open = false;
    QObject::connect(&ws, &QWebSocket::connected, [&open]() { open = true; });
    ws.open(QUrl(QString("ws://127.0.0.1:%1").arg(port)));
    QElapsedTimer el; el.start();
    while (!open && el.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return open;
}

static QString helloJson(const QString &token, int proto = RemoteHead::kProto,
                         const QString &role = "head")
{
    return QString::fromUtf8(QJsonDocument(QJsonObject{
        { "t", "hello" }, { "role", role }, { "app", "test" }, { "ver", "0" },
        { "proto", proto }, { "token", token } }).toJson(QJsonDocument::Compact));
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    // Own settings scope: the test must never touch a real station's token.
    QCoreApplication::setOrganizationName("LiaisonOS-test");
    QCoreApplication::setApplicationName("Mesh25-remotehead-test");
    QSettings().clear();

    const quint16 port = 25299;
    RemoteHead srv;
    srv.setIdentity("VA2OPS-7", "FN35ab");
    srv.setSnapshotProvider([]() {
        return QJsonObject{ { "me", "VA2OPS-7" },
                            { "stations", QJsonArray{ QJsonObject{ { "call", "VE2GWM" } } } } };
    });
    CHECK(srv.start(port), "server listens");
    const QString good = srv.token();
    CHECK(good.size() == 8, "token generated (8 chars)");

    { // Wrong token is refused, readably.
        QWebSocket ws; Rx rx(ws);
        CHECK(openSock(ws, port), "connect (bad token)");
        ws.sendTextMessage(helloJson("WRONGTOK"));
        const QJsonObject r = rx.take();
        CHECK(r.value("t") == "refuse" && r.value("why") == "bad-token", "bad token -> refuse bad-token");
    }
    { // Wrong protocol: the head gets a sentence it can show the operator.
        QWebSocket ws; Rx rx(ws);
        CHECK(openSock(ws, port), "connect (bad proto)");
        ws.sendTextMessage(helloJson(good, 999));
        const QJsonObject r = rx.take();
        CHECK(r.value("t") == "refuse" && r.value("why") == "proto", "proto mismatch -> refuse proto");
        CHECK(r.value("say").toString().contains("protocol"), "proto refuse is readable");
    }

    QWebSocket head; Rx rx(head);
    { // The real thing: welcome, snapshot, watch-only, live events.
        CHECK(openSock(head, port), "connect (good)");
        head.sendTextMessage(helloJson(good));
        const QJsonObject w = rx.take();
        CHECK(w.value("t") == "welcome" && w.value("call") == "VA2OPS-7", "welcome carries the station");
        CHECK(w.value("proto").toInt() == RemoteHead::kProto, "welcome carries proto");
        const QJsonObject s = rx.take();
        CHECK(s.value("t") == "snapshot", "snapshot follows the welcome");
        CHECK(s.value("stations").toArray().size() == 1, "snapshot carries the provider's state");
        CHECK(srv.clientCount() == 1, "one authenticated head");

        head.sendTextMessage(R"({"t":"send","chan":"CQ","text":"nope"})");
        head.sendTextMessage(R"({"t":"ping"})");
        const QJsonObject p = rx.take();
        CHECK(p.value("t") == "pong", "watch-only: send ignored, ping answered");

        srv.broadcast("line", QJsonObject{ { "chan", "CQ" }, { "text", "hello net" } });
        const QJsonObject l = rx.take();
        CHECK(l.value("t") == "line" && l.value("text") == "hello net", "broadcast reaches the head");
    }

    auto waitFor = [](std::function<bool()> cond, int ms = 4000) {
        QElapsedTimer el; el.start();
        while (!cond() && el.elapsed() < ms)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        return cond();
    };

    RemoteHead peer;                           // the other instance of the SAME station
    { // Cluster peer link, both directions.
        peer.setIdentity("VA2OPS-7", "FN35ab");
        QJsonObject peerGot, srvGot;
        QObject::connect(&peer, &RemoteHead::peerMessage, [&](const QJsonObject &o) { peerGot = o; });
        QObject::connect(&srv,  &RemoteHead::peerMessage, [&](const QJsonObject &o) { srvGot = o; });
        peer.connectPeer("127.0.0.1", port, good);
        CHECK(waitFor([&]{ return peer.peerLinkUp() && srv.peerLinkUp(); }), "peer link up both sides");
        CHECK(srv.clientCount() == 1, "the peer is not counted as a head");

        srv.sendToPeers("heard", QJsonObject{ { "src", "VE2GWM" }, { "dest", "CQ" }, { "info", "QUJD" } });
        CHECK(waitFor([&]{ return peerGot.value("t") == "heard"; }), "heard crosses server -> peer");
        CHECK(peerGot.value("src") == "VE2GWM", "heard carries the frame's source");
        peer.sendToPeers("roster", QJsonObject{ { "stations", QJsonArray() } });
        CHECK(waitFor([&]{ return srvGot.value("t") == "roster"; }), "roster crosses peer -> server");

        RemoteHead wrong;                      // a DIFFERENT address: not our station
        wrong.setIdentity("VA2OPS-9", "FN35ab");
        wrong.connectPeer("127.0.0.1", port, good);
        CHECK(waitFor([&]{ return wrong.peerStatus().contains("address"); }),
              "peer with another address refused, readably");
        CHECK(!wrong.peerLinkUp(), "wrong-address peer never links");
        wrong.disconnectPeer();
    }

    { // A new token retires the old one; the connected head is not kicked.
        const QString fresh = srv.regenerateToken();
        CHECK(fresh != good && fresh.size() == 8, "token regenerated");
        QWebSocket ws; Rx r2(ws);
        CHECK(openSock(ws, port), "connect (old token)");
        ws.sendTextMessage(helloJson(good));
        CHECK(r2.take().value("why") == "bad-token", "old token refused after regenerate");
        CHECK(srv.clientCount() == 1, "existing head stays connected");

        // That was miss #1 for 127.0.0.1; two more lock the address...
        for (int i = 0; i < 2; ++i) {
            QWebSocket w2; Rx r3(w2);
            openSock(w2, port);
            w2.sendTextMessage(helloJson("WRONGTOK"));
            r3.take();
        }
        // ...so now even the RIGHT token is refused on sight for a minute.
        QWebSocket w3; Rx r4(w3);
        CHECK(openSock(w3, port), "connect (locked address)");
        w3.sendTextMessage(helloJson(fresh));
        CHECK(r4.take().value("why") == "too-many-tries", "3 misses lock the address");
    }

    srv.stop();
    CHECK(!srv.isListening() && srv.clientCount() == 0, "stop drops everything");

    printf(g_fail ? "\n%d FAILURE(S)\n" : "\nall passed\n", g_fail);
    return g_fail ? 1 : 0;
}
