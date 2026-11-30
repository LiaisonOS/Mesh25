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
#include "../engine/KissFraming.h"
#include "../engine/Ax25.h"
#include "../engine/Packet.h"
#include "../engine/ScenarioRunner.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QRandomGenerator>
#include <QDateTime>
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
static int count(const QString &st, const QString &type,
                 std::function<bool(const QVariantMap &)> pred = {})
{
    int n = 0;
    for (const auto &e : g_events)
        if (e.station == st && e.type == type && (!pred || pred(e.data))) ++n;
    return n;
}
// Lossy RF: return true to drop this frame (sender station name, receiving
// station name, the decoded Mesh25 text) on its way to that one receiver.
static std::function<bool(const QString &, const QString &, const QString &)> g_drop;
static qint64 g_final25OffAt = 0, g_final25OnAt = 0;   // final25: VA2OPS-3's radio off between these
static int g_rreqSeen = 0;   // resend requests that went on the air
static int g_rreqSigned = 0; // ...of which carried a signature (they shouldn't)
static int g_bundles = 0;    // frames carrying several chat lines
static QMap<QString, int> g_maxBundle;   // largest shared frame (info bytes) per sender

// Outside traffic on the frequency (stations not under test): signed-size
// frames from VA2ZZZ to a room nobody joined, written straight to every
// station, so the channel looks busy without any test station pacing it.
static QMap<QString, QTcpSocket *> *g_live = nullptr;
static void flood(int count, int everyMs, int startMs)
{
    for (int i = 0; i < count; ++i)
        QTimer::singleShot(startMs + i * everyMs, []() {
            mesh25::Packet p;
            std::string junk(150, ' ');           // random text: deflate can't shrink it
            for (char &c : junk) c = (char)('a' + QRandomGenerator::global()->bounded(26));
            p.message = junk;
            const auto ax = mesh25::ax25EncodeUi("VA2ZZZ", "ZZ", {}, p.assemble());
            const auto k = mesh25::kissWrap(ax);
            for (QTcpSocket *s : *g_live)
                s->write(reinterpret_cast<const char *>(k.data()), (qint64)k.size());
        });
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

    // Room relay, VA2OPS's bench: two roof stations (B, D) hear both HTs (A, C);
    // the HTs do not hear each other.
    if (mode == "roomrelay2" || mode == "pathfinder2" || mode == "relayorder" || mode == "relayorder2") {
        stations = { {"A","VA2AAA",0,9201}, {"B","VA2BBB",0,9202}, {"C","VA2CCC",0,9203}, {"D","VA2DDD",0,9204} };
        nbr = { {"A",{"B","D"}}, {"B",{"A","C","D"}}, {"C",{"B","D"}}, {"D",{"A","B","C"}} };
    }
    // final25: demo/scenario-25-final.json on VA2OPS's field setup - two roof
    // bases hear everyone, three low-power HTs hear only the bases.
    if ((mode == "final25" || mode == "short25")) {
        stations = { {"P1","VA2PPA",0,9201}, {"P2","VA2PPB",0,9202}, {"A","VA2GWM",0,9203},
                     {"B","VE2GWM",0,9204}, {"C","VA2PPC",0,9205} };
        nbr = { {"P1",{"P2","A","B","C"}}, {"P2",{"P1","A","B","C"}},
                {"A",{"P1","P2"}}, {"B",{"P1","P2"}}, {"C",{"P1","P2"}} };
    }
    if (mode == "roomnorelay")
        nbr = { {"A",{"B","C"}}, {"B",{"A","C"}}, {"C",{"A","B"}} };

    // Numbered-chat modes: everyone hears everyone, losses come from g_drop.
    // "deaf": a bench where everyone hears everyone (as on VA2OPS's bench);
    // the drill deaf list makes A and C out of range of each other.
    if (mode == "deaf" || mode == "dmack" || mode == "dmretry" || mode == "dmackdup" || mode == "dmfail")
        nbr = { {"A",{"B","C"}}, {"B",{"A","C"}}, {"C",{"A","B"}} };
    const QStringList seqModes = { "gap", "gap3p", "lost", "qrt", "dmgap", "shared", "busy", "sharedlost", "sma", "sma3p", "pace", "pacenorm", "lbt", "multi", "bundle", "bundlegap", "starve", "maxframe", "mailscn" };
    if (seqModes.contains(mode))
        nbr = { {"A",{"B","C"}}, {"B",{"A","C"}}, {"C",{"A","B"}} };

    // Clean any parked state and chat counters from a previous run.
    for (const S &s : stations) {
        const QString addr = s.ssid ? QString("%1-%2").arg(s.call).arg(s.ssid) : s.call;
        QFile::remove(QDir::homePath() + "/.local/share/liaisonos/mesh25/parked-" + addr + ".txt");
        QFile::remove(QDir::homePath() + "/.local/share/liaisonos/mesh25/seq-" + addr + ".txt");
    }

    // ---- RF hub: one listener per station, forward raw KISS bytes by adjacency.
    static QMap<QString, QTcpSocket *> live;
    g_live = &live;
    for (const S &s : stations) {
        auto *srv = new QTcpServer(&app);
        if (!srv->listen(QHostAddress::LocalHost, (quint16)s.port)) {
            printf("hub: cannot listen on %d\n", s.port); return 2;
        }
        const QString name = s.name;
        QObject::connect(srv, &QTcpServer::newConnection, &app, [srv, name, nbr]() {
            QTcpSocket *sock = srv->nextPendingConnection();
            live[name] = sock;
            auto *dec = new mesh25::KissDecoder();
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, name, nbr, dec]() {
                const QByteArray b = sock->readAll();
                std::vector<std::vector<uint8_t>> frames;   // AX.25, KISS framing removed
                dec->feed(reinterpret_cast<const uint8_t *>(b.constData()), (size_t)b.size(), frames);
                for (const auto &ax25 : frames) {
                    QString text;
                    mesh25::Ax25Frame ax;
                    bool isSigned = false;
                    if (mesh25::ax25DecodeUi(ax25, ax)) {
                        try {
                            const auto pk = mesh25::Packet::disassemble(ax.info);
                            text = QString::fromStdString(pk.message);
                            isSigned = pk.isSigned;
                        } catch (...) {}
                    }
                    if (text.startsWith(QStringLiteral("\001C\001")) && text.contains(QChar(0x1E))) {
                        ++g_bundles;
                        g_maxBundle[name] = qMax(g_maxBundle.value(name), (int)ax.info.size());
                    }
                    if (text.startsWith(QStringLiteral("\001RREQ\001"))) {
                        ++g_rreqSeen;
                        if (isSigned) ++g_rreqSigned;
                    }
                    const auto wrapped = mesh25::kissWrap(ax25);
                    for (const QString &n : nbr.value(name)) {
                        if (!live.contains(n)) continue;
                        if (g_drop && g_drop(name, n, text)) {
                            printf("  ~~ RF loss: %s -> %s\n", qPrintable(name), qPrintable(n));
                            continue;
                        }
                        live[n]->write(reinterpret_cast<const char *>(wrapped.data()), (qint64)wrapped.size());
                    }
                }
            });
        });
    }

    // ---- stations: Keystore + KissTnc + MeshEngine ----
    struct Eng { QString name, call; MeshEngine *eng; };
    static QList<Eng> engines;
    static QMap<QString, ScenarioRunner *> runners;   // mailscn: the real drill runner per station
    QList<QPair<QString, mesh25::Keystore *>> stores;
    for (const S &s : stations) {
        auto *ks = new mesh25::Keystore();           // in-memory (no path -> no save)
        ks->generateIdentity(s.call.toStdString());
        stores.append({ s.call, ks });
        auto *tnc = new KissTnc(&app);
        auto *eng = new MeshEngine(tnc, ks, &app);
        eng->setIdentity(s.call, s.ssid);
        const QString name = s.name;
        QObject::connect(eng, &MeshEngine::engineEvent, &app,
                         [name, eng, mode](const QString &type, const QVariantMap &d) {
            g_events.append({ name, type, d });
            if (runners.contains(name)) runners[name]->onEvent(type, d);
            if ((mode == "final25" || mode == "short25") && name == "A" && type == "dm-failed") {
                static int fails = 0;
                if (++fails == 2) g_final25OnAt = QDateTime::currentMSecsSinceEpoch() + 60000;
            }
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
    // Numbered-chat tests: the stations already know each other's keys, as on
    // a net where everyone has met - no key exchange traffic to wait behind.
    if (seqModes.contains(mode))
        for (const auto &a : stores)
            for (const auto &b : stores)
                if (a.first != b.first)
                    a.second->addPublicKey(b.first.toStdString(), b.second->myPublicKey());

    // keymesh: B (the relay) knows A and C; A and C know only B. keymesh2: B
    // does not know C's key either.
    if (mode == "keymesh" || mode == "keymesh2") {
        auto ks = [&](const QString &call) -> mesh25::Keystore * {
            for (const auto &p : stores) if (p.first == call) return p.second;
            return nullptr; };
        auto give = [&](const QString &to, const QString &of) {
            ks(to)->addPublicKey(of.toStdString(), ks(of)->myPublicKey()); };
        give("VA2AAA", "VA2BBB"); give("VA2CCC", "VA2BBB"); give("VA2BBB", "VA2AAA");
        if (mode == "keymesh") give("VA2BBB", "VA2CCC");
    }

    // mailscn: run demo/scenario-mail.json for real, call signs mapped onto
    // the harness stations (VA2GWM->A, VE2GWM->B, VA2OPS-1->C).
    if (mode == "mailscn") {
        QFile in(QStringLiteral(MESH25_SRC "/demo/scenario-mail.json"));
        if (!in.open(QIODevice::ReadOnly)) { printf("cannot read scenario-mail.json\n"); return 2; }
        QString js = QString::fromUtf8(in.readAll());
        js.replace("VA2OPS-1", "VA2CCC").replace("VE2GWM", "VA2BBB").replace("VA2GWM", "VA2AAA");
        const QString tmp = QDir::tempPath() + "/m25-scenario-mail.json";
        QFile out(tmp);
        out.open(QIODevice::WriteOnly); out.write(js.toUtf8()); out.close();
        for (const auto &e : engines) {
            auto *r = new ScenarioRunner(e.eng, &app);
            const QString nm = e.name;
            QObject::connect(r, &ScenarioRunner::logLine, &app, [nm](const QString &t) {
                printf("    {%s} %s\n", qPrintable(nm), qPrintable(t)); });
            QString err;
            if (!r->load(tmp, e.call, &err)) { printf("load %s: %s\n", qPrintable(e.call), qPrintable(err)); return 2; }
            runners.insert(e.name, r);
        }
    }

    if ((mode == "final25" || mode == "short25")) {
        QFile in(mode == "short25" ? QStringLiteral(MESH25_SRC "/demo/scenario-25-short.json")
                                   : QStringLiteral(MESH25_SRC "/demo/scenario-25-final.json"));
        if (!in.open(QIODevice::ReadOnly)) { printf("cannot read scenario-25-final.json\n"); return 2; }
        QString js = QString::fromUtf8(in.readAll());
        js.replace("VA2OPS-1", "VA2PPA").replace("VA2OPS-2", "VA2PPB").replace("VA2OPS-3", "VA2PPC");
        const QString tmp = QDir::tempPath() + "/m25-scenario-final.json";
        QFile out(tmp);
        out.open(QIODevice::WriteOnly); out.write(js.toUtf8()); out.close();
        static const QMap<QString, QString> grid = { {"P1","FN35fm"}, {"P2","FN36jh"}, {"A","FN35fl"},
                                                     {"B","FN35gl"}, {"C","FN35fn"} };
        for (const auto &e : engines) {
            auto *r = new ScenarioRunner(e.eng, &app);
            const QString nm = e.name;
            MeshEngine *eng = e.eng;
            QObject::connect(r, &ScenarioRunner::logLine, &app, [nm](const QString &t) {
                printf("    {%s} %s\n", qPrintable(nm), qPrintable(t)); });
            // Stand-in for the GUI: beacons carry the station's grid; a DM goes
            // through the learned relay, the way the GUI picks it.
            r->setPerformer([nm, eng](const QJsonObject &a0) {
                QVariantMap a = a0.toVariantMap();
                const QString t = a.value("type").toString();
                if (t == "beacon") { a["grid"] = grid.value(nm); a["text"] = "QRV"; }
                if (t == "tx" && a.value("to").toString() != "CQ") {
                    bool ok = false, conf = false;
                    const QStringList via = eng->routeTo(a.value("to").toString(), &ok, &conf);
                    if (ok && !via.isEmpty()) a["via"] = via.first();
                    printf("    {%s} DM to %s via %s\n", qPrintable(nm), qPrintable(a.value("to").toString()),
                           ok && !via.isEmpty() ? qPrintable(via.first()) : "direct");
                }
                eng->command(a);
            });
            QString err;
            if (!r->load(tmp, e.call, &err)) { printf("load %s: %s\n", qPrintable(e.call), qPrintable(err)); return 2; }
            runners.insert(e.name, r);
        }
        // VA2OPS-3's operator turns the HT off after its [S6] line, back on
        // 60 s after VA2GWM's second DM failed.
        g_drop = [](const QString &f, const QString &t, const QString &x) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (f == "C" && x.contains("[S6] VA2PPC going QRT") && !g_final25OffAt) {
                g_final25OffAt = now + 3000; return false; }
            const bool off = g_final25OffAt && now >= g_final25OffAt && (!g_final25OnAt || now < g_final25OnAt);
            return off && (f == "C" || t == "C");
        };
    }

    auto byName = [](const QString &n) -> MeshEngine * {
        for (const auto &e : engines) if (e.name == n) return e.eng;
        return nullptr;
    };

    // ---- inject the scenario once links are up ----
    QTimer::singleShot(1500, &app, [mode, byName]() {
        printf("  --- injecting %s A -> C ---\n", qPrintable(mode));
        auto say = [byName](const QString &st, const QString &to, const QString &text, int atMs) {
            QTimer::singleShot(atMs, Qt::PreciseTimer, byName(st), [byName, st, to, text]() {
                byName(st)->command({ {"type","tx"}, {"to",to}, {"text",text} });
            });
        };
        static bool resendPhase = false;
        if (mode == "gap" || mode == "gap3p" || mode == "lost" || mode == "shared" || mode == "sharedlost") {
            if (mode == "gap") {             // C misses #2 once; the author fills it
                static int lostOnce = 0;
                g_drop = [](const QString &f, const QString &t, const QString &x) {
                    return f == "A" && t == "C" && x.endsWith("|two") && lostOnce++ == 0; };
            } else if (mode == "gap3p") {    // the author's resend is lost too: B must answer
                // A goes off the air (its resend is lost too) once its #3 is out.
                g_drop = [](const QString &f, const QString &t, const QString &x) {
                    if (f == "A" && x.endsWith("|three")) resendPhase = true;
                    return f == "A" && x.endsWith("|two") && (t == "C" || resendPhase); };
            } else if (mode == "sharedlost") { // #2 never reaches B nor C: each asks 3 times itself
                g_drop = [](const QString &, const QString &t, const QString &x) {
                    return (t == "B" || t == "C") && x.endsWith("|two"); };
            } else if (mode == "lost") {     // #2 never reaches C, from anyone
                g_drop = [](const QString &, const QString &t, const QString &x) {
                    return t == "C" && x.endsWith("|two"); };
            } else {                         // B and C both miss #2 once
                static int lostB = 0, lostC = 0;
                g_drop = [](const QString &f, const QString &t, const QString &x) {
                    if (f != "A" || !x.endsWith("|two")) return false;
                    return t == "B" ? lostB++ == 0 : lostC++ == 0; };
            }
            say("A", "CQ", "one", 0);
            say("A", "CQ", "two", 1500);
            say("A", "CQ", "three", 3000);
        } else if (mode == "sma" || mode == "sma3p") {
            // C never gets A's #1 (as if C came on the air after it): no gap is
            // ever seen. An operator sends it again with SMA#1.
            static int lostOnce = 0;          // only the original is lost, not the SMA copy
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "A" && t == "C" && x.endsWith("|one") && lostOnce++ == 0; };
            say("A", "CQ", "one", 0);
            say("A", "CQ", "two", 1500);
            say("A", "CQ", "three", 3000);
            const QString who = mode == "sma" ? "A" : "B";
            QTimer::singleShot(6000, byName(who), [byName, who, mode]() {
                QVariantMap c{ {"type","resend"}, {"room","CQ"}, {"from",1}, {"to",1} };
                if (mode == "sma3p") c["origin"] = "VA2AAA";     // B sends A's line from its copy
                byName(who)->command(c);
                byName(who)->command({ {"type","resend"}, {"room","CQ"}, {"from",99}, {"to",99} });
            });
        } else if (mode == "pace" || mode == "pacenorm") {
            // pace: the frequency is full of outside traffic; A's lines must be
            // held, then go out when it clears, and a line taken back never goes.
            if (mode == "pace") flood(70, 250, 0);   // ~17 s of heavy traffic
            // pacenorm: a warm-up line first - it starts the automatic key
            // exchange, which is real traffic. The test lines come once that
            // has long gone quiet.
            const int at = mode == "pace" ? 9000 : 40000;
            if (mode == "pacenorm") say("A", "CQ", "warm-up", 0);
            for (int i = 1; i <= 3; ++i) say("A", "CQ", QString("held %1").arg(i), at + i * 500);
            if (mode == "pace") {
                say("A", "CQ", "taken back", 11500);
                QTimer::singleShot(12000, Qt::PreciseTimer, byName("A"), []() {
                    for (const auto &e : g_events)
                        if (e.station == "A" && e.type == "queued"
                            && e.data.value("message").toString() == "taken back")
                            for (const auto &x : engines)
                                if (x.name == "A")
                                    x.eng->command({ {"type","cancel-queued"},
                                                     {"qid", e.data.value("qid")} });
                });
            }
        } else if (mode == "starve") {
            // Outside traffic every 3 s for 90 s: only short quiet gaps. A line
            // in any slot must still get out - its waiting adds up across gaps.
            flood(30, 3000, 0);
            say("A", "CQ", "warm-up", 0);
            for (int i = 1; i <= 3; ++i) say("A", "CQ", QString("patient %1").arg(i), 40000 + i * 300);
        } else if ((mode == "final25" || mode == "short25")) {
            runners["P1"]->roll();               // VA2OPS-1 opens; the others join on their cues
        } else if (mode == "mailscn") {
            runners["A"]->roll();            // VA2GWM and VE2GWM are rolled by hand
            runners["B"]->roll();
        } else if (mode == "maxframe") {
            // A's radio is a weak TNC (--max-frame 120): its waiting lines must
            // still go out, one per frame, never bundled past the limit.
            byName("A")->command({ {"type","max-frame"}, {"bytes",120} });
            flood(60, 250, 0);
            say("A", "CQ", "warm-up", 0);
            for (int i = 1; i <= 3; ++i) say("A", "CQ", QString("pile %1").arg(i), 8000 + i * 400);
        } else if (mode == "bundle" || mode == "bundlegap") {
            // A's lines pile up while outside traffic fills the frequency; when
            // it clears they leave together, one frame, one signature.
            flood(60, 250, 0);
            say("A", "CQ", "warm-up", 0);
            for (int i = 1; i <= 3; ++i) say("A", "CQ", QString("pile %1").arg(i), 8000 + i * 400);
            if (mode == "bundlegap") {
                // ...and that shared frame is lost to C once. A's next line
                // shows C the hole; one request, one resend of the frame.
                static int lostOnce = 0;
                g_drop = [](const QString &f, const QString &t, const QString &x) {
                    return f == "A" && t == "C" && x.contains(QChar(0x1E)) && lostOnce++ == 0; };
                say("A", "CQ", "after", 55000);
            }
        } else if (mode == "multi") {
            // C misses one line from A AND one from B: one request asks for both.
            static int lostA = 0, lostB = 0;
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                if (t != "C") return false;
                if (f == "A" && x.endsWith("|a2")) return lostA++ < 2;   // the line AND its first resend
                if (f == "B" && x.endsWith("|b2")) return lostB++ == 0;
                return false; };
            say("A", "CQ", "warm-up a", 0);
            say("B", "CQ", "warm-up b", 500);
            // 10 s apart: each line leaves alone (no listen-before-talk wait,
            // so nothing shares a frame) - the test is about the request.
            say("A", "CQ", "a2", 30000);
            say("B", "CQ", "b2", 40000);
            say("A", "CQ", "a3", 50000);     // reveals A's hole; its first resend is lost too
            say("B", "CQ", "b3", 58000);     // reveals B's hole while A's is still open
        } else if (mode == "lbt") {
            // Listen before talk: B is on the air; A presses Send right after.
            // A must wait for B to finish and the frequency to be clear.
            say("A", "CQ", "warm-up", 0);     // key exchange happens now, long before
            say("B", "CQ", "B talking", 40000);
            say("A", "CQ", "A answers", 40100);
        } else if (mode == "busy") {         // a congested channel: recovery must back off, then work
            // A's first lines may share a frame (held during the flood): the
            // frame carrying #2 is lost to C; #3, sent alone later, shows the hole.
            static int lostOnce = 0;
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "A" && t == "C"
                       && (x.endsWith("|two") || x.contains(QStringLiteral("|two") + QChar(0x1E)))
                       && lostOnce++ == 0; };
            flood(40, 250, 0);               // outside stations fill the frequency for 10 s
            say("A", "CQ", "one", 0);        // before the flood: C knows where A starts
            say("A", "CQ", "two", 11500);
            say("A", "CQ", "three", 40000);
        } else if (mode == "qrt") {          // C misses A's LAST line; A's QRT reveals it
            static int lostOnce = 0;
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "A" && t == "C" && x.endsWith("|two") && lostOnce++ == 0; };
            say("A", "CQ", "one", 0);
            say("A", "CQ", "two", 1500);
            QTimer::singleShot(4000, byName("A"), [byName]{ byName("A")->command({ {"type","qrt"} }); });
        } else if (mode == "relayorder" || mode == "relayorder2") {
            // A at FN35fl; one roof station 2 km away, the other ~96 km away.
            // relayorder: D is the far one; relayorder2: B is.
            const bool dFar = mode == "relayorder";
            const QMap<QString, QString> grid = { {"A","FN35fl"}, {"C","FN35fm"},
                {"B", dFar ? "FN35fm" : "FN36jh"}, {"D", dFar ? "FN36jh" : "FN35fm"} };
            int t = 300;
            for (int round = 0; round < 2; ++round)
                for (const QString &n : QStringList{ "A", "B", "C", "D" }) {
                    const QString g = grid.value(n);
                    QTimer::singleShot(t, byName(n), [byName, n, g]() {
                        byName(n)->command({ {"type","beacon"}, {"action","once"}, {"text","QRV"}, {"grid", g} }); });
                    t += 2500;
                }
            say("A", "CQ", "who covers more", t + 1500);
        } else if (mode == "roomrelay" || mode == "roomnorelay" || mode == "roomrelay2") {
            // Everyone beacons twice (so each beacon lists who it heard), then
            // A says something in CQ.
            QStringList who{ "A", "B", "C" };
            if (mode == "roomrelay2") who << "D";
            int t = 300;
            for (int round = 0; round < 2; ++round)
                for (const QString &n : who) {
                    QTimer::singleShot(t, byName(n), [byName, n]() {
                        byName(n)->command({ {"type","beacon"}, {"action","once"}, {"text","QRV"} }); });
                    t += 2500;
                }
            say("A", "CQ", "hello the net", t + 1500);
            QTimer::singleShot(t + 9000, byName("A"), [byName, who]() {
                for (const QString &n : who) byName(n)->command({ {"type","routes"} }); });
        } else if (mode == "beaconearly") {
            // B beacons on its schedule (first one within ~30 s); C comes on air
            // right after it (inside B's 2-min minimum). B must still list C in an
            // early beacon at the end of those 2 min, not at its next 15-min one.
            byName("B")->command({ {"type","beacon"}, {"action","start"}, {"intervalMin",15}, {"text","QRV"} });
            QTimer::singleShot(35000, byName("C"), [byName]() {
                byName("C")->command({ {"type","beacon"}, {"action","once"}, {"text","QRV"} }); });
        } else if (mode == "keymesh" || mode == "keymesh2") {
            // C and B beacon (B's lists C), then A re-fetches C's key: A cannot hear C.
            QTimer::singleShot(300, byName("C"), [byName]() {
                byName("C")->command({ {"type","beacon"}, {"action","once"}, {"text","QRV"} }); });
            QTimer::singleShot(2800, byName("B"), [byName]() {
                byName("B")->command({ {"type","beacon"}, {"action","once"}, {"text","QRV"} }); });
            if (mode == "keymesh2")             // nobody holds C's key when A asks: B must fetch it
                QTimer::singleShot(5500, byName("B"), [byName]() {
                    byName("B")->command({ {"type","key-forget"}, {"call","VA2CCC"} });
                    byName("A")->command({ {"type","key-forget"}, {"call","VA2CCC"} }); });
            QTimer::singleShot(6000, byName("A"), [byName]() {
                byName("A")->command({ {"type","key-request"}, {"call","VA2CCC"} }); });
        } else if (mode == "pathfinder2") {  // two roof stations both answer A's search for C
            say("C", "CQ", "C on the air", 300);   // B and D hear C
            QTimer::singleShot(2500, byName("A"), [byName]() {
                byName("A")->command({ {"type","pathfinder"}, {"target","VA2CCC"} }); });
        } else if (mode == "dmack") {        // a DM is ACKed, nothing resent
            say("A", "VA2CCC", "hello C", 0);
        } else if (mode == "dmretry") {      // the line is lost once: resent, then ACKed
            static int lost = 0;
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "A" && t == "C" && x.endsWith("|lost first") && lost++ == 0; };
            say("A", "VA2CCC", "lost first", 0);
        } else if (mode == "dmackdup") {     // the ACK is lost once: line resent, re-ACKed, shown once
            static int lost = 0;
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "C" && t == "A" && x.startsWith(QStringLiteral("\001DACK\001")) && lost++ == 0; };
            say("A", "VA2CCC", "ack lost", 0);
        } else if (mode == "dmfail") {       // C never gets it: 3 resends, then not delivered
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "A" && t == "C" && x.endsWith("|nobody home"); };
            say("A", "VA2CCC", "nobody home", 0);
        } else if (mode == "dmrelay") {      // chain A-B-C: DM through B, ACK back through B
            byName("A")->command({ {"type","tx"}, {"to","VA2CCC"}, {"via","VA2BBB"}, {"text","through B"} });
        } else if (mode == "routehealth") {  // chain A-B-C: C goes off the air, DMs via B fail, then C is back
            static bool cOff = false;
            g_drop = [](const QString &f, const QString &t, const QString &) {
                return cOff && ((f == "B" && t == "C") || (f == "C" && t == "B")); };
            byName("A")->command({ {"type","tx"}, {"to","VA2CCC"}, {"via","VA2BBB"}, {"text","works"} });
            QTimer::singleShot(10000, byName("A"), [byName]() {
                byName("A")->command({ {"type","routes"} });
                cOff = true;
                byName("A")->command({ {"type","tx"}, {"to","VA2CCC"}, {"via","VA2BBB"}, {"text","lost one"} });
            });
            QTimer::singleShot(16000, byName("A"), [byName]() {
                byName("A")->command({ {"type","tx"}, {"to","VA2CCC"}, {"via","VA2BBB"}, {"text","lost two"} });
            });
            QTimer::singleShot(285000, byName("A"), [byName]() {
                byName("A")->command({ {"type","routes"} });
                cOff = false;                  // C is back: a DM through B works again
                byName("A")->command({ {"type","tx"}, {"to","VA2CCC"}, {"via","VA2BBB"}, {"text","back again"} });
            });
            QTimer::singleShot(305000, byName("A"), [byName]() { byName("A")->command({ {"type","routes"} }); });
        } else if (mode == "dmhoplost") {    // the line never reaches the relay once: resent early
            static int lost = 0;
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "A" && t == "B" && x.endsWith("|to the relay") && lost++ == 0; };
            byName("A")->command({ {"type","tx"}, {"to","VA2CCC"}, {"via","VA2BBB"}, {"text","to the relay"} });
        } else if (mode == "dmgap") {        // direct messages A -> C, #2 lost once
            static int lostOnce = 0;
            g_drop = [](const QString &f, const QString &t, const QString &x) {
                return f == "A" && t == "C" && x.endsWith("|d2") && lostOnce++ == 0; };
            say("A", "VA2CCC", "d1", 0);
            say("A", "VA2CCC", "d2", 1500);
            say("A", "VA2CCC", "d3", 3000);
        } else if (mode == "ssid") {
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
        } else if (mode == "deaf") {
            byName("A")->command({ {"type","drill-deaf"}, {"calls", QStringList{"VA2CCC"}} });
            byName("C")->command({ {"type","drill-deaf"}, {"calls", QStringList{"VA2AAA"}} });
            byName("A")->command({ {"type","mail"}, {"to","VA2CCC"}, {"id","deafm1"},
                                   {"subject","Deaf"}, {"body","through B only"}, {"mesh",true} });
            QTimer::singleShot(11000, byName("A"), [byName]() {
                for (const char *n : { "A", "B", "C" }) byName(n)->command({ {"type","routes"} });
            });
        } else if (mode == "qrtquiet") {     // C alone in its corner: said nothing, heard nobody
            QTimer::singleShot(2000, byName("C"), [byName]() { byName("C")->command({ {"type","qrt"} }); });
        } else if (mode == "kissdrop") {     // the hub drops A's KISS link: A must reconnect by itself
            QTimer::singleShot(2000, byName("A"), []() { if (g_live->value("A")) g_live->value("A")->abort(); });
            say("A", "CQ", "after the drop", 12000);
        } else if (mode == "range") {        // B pings 3 times with its position; A and C (both hear B) log them
            for (int n = 1; n <= 3; ++n)
                QTimer::singleShot(n * 2500, byName("B"), [byName, n]() {
                    byName("B")->command({ {"type","range-ping"}, {"run","R1"}, {"n",n}, {"of",3},
                                           {"pos", "45.50000,-73.60000"} });
                });
        } else if (mode == "trace" || mode == "tracelost") {
            // Traceroute A -> C over the chain (only B links them). tracelost:
            // a station nobody has - the request must time out, not hang.
            byName("A")->command({ {"type","trace"}, {"target", mode == "trace" ? "VA2CCC" : "VA2ZZZ"},
                                   {"timeoutMs", 12000} });
        } else if (mode == "routes") {
            // Route learning (PLAN-routing step 1): one mesh mail A -> C, then
            // every station reports what it learned.
            byName("A")->command({ {"type","mail"}, {"to","VA2CCC"}, {"id","routem1"},
                                   {"subject","Routes"}, {"body","learn the way"}, {"mesh",true} });
            QTimer::singleShot(11000, byName("A"), [byName]() {
                for (const char *n : { "A", "B", "C" }) byName(n)->command({ {"type","routes"} });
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
    const int verdictMs = mode == "sharedlost" ? 160000 : mode == "lost" ? 80000
                        : (mode == "busy" || mode == "pace" || mode == "bundle" || mode == "maxframe") ? 75000
                        : mode == "final25" ? 1000000 : mode == "short25" ? 300000 : mode == "mailscn" ? 330000 : mode == "starve" ? 130000 : mode == "bundlegap" ? 100000
                        : (mode == "pacenorm" || mode == "lbt") ? 60000 : mode == "multi" ? 110000
                        : mode == "gap3p" ? 45000
                        : mode == "pathfinder2" ? 15000 : (mode == "trace" || mode == "tracelost" || mode == "kissdrop" || mode == "qrtquiet") ? 16000
                        : (mode == "keymesh" || mode == "keymesh2") ? 20000
                        : mode == "beaconearly" ? 190000
                        : (mode == "relayorder" || mode == "relayorder2") ? 40000
                        : (mode == "roomrelay" || mode == "roomnorelay") ? 30000 : mode == "roomrelay2" ? 40000
                        : mode == "routehealth" ? 320000 : mode == "dmfail" ? 150000 : (mode == "dmretry" || mode == "dmackdup") ? 60000
                        : (mode == "dmack" || mode == "dmrelay") ? 20000 : mode == "dmhoplost" ? 40000
                        : seqModes.contains(mode) ? 25000 : 15000;
    QTimer::singleShot(verdictMs, &app, [mode, &app]() {
        printf(" ---------------------------------------------------------\n");
        auto rxText = [](const QString &st, const QString &text, std::function<bool(const QVariantMap &)> more = {}) {
            return has(st, "rx", [text, more](const QVariantMap &d) {
                return d.value("message").toString() == text && (!more || more(d)); });
        };
        auto isLate = [](const QVariantMap &d) { return d.value("late").toBool(); };
        if (mode == "gap") {
            check(has("C","chat-gap",[](const QVariantMap&d){ return d.value("seq").toInt()==2
                      && d.value("before").toInt()==3 && d.value("from").toString()=="VA2AAA"
                      && d.value("channel").toString()=="CQ"; }),
                  "C saw #2 missing (between #1 and #3)");
            check(has("C","chat-request"),                                     "C asked for it");
            check(has("A","chat-resent"),                                      "A (the author) resent it");
            check(rxText("C","two",isLate),                                    "C got #2, marked late");
            check(rxText("C","two",[](const QVariantMap&d){
                      const qint64 t = d.value("sent").toLongLong();
                      return t > 0 && qAbs(QDateTime::currentMSecsSinceEpoch() - t) < 60000; }),
                  "the late #2 carries its author's send time");
            check(rxText("C","three",[](const QVariantMap&d){ return !d.value("late").toBool()
                      && d.value("seq").toInt()==3; }),                       "C got #3 normally");
            check(count("B","rx",[](const QVariantMap&d){ return d.value("message").toString()=="two"; })==1,
                  "B (had #2) did not show the resend twice");
            check(!has("C","chat-lost"),                                       "nothing given up");
        } else if (mode == "gap3p") {
            check(has("C","chat-gap",[](const QVariantMap&d){ return d.value("seq").toInt()==2; }),
                  "C saw #2 missing");
            check(has("B","chat-resent"),                                      "B (third station) resent it");
            check(rxText("C","two",[](const QVariantMap&d){ return d.value("late").toBool()
                      && d.value("via").toString()=="VA2BBB" && d.value("from").toString()=="VA2AAA"; }),
                  "C got #2 from B, still credited to A");
            check(!has("C","rx",[](const QVariantMap&d){ return d.value("verification").toString()=="Invalid"; }),
                  "the relayed copy kept A's valid signature");
        } else if (mode == "lost") {
            check(count("C","chat-request")==3,                                "C asked exactly 3 times");
            check(has("C","chat-lost",[](const QVariantMap&d){ return d.value("seq").toInt()==2; }),
                  "C gave up on #2 (not received)");
            check(!rxText("C","two"),                                          "and never showed it");
        } else if (mode == "pace") {
            check(has("A","channel",[](const QVariantMap&d){ return d.value("state").toString()!="normal"; }),
                  "A saw the frequency busy");
            check(count("A","queued")==4,                                      "A held its 4 lines instead of sending");
            check(has("A","unqueued",[](const QVariantMap&d){ return d.value("message").toString()=="taken back"; }),
                  "the line taken back left the outbox");
            check(!rxText("C","taken back"),                                   "and never went on the air");
            check(rxText("C","held 1") && rxText("C","held 2") && rxText("C","held 3"),
                  "the 3 held lines all reached C");
            qint64 w = 0;
            for (const auto &e : g_events)
                if (e.station == "A" && e.type == "tx") w = qMax(w, e.data.value("waited").toLongLong());
            printf("  (longest wait in A's outbox: %.1f s)\n", w / 1000.0);
            check(w > 3000,                                                    "they waited for the frequency to clear");
        } else if ((mode == "final25" || mode == "short25")) {
            for (const QString n : { "P1", "P2", "A", "B", "C" })
                printf("  (%s runner: %s — %s)\n", qPrintable(n),
                       runners[n]->state() == ScenarioRunner::State::Finished ? "finished" : "NOT finished",
                       qPrintable(runners[n]->statusLine()));
            check(count("P1","beacon") >= (mode == "short25" ? 4 : 6),        "bases heard everyone's beacons");
            check(count("B","rx",[](const QVariantMap&d){ return d.value("message").toString().contains("[S2] VA2GWM"); }) == 1,
                  "[S2] VE2GWM got VA2GWM's CQ line once (one base passed it on)");
            check(count("C","rx",[](const QVariantMap&d){ return d.value("message").toString().contains("[S2] VE2GWM"); }) == 1,
                  "[S2] VA2OPS-3 got VE2GWM's line once");
            check(has("A","dm-hop") && has("A","dm-acked",[](const QVariantMap&d){ return d.value("channel").toString()=="VE2GWM"; }),
                  "[S3] VA2GWM's DM: hop ACK, then delivered");
            check(has("B","dm-acked",[](const QVariantMap&d){ return d.value("channel").toString()=="VA2GWM"; }),
                  "[S3] VE2GWM's reply delivered");
            check(has("A","trace-result",[](const QVariantMap&d){ return d.value("target").toString()=="VA2PPC"
                      && !d.value("forward").toString().isEmpty(); }), "[S4] traceroute to VA2OPS-3, through a base");
            const int pings = mode == "short25" ? 3 : 5;
            check(count("P1","range-rx",[](const QVariantMap&d){ return d.value("run").toString()=="S5"; }) == pings,
                  "[S5] a base logged all the range pings");
            if (mode == "final25") {
            check(count("A","dm-failed") == 2,                                  "[S6] both DMs to VA2OPS-3 (off) not delivered");
            check(has("A","link-failed",[](const QVariantMap&d){ return d.value("to").toString()=="VA2PPC"
                      && d.value("down").toBool(); }), "[S6] the hop to VA2OPS-3 marked down");
            check(has("A","link-ok",[](const QVariantMap&d){ return d.value("to").toString()=="VA2PPC"; }),
                  "[S7] VA2OPS-3 back: its hop ok again");
            }
            bool all = true;
            for (const QString n : { "P1", "P2", "A", "B", "C" })
                all = all && runners[n]->state() == ScenarioRunner::State::Finished;
            check(all, "all 5 stations completed the drill");
        } else if (mode == "mailscn") {
            for (const QString n : { "A", "B", "C" })
                printf("  (%s runner: %s)\n", qPrintable(n),
                       runners[n]->state() == ScenarioRunner::State::Finished ? "finished" : "NOT finished");
            check(count("C","mail")==4,                                        "VA2OPS-1 received 4 mails (2 check-ins, 2 answers)");
            check(count("A","mail")==1 && count("B","mail")==1,               "VA2GWM and VE2GWM each received the reply");
            const QStringList ids = { "mx1gwm", "mx1ve", "mx2r1", "mx2r2", "mx3gwm", "mx3ve" };
            int acked = 0;
            for (const QString &id : ids)
                for (const QString n : { "A", "B", "C" })
                    if (has(n, "mail-ack", [id](const QVariantMap&d){ return d.value("id").toString()==id; })) { ++acked; break; }
            check(acked == 6,                                                  "all 6 mails were acknowledged");
            check(runners["A"]->state() == ScenarioRunner::State::Finished
                  && runners["B"]->state() == ScenarioRunner::State::Finished
                  && runners["C"]->state() == ScenarioRunner::State::Finished,
                  "all 3 stations completed the scenario");
        } else if (mode == "maxframe") {
            check(has("A","max-frame",[](const QVariantMap&d){ return d.value("bytes").toInt()==120; }),
                  "A took the 120-byte limit");
            printf("  (largest shared frame from A: %d bytes)\n", g_maxBundle.value("A"));
            check(g_maxBundle.value("A") <= 120,                               "no frame from A over its 120-byte limit");
            check(rxText("C","pile 1") && rxText("C","pile 2") && rxText("C","pile 3"),
                  "its 3 lines still all reached C");
        } else if (mode == "starve") {
            qint64 w = 0;
            for (const auto &e : g_events)
                if (e.station == "A" && e.type == "tx" && e.data.value("message").toString().startsWith("patient"))
                    w = qMax(w, e.data.value("waited").toLongLong());
            printf("  (longest wait: %.1f s; forced send would be at 90 s)\n", w / 1000.0);
            check(rxText("C","patient 1") && rxText("C","patient 2") && rxText("C","patient 3"),
                  "all 3 lines went out during the traffic");
            check(w > 0 && w < 60000,                                          "none starved until the forced send");
        } else if (mode == "bundle" || mode == "bundlegap") {
            printf("  (shared frames on the air: %d)\n", g_bundles);
            check(has("A","tx",[](const QVariantMap&d){ return d.value("bundle").toInt() >= 2; }),
                  "A's waiting lines left together in one frame");
            const bool all = rxText("C","pile 1") && rxText("C","pile 2") && rxText("C","pile 3");
            check(all,                                                         "C got all 3 lines");
            if (mode == "bundle") {
                check(!has("C","rx",[](const QVariantMap&d){ return d.value("late").toBool(); }),
                      "none late: they arrived together");
                check(!has("C","rx",[](const QVariantMap&d){ return d.value("verification").toString()=="Invalid"; }),
                      "one signature covers them all");
            } else {
                printf("  (requests from C: %d, resends by A: %d)\n",
                       count("C","chat-request"), count("A","chat-resent"));
                check(count("C","chat-request") == 1,                          "C asked once for the whole hole");
                check(count("A","chat-resent") == 1,                           "A resent the shared frame once, not per line");
                check(rxText("C","pile 1",[](const QVariantMap&d){ return d.value("late").toBool(); }),
                      "the lines came back late, in place");
            }
        } else if (mode == "multi") {
            printf("  (requests on the air: %d, signed: %d)\n", g_rreqSeen, g_rreqSigned);
            check(has("C","chat-request",[](const QVariantMap&d){ return d.value("streams").toInt()==2; }),
                  "a request asked for A's AND B's missing lines together");
            check(count("C","chat-request")<=2,                                "no more requests than needed");
            check(rxText("C","a2",[](const QVariantMap&d){ return d.value("late").toBool(); })
                  && rxText("C","b2",[](const QVariantMap&d){ return d.value("late").toBool(); }),
                  "both came back");
            check(g_rreqSigned == 0,                                           "requests go out unsigned");
        } else if (mode == "lbt") {
            qint64 heardB = 0, sentA = 0;
            for (const auto &e : g_events) {
                if (e.station == "A" && e.type == "rx" && e.data.value("message").toString() == "B talking")
                    heardB = e.data.value("ts").toLongLong();
                if (e.station == "A" && e.type == "tx" && e.data.value("message").toString() == "A answers")
                    sentA = e.data.value("ts").toLongLong();
            }
            printf("  (A sent %.1f s after hearing B)\n", (sentA - heardB) / 1000.0);
            for (const auto &e : g_events)
                if ((e.type == "tx" || e.type == "rx" || e.type == "queued")
                    && (e.data.value("message").toString() == "B talking"
                        || e.data.value("message").toString() == "A answers"))
                    printf("    %s %s %s %lld\n", qPrintable(e.station), qPrintable(e.type),
                           qPrintable(e.data.value("message").toString()), e.data.value("ts").toLongLong() % 100000);
            check(has("A","queued",[](const QVariantMap&d){ return d.value("message").toString()=="A answers"; }),
                  "A's line waited instead of keying over B");
            check(heardB > 0 && sentA - heardB >= 2000,                         "it went after the frequency was clear 2 s");
            check(rxText("C","A answers") && rxText("C","B talking"),           "C got both lines");
        } else if (mode == "pacenorm") {
            check(!has("A","queued",[](const QVariantMap&d){ return d.value("message").toString().startsWith("held"); }),
                  "quiet frequency: nothing held");
            check(rxText("C","held 1") && rxText("C","held 2") && rxText("C","held 3"),
                  "lines went out at once, back to back");
        } else if (mode == "busy") {
            check(has("C","chat-request",[](const QVariantMap&d){ return d.value("load").toInt() > 20; }),
                  "C asked while the channel was busy (load > 20 frames/min)");
            qint64 gapT = 0, reqT = 0;
            for (const auto &e : g_events) {
                if (e.station != "C") continue;
                if (e.type == "chat-gap" && !gapT) gapT = e.data.value("ts").toLongLong();
                if (e.type == "chat-request" && !reqT) reqT = e.data.value("ts").toLongLong();
            }
            printf("  (C waited %.1f s before asking; 2-8 s when quiet)\n", (reqT - gapT) / 1000.0);
            check(reqT - gapT > 2000 * 2,                                      "and backed off (waited longer than quiet minimum x2)");
            check(rxText("C","two",isLate),                                    "C still recovered #2");
        } else if (mode == "sma" || mode == "sma3p") {
            const QString who = mode == "sma" ? "A" : "B";
            check(!has("C","chat-gap"),                                        "C never saw a gap (#1 was before its first line)");
            check(has(who,"resend-done",[](const QVariantMap&d){
                      return d.value("sent").toStringList() == QStringList{"1"}; }),
                  "SMA#1 sent the line again");
            check(has(who,"resend-done",[](const QVariantMap&d){
                      return d.value("missing").toStringList() == QStringList{"99"}; }),
                  "SMA#99 reported 'not held here'");
            check(rxText("C","one",[mode](const QVariantMap&d){ return d.value("late").toBool()
                      && d.value("from").toString()=="VA2AAA"
                      && (mode == "sma" || d.value("via").toString()=="VA2BBB"); }),
                  "C filled in #1, credited to A");
            check(count("B","rx",[](const QVariantMap&d){ return d.value("message").toString()=="one"; })==1,
                  "B (already had it) ignored the copy");
            check(!has("C","rx",[](const QVariantMap&d){ return d.value("verification").toString()=="Invalid"; }),
                  "signature still valid");
        } else if (mode == "sharedlost") {
            printf("  (requests: B %d, C %d)\n", count("B","chat-request"), count("C","chat-request"));
            check(count("B","chat-request")==3 && count("C","chat-request")==3,
                  "B and C each asked 3 times themselves (others' asks don't use up tries)");
            check(has("B","chat-lost") && has("C","chat-lost"),                "both then gave up");
        } else if (mode == "shared") {
            check(rxText("B","two",isLate) && rxText("C","two",isLate),       "B and C both recovered #2");
            printf("  (resend requests on the air: %d)\n", g_rreqSeen);
            check(g_rreqSeen <= 2,                                             "no request storm");
        } else if (mode == "qrt") {
            check(has("A","qrt-done",[](const QVariantMap&d){ return d.value("sent").toBool(); }),
                  "A sent its QRT (twice)");
            check(has("C","qrt",[](const QVariantMap&d){ return d.value("from").toString()=="VA2AAA"
                      && d.value("channels").toStringList().contains("CQ"); }),
                  "C shows A QRT in CQ");
            check(count("C","qrt")==1,                                         "the repeat copy is not shown twice");
            check(has("C","chat-gap",[](const QVariantMap&d){ return d.value("seq").toInt()==2
                      && d.value("before").toInt()==0; }),
                  "the QRT revealed A's lost last line");
            check(rxText("C","two",isLate),                                    "C recovered it before A left");
        } else if (mode == "beaconearly") {
            qint64 first = 0, second = 0;
            for (const auto &e : g_events)
                if (e.station == "B" && e.type == "beacon-sent") {
                    if (!first) first = e.data.value("ts").toLongLong();
                    else if (!second) second = e.data.value("ts").toLongLong();
                }
            printf("  (B's beacons: %.0f s apart)\n", (second - first) / 1000.0);
            check(has("A","beacon",[](const QVariantMap&d){ return d.value("from").toString()=="VA2BBB"
                      && d.value("neighbors").toStringList().contains("VA2CCC"); }),
                  "A learned from B's beacon that B hears C (no 15-min wait)");
            check(second > 0 && second - first >= 120000,
                  "B's early beacon still kept the 2-min minimum");
        } else if (mode == "keymesh" || mode == "keymesh2") {
            check(has("A","key-requested",[](const QVariantMap&d){ return d.value("to").toString()=="VA2CCC"
                      && d.value("via").toString()=="VA2BBB"; }),
                  "A asked B (the relay that hears C) for C's key");
            if (mode == "keymesh2")
                check(has("B","key-fetching",[](const QVariantMap&d){ return d.value("key").toString()=="VA2CCC"; }),
                      "B did not hold it: B fetched it from C");
            check(has("A","key-learned",[](const QVariantMap&d){ return d.value("from").toString()=="VA2CCC"
                      && d.value("ts").toLongLong() > 0; }),
                  "A got C's key over the relay");
            if (mode == "keymesh2") {
                qint64 forgotAt = 0, learnedAt = 0;
                for (const auto &e : g_events) {
                    if (e.station == "B" && e.type == "key-fetching") forgotAt = e.data.value("ts").toLongLong();
                    if (e.station == "A" && e.type == "key-learned" && e.data.value("from").toString()=="VA2CCC")
                        learnedAt = e.data.value("ts").toLongLong();
                }
                check(forgotAt > 0 && learnedAt > forgotAt, "A got it AFTER B fetched it (the pass-on, not old gossip)");
            }
        } else if (mode == "pathfinder2") {
            check(has("A","pathfinder-reply",[](const QVariantMap&d){ return d.value("from").toString()=="VA2BBB"
                      && d.value("target").toString()=="VA2CCC"; }),
                  "B's answer reached A");
            check(has("A","pathfinder-reply",[](const QVariantMap&d){ return d.value("from").toString()=="VA2DDD"; }),
                  "D's answer reached A too (no collision)");
        } else if (mode == "relayorder" || mode == "relayorder2") {
            const QString far = mode == "relayorder" ? "D" : "B", near = mode == "relayorder" ? "B" : "D";
            check(count(far,"room-relayed") == 1,                              qPrintable(far + " (farther from A) passed the line on"));
            check(count(near,"room-relayed") == 0,                             qPrintable(near + " (near A) stood down"));
            check(count("C","rx",[](const QVariantMap&d){ return d.value("message").toString()=="who covers more"; })==1,
                  "C got it once");
        } else if (mode == "roomrelay") {
            check(has("B","room-relayed",[](const QVariantMap&d){ return d.value("origin").toString()=="VA2AAA"; }),
                  "B passed A's CQ line on (C hears B, not A)");
            check(rxText("C","hello the net",[](const QVariantMap&d){ return d.value("via").toString()=="VA2BBB"
                      && d.value("from").toString()=="VA2AAA"; }),
                  "C got A's line, via B");
            check(!has("C","rx",[](const QVariantMap&d){ return d.value("verification").toString()=="Invalid"; }),
                  "A's signature still valid");
            auto knows = [](const QString &st, const QString &dest, const QString &via) {
                for (const auto &e : g_events)
                    if (e.station == st && e.type == "routes")
                        for (const QVariant &r : e.data.value("routes").toList()) {
                            const QVariantMap m = r.toMap();
                            if (m.value("dest").toString() == dest && m.value("reachable").toBool()
                                && m.value("via").toStringList() == QStringList{via}) return true;
                        }
                return false;
            };
            check(knows("A","VA2CCC","VA2BBB"),
                  "A's learned routes know C (via B) - from B's beacon, no mesh traffic needed");
            check(knows("C","VA2AAA","VA2BBB"),
                  "C's learned routes know A (via B)");
        } else if (mode == "roomnorelay") {
            check(rxText("C","hello the net",[](const QVariantMap&d){ return d.value("via").toString().isEmpty(); }),
                  "C heard A directly");
            check(!has("B","room-relayed"),                                    "nobody needed it: B did NOT pass it on");
        } else if (mode == "roomrelay2") {
            const int relayed = count("B","room-relayed") + count("D","room-relayed");
            check(relayed == 1,                                                "exactly ONE roof station passed it on");
            check(has("B","room-relay-cancelled") || has("D","room-relay-cancelled"),
                  "the other stood down (heard the copy first)");
            check(count("C","rx",[](const QVariantMap&d){ return d.value("message").toString()=="hello the net"; })==1,
                  "C got A's line once");
        } else if (mode == "dmack") {
            check(rxText("C","hello C",[](const QVariantMap&d){ return d.value("kind").toString()=="dm"; }),
                  "C got the DM");
            check(has("C","dm-ack-sent"),                                      "C sent a DM ACK");
            check(has("A","dm-acked",[](const QVariantMap&d){ return d.value("channel").toString()=="VA2CCC"
                      && d.value("tries").toInt()==1; }),                     "A got the ACK on the first try");
            check(!has("A","dm-retry"),                                        "nothing resent");
        } else if (mode == "dmretry") {
            check(has("A","dm-retry",[](const QVariantMap&d){ return d.value("try").toInt()==1; }),
                  "no ACK -> A resent the line (try 1 of 3)");
            check(rxText("C","lost first"),                                    "C got the resent line");
            check(has("A","dm-acked",[](const QVariantMap&d){ return d.value("tries").toInt()==2; }),
                  "A got the ACK for the resend");
            check(!has("A","dm-failed"),                                       "not reported as failed");
        } else if (mode == "dmackdup") {
            check(count("C","rx",[](const QVariantMap&d){ return d.value("message").toString()=="ack lost"; })==1,
                  "C shows the line ONCE (the resend was a duplicate)");
            check(count("C","dm-ack-sent")>=2,                                 "C ACKed the duplicate again");
            check(has("A","dm-retry"),                                         "A resent (its ACK was lost)");
            check(has("A","dm-acked"),                                         "A got the second ACK");
        } else if (mode == "routehealth") {
            // The n-th "routes" report of A: its route to C.
            auto routeC = [](int nth) -> QVariantMap {
                int i = 0;
                for (const auto &e : g_events)
                    if (e.station == "A" && e.type == "routes" && i++ == nth)
                        for (const QVariant &r : e.data.value("routes").toList())
                            if (r.toMap().value("dest").toString() == "VA2CCC") return r.toMap();
                return {};
            };
            check(routeC(0).value("via").toStringList() == QStringList{"VA2BBB"}, "before: A routes to C via B");
            check(count("A","dm-failed") == 2,                                  "both DMs while C was off: not delivered");
            check(has("A","link-failed",[](const QVariantMap&d){ return d.value("from").toString()=="VA2BBB"
                      && d.value("to").toString()=="VA2CCC" && d.value("down").toBool(); }),
                  "the hop B -> C was blamed (B was heard passing it on) and is down");
            check(!has("A","link-failed",[](const QVariantMap&d){ return d.value("from").toString()=="VA2AAA"; }),
                  "A -> B not blamed");
            check(!routeC(1).value("reachable").toBool(),                      "while down: no route to C through B");
            check(rxText("C","back again") && has("A","link-ok",[](const QVariantMap&d){
                      return d.value("from").toString()=="VA2BBB" && d.value("to").toString()=="VA2CCC"; }),
                  "C back: delivered, link B -> C ok again");
            check(routeC(2).value("via").toStringList() == QStringList{"VA2BBB"}, "after: A routes to C via B again");
        } else if (mode == "dmfail") {
            check(count("A","dm-retry")==3,                                    "A resent exactly 3 times");
            check(has("A","dm-failed",[](const QVariantMap&d){ return d.value("tries").toInt()==4; }),
                  "then reported not delivered (1 + 3 tries)");
            check(!rxText("C","nobody home"),                                  "C never got it");
        } else if (mode == "dmrelay") {
            check(has("B","dm-forwarded",[](const QVariantMap&d){ return d.value("kind").toString()=="line"; }),
                  "B forwarded the DM line");
            check(rxText("C","through B",[](const QVariantMap&d){ return d.value("kind").toString()=="dm"
                      && d.value("via").toString()=="VA2BBB" && d.value("from").toString()=="VA2AAA"; }),
                  "C got it as A's DM, via B");
            check(!has("C","rx",[](const QVariantMap&d){ return d.value("verification").toString()=="Invalid"; }),
                  "A's signature still valid after the relay");
            check(has("C","dm-ack-sent",[](const QVariantMap&d){ return d.value("via").toString()=="VA2BBB"; }),
                  "C sent the ACK back through B");
            check(has("B","dm-forwarded",[](const QVariantMap&d){ return d.value("kind").toString()=="ack"; }),
                  "B forwarded the ACK");
            check(has("A","dm-acked",[](const QVariantMap&d){ return d.value("channel").toString()=="VA2CCC"; }),
                  "A got the ACK, through B");
            check(has("A","dm-hop",[](const QVariantMap&d){ return d.value("via").toString()=="VA2BBB"; }),
                  "A heard B pass the line on (implicit hop ACK)");
            check(!has("A","dm-hop-missed"),                                   "no hop missed");
        } else if (mode == "dmhoplost") {
            qint64 txAt = 0, retryAt = 0;
            for (const auto &e : g_events) {
                if (e.station == "A" && e.type == "tx" && !txAt) txAt = e.data.value("ts").toLongLong();
                if (e.station == "A" && e.type == "dm-retry" && !retryAt) retryAt = e.data.value("ts").toLongLong();
            }
            printf("  (A resent %.1f s after sending)\n", (retryAt - txAt) / 1000.0);
            check(has("A","dm-hop-missed"),                                    "A noticed B never passed it on");
            check(retryAt > 0 && retryAt - txAt < 20000,                      "and resent within 20 s (not the 45 s end-to-end wait)");
            check(has("A","dm-acked"),                                         "delivered after the resend");
        } else if (mode == "dmgap") {
            check(rxText("C","d2",[](const QVariantMap&d){ return d.value("late").toBool()
                      && d.value("kind").toString()=="dm" && d.value("channel").toString()=="VA2AAA"; }),
                  "C recovered DM #2 in the VA2AAA conversation");
            check(has("A","chat-resent"),                                      "A resent it");
            check(!has("B","rx"),                                              "B never shows A->C direct messages");
        } else if (mode == "ssid") {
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
        } else if (mode == "qrtquiet") {
            check(has("C","qrt-done",[](const QVariantMap&d){ return !d.value("sent").toBool(); }),
                  "C closed without a QRT (nothing said, nobody heard)");
            check(!has("C","qrt-sent") && !has("A","qrt") && !has("B","qrt"), "nothing went on the air");
        } else if (mode == "kissdrop") {
            check(count("A","status",[](const QVariantMap&d){ return d.value("state").toString()=="close"; }) == 1,
                  "A saw its KISS link drop (once)");
            check(count("A","status",[](const QVariantMap&d){ return d.value("state").toString()=="open"; }) == 2,
                  "A reconnected on its own");
            check(rxText("B","after the drop"),                               "B heard A after the reconnect");
        } else if (mode == "range") {
            for (const char *st : { "A", "C" })
                check(count(st,"range-rx",[](const QVariantMap&d){ return d.value("from").toString()=="VA2BBB"
                          && d.value("run").toString()=="R1" && d.value("of").toInt()==3
                          && d.value("pos").toString()=="45.50000,-73.60000"; }) == 3,
                      qPrintable(QString("%1 heard all 3 pings, with B's position").arg(st)));
            check(count("B","range-sent") == 3, "B sent 3");
        } else if (mode == "trace") {
            check(has("C","trace-answered",[](const QVariantMap&d){ return d.value("from").toString()=="VA2AAA"
                      && d.value("path").toString()=="VA2BBB"; }),
                  "C answered, the request came via B");
            check(has("A","trace-result",[](const QVariantMap&d){ return d.value("target").toString()=="VA2CCC"
                      && d.value("forward").toString()=="VA2BBB" && d.value("back").toString()=="VA2BBB"; }),
                  "A got the trace: there via B, back via B");
            check(!has("A","trace-timeout"), "no timeout after the answer");
            check(!has("A","mesh-msg") && !has("C","mesh-msg"), "the trace is not shown as a message");
        } else if (mode == "tracelost") {
            check(has("A","trace-timeout",[](const QVariantMap&d){ return d.value("target").toString()=="VA2ZZZ"; }),
                  "the trace to a missing station timed out");
            check(!has("A","trace-result"), "no result invented");
        } else if (mode == "routes" || mode == "deaf") {
            auto route = [](const QString &st, const QString &dest) -> QVariantMap {
                for (const auto &e : g_events)
                    if (e.station == st && e.type == "routes")
                        for (const QVariant &r : e.data.value("routes").toList())
                            if (r.toMap().value("dest").toString() == dest) return r.toMap();
                return {};
            };
            auto link = [](const QString &st, const QString &from, const QString &to) {
                for (const auto &e : g_events)
                    if (e.station == st && e.type == "routes")
                        for (const QVariant &l : e.data.value("links").toList())
                            if (l.toMap().value("from").toString() == from && l.toMap().value("to").toString() == to)
                                return true;
                return false;
            };
            for (const char *n : { "A", "B", "C" })
                for (const char *d : { "VA2AAA", "VA2BBB", "VA2CCC" }) {
                    const QVariantMap r = route(n, d);
                    if (!r.isEmpty())
                        printf("    %s -> %s: %s via [%s] %s\n", n, d, r.value("reachable").toBool() ? "yes" : "no",
                               qPrintable(r.value("via").toStringList().join(",")),
                               r.value("confirmed").toBool() ? "confirmed" : "assumed");
                }
            const QString mid = mode == "deaf" ? "deafm1" : "routem1";
            if (mode == "deaf") {
                check(has("A","drill-deaf") && has("C","drill-deaf"),         "A and C play deaf to each other");
                check(has("B","mesh-relayed"),                                 "B relayed (A and C could not hear each other)");
                check(has("C","mail",[](const QVariantMap&d){return d.value("from").toString()=="VA2AAA";}),
                      "C filed the mail, through B");
            }
            check(has("A","mail-ack",[mid](const QVariantMap&d){return d.value("id").toString()==mid;}),
                  "A got the ACK (id still read correctly with the path appended)");
            check(link("A","VA2BBB","VA2CCC"),
                  "A learned B->C from the ACK's path (a link A can never hear itself)");
            const QVariantMap ac = route("A","VA2CCC");
            check(ac.value("reachable").toBool() && ac.value("via").toStringList() == QStringList{"VA2BBB"}
                  && ac.value("confirmed").toBool(),
                  "A: route to C = via B, confirmed");
            const QVariantMap ca = route("C","VA2AAA");
            check(ca.value("reachable").toBool() && ca.value("via").toStringList() == QStringList{"VA2BBB"},
                  "C: route to A = via B");
            check(!ca.value("confirmed").toBool(),
                  "C's route to A is only ASSUMED (C never saw B->A)");
            check(route("B","VA2AAA").value("hops").toInt() == 1 && route("B","VA2CCC").value("hops").toInt() == 1,
                  "B: A and C both direct");
            check(!route("B","VA2AAA").value("confirmed").toBool(),
                  "B hears A directly, but direct B->A is NOT confirmed (nothing showed A hearing B)");
            check(route("A","VA2BBB").value("confirmed").toBool(),
                  "A->B direct IS confirmed (B relayed A's mail: B heard A)");
            check(!link("A","VA2CCC","VA2AAA"),
                  "no A<->C link invented (they never heard each other)");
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
