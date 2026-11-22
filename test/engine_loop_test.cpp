//
// Mesh25 — engine_loop_test.cpp
// Native twin of the Node mesh-lab: an in-process TCP "RF hub" (chain
// A<->B<->C, A can't hear C) with three REAL MeshEngine + KissTnc stations.
// Exercises the whole native stack (MeshEngine -> KissTnc -> Ax25 -> KISS ->
// Packet -> Keystore -> Ed25519) with NO radios. Exit 0 = PASS.
//
//   mode: mail (default) | via | chat | park
//
#include "../engine/MeshEngine.h"
#include "../engine/KissTnc.h"
#include "../engine/Keystore.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QHostAddress>
#include <QMap>
#include <QList>
#include <QFile>
#include <QDir>
#include <functional>
#include <cstdio>

struct Rec { QString station, type; QVariantMap data; };
static QList<Rec> g_events;
static int g_fails = 0;

static bool has(const QString &st, const QString &type,
                std::function<bool(const QVariantMap &)> pred = {})
{
    for (const auto &e : g_events)
        if (e.station == st && e.type == type && (!pred || pred(e.data))) return true;
    return false;
}
static void check(bool cond, const char *what)
{
    printf("  %s  %s\n", cond ? "\033[32m✓\033[0m" : "\033[31m✗\033[0m", what);
    if (!cond) ++g_fails;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString mode = argc > 1 ? QString(argv[1]) : "mail";
    printf("\n Mesh25 engine loopback — mode: %s  (chain A<->B<->C)\n", qPrintable(mode));
    printf(" ---------------------------------------------------------\n");

    struct S { QString name, call; int ssid; int port; };
    // Default chain A<->B<->C with three distinct callsigns.
    QList<S> stations = { {"A","VA2AAA",0,9201}, {"B","VA2BBB",0,9202}, {"C","VA2CCC",0,9203} };
    QMap<QString, QStringList> nbr = { {"A",{"B"}}, {"B",{"A","C"}}, {"C",{"B"}} };

    // "ssid" mode: ONE operator running TWO stations (a base on air 24/7 and a
    // mobile), plus a far station. The mobile can only reach the far station
    // through its own base. This is ordinary amateur practice and it is the
    // case that breaks if routing compares base callsigns instead of addresses.
    if (mode == "ssid") {
        stations = { {"BASE","VA2OPS",1,9201}, {"MOBI","VA2OPS",2,9202}, {"FAR","VA2GWM",0,9203} };
        nbr = { {"BASE",{"MOBI","FAR"}}, {"MOBI",{"BASE"}}, {"FAR",{"BASE"}} };
    }

    // Clean any parked state from a previous run.
    for (const S &s : stations) {
        const QString addr = s.ssid ? QString("%1-%2").arg(s.call).arg(s.ssid) : s.call;
        QFile::remove(QDir::homePath() + "/.local/share/liaisonos/mesh25/parked-" + addr + ".txt");
    }

    // ---- RF hub: one listener per station, forward raw KISS bytes by adjacency.
    static QMap<QString, QTcpSocket *> live;
    for (const S &s : stations) {
        auto *srv = new QTcpServer(&app);
        if (!srv->listen(QHostAddress::LocalHost, (quint16)s.port)) {
            printf("hub: cannot listen on %d\n", s.port); return 2;
        }
        const QString name = s.name;
        QObject::connect(srv, &QTcpServer::newConnection, &app, [srv, name, nbr]() {
            QTcpSocket *sock = srv->nextPendingConnection();
            live[name] = sock;
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, name, nbr]() {
                const QByteArray b = sock->readAll();
                for (const QString &n : nbr.value(name))
                    if (live.contains(n)) live[n]->write(b);
            });
        });
    }

    // ---- stations: Keystore + KissTnc + MeshEngine ----
    struct Eng { QString name, call; MeshEngine *eng; };
    static QList<Eng> engines;
    for (const S &s : stations) {
        auto *ks = new mesh25::Keystore();           // in-memory (no path -> no save)
        ks->generateIdentity(s.call.toStdString());
        auto *tnc = new KissTnc(&app);
        auto *eng = new MeshEngine(tnc, ks, &app);
        eng->setIdentity(s.call, s.ssid);
        const QString name = s.name;
        QObject::connect(eng, &MeshEngine::engineEvent, &app,
                         [name, eng, mode](const QString &type, const QVariantMap &d) {
            g_events.append({ name, type, d });
            if (type != "status" && type != "ready")
                printf("  [%s] %s\n", qPrintable(name), qPrintable(type));
            // park mode: recipient BROADCASTS a request (no host) when notified.
            // push mode: recipient does nothing — the host pushes on hearing it.
            if (mode == "park" && name == "C" && type == "park-waiting")
                eng->command({ {"type","park-request"} });   // no host = broadcast
        });
        eng->start();
        tnc->open(QString("kiss://127.0.0.1:%1").arg(s.port));
        engines.append({ s.name, s.call, eng });
    }
    auto byName = [](const QString &n) -> MeshEngine * {
        for (const auto &e : engines) if (e.name == n) return e.eng;
        return nullptr;
    };

    // ---- inject the scenario once links are up ----
    QTimer::singleShot(1500, &app, [mode, byName]() {
        printf("  --- injecting %s A -> C ---\n", qPrintable(mode));
        if (mode == "ssid") {
            // FAR -> the MOBILE, routed through the mobile's own BASE. The base
            // and the mobile share the callsign VA2OPS; only the SSID tells
            // them apart. The base must RELAY this, not swallow it.
            byName("FAR")->command({ {"type","mesh"}, {"dest","VA2OPS-2"},
                                     {"via","VA2OPS-1"}, {"text","mobile via base"} });
            // Then mesh mail the other way: mobile -> far, through the base.
            QTimer::singleShot(4000, byName("MOBI"), [byName]() {
                byName("MOBI")->command({ {"type","mail"}, {"to","VA2GWM"}, {"id","ssidm1"},
                                          {"subject","From the mobile"},
                                          {"body","sent while mobile"},
                                          {"mesh",true}, {"via","VA2OPS-1"} });
            });
        } else if (mode == "mail" || mode == "via") {
            QVariantMap c{ {"type","mail"}, {"to","VA2CCC"}, {"id","labm1"},
                           {"subject","Lab test"}, {"body","mail over mesh"}, {"mesh",true} };
            if (mode == "via") c["via"] = "VA2BBB";
            byName("A")->command(c);
        } else if (mode == "chat") {
            byName("A")->command({ {"type","mesh"}, {"dest","VA2CCC"}, {"text","hello mesh"} });
        } else if (mode == "keyx") {
            // A & B don't have each other's keys. A chats; B auto-fetches A's key
            // (TOFU), then A's 2nd message verifies as "Seen".
            byName("A")->command({ {"type","tx"}, {"to","CQ"}, {"text","hello one"} });
            QTimer::singleShot(3000, byName("A"), [byName]() {
                byName("A")->command({ {"type","tx"}, {"to","CQ"}, {"text","hello two"} });
            });
        } else if (mode == "keyall") {
            // A broadcasts "everyone send your key". B replies (A learns B) AND
            // B hears A's signed request (B learns A) — bidirectional from one tap.
            byName("A")->command({ {"type","key-request-all"} });
        } else if (mode == "keyrelay") {
            // Chain A<->B<->C (A can't hear C). Beacons alone: the middle B learns
            // both ends, then AUTO-RELAYS each end's key to the other. NO taps.
            byName("A")->command({ {"type","beacon"}, {"action","once"} });
            byName("C")->command({ {"type","beacon"}, {"action","once"} });
            QTimer::singleShot(4000, byName("B"), [byName]() {   // B beacons later so it heard both first
                byName("B")->command({ {"type","beacon"}, {"action","once"} });
            });
        } else if (mode == "selfpark") {
            // B parks mail at its OWN callsign (recipient C is off-air), then C
            // comes on air (beacons) and B must auto-deliver it.
            byName("B")->command({ {"type","park"}, {"host","VA2BBB"}, {"to","VA2CCC"},
                                   {"id","labm1"}, {"subject","Lab"}, {"body","self-parked"} });
            QTimer::singleShot(2500, byName("C"), [byName]() {
                byName("C")->command({ {"type","beacon"}, {"action","once"}, {"text","QRV"} });
            });
        } else if (mode == "park" || mode == "push") {
            byName("B")->command({ {"type","parking"}, {"enabled",true} });
            QTimer::singleShot(600, byName("A"), [byName]() {
                byName("A")->command({ {"type","park"}, {"host","VA2BBB"}, {"to","VA2CCC"},
                                       {"id","labm1"}, {"subject","Lab"}, {"body","parked"} });
            });
            if (mode == "push") {
                // C just transmits SOMETHING (a beacon) — never asks. B must hear
                // it and push the held mail on its own (no ping-pong).
                QTimer::singleShot(2500, byName("C"), [byName]() {
                    byName("C")->command({ {"type","beacon"}, {"action","once"}, {"text","QRV"} });
                });
            }
        }
    });

    // ---- verdict ----
    QTimer::singleShot(15000, &app, [mode, &app]() {
        printf(" ---------------------------------------------------------\n");
        if (mode == "ssid") {
            // The whole point: one callsign, two stations, told apart by SSID.
            check(has("BASE","mesh-relayed"),
                  "BASE relayed the frame (did NOT swallow it as its own)");
            // A delivered mesh text surfaces as "mesh-msg" (text/origin/dest),
            // not "rx" — rx is for plain chat/DM frames.
            check(has("MOBI","mesh-msg",[](const QVariantMap&d){
                      return d.value("text").toString()=="mobile via base"
                             && d.value("dest").toString()=="VA2OPS-2"
                             && d.value("origin").toString()=="VA2GWM"; }),
                  "MOBILE received the mesh message addressed to VA2OPS-2");
            check(!has("BASE","mesh-msg",[](const QVariantMap&d){
                      return d.value("text").toString()=="mobile via base"; }),
                  "BASE did not deliver VA2OPS-2's mesh message to itself");
            check(!has("BASE","rx",[](const QVariantMap&d){
                      return d.value("message").toString()=="mobile via base"
                             && d.value("kind").toString()=="dm"; }),
                  "BASE did not treat VA2OPS-2 traffic as its own DM");
            check(has("FAR","mail",[](const QVariantMap&d){
                      return d.value("from").toString()=="VA2OPS-2"; }),
                  "FAR filed mail whose origin kept the SSID (VA2OPS-2)");
            check(has("MOBI","mail-ack",[](const QVariantMap&d){
                      return d.value("id").toString()=="ssidm1"; }),
                  "MOBILE got the ack back through its base");
            // Signing is per OPERATOR: base and mobile share the VA2OPS key, so
            // the far station must not see an invalid signature from either.
            check(!has("FAR","rx",[](const QVariantMap&d){
                      return d.value("verification").toString()=="Invalid"; }),
                  "no invalid signatures across SSIDs (one key per callsign)");
        } else if (mode == "mail" || mode == "via") {
            check(has("A","mail-sent",[](const QVariantMap&d){return !d.value("via").toString().isEmpty();}),
                  "A sent mail via mesh");
            if (mode == "via")
                check(has("A","mail-sent",[](const QVariantMap&d){return d.value("via").toString()=="VA2BBB";}),
                      "relay pinned to VA2BBB");
            check(has("B","mesh-relayed"),                                       "B relayed the mail frame");
            check(has("C","mail",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                  "C filed the mail");
            check(has("A","mail-ack",[](const QVariantMap&d){return d.value("id").toString()=="labm1";}),
                  "A saw mail delivered (ACK)");
        } else if (mode == "chat") {
            check(has("A","mesh-sent"),                                          "A originated mesh to C");
            check(has("B","mesh-relayed"),                                       "B relayed it (A can't hear C)");
            check(has("C","mesh-msg",[](const QVariantMap&d){return d.value("origin").toString()=="VA2AAA";}),
                  "C received the mesh chat");
            check(has("A","mesh-ack"),                                           "A got the delivery ack");
        } else if (mode == "park") {
            check(has("A","park-sent"),                                          "A parked mail at host B");
            check(has("B","park-stored",[](const QVariantMap&d){return d.value("to").toString()=="VA2CCC";}),
                  "B is holding it for C");
            check(has("A","park-ack"),                                           "A got the parking confirmation");
            check(has("C","park-waiting"),                                       "C was notified mail is waiting");
            check(has("C","mail",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                  "C received the parked mail");
            check(has("B","park-purged"),                                        "B purged after pickup");
            check(has("A","park-delivered"),                                     "A got the delivery receipt");
        } else if (mode == "keyx") {
            check(has("B","key-requested",[](const QVariantMap&d){return d.value("to").toString()=="VA2AAA";}),
                  "B auto-requested A's key (KeyNotFound)");
            check(has("B","key-learned",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                  "B learned A's key (TOFU)");
            check(has("B","rx",[](const QVariantMap&d){return d.value("message").toString()=="hello two"
                                                           && d.value("verification").toString()=="Seen";}),
                  "A's next message verifies as Seen (unverified-valid)");
        } else if (mode == "keyall") {
            check(has("A","key-learned",[](const QVariantMap&d){return d.value("from").toString()=="VA2BBB";}),
                  "A learned B's key (broadcast reply)");
            check(has("B","key-learned",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                  "B learned A's key (heard the signed broadcast)");
        } else if (mode == "keyrelay") {
            check(has("B","key-learned",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                  "B (middle) learned A");
            check(has("B","key-learned",[](const QVariantMap&d){return d.value("from").toString()=="VA2CCC";}),
                  "B (middle) learned C");
            check(has("A","key-learned",[](const QVariantMap&d){return d.value("from").toString()=="VA2CCC";}),
                  "A AUTO-got C's key relayed by B (no tap)");
            check(has("C","key-learned",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                  "C AUTO-got A's key relayed by B (no tap)");
        } else if (mode == "selfpark") {
            check(has("B","park-sent",[](const QVariantMap&d){return d.value("self").toBool();}),
                  "B self-parked (no transmission)");
            check(has("B","park-stored",[](const QVariantMap&d){return d.value("from").toString()=="VA2BBB";}),
                  "B holds it in its own box (from=B)");
            check(has("C","mail",[](const QVariantMap&d){return d.value("from").toString()=="VA2BBB";}),
                  "C received it when heard (auto-release)");
            check(has("B","park-purged"),                                        "B purged after C picked up");
            check(has("B","park-delivered",[](const QVariantMap&d){return d.value("to").toString()=="VA2CCC";}),
                  "B got a LOCAL receipt (Sent -> delivered, no self-TX)");
        } else if (mode == "push") {
            check(has("A","park-sent"),                                          "A parked mail at host B");
            check(has("B","park-stored",[](const QVariantMap&d){return d.value("to").toString()=="VA2CCC";}),
                  "B is holding it for C");
            check(!has("C","park-requested"),                                    "C never sent a request (no ping-pong)");
            check(has("B","park-served",[](const QVariantMap&d){return d.value("pushed").toBool();}),
                  "B PUSHED on hearing C");
            check(has("C","mail",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                  "C received the pushed mail");
            check(has("B","park-purged"),                                        "B purged after pickup");
            check(has("A","park-delivered"),                                     "A got the delivery receipt");
        }
        printf(" ---------------------------------------------------------\n");
        printf(g_fails == 0 ? " \033[32m✅ %s ENGINE ROUND-TRIP OK\033[0m\n\n"
                            : " \033[31m❌ %s: %d failure(s)\033[0m\n\n",
               qPrintable(mode.toUpper()), g_fails);
        app.exit(g_fails == 0 ? 0 : 1);
    });

    return app.exec();
}
