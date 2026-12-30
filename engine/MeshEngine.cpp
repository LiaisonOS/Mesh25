//
// Mesh25 — MeshEngine.cpp   (faithful C++/Qt port of the Node chattervox bridge)
//
// Control-char sentinels use OCTAL escapes (\001, \002): a hex escape like
// "\x01B" would greedily eat the 'B' as a hex digit. Octal is fixed-length.
//
#include <QLockFile>
#include "Instance.h"
#include "MeshEngine.h"
#include <climits>
#include "../app/Geo.h"
#include "KissTnc.h"
#include "Keystore.h"
#include "Packet.h"
#include "Aprs.h"
#include "Crypto.h"
#include <QTimer>
#include <QRandomGenerator>
#include <QPair>
#include <QRegularExpression>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimeZone>
#include <QCryptographicHash>
#include <algorithm>
#include <cmath>

using mesh25::Keystore;

// ---- protocol constants ----------------------------------------------------
static const QChar   SEP(1);
static const QString BEACON_ADDR  = QStringLiteral("BEACON");
static const QString BCN_PREFIX   = QStringLiteral("\001B1\001");
static const QString MAIL_PREFIX  = QStringLiteral("\001MAIL\001");
static const QString MACK_PREFIX  = QStringLiteral("\001MACK\001");
static const QString MAILBOX_ADDR = QStringLiteral("MBOX");
static const QString PARK_PREFIX  = QStringLiteral("\001PARK\001");
static const QString PACK_PREFIX  = QStringLiteral("\001PACK\001");
static const QString PAVL_PREFIX  = QStringLiteral("\001PAVL\001");
static const QString PREQ_PREFIX  = QStringLiteral("\001PREQ\001");
static const QString PMAIL_PREFIX = QStringLiteral("\001PMAIL\001");
static const QString PDLV_PREFIX  = QStringLiteral("\001PDLV\001");
static const QString PSQ_PREFIX   = QStringLiteral("\001PSQ\001");   // status query (what's waiting for me?)
static const QString PSR_PREFIX   = QStringLiteral("\001PSR\001");   // status reply (the list)
static const QString KEYQ_PREFIX  = QStringLiteral("\001KEYQ\001");  // "send me your public key"
static const QString KEYR_PREFIX  = QStringLiteral("\001KEYR\001");  // "here's my public key" <pubhex>
static const QString KEYS_ADDR    = QStringLiteral("KEYS");          // broadcast: everyone send your key
static const QChar   FLD(2);                                         // field sep inside a PSR item
static const qint64  KEY_REQ_COOLDOWN_MS = 20 * 1000;               // retry an unknown key every ~20s
static const QString PATH_ADDR    = QStringLiteral("PATH");
static const QString PFQ_PREFIX   = QStringLiteral("\001PFQ\001");
static const QString PFR_PREFIX   = QStringLiteral("\001PFR\001");
static const QString RLY_PREFIX   = QStringLiteral("\001RLY\001");
static const QString RMSG_PREFIX  = QStringLiteral("\001RMSG\001");
// DM delivery ACK: "<to><SEP><acker><SEP><day><SEP><n,n,...>" (unsigned, like RREQ)
static const QString DACK_PREFIX  = QStringLiteral("\001DACK\001");
static const int DM_ACK_WAIT_MS = 25000;     // wait for a DM ACK before resending...
static const int DM_ACK_RELAY_EXTRA_MS = 20000;   // ...longer through a relay (two hops each way)
static const int DM_MAX_RETRIES = 3;
static const int DM_HOP_WAIT_MS = 12000;     // through a relay: it should be heard passing the line on by then         // resends after the first try, then "not delivered"
static const QString MESH_PREFIX  = QStringLiteral("\001MESH\001");
static const QString MESH_ACK_PREFIX = QStringLiteral("\002MACK\002");
// Traceroute over the mesh: the request floods to the destination, which
// answers with the path it came by; the answer's own path is the way back.
static const QString TRQ_PREFIX = QStringLiteral("\002TRQ\002");   // <tid>
static const QString TRP_PREFIX = QStringLiteral("\002TRP\002");   // <tid><SEP><forward path>
static const int TRACE_TIMEOUT_MS = 90000;
// Numbered chat: \001C\001<origin>|<room>|<MMDDhhmmss>|<seq>|<text> (UTC; the
// time places a late line among the others; a bare MMDD is accepted). The header sits
// inside the signed text, so a resend by any station still verifies against
// the real author.
static const QString CHAT_PREFIX  = QStringLiteral("\001C\001");
// Several waiting lines of one author can share a frame (and its signature):
// the lines, each with its own header, joined by an RS control character.
static const QChar   LINE_SEP(0x1E);
static const int     BUNDLE_MAX_LINES = 4, BUNDLE_MAX_INFO = 250;   // default; a weak TNC sets less
// A request lists everything one station is missing, across authors and
// rooms: <origin>|<room>|<MMDD>|<seq,seq>;<origin>|<room>|... It is sent
// unsigned - the resend it triggers carries the author's own signature.
static const QString RREQ_PREFIX  = QStringLiteral("\001RREQ\001");
static const int REQ_MAX_ENTRIES = 8, REQ_MAX_CHARS = 200;
static const QString QRT_ADDR     = QStringLiteral("QRT");
// Range test: numbered pings to everyone, with the sender's position at the
// time: <run><SEP><n><SEP><of><SEP><position "lat,lon" or grid>.
static const QString RANGE_ADDR   = QStringLiteral("RANGE");
static const QString RT_PREFIX    = QStringLiteral("\001RT\001");
// SAR objects (evidence markers on the map), broadcast like beacons:
//   OBJ  <id><SEP><ts ms><SEP><lat;lon><SEP><category><SEP><type><SEP><foundBy><SEP><notes>
//   OBJD <id><SEP><ts ms>        a delete — kept as a tombstone, never resurrected
static const QString OBJ_ADDR     = QStringLiteral("OBJ");
static const QString OBJ_PREFIX   = QStringLiteral("\001OBJ\001");
static const QString OBJD_PREFIX  = QStringLiteral("\001OBJD\001");
static const qint64  OBJ_TOMB_KEEP_MS = 14LL * 24 * 3600 * 1000;
static const qint64  OBJ_FRESH_MS = 60 * 1000;     // just sent: skip the re-announce round
static const QString QRT_PREFIX   = QStringLiteral("\001QRT\001");   // <room>:<MMDD>:<last>,...
static const int REQ_DELAY_MIN = 2000, REQ_DELAY_MAX = 8000;        // first ask after a gap
static const int REQ_URGENT_MIN = 1000, REQ_URGENT_MAX = 3000;      // gap seen in a QRT
static const int REQ_RETRY_MIN = 15000, REQ_RETRY_MAX = 20000;      // between asks
static const int REQ_MAX_TRIES = 3;
static const qint64 REQ_GIVE_UP_MS = 5 * 60 * 1000;   // a hole never asked for (busy) ends too
static const int ANSWER_AUTHOR_MIN = 500, ANSWER_AUTHOR_MAX = 2000;
static const int ANSWER_OTHER_MIN = 10000, ANSWER_OTHER_MAX = 14000; // others wait for the author
static const qint64 HELD_KEEP_MS = 26LL * 3600 * 1000;
static const int QRT_REPEAT_MS = 2500;
// Recovery traffic yields to the channel: it waits for a quiet moment (up to
// RECOVERY_DEFER_MS), and above BUSY_FRAMES_PER_MIN its delays stretch, up to
// BUSY_MAX_SCALE times, so on a congested net it doesn't add to the collisions.
static const int RECOVERY_DEFER_MS = 20000;
static const int BUSY_FRAMES_PER_MIN = 20;
static const double BUSY_MAX_SCALE = 4.0;
// Pacing. A station measures how much of the last minute the frequency was in
// use (from the size of every frame heard and sent) and how many lines are
// going missing, and from that:
//   Normal     a line leaves the moment Send is pressed (as always)
//   Busy       a line waits for a clear moment, within this station's share
//   Congested  lines are being lost: the share is halved until it calms down
// The share then grows back by itself while the frequency stays calm. These
// thresholds are starting points, tuned from the stress runs.
static const int    TXDELAY_EST_MS = 300, AX25_OVERHEAD = 20;
static const double OCC_BUSY_IN = 0.45, OCC_BUSY_OUT = 0.30;   // a normal 3-station net peaks ~38%
static const double OCC_CONG_IN = 0.60, OCC_CONG_OUT = 0.45;
static const int    HOLES_CONG_IN = 3, HOLES_CONG_OUT = 1;
static const double TARGET_UTIL = 0.5;                 // fair-share target of the air
static const int    AIR_WINDOW_MS = 30000;             // how far back "busy" looks
static const int    ALLOW_MAX = 15000, ALLOW_MIN = 2000, ALLOW_STEP = 1500;   // ms of air per window
static const int    CHAN_EVAL_MS = 5000, OUTBOX_TICK_MS = 250, OUTBOX_MAX_WAIT_MS = 90000;
static const int    CLEAR_RELEASE_MS = 10000;           // frequency silent this long: just go
// Listen before talk, on every line: like voice, wait for the other station to
// unkey - the others silent LBT_CLEAR_MS, plus a random pause up to
// LBT_JITTER_MS so two stations that were both waiting don't key together.
static const int    LBT_CLEAR_MS = 2000, LBT_JITTER_MS = 1000;
// We only learn someone transmitted once their whole frame is decoded, ~1.6 s
// after they keyed up - we can't hear a carrier. So stations waiting for the
// same gap pick a random SLOT one frame long; two collide only on the same slot.
static const int    SLOT_MS = 1800, SLOT_MAX = 8;

static const int HEARD_WINDOW_S = 30 * 60;
static const int QUIET_GAP_MS = 2000, MAX_DEFER_MS = 8000;
static const int TX_CAPACITY = 6, TX_REFILL_MS = 10000;
static const int MESH_MAX_HOPS = 2;
static const int MESH_JITTER_MIN = 500, MESH_JITTER_MAX = 3000, MESH_JITTER_FLOOR = 300;
static const int SLOT_WIDTH_MS = 5000, BEACON_WARMUP_MS = 8000;
static const int LINK_FAILS_DOWN = 2;      // route health: a link that lost 2 DMs is left out of routes until seen working
static const qint64 LINK_TTL_MS = 2LL * 3600 * 1000;   // a link unseen for 2 h is forgotten
static const int BEACON_WARMUP_SPREAD = 20000, BEACON_TARGET_DENSITY = 8;
static const int MAIL_SUBJ_MAX = 60, MAIL_BODY_MAX = 500;
static const qint64 PARK_ANNOUNCE_MS = 5 * 60 * 1000;
static const qint64 PUSH_COOLDOWN_MS = 2 * 60 * 1000;   // don't re-push the same item < 2 min
// Cluster: the same frame bytes go on one band at most once per this window.
// It exists ONLY to mute immediate echoes (a relayed copy of our own bridge
// TX, a second cluster's simultaneous copy). It MUST stay well under the
// recovery cadence (DM retries ~25 s, resend requests ~15-20 s): a 2-minute
// window once censored every retry of a line whose first crossing was lost —
// the receiver stayed deaf while the sender tried four times.
static const qint64 CLUSTER_SEEN_MS = 10 * 1000;

struct PacedState {
    QString dest, payload; bool urgent; qint64 deadline;
    QByteArray raw;          // a resend: these exact bytes, not a new signed frame
    QString heardKey;        // ...dropped if this line is heard on the air meanwhile
    qint64 askedAt = 0;
    bool recovery = false;   // a request or resend: needs TX budget, never forced
    QList<QPair<QString, QList<int>>> reqs;   // a request: each stream and the numbers it asks for
    QString relayOrigin;     // a room relay (author's line passed on): reported when really sent
};

static QString verName(Keystore::Verification v)
{
    switch (v) {
        case Keystore::Verification::Valid:       return "Valid";
        case Keystore::Verification::Invalid:     return "Invalid";
        case Keystore::Verification::KeyNotFound: return "KeyNotFound";
        default:                                  return "NotSigned";
    }
}

// ---- lifecycle -------------------------------------------------------------
MeshEngine::MeshEngine(KissTnc *tnc, Keystore *ks, QObject *parent)
    : QObject(parent), m_tnc(tnc), m_ks(ks)
{
    m_joined.insert("CQ");
}

void MeshEngine::setIdentity(const QString &callsign, int ssid)
{
    m_call = baseOf(callsign);
    m_ssid = ssid;
    // Routing address: what every mesh/park/delivery comparison uses.
    m_addr = m_ssid ? QString("%1-%2").arg(m_call).arg(m_ssid) : m_call;
    purgeLegacyState();   // one-time clean slate on a state-schema upgrade (before start() loads)
}

void MeshEngine::start()
{
    m_signDefault = m_ks && m_ks->hasPrivateKey(m_call.toStdString());
    connect(m_tnc, &KissTnc::frameReceived, this, &MeshEngine::onFrame);
    connect(m_tnc, &KissTnc::opened, this, &MeshEngine::onTncOpened);
    connect(m_tnc, &KissTnc::closed, this, &MeshEngine::onTncClosed);

    m_refillTimer = new QTimer(this);
    m_refillTimer->setInterval(TX_REFILL_MS);
    connect(m_refillTimer, &QTimer::timeout, this,
            [this]{ if (m_txTokens < TX_CAPACITY) m_txTokens++; });
    m_refillTimer->start();

    loadParked();
    loadSeq();
    loadStreams();   // the battery-change memory: today's heard numbers return
    loadObjects();   // SAR objects survive a restart; the GUI gets them below
    emitObjects();

    m_allowMs = ALLOW_MAX;
    m_maxFrame = BUNDLE_MAX_INFO;
    m_chanTimer = new QTimer(this);
    m_chanTimer->setInterval(CHAN_EVAL_MS);
    connect(m_chanTimer, &QTimer::timeout, this, [this]{ evaluateChannel(); });
    m_chanTimer->start();
    m_outTimer = new QTimer(this);
    m_outTimer->setInterval(OUTBOX_TICK_MS);
    connect(m_outTimer, &QTimer::timeout, this, [this]{ pumpOutbox(); });
    // callsign = signing identity (base). ssid/addr = this STATION. The GUI
    // needs the addr to know what it is on the air, e.g. VA2OPS-2.
    emitEvent("ready", {{"callsign", m_call}, {"ssid", m_ssid},
                        {"addr", m_addr}, {"signing", m_signDefault}});
}

void MeshEngine::onTncOpened() { emitEvent("status", {{"state", "open"}}); startBeaconIfQueued(); }
void MeshEngine::onTncClosed() { emitEvent("status", {{"state", "close"}}); }

void MeshEngine::emitEvent(const QString &type, QVariantMap d)
{
    d.insert("ts", (qlonglong)now());
    emit engineEvent(type, d);
}

// ---- helpers ---------------------------------------------------------------
QString MeshEngine::baseOf(const QString &call) { return call.section('-', 0, 0).toUpper(); }
int MeshEngine::ssidOf(const QString &call)
{
    const int dash = call.indexOf('-');
    return dash >= 0 ? call.mid(dash + 1).toInt() : 0;
}
QString MeshEngine::myAddr() const { return m_addr; }
bool MeshEngine::isMeAddr(const QString &dest) const { return baseOf(dest) == m_call && ssidOf(dest) == m_ssid; }
QString MeshEngine::randId(const QString &prefix)
{ return prefix + QString::number(QRandomGenerator::global()->generate(), 36).right(6); }

// ---- send path -------------------------------------------------------------
QByteArray MeshEngine::buildFrame(const QString &payload) const
{
    mesh25::Packet p;
    p.message = payload.toStdString();
    if (m_signDefault && m_ks && m_ks->hasPrivateKey(m_call.toStdString())
        && !payload.startsWith(RREQ_PREFIX)) {
        try { p.signature = m_ks->sign(m_call.toStdString(), p.message); } catch (...) {}
    }
    auto bytes = p.assemble();
    return QByteArray(reinterpret_cast<const char *>(bytes.data()), (int)bytes.size());
}

void MeshEngine::rawSend(const QString &dest, const QString &payload)
{
    const QByteArray info = buildFrame(payload);
    if (!m_tnc->send(myAddr(), dest, info))
        // Never silent: the TNC is not there or not in KISS - say so.
        emitEvent("tx-failed", {{"to", dest}, {"why", m_tnc->status()}});
    noteAir(info.size(), true, payload.startsWith(CHAT_PREFIX));
    // Keep our own numbered chat exactly as sent, to answer a resend request:
    // every line of a shared frame points at that frame.
    if (payload.startsWith(CHAT_PREFIX))
        for (const QString &line : payload.split(LINE_SEP)) {
            ChatHdr h;
            if (parseChat(line, h))
                holdFrame(h.origin + '|' + h.room + '|' + h.day + '|' + QString::number(h.seq), info);
        }
    // Cluster: what this station says on this band it says on the other too.
    if (m_clusterOn) clusterShare(myAddr(), dest, payload, info);
}

void MeshEngine::markOnAir(const QByteArray &info)
{
    try {
        const auto pk = mesh25::Packet::disassemble(std::vector<uint8_t>(info.begin(), info.end()));
        for (const QString &line : QString::fromStdString(pk.message).split(LINE_SEP)) {
            ChatHdr h;
            if (parseChat(line, h))
                m_lastOnAir.insert(h.origin + '|' + h.room + '|' + h.day + '|' + QString::number(h.seq), now());
        }
    } catch (...) {}
}

void MeshEngine::sendPaced(const QString &dest, const QString &payload, bool urgent)
{
    pacedAttempt(new PacedState{ dest, payload, urgent, now() + MAX_DEFER_MS });
}
void MeshEngine::pacedAttempt(PacedState *st)
{
    if (!st->heardKey.isEmpty() && m_lastOnAir.value(st->heardKey, 0) > st->askedAt) {
        if (!st->relayOrigin.isEmpty())             // waiting for a clear channel, heard a copy
            emitEvent("room-relay-cancelled", {{"line", st->heardKey}, {"queued", true}});
        delete st;                                   // another station resent it first
        return;
    }
    const qint64 n = now();
    const bool forced = n >= st->deadline;
    const bool quiet  = (n - m_lastHeardTs) >= QUIET_GAP_MS;
    // Recovery traffic is capped by the TX budget: past its deadline with no
    // budget left it is skipped (a request is retried by its own timer), so
    // on a saturated channel it can't add to the load.
    if (st->recovery && forced && m_txTokens <= 0) {
        emitEvent("recovery-skipped", {{"key", st->heardKey}});
        delete st;
        return;
    }
    if (st->recovery ? (m_txTokens > 0 && m_outbox.isEmpty() && (quiet || forced))
                     : (st->urgent || forced || (quiet && m_txTokens > 0))) {
        if (!st->urgent && m_txTokens > 0) m_txTokens--;
        if (!st->raw.isEmpty()) {
            if (!m_tnc->send(myAddr(), st->dest, st->raw))   // the original frame, unchanged
                emitEvent("tx-failed", {{"to", st->dest}, {"why", m_tnc->status()}});
            noteAir(st->raw.size(), true, false);
            markOnAir(st->raw);              // a shared frame answers for all its lines
            if (!st->relayOrigin.isEmpty()) {
                m_lastOnAir.insert(st->heardKey, n);
                emitEvent("room-relayed", {{"origin", st->relayOrigin}, {"room", st->dest}, {"line", st->heardKey}});
            } else if (!st->heardKey.isEmpty()) {
                m_lastOnAir.insert(st->heardKey, n);
                emitEvent("chat-resent", {{"key", st->heardKey}});
            }
        } else {
            rawSend(st->dest, st->payload);
            if (!st->reqs.isEmpty()) {               // a request really went out: count it
                QStringList nums;
                QString firstFrom, firstChannel;
                for (const auto &r : st->reqs) {
                    auto it = m_streams.find(r.first);
                    if (it == m_streams.end()) continue;
                    if (firstFrom.isEmpty()) { firstFrom = it->origin; firstChannel = it->channel; }
                    for (int q : r.second)
                        if (it->missing.contains(q)) { it->missing[q]++; nums << QString::number(q); }
                }
                emitEvent("chat-request", {{"from", firstFrom}, {"channel", firstChannel},
                          {"seqs", nums}, {"streams", st->reqs.size()}, {"load", channelLoad()}});
            }
        }
        delete st;
        return;
    }
    QTimer::singleShot(300, this, [this, st]{ pacedAttempt(st); });
}

// ---- receive ---------------------------------------------------------------
#ifdef MESH25_DRILL
bool MeshEngine::isDeafTo(const QString &source)
{
    if (!m_deafLoaded) {
        m_deafLoaded = true;
        QStringList raw = qEnvironmentVariable("MESH25_DEAF").split(',', Qt::SkipEmptyParts);
        QFile f(mesh25::dataDir() + "/drill-deaf.txt");
        if (f.open(QIODevice::ReadOnly | QIODevice::Text))
            raw += QString::fromUtf8(f.readAll()).split(QRegularExpression("[\\s,]+"), Qt::SkipEmptyParts);
        for (const QString &c : raw) {
            const QString u = c.trimmed().toUpper();
            if (!u.isEmpty() && !u.startsWith('#') && !m_deaf.contains(u)) m_deaf << u;
        }
        if (!m_deaf.isEmpty()) emitEvent("drill-deaf", {{"calls", m_deaf}});
    }
    if (m_deaf.isEmpty()) return false;
    const QString s = source.trimmed().toUpper();
    for (const QString &d : m_deaf)
        if (s == d || (!d.contains('-') && baseOf(s) == d)) return true;
    return false;
}
#endif

void MeshEngine::onFrame(const QString &source, const QString &dest,
                         const QStringList & /*path*/, const QByteArray &info)
{
#ifdef MESH25_DRILL
    // Drill: transmitted directly by a station we play deaf to -> never heard.
    if (isDeafTo(source)) return;
#endif
    // Channel measurement counts EVERY frame heard (APRS included — its
    // airtime is real), but the mesh bookkeeping (heard list, beacon
    // neighbours, route gossip, early-beacon nudge) waits until the frame
    // proves to be Mesh25: an APRS HT on our frequency can never relay a
    // Mesh25 line, so it must never look like a neighbour (PLAN-aprs step 0).
    m_lastHeardTs = now();
    m_rxTimes.append(m_lastHeardTs);
    channelLoad();                                   // trims the window
    noteAir(info.size(), false, false);

    QString message;
    QString verification = "NotSigned";
    try {
        auto pkt = mesh25::Packet::disassemble(
            std::vector<uint8_t>(info.begin(), info.end()));
        message = QString::fromStdString(pkt.message);
        // Numbered chat names its author inside the signed text: a resend
        // relayed by another station is checked against that author.
        QString signer = source;
        ChatHdr hdr;
        if (message.startsWith(CHAT_PREFIX) && parseChat(message, hdr)) signer = hdr.origin;
        if (!pkt.signature.empty()) {
            const QString srcBase = baseOf(signer);
            const auto ver = m_ks ? m_ks->verify(srcBase.toStdString(), pkt.message, pkt.signature)
                                  : Keystore::Verification::KeyNotFound;
            verification = verName(ver);
            // A valid signature from an unverified (TOFU) key reads as "Seen".
            if (ver == Keystore::Verification::Valid && m_ks && !m_ks->isVerified(srcBase.toStdString()))
                verification = "Seen";
            // We don't have this station's key yet → auto-fetch it (throttled).
            if (ver == Keystore::Verification::KeyNotFound)
                requestKey(signer);
        }
    } catch (...) {
        // Not a Mesh25 packet. With APRS interop on it may be an HT on our
        // frequency — decoded and surfaced as events, never into the mesh.
        if (m_aprsOn) handleAprs(source, dest, info);
        return;
    }
    // Only now is the frame known to be Mesh25: the source joins the heard
    // list and may earn an early beacon (who we hear is how others learn
    // routes and who needs a room relay) — at most one early beacon every
    // 2 min, after a random pause; within 2 min of our last beacon it is
    // postponed to the end of those 2 min, never dropped.
    nudgeBeacon(source);
    m_heard.insert(source.toUpper(), now());
#ifdef MESH25_DRILL
    // Stress tests: a share of incoming chat lines (originals and resends) is
    // thrown away on top of real RF losses - set by the stress scenario
    // (drill-drop command) or MESH25_DROP=<percent>.
    if (m_dropPct < 0) m_dropPct = qEnvironmentVariableIntValue("MESH25_DROP");
    if (m_dropPct > 0 && message.startsWith(CHAT_PREFIX)
        && (int)QRandomGenerator::global()->bounded(100) < m_dropPct) {
        ChatHdr d;
        if (parseChat(message, d))
            emitEvent("drill-dropped", {{"from", d.origin}, {"channel", d.room},
                      {"day", d.day}, {"seq", d.seq}});
        return;
    }
#endif
    // Cluster: a frame this band heard crosses to the other band, verbatim.
    // Heard directly also means NOT a peer-only station any more.
    if (m_clusterOn) {
        clusterShare(source, dest, message, info);
        m_clusterHeard.remove(source.toUpper());
        scheduleClusterRoster();
    }
    noteLink(source, myAddr());                  // we heard it: source -> us
    processMessage(source, dest, message, verification, info);

    // Proactive push on NORMAL traffic (beacon/chat/mesh/mail): if we hold mail
    // for a station we just heard, send it — no request needed. But if the
    // station is actively managing its own pickup (status query / explicit
    // request / ack), respect that and don't auto-dump everything.
    if (!message.startsWith(PSQ_PREFIX) && !message.startsWith(PREQ_PREFIX)
        && !message.startsWith(MACK_PREFIX))
        maybePushParked(source);
}

void MeshEngine::maybePushParked(const QString &fullCall)
{
    if (!m_parkingEnabled) return;
    const QString who = fullCall.toUpper();        // EXACT station — SSID is part of the address
    for (const Parked &e : m_parkStore) {
        if (e.to.toUpper() != who) continue;
        if (now() - m_lastPushed.value(e.id, 0) < PUSH_COOLDOWN_MS) continue;  // throttle re-pushes
        rawSend(fullCall, PMAIL_PREFIX + e.id + SEP + e.from + SEP + e.subject + SEP + e.body);
        m_lastPushed.insert(e.id, now());
        emitEvent("park-served", {{"to", who}, {"count", 1}, {"pushed", true}});
    }
}

void MeshEngine::processMessage(const QString &fromStr, const QString &toCall,
                                const QString &message, const QString &verification,
                                const QByteArray &info)
{
    // --- DM delivery ACK ---
    if (message.startsWith(DACK_PREFIX)) {
        const QStringList p = message.mid(DACK_PREFIX.size()).split(SEP);
        const QString to = p.value(0).toUpper(), acker = p.value(1).toUpper(), day = p.value(2);
        if (isMeAddr(to)) {                                    // an ACK for our DM lines
            for (const QString &n : p.value(3).split(',', Qt::SkipEmptyParts)) {
                const QString key = acker + '|' + day + '|' + n;
                if (m_dmPend.contains(key)) {
                    DmPend d = m_dmPend.take(key);
                    if (d.timer) { d.timer->stop(); d.timer->deleteLater(); }
                    if (d.hopTimer) { d.hopTimer->stop(); d.hopTimer->deleteLater(); }
                    // Delivered: the way it went works (route health back to good).
                    if (d.via.isEmpty()) noteLink(myAddr(), acker);
                    else { noteLink(myAddr(), d.via); noteLink(d.via, acker); }
                    emitEvent("dm-acked", {{"channel", acker}, {"day", day}, {"seq", n.toInt()},
                              {"tries", d.tries + 1}, {"via", fromStr}});
                } else if (m_dmGaveUp.remove(key)) {
                    // We'd given up (✗) — the recipient came back and got it.
                    emitEvent("dm-acked", {{"channel", acker}, {"day", day}, {"seq", n.toInt()},
                              {"via", fromStr}, {"late", true}});
                }
            }
        } else if (isMeAddr(toCall) && !to.isEmpty()) {       // we are the relay: pass it on
            pacedAttempt(new PacedState{ to, QString(), false, now() + MAX_DEFER_MS, info });
            emitEvent("dm-forwarded", {{"kind", "ack"}, {"from", acker}, {"to", to}});
        }
        return;
    }
    // --- Numbered chat, resend requests, sign-off ---
    if (message.startsWith(CHAT_PREFIX)) {
        // A DM line sent TO us for another station: we are its relay. Pass the
        // exact frame on (its author's signature stays valid).
        {
            ChatHdr h0;
            const QString first = message.split(LINE_SEP).value(0);
            if (isMeAddr(toCall) && parseChat(first, h0) && !isMeAddr(h0.room)
                && h0.room != "CQ" && !m_joined.contains(h0.room) && h0.origin != m_addr) {
                pacedAttempt(new PacedState{ h0.room, QString(), false, now() + MAX_DEFER_MS, info });
                emitEvent("relayed-out", {{"origin", h0.origin}, {"target", h0.room}});
                emitEvent("dm-forwarded", {{"kind", "line"}, {"from", h0.origin}, {"to", h0.room},
                          {"seq", h0.seq}});
                return;
            }
        }
        // One line, or several lines of one author sharing the frame.
        QString author;
        for (const QString &line : message.split(LINE_SEP)) {
            ChatHdr h;
            if (!parseChat(line, h)) continue;
            if (author.isEmpty()) author = h.origin;
            if (h.origin != author) continue;    // one frame, one signer
            handleChat(fromStr, toCall, h, info, verification);
        }
        return;
    }
    if (message.startsWith(RREQ_PREFIX)) {
        handleRequest(fromStr, toCall, message.mid(RREQ_PREFIX.size()));
        return;
    }
    if (baseOf(toCall) == RANGE_ADDR && message.startsWith(RT_PREFIX)) {
        const QStringList p = message.mid(RT_PREFIX.size()).split(SEP);
        emitEvent("range-rx", {{"from", fromStr}, {"run", p.value(0)}, {"n", p.value(1).toInt()},
                  {"of", p.value(2).toInt()}, {"pos", p.value(3)}, {"verification", verification}});
        return;
    }
    if (baseOf(toCall) == QRT_ADDR && message.startsWith(QRT_PREFIX)) {
        handleQrt(fromStr, message.mid(QRT_PREFIX.size()));
        return;
    }

    // --- Public-key exchange ---
    // Someone asks for a public key.  KEYR carries <callsign>\x01<pubhex> so a
    // station can GOSSIP keys it holds for others (relay across a partial mesh).
    if (message.startsWith(KEYQ_PREFIX) && (isMeAddr(toCall) || baseOf(toCall) == KEYS_ADDR)) {
        if (!m_ks) return;
        const QString myPub = QString::fromStdString(m_ks->myPublicKey());
        const QString req = fromStr;
        // A request for ONE station's key (over a relay, or net-wide).
        const QString wanted = message.mid(KEYQ_PREFIX.size()).trimmed().toUpper();
        if (!wanted.isEmpty()) {
            const bool toMe = isMeAddr(toCall);
            if (wanted == m_call) {                        // it is ours
                if (!myPub.isEmpty()) rawSend(req, KEYR_PREFIX + m_call + SEP + myPub);
                emitEvent("key-served", {{"to", baseOf(req)}});
            } else if (m_ks->hasKey(wanted.toStdString())) {   // we hold it: pass it on
                QString pub;
                for (const auto &k : m_ks->listKeys())
                    if (QString::fromStdString(k.callsign) == wanted) pub = QString::fromStdString(k.publicHex);
                if (!pub.isEmpty()) {
                    const int delay = toMe ? 200 : 300 + (int)QRandomGenerator::global()->bounded(2200);
                    QTimer::singleShot(delay, this, [this, req, wanted, pub]{
                        rawSend(req, KEYR_PREFIX + wanted + SEP + pub); });
                    emitEvent("key-served", {{"to", baseOf(req)}, {"key", wanted}});
                }
            } else if (toMe) {                             // asked as the relay: fetch it, then pass it on
                QStringList &w = m_keyFor[wanted];
                if (!w.contains(req)) w << req;
                m_keyRequested.remove(wanted);
                requestKey(wanted);
                emitEvent("key-fetching", {{"key", wanted}, {"for", baseOf(req)}});
            }
            return;
        }
        if (baseOf(toCall) != KEYS_ADDR) {                 // direct request → just our key
            if (!myPub.isEmpty()) {
                rawSend(req, KEYR_PREFIX + m_call + SEP + myPub);
                emitEvent("key-served", {{"to", baseOf(req)}});
            } else {
                emitEvent("key-served", {{"to", baseOf(req)}, {"nokey", true}});   // we have no identity!
            }
            return;
        }
        // Broadcast → our key PLUS every peer key we hold, so the middle station
        // passes end-stations' keys to each other. Staggered to avoid collisions.
        QList<QPair<QString, QString>> keys;
        if (!myPub.isEmpty()) keys.append({ m_call, myPub });
        for (const auto &k : m_ks->listKeys())
            if (!k.hasPrivate)
                keys.append({ QString::fromStdString(k.callsign), QString::fromStdString(k.publicHex) });
        for (int i = 0; i < keys.size(); ++i) {
            const QString call = keys[i].first, pub = keys[i].second;
            const int delay = 150 + i * 400 + (int)QRandomGenerator::global()->bounded(250);
            QTimer::singleShot(delay, this, [this, req, call, pub]() {
                rawSend(req, KEYR_PREFIX + call + SEP + pub); });
        }
        return;
    }
    // A public key arrives (for <callsign> — may be its own, or relayed by a
    // station that holds it). TOFU-accept a new one; flag a CHANGE for a known
    // callsign (never silently replace).
    if (message.startsWith(KEYR_PREFIX) && isMeAddr(toCall)) {
        const QStringList p = message.mid(KEYR_PREFIX.size()).split(SEP);
        const QString call = baseOf(p.value(0));
        const QString pub  = p.value(1).trimmed();
        if (call.isEmpty() || pub.isEmpty() || call == m_call || !m_ks) return;
        const QString fp = QString::fromStdString(mesh25::fingerprint(pub.toStdString()));
        const std::string base = call.toStdString();
        if (!m_ks->hasKey(base)) {
            m_ks->addPublicKey(base, pub.toStdString(), false);   // auto-accept (seen)
            emitEvent("key-learned", {{"from", call}, {"fingerprint", fp}});
            // Fetched for someone who asked us (as the relay): pass it on.
            for (const QString &req : m_keyFor.take(call))
                rawSend(req, KEYR_PREFIX + call + SEP + pub);
            relayNewKey(call, pub);   // middle-of-chain relay: share it around
        } else if (!m_ks->keyMatches(base, pub.toStdString())) {
            emitEvent("key-changed", {{"from", call}, {"newkey", pub}, {"fingerprint", fp}});
        }
        return;
    }

    // --- Pathfinder query to PATH: answer if we are/have-heard the target ---
    if (baseOf(toCall) == PATH_ADDR && message.startsWith(PFQ_PREFIX)) {
        const QString rest = message.mid(PFQ_PREFIX.size());
        const int i1 = rest.indexOf(SEP);
        const QString qid = i1 >= 0 ? rest.left(i1) : QString();
        const QString target = (i1 >= 0 ? rest.mid(i1 + 1) : QString()).toUpper();
        // A call without SSID matches any SSID of it; the answer names the
        // exact station heard (the most recent one).
        int ageS = -1;
        QString found = target;
        if (target == m_addr || (!target.contains('-') && baseOf(m_addr) == target && m_ssid == 0)) {
            ageS = 0; found = m_addr;
        } else {
            qint64 best = 0;
            for (auto it = m_heard.cbegin(); it != m_heard.cend(); ++it) {
                const bool match = it.key() == target || (!target.contains('-') && baseOf(it.key()) == target);
                if (match && it.value() > best) { best = it.value(); found = it.key(); }
            }
            if (best > 0) {
                const int a = (int)std::lround((now() - best) / 1000.0);
                if (a <= HEARD_WINDOW_S) ageS = a;
            }
        }
        // Several stations may answer the same query: a random pause and the
        // normal pacing (listen before talk), so the answers don't collide.
        if (ageS >= 0 && !qid.isEmpty()) {
            const QString payload = PFR_PREFIX + qid + SEP + found + SEP + QString::number(ageS);
            QTimer::singleShot(500 + (int)QRandomGenerator::global()->bounded(3500), this,
                               [this, fromStr, payload]{ sendPaced(fromStr, payload, false); });
        }
        return;
    }
    if (message.startsWith(PFR_PREFIX) && isMeAddr(toCall)) {
        const QStringList p = message.mid(PFR_PREFIX.size()).split(SEP);
        emitEvent("pathfinder-reply", {{"from", fromStr}, {"qid", p.value(0)},
                  {"target", p.value(1)}, {"ageSec", p.value(2).toInt()}});
        return;
    }
    if (message.startsWith(RLY_PREFIX) && isMeAddr(toCall)) {
        const QString rest = message.mid(RLY_PREFIX.size());
        const int i1 = rest.indexOf(SEP);
        const QString target = i1 >= 0 ? rest.left(i1) : QString();
        const QString text   = i1 >= 0 ? rest.mid(i1 + 1) : QString();
        if (!target.isEmpty() && !text.isEmpty()) {
            rawSend(target, RMSG_PREFIX + fromStr + SEP + text);
            emitEvent("relayed-out", {{"origin", fromStr}, {"target", target}});
        }
        return;
    }
    if (message.startsWith(RMSG_PREFIX) && isMeAddr(toCall)) {
        const QString rest = message.mid(RMSG_PREFIX.size());
        const int i1 = rest.indexOf(SEP);
        emitEvent("relayed-msg", {{"origin", i1 >= 0 ? rest.left(i1) : QString()},
                  {"via", fromStr}, {"text", i1 >= 0 ? rest.mid(i1 + 1) : rest},
                  {"verification", verification}});
        return;
    }

    // --- Mail parking ---
    if (message.startsWith(PARK_PREFIX) && isMeAddr(toCall)) {
        if (!m_parkingEnabled) return;
        const QStringList p = message.mid(PARK_PREFIX.size()).split(SEP);
        const QString id = p.value(0), dest = p.value(1).trimmed().toUpper();  // full addr (SSID kept)
        const QString subject = p.value(2), body = p.mid(3).join(SEP);
        if (!id.isEmpty()) rawSend(fromStr, PACK_PREFIX + id);
        bool dup = false;
        for (const auto &e : m_parkStore) if (e.id == id) { dup = true; break; }
        if (!id.isEmpty() && !dest.isEmpty() && !dup) {
            m_parkStore.append({ id, fromStr, dest, subject, body, now() });
            saveParked();
            emitEvent("park-stored", {{"id", id}, {"from", fromStr}, {"to", dest}, {"subject", subject}});
            announceParked();
        }
        return;
    }
    if (message.startsWith(PACK_PREFIX) && isMeAddr(toCall)) {
        emitEvent("park-ack", {{"host", fromStr}, {"id", message.mid(PACK_PREFIX.size())}});
        return;
    }
    if (baseOf(toCall) == MAILBOX_ADDR && message.startsWith(PAVL_PREFIX)) {
        const QStringList list = message.mid(PAVL_PREFIX.size()).split(',', Qt::SkipEmptyParts);
        for (const QString &c : list)
            if (c.trimmed().toUpper() == m_addr) { emitEvent("park-waiting", {{"host", fromStr}}); break; }
        return;
    }
    // Pickup request — addressed to us OR broadcast to MBOX ("anyone holding my
    // mail, send it"). We answer only if we actually hold mail for the asker, so
    // a broadcast stays quiet on hosts that have nothing.
    if (message.startsWith(PREQ_PREFIX) && (isMeAddr(toCall) || baseOf(toCall) == MAILBOX_ADDR)) {
        if (!m_parkingEnabled) return;
        const QString wantId = message.mid(PREQ_PREFIX.size());   // empty = all; else one id
        const QString who = fromStr.toUpper();
        int count = 0;
        for (const auto &e : m_parkStore)
            if (e.to.toUpper() == who && (wantId.isEmpty() || e.id == wantId)) {
                rawSend(fromStr, PMAIL_PREFIX + e.id + SEP + e.from + SEP + e.subject + SEP + e.body);
                m_lastPushed.insert(e.id, now());
                ++count;
            }
        if (count > 0) emitEvent("park-served", {{"to", who}, {"count", count}});
        return;
    }
    // Status query — "what are you holding for me?" Reply with the list (id,
    // from, subject per item) so the recipient can choose one or all.
    if (message.startsWith(PSQ_PREFIX) && (isMeAddr(toCall) || baseOf(toCall) == MAILBOX_ADDR)) {
        if (!m_parkingEnabled) return;
        const QString who = fromStr.toUpper();
        QStringList items;
        for (const auto &e : m_parkStore)
            if (e.to.toUpper() == who) items << (e.id + FLD + e.from + FLD + e.subject);
        if (!items.isEmpty()) rawSend(fromStr, PSR_PREFIX + items.join(SEP));
        return;
    }
    // Status reply from a host — tell the GUI what's waiting for us + where.
    if (message.startsWith(PSR_PREFIX) && isMeAddr(toCall)) {
        QVariantList items;
        const QStringList raw = message.mid(PSR_PREFIX.size()).split(SEP, Qt::SkipEmptyParts);
        for (const QString &it : raw) {
            const QStringList f = it.split(FLD);
            items.append(QVariantMap{{"id", f.value(0)}, {"from", f.value(1)}, {"subject", f.value(2)}});
        }
        emitEvent("park-status", {{"host", fromStr}, {"count", items.size()}, {"items", items}});
        return;
    }
    if (message.startsWith(PMAIL_PREFIX) && isMeAddr(toCall)) {
        const QStringList p = message.mid(PMAIL_PREFIX.size()).split(SEP);
        const QString id = p.value(0), origSender = p.value(1).isEmpty() ? fromStr : p.value(1);
        const QString subject = p.value(2), body = p.mid(3).join(SEP);
        if (!id.isEmpty()) rawSend(fromStr, MACK_PREFIX + id);
        if (!id.isEmpty() && m_seenMailIds.contains(id)) return;
        if (!id.isEmpty()) m_seenMailIds.insert(id);
        emitEvent("mail", {{"from", origSender}, {"to", m_addr}, {"id", id},
                  {"subject", subject}, {"body", body}, {"parkedVia", fromStr}});
        return;
    }
    if (message.startsWith(PDLV_PREFIX) && isMeAddr(toCall)) {
        const QStringList p = message.mid(PDLV_PREFIX.size()).split(SEP);
        emitEvent("park-delivered", {{"host", fromStr}, {"id", p.value(0)}, {"to", p.value(1)}});
        return;
    }

    // --- Mail (direct) ---
    if (message.startsWith(MAIL_PREFIX)) {
        if (!isMeAddr(toCall)) return;
        const QStringList p = message.mid(MAIL_PREFIX.size()).split(SEP);
        const QString id = p.value(0), subject = p.value(1), body = p.mid(2).join(SEP);
        if (!id.isEmpty()) rawSend(fromStr, MACK_PREFIX + id);
        if (!id.isEmpty() && m_seenMailIds.contains(id)) return;
        if (!id.isEmpty()) m_seenMailIds.insert(id);
        emitEvent("mail", {{"from", fromStr}, {"to", toCall}, {"id", id},
                  {"subject", subject}, {"body", body}, {"verification", verification}});
        return;
    }
    if (message.startsWith(MACK_PREFIX)) {
        const QString id = message.mid(MACK_PREFIX.size());
        for (int i = 0; i < m_parkStore.size(); ++i)
            if (m_parkStore[i].id == id) {                 // held mail picked up → purge + receipt
                const Parked e = m_parkStore.takeAt(i);
                saveParked();
                if (e.from.toUpper() == m_addr)
                    // WE were the sender (self-parked): deliver the receipt
                    // locally — a TX to ourselves would never be heard.
                    emitEvent("park-delivered", {{"host", m_addr}, {"id", id}, {"to", e.to}});
                else
                    rawSend(e.from, PDLV_PREFIX + id + SEP + e.to);   // receipt to the sender
                emitEvent("park-purged", {{"id", id}, {"to", e.to}, {"from", e.from}});
                return;
            }
        emitEvent("mail-ack", {{"from", fromStr}, {"id", id}});
        return;
    }

    // --- Beacon ---
    if (baseOf(toCall) == BEACON_ADDR) {
        QString grid, text = message, precisePos; QStringList neighbors;
        if (message.startsWith(BCN_PREFIX)) {
            const QStringList p = message.mid(BCN_PREFIX.size()).split(SEP);
            grid = p.value(0); text = p.value(1);
            neighbors = p.value(2).split(',', Qt::SkipEmptyParts);
            // Field 3 (optional): the grids of the stations in field 2, same
            // order, empty when the sender does not know one. Zip WITHOUT
            // skipping empties or the alignment breaks.
            const QStringList nAll   = p.value(2).split(',');
            const QStringList ngrids = p.value(3).split(',');
            for (int i = 0; i < nAll.size() && i < ngrids.size(); ++i)
                learnGrid(nAll.at(i), ngrids.at(i), false);
            // Field 4 (optional): gossip "CALL:GRID" pairs for stations beyond
            // the sender's own neighbours — positions cross hop after hop.
            for (const QString &pair : p.value(4).split(',', Qt::SkipEmptyParts)) {
                const int k = pair.indexOf(':');
                if (k > 0) learnGrid(pair.left(k), pair.mid(k + 1), false);
            }
            // Field 5 (optional): the sender's precise "lat;lon". Exactly 0;0
            // is an unset profile or a cold GPS, not a QTH — drop it so the
            // grid (field 0) places the station instead.
            precisePos = p.value(5).trimmed();
            const int ppk = precisePos.indexOf(';');
            if (ppk > 0 && precisePos.left(ppk).toDouble() == 0.0
                        && precisePos.mid(ppk + 1).toDouble() == 0.0)
                precisePos.clear();
        }
        learnGrid(fromStr, precisePos.isEmpty() ? grid : precisePos, true);
        // Who this station hears: links N -> it (route learning), and the
        // basis for passing room lines on to a station that misses someone.
        HeardList &hl = m_beaconHeard[fromStr.toUpper()];
        hl.ts = now();
        if (!grid.isEmpty()) hl.grid = grid;
        hl.calls.clear();
        for (const QString &n : neighbors) {
            hl.calls << n.trimmed().toUpper();
            noteLink(n, fromStr);
        }
        // "pos" = the sender's precise "lat;lon" (field 5) when the beacon
        // carried one. The GUI shows THE POSITION THE STATION SENT — without
        // it, every display fell back to the coarse grid while the map (fed
        // by learnGrid above) sat at the true spot: two different answers.
        emitEvent("beacon", {{"from", fromStr}, {"grid", grid}, {"pos", precisePos},
                  {"text", text},
                  {"neighbors", neighbors}, {"verification", verification}});
        return;
    }

    // --- SAR objects (evidence markers shared on the air) ---
    if (baseOf(toCall) == OBJ_ADDR) {
        handleObject(fromStr, message, info);
        return;
    }

    // --- Mesh ---
    if (message.startsWith(MESH_PREFIX)) {
        const QStringList p = message.mid(MESH_PREFIX.size()).split(SEP);
        const QString id = p.value(0);
        const int ttl = p.value(1).toInt();
        const QString prio = p.value(2), origin = p.value(3), dest = p.value(4), path = p.value(5);
        const QString inner = p.mid(6).join(SEP);
        const bool urgent = prio == "1";
        if (id.isEmpty()) return;
        const bool relayedCopy = fromStr != origin;
        // Learn the chain before any duplicate check: a second copy through
        // another relay is exactly what shows a second way.
        learnFromMesh(origin, path.isEmpty() ? QStringList() : path.split(','), fromStr);

        if (m_pendingForwards.contains(id)) {
            if (relayedCopy) {
                QTimer *t = m_pendingForwards.take(id);
                if (t) { t->stop(); t->deleteLater(); }
                emitEvent("mesh-relay-cancelled", {{"id", id}, {"by", fromStr}});
            }
            return;
        }
        if (m_seenMeshIds.contains(id)) return;
        noteMeshId(id);

        if (dest == m_addr) {                               // delivered to us
            if (inner.startsWith(TRQ_PREFIX)) {            // traceroute: answer with the way it came
                const QString tid = inner.mid(TRQ_PREFIX.size());
                const QString rid = randId(m_addr + "-t");
                noteMeshId(rid);
                sendPaced(origin, buildMesh(rid, MESH_MAX_HOPS, "0", m_addr, origin, QString(),
                                            TRP_PREFIX + tid + SEP + path), false);
                emitEvent("trace-answered", {{"from", origin}, {"id", tid}, {"path", path}});
                return;
            }
            if (inner.startsWith(TRP_PREFIX)) {
                const QString rest = inner.mid(TRP_PREFIX.size());
                const QString tid = rest.section(SEP, 0, 0), fwd = rest.section(SEP, 1);
                learnForward(origin, fwd);
                if (!m_traces.contains(tid)) return;       // timed out, or not ours
                const Trace t = m_traces.take(tid);
                emitEvent("trace-result", {{"id", tid}, {"target", origin}, {"forward", fwd},
                          {"back", path}, {"ms", now() - t.sentAt}});
                return;
            }
            if (inner.startsWith(MESH_ACK_PREFIX)) {
                // "<id><SEP><path>": the path our message took to its destination.
                const QString rest = inner.mid(MESH_ACK_PREFIX.size());
                learnForward(origin, rest.section(SEP, 1));
                emitEvent("mesh-ack", {{"id", rest.section(SEP, 0, 0)}, {"from", origin}});
                return;
            }
            if (inner.startsWith(MAIL_PREFIX)) {            // mail over mesh
                const QStringList mp = inner.mid(MAIL_PREFIX.size()).split(SEP);
                const QString mid = mp.value(0), subject = mp.value(1), body = mp.mid(2).join(SEP);
                if (!mid.isEmpty()) {
                    const QString ackId = randId(m_addr + "-a");
                    noteMeshId(ackId);
                    // The ACK carries home the path this mail took (route learning).
                    sendPaced(origin, buildMesh(ackId, MESH_MAX_HOPS, prio, m_addr, origin, QString(),
                                                MACK_PREFIX + mid + SEP + path), urgent);
                }
                if (!mid.isEmpty() && m_seenMailIds.contains(mid)) return;
                if (!mid.isEmpty()) m_seenMailIds.insert(mid);
                emitEvent("mail", {{"from", origin}, {"to", m_addr}, {"id", mid},
                          {"subject", subject}, {"body", body}, {"via", "mesh"}});
                return;
            }
            if (inner.startsWith(MACK_PREFIX)) {
                const QString rest = inner.mid(MACK_PREFIX.size());
                learnForward(origin, rest.section(SEP, 1));
                emitEvent("mail-ack", {{"from", origin}, {"id", rest.section(SEP, 0, 0)}});
                return;
            }
            emitEvent("mesh-msg", {{"origin", origin}, {"dest", dest}, {"text", inner},
                      {"path", path}, {"via", fromStr}, {"verification", verification}});
            const QString ackId = randId(m_addr + "-a");
            noteMeshId(ackId);
            // The ACK carries home the path this message took (route learning).
            sendPaced(origin, buildMesh(ackId, MESH_MAX_HOPS, prio, m_addr, origin, QString(),
                                        MESH_ACK_PREFIX + id + SEP + path), urgent);
            return;
        }

        // relay
        const QStringList pathList = path.isEmpty() ? QStringList() : path.split(',');
        if (ttl > 0 && origin != m_addr && !pathList.contains(m_addr)) {
            const int range = MESH_JITTER_MAX - MESH_JITTER_MIN;
            double jitter = MESH_JITTER_MIN + QRandomGenerator::global()->generateDouble() * range;
            const qint64 destHeard = m_heard.value(dest.toUpper(), 0);
            if (destHeard) {
                const double ageS = (now() - destHeard) / 1000.0;
                const double bias = std::max(0.0, 1.0 - ageS / HEARD_WINDOW_S);
                jitter -= bias * range * 0.8;
            } else {
                // No one of us has the destination in sight: farthest from the
                // sender first (covers the most new ground), 800 ms apart.
                int ranked = 0;
                const int rank = relayRank(fromStr, &ranked);
                if (rank >= 0)
                    jitter = MESH_JITTER_MIN + rank * 800 + QRandomGenerator::global()->generateDouble() * 250;
            }
            if (isMeAddr(toCall)) jitter = MESH_JITTER_FLOOR;   // pinned relay → go first
            jitter = std::max((double)MESH_JITTER_FLOOR, jitter);

            QTimer *t = new QTimer(this);
            t->setSingleShot(true);
            connect(t, &QTimer::timeout, this, [this, id, ttl, prio, origin, dest, path, inner, urgent, t]{
                m_pendingForwards.remove(id);
                t->deleteLater();
                const QString newPath = (path.isEmpty() ? QString() : path + ",") + m_addr;
                sendPaced(dest, buildMesh(id, ttl - 1, prio, origin, dest, newPath, inner), urgent);
                emitEvent("mesh-relayed", {{"id", id}, {"origin", origin}, {"dest", dest}});
            });
            m_pendingForwards.insert(id, t);
            t->start((int)jitter);
        }
        return;
    }

    // --- Chat / DM ---
    QString channel, kind;
    if (isMeAddr(toCall)) { channel = baseOf(fromStr); kind = "dm"; }
    else                  { channel = baseOf(toCall);  kind = "room"; }
    if (kind != "dm" && !m_joined.contains(channel)) return;
    emitEvent("rx", {{"from", fromStr}, {"to", toCall}, {"channel", channel},
              {"kind", kind}, {"message", message}, {"verification", verification}});
}

// ---- mesh helpers ----------------------------------------------------------
// ---- route learning (step 1: passive) --------------------------------------

void MeshEngine::noteLink(const QString &from, const QString &to)
{
    const QString a = from.trimmed().toUpper(), b = to.trimmed().toUpper();
    if (a.isEmpty() || b.isEmpty() || a == b) return;
    LinkInfo &l = m_links[a + '>' + b];
    l.last = now();
    ++l.count;
    if (l.fails) {                                     // seen working again
        l.fails = 0;
        emitEvent("link-ok", {{"from", a}, {"to", b}});
    }
    // The other way: a hop X -> B that lost DMs, and B is heard again through
    // X. Usually B had gone off the air - it is back, give the hop another
    // chance (two more lost DMs mark it down again).
    auto rev = m_links.find(b + '>' + a);
    if (rev != m_links.end() && rev->fails) {
        rev->fails = 0;
        emitEvent("link-ok", {{"from", b}, {"to", a}, {"why", "heard back"}});
    }
    if (m_links.size() > 2000) {                       // keep it bounded: drop stale ones
        const qint64 cut = now() - LINK_TTL_MS;
        for (auto it = m_links.begin(); it != m_links.end(); )
            it = (it->last < cut) ? m_links.erase(it) : std::next(it);
    }
}

void MeshEngine::noteLinkFail(const QString &from, const QString &to, const QString &why)
{
    const QString a = from.trimmed().toUpper(), b = to.trimmed().toUpper();
    if (a.isEmpty() || b.isEmpty() || a == b) return;
    auto it = m_links.find(a + '>' + b);
    if (it == m_links.end()) return;                  // nothing learned over it: nothing to mark
    ++it->fails;
    emitEvent("link-failed", {{"from", a}, {"to", b}, {"fails", it->fails},
              {"down", it->fails >= LINK_FAILS_DOWN}, {"why", why}});
}

// A mesh frame: origin, then each relay appended its address before sending,
// and heardFrom is whoever we just heard. So the chain is
// origin -> path[0] -> ... -> path[n-1] -> us (path[n-1] == heardFrom when
// relayed). Every step is a link seen in that direction.
void MeshEngine::learnFromMesh(const QString &origin, const QStringList &path, const QString &heardFrom)
{
    QStringList chain;
    chain << origin.trimmed().toUpper();
    for (const QString &h : path)
        if (!h.trimmed().isEmpty()) chain << h.trimmed().toUpper();
    const QString last = heardFrom.trimmed().toUpper();
    if (chain.last() != last) chain << last;           // e.g. a digipeated copy
    for (int i = 0; i + 1 < chain.size(); ++i)
        noteLink(chain.at(i), chain.at(i + 1));
}

// An ACK told us the way our message reached dest: us -> relays... -> dest.
// Every step is a link in that direction, confirmed by delivery.
void MeshEngine::learnForward(const QString &dest, const QString &relays)
{
    QStringList chain{ myAddr().toUpper() };
    for (const QString &r : relays.split(',', Qt::SkipEmptyParts))
        chain << r.trimmed().toUpper();
    chain << dest.trimmed().toUpper();
    for (int i = 0; i + 1 < chain.size(); ++i)
        noteLink(chain.at(i), chain.at(i + 1));
}

QStringList MeshEngine::routeTo(const QString &destIn, bool *ok, bool *confirmed) const
{
    const QString me = myAddr().toUpper(), dest = destIn.trimmed().toUpper();
    if (ok) *ok = false;
    if (confirmed) *confirmed = false;
    if (dest.isEmpty() || dest == me) return {};
    const qint64 cut = now() - LINK_TTL_MS;
    // Edges: a link seen A>B costs 2 (confirmed); its reverse B>A, when B>A
    // itself was never seen, costs 3 (assumed two-way).
    struct E { QString to; int cost; bool conf; };
    QHash<QString, QList<E>> out;
    for (auto it = m_links.cbegin(); it != m_links.cend(); ++it) {
        if (it->last < cut || it->fails >= LINK_FAILS_DOWN) continue;   // stale, or lost DMs lately
        const int k = it.key().indexOf('>');
        const QString a = it.key().left(k), b = it.key().mid(k + 1);
        out[a].append({ b, 2, true });
        const auto rev = m_links.constFind(b + '>' + a);
        if (rev == m_links.cend() || rev->last < cut)
            out[b].append({ a, 3, false });
    }
    // Dijkstra (small graph: a linear pick is fine).
    QHash<QString, int> dist;
    QHash<QString, QPair<QString, bool>> prev;        // node -> (previous node, link confirmed)
    QSet<QString> done;
    dist.insert(me, 0);
    while (true) {
        QString n; int best = INT_MAX;
        for (auto it = dist.cbegin(); it != dist.cend(); ++it)
            if (!done.contains(it.key()) && it.value() < best) { best = it.value(); n = it.key(); }
        if (n.isEmpty() || n == dest) break;
        done.insert(n);
        for (const E &e : out.value(n)) {
            const int d = best + e.cost;
            if (!dist.contains(e.to) || d < dist.value(e.to)) {
                dist.insert(e.to, d);
                prev.insert(e.to, { n, e.conf });
            }
        }
    }
    if (!dist.contains(dest)) return {};
    QStringList relays;
    bool allConf = true;
    for (QString n = dest; n != me; ) {
        const auto pv = prev.value(n);
        allConf = allConf && pv.second;
        n = pv.first;
        if (n != me) relays.prepend(n);
    }
    if (ok) *ok = true;
    if (confirmed) *confirmed = allConf;
    return relays;
}

QVariantMap MeshEngine::routesSnapshot() const
{
    const QString me = myAddr().toUpper();
    const qint64 cut = now() - LINK_TTL_MS, t = now();
    QVariantList links;
    QSet<QString> stations;
    for (auto it = m_links.cbegin(); it != m_links.cend(); ++it) {
        if (it->last < cut) continue;
        const int k = it.key().indexOf('>');
        const QString a = it.key().left(k), b = it.key().mid(k + 1);
        const bool twoWay = m_links.contains(b + '>' + a) && m_links.value(b + '>' + a).last >= cut;
        links.append(QVariantMap{ {"from", a}, {"to", b}, {"ageS", (t - it->last) / 1000},
                                  {"count", it->count}, {"twoWay", twoWay}, {"fails", it->fails},
                                  {"down", it->fails >= LINK_FAILS_DOWN} });
        stations << a << b;
    }
    stations.remove(me);
    QVariantList routes;
    QStringList sorted = stations.values();
    std::sort(sorted.begin(), sorted.end());
    for (const QString &s : sorted) {
        bool ok = false, conf = false;
        const QStringList via = routeTo(s, &ok, &conf);
        routes.append(QVariantMap{ {"dest", s}, {"reachable", ok}, {"via", via},
                                   {"hops", ok ? via.size() + 1 : 0}, {"confirmed", conf} });
    }
    return { {"me", me}, {"links", links}, {"routes", routes} };
}

QString MeshEngine::buildMesh(const QString &id, int ttl, const QString &prio,
                              const QString &origin, const QString &dest,
                              const QString &path, const QString &inner) const
{
    return MESH_PREFIX + QStringList{ id, QString::number(ttl), prio, origin, dest, path, inner }.join(SEP);
}
void MeshEngine::noteMeshId(const QString &id)
{
    m_seenMeshIds.insert(id);
    if (m_seenMeshIds.size() > 1000) m_seenMeshIds.clear();
}

void MeshEngine::emitKeyList()
{
    QVariantList items;
    if (m_ks)
        for (const auto &k : m_ks->listKeys())
            items.append(QVariantMap{
                {"call", QString::fromStdString(k.callsign)},
                {"fingerprint", QString::fromStdString(mesh25::fingerprint(k.publicHex))},
                {"verified", k.verified},
                {"me", k.hasPrivate}});   // our own identity row (has the private key)
    emitEvent("keys", {{"items", items}, {"mycall", m_call}, {"signing", m_signDefault},
              {"myfp", m_ks ? QString::fromStdString(mesh25::fingerprint(m_ks->myPublicKey())) : QString()}});
}

void MeshEngine::relayNewKey(const QString &call, const QString &pub)
{
    // We just learned <call>'s key. If we also hold keys for OTHER stations,
    // they may not hear <call> directly (we're the middle of a chain). So push
    // <call>'s key to each of them, and push each of their keys to <call>. Each
    // (dest, key) pair is sent at most once to avoid storms.
    if (!m_ks) return;
    int i = 0;
    auto send1 = [&](const QString &dest, const QString &kcall, const QString &kpub) {
        if (baseOf(dest) == kcall) return;                 // don't send a station its own key
        const QString tag = baseOf(dest) + ">" + kcall;
        if (m_gossiped.contains(tag)) return;
        m_gossiped.insert(tag);
        const int delay = 400 + (i++) * 450 + (int)QRandomGenerator::global()->bounded(250);
        QTimer::singleShot(delay, this, [this, dest, kcall, kpub]() {
            rawSend(dest, KEYR_PREFIX + kcall + SEP + kpub); });
    };
    for (const auto &k : m_ks->listKeys()) {
        if (k.hasPrivate) continue;                        // skip our own identity
        const QString peer = QString::fromStdString(k.callsign);
        const QString peerPub = QString::fromStdString(k.publicHex);
        if (peer == call) continue;                        // skip the one we just learned
        send1(peer, call, pub);                            // tell <peer> about <call>
        send1(call, peer, peerPub);                        // tell <call> about <peer>
    }
}

// Fetch a station's public key the way it can be reached: direct when we hear
// it; else ask a relay that hears it (it answers from its store, or fetches
// it and passes it on); else ask the whole net for that one key.
void MeshEngine::requestKey(const QString &call)
{
    const QString base = baseOf(call);
    if (base == m_addr || base == m_call) return;
    if (now() - m_keyRequested.value(base, 0) < KEY_REQ_COOLDOWN_MS) return;   // throttle
    m_keyRequested.insert(base, now());
    // Heard directly (any SSID of it, recently): ask it.
    QString heardAddr; qint64 heardAt = 0;
    for (auto it = m_heard.cbegin(); it != m_heard.cend(); ++it)
        if ((it.key() == call.toUpper() || baseOf(it.key()) == base) && it.value() > heardAt) {
            heardAt = it.value(); heardAddr = it.key();
        }
    if (heardAt && now() - heardAt <= (qint64)HEARD_WINDOW_S * 1000) {
        rawSend(heardAddr, KEYQ_PREFIX);
        emitEvent("key-requested", {{"to", base}, {"via", QString()}});
        return;
    }
    // Through a relay: a learned one-relay route, else a station whose beacon lists it.
    QString relay;
    bool ok = false;
    const QStringList via = routeTo(call, &ok);
    if (ok && via.size() == 1) relay = via.first();
    if (relay.isEmpty()) {
        qint64 best = 0;
        for (auto it = m_beaconHeard.cbegin(); it != m_beaconHeard.cend(); ++it) {
            bool lists = false;
            for (const QString &c : it->calls) if (c == call.toUpper() || baseOf(c) == base) lists = true;
            if (lists && m_heard.contains(it.key()) && it->ts > best) { best = it->ts; relay = it.key(); }
        }
    }
    if (!relay.isEmpty()) {
        rawSend(relay, KEYQ_PREFIX + base);
        emitEvent("key-requested", {{"to", base}, {"via", relay}});
        return;
    }
    // Nobody known: ask the net for that one key.
    rawSend(KEYS_ADDR, KEYQ_PREFIX + base);
    emitEvent("key-requested", {{"to", base}, {"via", QStringLiteral("(everyone)")}});
}

// ---- commands (GUI -> engine) ---------------------------------------------
void MeshEngine::command(const QVariantMap &cmd)
{
    const QString type = cmd.value("type").toString();

    // --- APRS interop switch + outgoing APRS message (PLAN-aprs.md) ---
    if (type == "aprs") {
        m_aprsOn = cmd.value("on").toBool();
        if (!m_aprsOn) { m_aprsOut.clear(); if (m_aprsTimer) m_aprsTimer->stop(); }
        emitEvent("aprs-state", {{"on", m_aprsOn}});
        return;
    }
    if (type == "aprs-msg") {
        const QString to   = cmd.value("to").toString().trimmed().toUpper();
        const QString text = cmd.value("text").toString().trimmed();
        if (!m_aprsOn || to.isEmpty() || text.isEmpty()) {
            emitEvent("aprs-msg-failed", {{"to", to}, {"why",
                m_aprsOn ? "empty address or text" : "APRS interop is off"}});
            return;
        }
        const QString id = QString("%1").arg(++m_aprsSeq % 100, 2, 10, QLatin1Char('0'));
        m_aprsOut.append(AprsOut{ to, text, id, 0, 0 });
        if (!m_aprsTimer) {
            m_aprsTimer = new QTimer(this);
            m_aprsTimer->setInterval(5000);
            connect(m_aprsTimer, &QTimer::timeout, this, &MeshEngine::aprsTick);
        }
        if (!m_aprsTimer->isActive()) m_aprsTimer->start();
        aprsTick();                                  // first try leaves now
        return;
    }

    if (type == "tx") {
        const QString to = cmd.value("to").toString().isEmpty() ? "CQ" : cmd.value("to").toString();
        // A DM reached through a relay: the GUI says which one ("via"); empty = direct.
        if (cmd.contains("via")) {
            const QString via = cmd.value("via").toString().trimmed().toUpper();
            if (via.isEmpty()) m_dmVia.remove(to.toUpper()); else m_dmVia.insert(to.toUpper(), via);
        }
        QString text = cmd.value("text").toString();
        if (text.isEmpty()) return;
        text.remove(LINE_SEP);                 // reserved: separates lines sharing a frame
        if (text.isEmpty()) return;
        const QString qid = randId("q");
        // Normal frequency, nothing waiting, nobody else on the air: it leaves now.
        if (m_chan == Chan::Normal && m_outbox.isEmpty() && now() - m_lastHeardTs >= LBT_CLEAR_MS) {
            sendChatNow(to, text, qid, 0);
            return;
        }
        m_outbox.append(Queued{ qid, to, text, now(),
                                (int)QRandomGenerator::global()->bounded(LBT_JITTER_MS + 1) });
        const QString kind = (to == "CQ" || m_joined.contains(to.toUpper())) ? "room" : "dm";
        emitEvent("queued", {{"qid", qid}, {"to", to}, {"channel", to}, {"kind", kind},
                             {"message", text}, {"waiting", m_outbox.size()},
                             {"state", chanName()}});
        if (!m_outTimer->isActive()) m_outTimer->start();
    }
    else if (type == "cancel-queued") {      // the operator took a waiting line back
        const QString qid = cmd.value("qid").toString();
        for (int i = 0; i < m_outbox.size(); ++i)
            if (m_outbox[i].qid == qid) {
                const Queued q = m_outbox.takeAt(i);
                emitEvent("unqueued", {{"qid", qid}, {"channel", q.to}, {"message", q.text},
                                       {"waiting", m_outbox.size()}});
                break;
            }
    }
    else if (type == "qrt") {               // normal close: sign off on the air
        sendQrt();
    }
    else if (type == "max-frame") {         // radio/TNC limit (mode: --max-frame)
        m_maxFrame = qBound(80, cmd.value("bytes").toInt(), BUNDLE_MAX_INFO);
        emitEvent("max-frame", {{"bytes", m_maxFrame}});
    }
    else if (type == "resend") {            // operator's SMA-n: send a line to the room again
        const QString room   = cmd.value("room").toString().toUpper();
        const QString origin = cmd.value("origin").toString().isEmpty()
                               ? m_addr : cmd.value("origin").toString().toUpper();
        const int from = cmd.value("from").toInt();
        const int to   = qMax(from, cmd.value("to").toInt());
        QStringList sent, missing;
        for (int n = from; n <= to && n - from < 20; ++n) {
            // The newest copy we hold of origin's #n in this room (today or yesterday).
            QString best;
            qint64 bestTs = -1;
            const QString head = origin + '|' + room + '|';
            const QString tail = '|' + QString::number(n);
            for (auto it = m_held.cbegin(); it != m_held.cend(); ++it)
                if (it.key().startsWith(head) && it.key().endsWith(tail) && it->ts > bestTs) {
                    best = it.key();
                    bestTs = it->ts;
                }
            if (best.isEmpty()) { missing << QString::number(n); continue; }
            pacedAttempt(new PacedState{ room, QString(), false, now() + MAX_DEFER_MS,
                                         m_held.value(best).info });
            sent << QString::number(n);
        }
        emitEvent("resend-done", {{"room", room}, {"origin", origin},
                                  {"sent", sent}, {"missing", missing}});
    }
    else if (type == "cluster") {            // the peer link came up / went down
        const bool on = cmd.value("on").toBool();
        if (on != m_clusterOn) {
            m_clusterOn = on;
            emitEvent("cluster", {{"on", on}});
            if (on) clusterRosterOut();      // the peer gets this band at once
        }
    }
    else if (type == "cluster-rx")     { clusterRx(cmd); }
    else if (type == "cluster-roster") { clusterRosterRx(cmd); }
#ifdef MESH25_DRILL
    else if (type == "drill-drop") {        // stress scenario: induced chat loss, %
        m_dropPct = qBound(0, cmd.value("percent").toInt(), 90);
    }
    else if (type == "drill-deaf") {        // route tests: play deaf to these stations
        m_deafLoaded = true;
        m_deaf.clear();
        for (const QString &c : cmd.value("calls").toStringList())
            if (!c.trimmed().isEmpty()) m_deaf << c.trimmed().toUpper();
        emitEvent("drill-deaf", {{"calls", m_deaf}});
    }
#endif
    else if (type == "join") {
        const QString room = cmd.value("room").toString().toUpper();
        if (room.isEmpty()) return;
        m_joined.insert(room);
        emitEvent("rooms", {{"rooms", QStringList(m_joined.values())}});
    }
    else if (type == "leave") {
        const QString room = cmd.value("room").toString().toUpper();
        if (room != "CQ") m_joined.remove(room);
        emitEvent("rooms", {{"rooms", QStringList(m_joined.values())}});
    }
    else if (type == "mail") {
        const QString to = cmd.value("to").toString().trimmed();
        const QString id = cmd.value("id").toString().left(12);
        QString subject = cmd.value("subject").toString().left(MAIL_SUBJ_MAX);
        subject.replace(QRegularExpression("[\\x00-\\x08\\x0e-\\x1f]"), " ");
        const QString body = cmd.value("body").toString().left(MAIL_BODY_MAX);
        if (to.isEmpty()) { emitEvent("error", {{"error", "mail: missing recipient"}}); return; }
        const QString payload = MAIL_PREFIX + id + SEP + subject + SEP + body;
        if (cmd.value("mesh").toBool()) {
            const QString dest = to.trimmed().toUpper();
            const QString relay = cmd.value("via").toString().trimmed().toUpper();
            const QString mid = randId(m_addr + "-");
            noteMeshId(mid);
            sendPaced(relay.isEmpty() ? dest : relay,
                      buildMesh(mid, MESH_MAX_HOPS, "0", m_addr, dest, QString(), payload), false);
            emitEvent("mail-sent", {{"to", to}, {"id", id}, {"subject", subject},
                      {"body", body}, {"mesh", true}, {"via", relay.isEmpty() ? "mesh" : relay}});
        } else {
            rawSend(to, payload);
            emitEvent("mail-sent", {{"to", to}, {"id", id}, {"subject", subject}, {"body", body}});
        }
    }
    else if (type == "mesh") {
        const QString dest = cmd.value("dest").toString().trimmed().toUpper();
        const QString text = cmd.value("text").toString();
        const QString relay = cmd.value("via").toString().trimmed().toUpper();
        if (dest.isEmpty() || text.isEmpty()) { emitEvent("error", {{"error", "mesh: need dest and text"}}); return; }
        const QString id = randId(m_addr + "-");
        const bool urgent = cmd.value("urgent").toBool();
        noteMeshId(id);
        sendPaced(relay.isEmpty() ? dest : relay,
                  buildMesh(id, MESH_MAX_HOPS, urgent ? "1" : "0", m_addr, dest, QString(), text), urgent);
        QVariantMap d{{"id", id}, {"dest", dest}, {"urgent", urgent}};
        if (!relay.isEmpty()) d.insert("via", relay);
        emitEvent("mesh-sent", d);
    }
    else if (type == "range-ping") {         // one range test ping (the GUI paces them)
        const QString run = cmd.value("run").toString();
        const int n = cmd.value("n").toInt(), of = cmd.value("of").toInt();
        if (run.isEmpty() || n < 1) { emitEvent("error", {{"error", "range-ping: need run and n"}}); return; }
        const QString pos = cmd.value("pos").toString();
        sendPaced(RANGE_ADDR, RT_PREFIX + QStringList{ run, QString::number(n), QString::number(of), pos }.join(SEP), false);
        emitEvent("range-sent", {{"run", run}, {"n", n}, {"of", of}, {"pos", pos}});
    }
    else if (type == "object-add") {         // SAR object placed by the operator
        static const QRegularExpression ctrl("[\\x00-\\x1f]");
        SarObj o;
        // A caller may supply its own DETERMINISTIC id (the ATAK bridge hashes the
        // marker into one) so a replayed marker is idempotent: already known or
        // tombstoned → silently nothing, no duplicate, no error.
        o.id       = cmd.value("id").toString().remove(ctrl).trimmed().left(32);
        if (o.id.isEmpty()) o.id = randId(m_addr + "-o");
        else if (m_objects.contains(o.id) || m_objTombs.contains(o.id)) return;
        o.category = cmd.value("category").toString().remove(ctrl).trimmed().left(24);
        // "objtype": the command's own selector already uses the "type" key.
        o.type     = cmd.value("objtype").toString().remove(ctrl).trimmed().left(24);
        o.notes    = cmd.value("notes").toString().remove(ctrl).trimmed().left(120);
        o.lat      = cmd.value("lat").toDouble();
        o.lon      = cmd.value("lon").toDouble();
        // The finder may be someone behind this station (an ATAK user placing a
        // marker through the bridge): a label on the wire, default = us.
        o.foundBy  = cmd.value("foundBy").toString().remove(ctrl).trimmed().toUpper().left(16);
        if (o.foundBy.isEmpty()) o.foundBy = m_addr;
        o.mine     = true;                   // placed HERE → we own the re-announce
        o.ts       = now();
        if (o.type.isEmpty() || (o.lat == 0.0 && o.lon == 0.0)) {
            emitEvent("error", {{"error", "object-add: need a type and a position"}});
            return;
        }
        m_objects.insert(o.id, o);
        saveObjects();
        emitObjects();
        txObject(o);
    }
    else if (type == "object-del") {         // delete net-wide (tombstone)
        const QString id = cmd.value("id").toString();
        if (id.isEmpty() || m_objTombs.contains(id)) return;
        m_objects.remove(id);
        m_objTombs.insert(id, now());
        saveObjects();
        emitObjects();
        sendPaced(OBJ_ADDR, OBJD_PREFIX + id + SEP + QString::number(now()), false);
    }
    else if (type == "trace") {              // traceroute: the way there and back
        const QString target = cmd.value("target").toString().trimmed().toUpper();
        if (target.isEmpty() || target == m_addr) { emitEvent("error", {{"error", "trace: need a target"}}); return; }
        const QString id = randId(m_addr + "-");
        noteMeshId(id);
        m_traces.insert(id, Trace{ target, now() });
        sendPaced(target, buildMesh(id, MESH_MAX_HOPS, "0", m_addr, target, QString(), TRQ_PREFIX + id), false);
        emitEvent("trace-sent", {{"id", id}, {"target", target}});
        const int tmo = cmd.value("timeoutMs").toInt() > 0 ? cmd.value("timeoutMs").toInt() : TRACE_TIMEOUT_MS;
        QTimer::singleShot(tmo, this, [this, id]{
            if (!m_traces.contains(id)) return;
            const Trace t = m_traces.take(id);
            emitEvent("trace-timeout", {{"id", id}, {"target", t.target}});
        });
    }
    else if (type == "routes") {             // Routes view: learned links + routes
        emitEvent("routes", routesSnapshot());
    }
    else if (type == "pathfinder") {
        const QString target = cmd.value("target").toString().trimmed().toUpper();
        const QString qid = randId();
        emitEvent("pathfinder-sent", {{"qid", qid}, {"target", target}});
        rawSend(PATH_ADDR, PFQ_PREFIX + qid + SEP + target);
    }
    else if (type == "relay") {
        const QString via = cmd.value("via").toString().trimmed();
        const QString target = cmd.value("target").toString().trimmed().toUpper();
        const QString text = cmd.value("text").toString();
        if (via.isEmpty() || target.isEmpty() || text.isEmpty()) {
            emitEvent("error", {{"error", "relay: need via, target and text"}}); return;
        }
        rawSend(via, RLY_PREFIX + target + SEP + text);
        emitEvent("relay-sent", {{"via", via}, {"target", target}, {"text", text}});
    }
    else if (type == "beacon") {
        const QString action = cmd.value("action").toString();
        if (action == "start") {
            if (cmd.contains("text")) m_beaconText = cmd.value("text").toString();
            if (cmd.contains("grid")) m_beaconGrid = cmd.value("grid").toString();
            if (cmd.contains("pos"))  m_beaconPos  = cmd.value("pos").toString();
            m_beaconBaseMin = cmd.value("intervalMin").toInt() > 0 ? cmd.value("intervalMin").toInt() : 15;
            m_beaconGpsTime = cmd.value("gpsTime").toBool();
            m_beaconEnabled = true;
            scheduleBeacon(m_beaconGpsTime ? beaconSlotDelayMs()
                                           : BEACON_WARMUP_MS + (int)(beaconPhase() % BEACON_WARMUP_SPREAD));
        } else if (action == "stop") {
            m_beaconEnabled = false;
            if (m_beaconTimer) { m_beaconTimer->stop(); }
        } else if (action == "once") {
            if (cmd.contains("text")) m_beaconText = cmd.value("text").toString();
            if (cmd.contains("grid")) m_beaconGrid = cmd.value("grid").toString();
            if (cmd.contains("pos"))  m_beaconPos  = cmd.value("pos").toString();
            sendBeacon();
            // A beacon just went out, whoever asked for it (move check, Beacon
            // now): the periodic clock measures time SINCE THE LAST BEACON —
            // it is the STATIC clock. Restart it, so it fires only after a
            // full quiet interval; it must never stack mid-move with the
            // smart move-beacons.
            if (m_beaconEnabled && m_beaconTimer)
                scheduleBeacon(m_beaconGpsTime ? beaconSlotDelayMs() : beaconIntervalMs());
        }
    }
    else if (type == "parking") {
        m_parkingEnabled = cmd.value("enabled").toBool();
        scheduleParkAnnounce();
        if (m_parkingEnabled) announceParked();
        emitEvent("park-mode", {{"enabled", m_parkingEnabled}, {"holding", m_parkStore.size()},
                  {"recipients", parkRecipients()}});
    }
    else if (type == "park") {
        const QString host = cmd.value("host").toString().trimmed().toUpper();
        const QString to = cmd.value("to").toString().trimmed().toUpper();
        const QString id = cmd.value("id").toString().left(12);
        QString subject = cmd.value("subject").toString().left(MAIL_SUBJ_MAX);
        subject.replace(QRegularExpression("[\\x00-\\x08\\x0e-\\x1f]"), " ");
        const QString body = cmd.value("body").toString().left(MAIL_BODY_MAX);
        if (host.isEmpty() || to.isEmpty()) { emitEvent("error", {{"error", "park: need host and recipient"}}); return; }

        if (host.toUpper() == m_addr) {
            // SELF-PARK: hold it ourselves — the recipient is off-air. SILENT:
            // NO transmission at all. It goes straight into our own Park box and
            // is delivered later, when we hear the recipient (proactive push).
            bool dup = false;
            for (const Parked &e : m_parkStore) if (e.id == id) { dup = true; break; }
            if (!dup && !id.isEmpty()) {
                m_parkStore.append({ id, m_addr, to, subject, body, now() });   // full addr (SSID kept); from = us
                saveParked();
                m_parkingEnabled = true;   // so we serve/push it (but we do NOT announce)
                emitEvent("park-mode", {{"enabled", true}, {"holding", m_parkStore.size()},
                          {"recipients", parkRecipients()}});
                emitEvent("park-stored", {{"id", id}, {"from", m_addr}, {"to", to}, {"subject", subject}});
            }
            emitEvent("park-sent", {{"host", m_addr}, {"to", to}, {"id", id}, {"subject", subject},
                      {"self", true}});
            return;
        }
        rawSend(host, PARK_PREFIX + id + SEP + to + SEP + subject + SEP + body);
        emitEvent("park-sent", {{"host", host}, {"to", to}, {"id", id}, {"subject", subject}});
    }
    else if (type == "park-request") {
        // No host = broadcast to MBOX: "anyone holding my mail, send it." The
        // operator rarely knows WHICH station holds mail for them. Optional id =
        // pull just that one message; empty id = pull all.
        const QString host = cmd.value("host").toString().trimmed().toUpper();
        const QString id = cmd.value("id").toString();
        rawSend(host.isEmpty() ? MAILBOX_ADDR : host, PREQ_PREFIX + id);
        emitEvent("park-requested", {{"host", host.isEmpty() ? QStringLiteral("(any station)") : host},
                  {"id", id}});
    }
    else if (type == "park-status") {
        // "What's waiting for me?" — ask a host (or broadcast) for the list.
        const QString host = cmd.value("host").toString().trimmed().toUpper();
        rawSend(host.isEmpty() ? MAILBOX_ADDR : host, PSQ_PREFIX);
        emitEvent("park-status-sent", {{"host", host.isEmpty() ? QStringLiteral("(any station)") : host}});
    }
    else if (type == "park-list") {
        QVariantList items;
        for (const auto &e : m_parkStore)
            items.append(QVariantMap{{"id", e.id}, {"from", e.from}, {"to", e.to},
                                     {"subject", e.subject}, {"body", e.body}, {"ts", (qlonglong)e.ts}});
        emitEvent("park-held", {{"items", items}});
    }
    else if (type == "park-send") {
        // Operator force-delivers a held message to its recipient NOW, without
        // waiting to hear them (e.g. they know the recipient is listening).
        const QString id = cmd.value("id").toString();
        for (const Parked &e : m_parkStore)
            if (e.id == id) {
                rawSend(e.to, PMAIL_PREFIX + e.id + SEP + e.from + SEP + e.subject + SEP + e.body);
                m_lastPushed.insert(e.id, now());
                emitEvent("park-served", {{"to", e.to}, {"count", 1}, {"manual", true}});
                break;
            }
    }
    else if (type == "park-remove") {
        // Host drops a held message (e.g. a stuck one that'll never be collected).
        const QString id = cmd.value("id").toString();
        for (int i = 0; i < m_parkStore.size(); ++i)
            if (m_parkStore[i].id == id) { m_parkStore.removeAt(i); saveParked(); break; }
        QVariantList items;
        for (const auto &e : m_parkStore)
            items.append(QVariantMap{{"id", e.id}, {"from", e.from}, {"to", e.to},
                                     {"subject", e.subject}, {"body", e.body}, {"ts", (qlonglong)e.ts}});
        emitEvent("park-held", {{"items", items}});   // reply with the updated list
    }
    else if (type == "key-request") {        // manually (re)fetch a station's key
        const QString call = cmd.value("call").toString().trimmed().toUpper();
        if (!call.isEmpty()) { m_keyRequested.remove(baseOf(call)); requestKey(call); }
    }
    else if (type == "key-request-all") {    // net-wide: everyone, send me your key
        rawSend(KEYS_ADDR, KEYQ_PREFIX);
        emitEvent("key-requested", {{"to", QStringLiteral("(everyone)")}});
    }
    else if (type == "key-verify") {         // operator confirmed a key (seen -> verified)
        const QString call = baseOf(cmd.value("call").toString());
        if (m_ks && !call.isEmpty()) {
            m_ks->setVerified(call.toStdString(), true);
            emitEvent("key-verified", {{"call", call}});
        }
    }
    else if (type == "key-accept") {         // operator accepted a changed key
        const QString call = baseOf(cmd.value("call").toString());
        const QString pub = cmd.value("newkey").toString();
        if (m_ks && !call.isEmpty() && !pub.isEmpty()) {
            m_ks->replacePublicKey(call.toStdString(), pub.toStdString());
            emitEvent("key-learned", {{"from", call},
                      {"fingerprint", QString::fromStdString(mesh25::fingerprint(pub.toStdString()))}});
        }
    }
    else if (type == "key-forget") {         // drop a station's key from the store
        const QString call = baseOf(cmd.value("call").toString());
        if (m_ks && !call.isEmpty()) { m_ks->removeKey(call.toStdString()); emitKeyList(); }
    }
    else if (type == "keys-list") {          // for the Keys window
        emitKeyList();
    }
    else if (type == "key-generate") {       // (re)create our own signing identity
        if (m_ks && !m_call.isEmpty() && m_call != "N0CALL") {
            m_ks->removeKey(m_call.toStdString());        // drop any old identity (re-key)
            m_ks->generateIdentity(m_call.toStdString()); // fresh keypair
            m_signDefault = true;
            emitEvent("key-generated", {{"call", m_call},
                      {"fingerprint", QString::fromStdString(mesh25::fingerprint(m_ks->myPublicKey()))}});
            emitKeyList();
        } else {
            emitEvent("error", {{"error", "key-generate: set a valid callsign first (Operator profile)"}});
        }
    }
    else if (type == "identity-export") {    // write the whole keystore to a file (to clone)
        const QString path = cmd.value("path").toString();
        const bool okE = m_ks && !path.isEmpty() && m_ks->saveToFile(path.toStdString());
        emitEvent("identity-exported", {{"path", path}, {"ok", okE}});
    }
    else if (type == "identity-import") {    // adopt a keystore file as our identity
        const QString path = cmd.value("path").toString();
        const bool okI = m_ks && !path.isEmpty() && m_ks->importFrom(path.toStdString());
        if (okI) m_signDefault = m_ks->hasPrivateKey(m_call.toStdString());
        emitEvent("identity-imported", {{"path", path}, {"ok", okI},
                  {"fingerprint", okI ? QString::fromStdString(mesh25::fingerprint(m_ks->myPublicKey())) : QString()}});
        if (okI) emitKeyList();
    }
    else {
        emitEvent("error", {{"error", "unknown command type: " + type}});
    }
}

// ---- beacons ---------------------------------------------------------------
quint32 MeshEngine::beaconPhase() const
{
    quint32 h = 0;
    for (QChar c : m_addr) h = (h * 31u + c.unicode());
    return h;
}
int MeshEngine::beaconIntervalMs()
{
    const qint64 n = now();
    int cnt = 0;
    for (auto v : m_heard) if (n - v <= (qint64)HEARD_WINDOW_S * 1000) ++cnt;
    double base = std::max(1, m_beaconBaseMin) * 60000.0;
    double ms = base * std::max(1.0, cnt / (double)BEACON_TARGET_DENSITY);
    ms = std::min(std::max(ms, 5 * 60000.0), 60 * 60000.0);
    return (int)(ms * (0.9 + 0.2 * QRandomGenerator::global()->generateDouble()));
}
int MeshEngine::beaconSlotDelayMs() const
{
    const qint64 cycleMs = (qint64)std::max(5, m_beaconBaseMin) * 60000;
    const int numSlots = std::max(1, (int)(cycleMs / SLOT_WIDTH_MS));
    const qint64 slotOffset = (qint64)(beaconPhase() % numSlots) * SLOT_WIDTH_MS;
    const qint64 n = now();
    qint64 t = (n / cycleMs) * cycleMs + slotOffset;
    if (t <= n + 500) t += cycleMs;
    return (int)(t - n);
}
void MeshEngine::learnGrid(const QString &call, const QString &grid, bool firstHand)
{
    const QString c = call.trimmed().toUpper();
    const QString g = grid.trimmed();
    if (c.isEmpty() || g.isEmpty() || c == m_addr) return;
    KnownGrid &kg = m_gridTable[c];
    if (kg.firstHand && !firstHand) { return; }      // what we heard ourselves wins
    if (kg.grid == g) { kg.ts = now(); kg.firstHand = kg.firstHand || firstHand; return; }
    kg.grid = g; kg.ts = now(); kg.firstHand = firstHand;
    emitEvent("grid", {{"call", c}, {"grid", g}, {"firstHand", firstHand}});
}

void MeshEngine::sendBeacon()
{
    const qint64 n = now();
    QList<QPair<qint64, QString>> hs;
    for (auto it = m_heard.constBegin(); it != m_heard.constEnd(); ++it)
        if (it.key() != m_addr && (n - it.value()) <= (qint64)HEARD_WINDOW_S * 1000)
            hs.append({ it.value(), it.key() });
    std::sort(hs.begin(), hs.end(), [](const auto &a, const auto &b){ return a.first > b.first; });
    QStringList neigh;
    for (int i = 0; i < hs.size() && i < 8; ++i) neigh << hs[i].second;

    QString comment = m_beaconText.isEmpty() ? "QRV" : m_beaconText;
    comment.replace(QRegularExpression("[\\x00-\\x08\\x0e-\\x1f]"), " ");
    QString grid = m_beaconGrid; grid.remove(QRegularExpression("[\\x00-\\x1f,]"));
    // Field 3: the grid we know for each listed neighbour, same order, empty
    // when unknown. Old clients read fields 0-2 by index and ignore it; new
    // clients place a station they only reach through us at its true spot.
    QStringList ngrids;
    bool anyGrid = false;
    for (const QString &nb : neigh) {
        QString g = m_gridTable.value(nb.toUpper()).grid;
        g.remove(QRegularExpression("[\\x00-\\x1f,:]"));
        anyGrid = anyGrid || !g.isEmpty();
        ngrids << g;
    }
    // Field 4: gossip — "CALL:GRID" for stations NOT listed above, so a
    // position crosses any number of hops, beacon by beacon. At most 6 per
    // beacon (round-robin through the table), recent entries only: a station
    // that moves refreshes the net through its own beacons, stale gossip dies.
    QStringList gossip;
    {
        QStringList cands;
        const qint64 maxAgeMs = 6LL * 3600 * 1000;
        for (auto it = m_gridTable.constBegin(); it != m_gridTable.constEnd(); ++it)
            if (!neigh.contains(it.key()) && !it.value().grid.isEmpty()
                && (n - it.value().ts) <= maxAgeMs)
                cands << it.key();
        std::sort(cands.begin(), cands.end());
        for (int i = 0; i < cands.size() && gossip.size() < 6; ++i) {
            const QString &c = cands.at((m_gossipCursor + i) % cands.size());
            QString g = m_gridTable.value(c).grid;
            g.remove(QRegularExpression("[\\x00-\\x1f,:]"));
            if (!g.isEmpty()) gossip << c + ":" + g;
        }
        if (!cands.isEmpty()) m_gossipCursor = (m_gossipCursor + gossip.size()) % cands.size();
    }
    // Field 5: our precise position "lat;lon" (GPS or profile) when we have
    // one — old clients read the fields they know and ignore the rest.
    // Trailing empty fields are trimmed so the wire stays as short as before.
    QString myPos = m_beaconPos;
    myPos.remove(QRegularExpression("[^0-9.;-]"));
    QStringList fields{grid, comment, neigh.join(","),
                       anyGrid ? ngrids.join(",") : QString(),
                       gossip.join(","), myPos};
    while (!fields.isEmpty() && fields.last().isEmpty()) fields.removeLast();
    sendPaced(BEACON_ADDR, BCN_PREFIX + fields.join(SEP), false);
    m_lastBeaconTs = n;
    m_lastBeaconNeigh = QSet<QString>(neigh.begin(), neigh.end());
    emitEvent("beacon-sent", {{"text", comment}, {"grid", grid}, {"neighbors", neigh}});
    announceOwnObject();   // one own SAR object per beacon cycle (late joiners)
}
void MeshEngine::nudgeBeacon(const QString &call)
{
    // At most one early beacon every 2 min, after a random pause; within 2 min
    // of our last beacon the early one is postponed to the end of those 2 min,
    // never dropped (else the station waits a whole interval).
    if (!m_beaconEnabled || !m_beaconTimer || m_lastBeaconNeigh.contains(call.toUpper()))
        return;
    m_lastBeaconNeigh.insert(call.toUpper());          // once per new station
    const qint64 holdoff = std::max<qint64>(0, m_lastBeaconTs + 120000 - now());
    const int delay = (int)holdoff + 5000 + (int)QRandomGenerator::global()->bounded(15000);
    const int left = m_beaconTimer->remainingTime();
    if (left < 0 || left > delay + 5000)               // only ever brings the beacon forward
        scheduleBeacon(delay);
}
void MeshEngine::scheduleBeacon(int delayMs)
{
    if (!m_beaconTimer) {
        m_beaconTimer = new QTimer(this);
        m_beaconTimer->setSingleShot(true);
        connect(m_beaconTimer, &QTimer::timeout, this, [this]{
            if (!m_beaconEnabled) return;
            sendBeacon();
            scheduleBeacon(m_beaconGpsTime ? beaconSlotDelayMs() : beaconIntervalMs());
        });
    }
    m_beaconTimer->start(delayMs);
}
void MeshEngine::startBeaconIfQueued() { /* beacons are (re)armed by the GUI via command() */ }

// ---- cluster (PLAN-cluster.md): two rigs, two bands, ONE station ------------
// The bridge reuses the relay machinery: frames cross byte-identical (the
// signature stays valid, the author stays inside the signed text) and go on
// air through the same paced path as a room relay — the TX budget and the
// stand-down rules apply to the bridge like to any relay.

bool MeshEngine::clusterBridgeable(const QString &message)
{
    // Pass 1: chat (rooms + DMs), DM ACKs, resend requests, sign-offs.
    // Beacons NEVER cross as frames — the roster merge carries the other
    // band's stations. Mesh envelopes, mail and keys wait for pass 2b: their
    // own relay rules (TTL, forward timers) deserve bench observation first.
    return message.startsWith(CHAT_PREFIX) || message.startsWith(DACK_PREFIX)
        || message.startsWith(RREQ_PREFIX) || message.startsWith(QRT_PREFIX);
}

bool MeshEngine::clusterSeenRecently(const QByteArray &info, bool stamp)
{
    const QByteArray h = QCryptographicHash::hash(info, QCryptographicHash::Sha1);
    const qint64 n = now();
    for (auto it = m_clusterSeen.begin(); it != m_clusterSeen.end(); )
        if (n - it.value() > CLUSTER_SEEN_MS) it = m_clusterSeen.erase(it); else ++it;
    const bool seen = m_clusterSeen.contains(h);
    // A muted duplicate must NOT refresh the stamp: refreshed stamps slide,
    // and under 25 s DM retries a sliding stamp never expires — the line was
    // censored forever while the sender kept trying. Stamp only what passes.
    if (stamp && !seen) m_clusterSeen.insert(h, n);
    return seen;
}

void MeshEngine::clusterShare(const QString &source, const QString &dest,
                              const QString &message, const QByteArray &info)
{
    if (!m_clusterOn || !clusterBridgeable(message)) return;
    // Our own bridge TX coming back off someone's relay, or bytes the peer
    // just gave us: already carried, stays on this side.
    if (clusterSeenRecently(info, false)) return;
    // Our own DM ACK for a station on THIS band: the other band gains nothing.
    if (message.startsWith(DACK_PREFIX)) {
        const QString to = message.mid(DACK_PREFIX.size()).split(SEP).value(0).toUpper();
        if (!to.isEmpty() && m_heard.contains(to) && !m_clusterHeard.contains(to)
            && !isMeAddr(to))
            return;
    }
    emitEvent("cluster-heard", {{"src", source}, {"dest", dest}, {"info", info}});
}

void MeshEngine::clusterRx(const QVariantMap &d)
{
    if (!m_clusterOn) return;
    const QString src  = d.value("src").toString().toUpper();
    const QString dest = d.value("dest").toString().toUpper();
    // Over the GUI/JSON path the frame travels as base64 TEXT — and QVariant
    // happily turns a string into its utf-8 bytes, so the type must be
    // checked, not the emptiness (that mistake ate every bridged frame once).
    const QVariant iv = d.value("info");
    const QByteArray info = (iv.typeId() == QMetaType::QByteArray)
                                ? iv.toByteArray()
                                : QByteArray::fromBase64(iv.toString().toLatin1());
    if (src.isEmpty() || dest.isEmpty() || info.isEmpty()) return;
    if (clusterSeenRecently(info, true)) return;    // this band already carried it

    QString message;
    QString verification = "NotSigned";
    try {
        auto pkt = mesh25::Packet::disassemble(
            std::vector<uint8_t>(info.begin(), info.end()));
        message = QString::fromStdString(pkt.message);
        QString signer = src;
        ChatHdr hdr;
        if (message.startsWith(CHAT_PREFIX) && parseChat(message, hdr)) signer = hdr.origin;
        if (!pkt.signature.empty()) {
            const QString srcBase = baseOf(signer);
            const auto ver = m_ks ? m_ks->verify(srcBase.toStdString(), pkt.message, pkt.signature)
                                  : Keystore::Verification::KeyNotFound;
            verification = verName(ver);
            if (ver == Keystore::Verification::Valid && m_ks && !m_ks->isVerified(srcBase.toStdString()))
                verification = "Seen";
        }
    } catch (...) { return; }
    if (!clusterBridgeable(message)) return;

    // BRIDGE MODE: learn and hold, never auto-answer — the instance that heard
    // the frame off-air owns the ACKs and the recovery requests.
    if (src != m_addr) {
        m_heard.insert(src, now());
        if (!m_clusterHeard.contains(src)) { m_clusterHeard.insert(src); scheduleClusterRoster(); }
    }
    QString txDest = dest;
    bool suppressTx = isMeAddr(dest);        // addressed to the station: it has it
    QString heardKey;

    if (message.startsWith(CHAT_PREFIX)) {
        bool first = true;
        for (const QString &line : message.split(LINE_SEP)) {
            ChatHdr h;
            if (!parseChat(line, h)) continue;
            if (first) {
                first = false;
                heardKey = h.origin + '|' + h.room + '|' + h.day + '|' + QString::number(h.seq);
                // A DM handed to the station as RELAY: pass it on over here —
                // the target may live on this band (mirror of processMessage).
                if (isMeAddr(dest) && !isMeAddr(h.room) && h.origin != m_addr) {
                    txDest = h.room;
                    suppressTx = false;
                }
            }
            holdFrame(h.origin + '|' + h.room + '|' + h.day + '|' + QString::number(h.seq), info);
            if (h.origin == m_addr) {
                // Our own line, typed on the other instance: keep this side's
                // counter past it so the one station never reuses a number...
                if (h.day == m_seqDay && m_seq.value(h.room.toUpper()) < h.seq) {
                    m_seq.insert(h.room.toUpper(), h.seq);
                    saveSeq();
                }
                // ...and SHOW it here: one station, one conversation — what
                // the operator types on either window appears on both. No qid
                // (nothing queued here) and no ack flag (the typing side owns
                // the DM delivery), so the GUI just renders the line as ours.
                const bool dmLine = !(h.room.toUpper() == "CQ"
                                      || m_joined.contains(h.room.toUpper()));
                emitEvent("tx", {{"to", h.room}, {"channel", h.room},
                          {"kind", dmLine ? "dm" : "room"}, {"message", h.text},
                          {"seq", h.seq}, {"day", h.day}, {"via", QString()},
                          {"ack", false}, {"bridge", true}});
                continue;
            }
            const bool dm = isMeAddr(h.room);
            Stream &s = m_streams[h.origin + '|' + h.room + '|' + h.day];
            // "late" exactly as handleChat decides it, computed BEFORE the
            // baseline/highest move: a bridged line that fills a hole (or
            // arrives below our baseline) must slot into its numbered place,
            // not land at the bottom — a recovered #5 after a restart is late,
            // not new. (The bug that put recovered lines out of order.)
            bool late = false;
            if (s.baseline == 0) {
                s.origin = h.origin; s.room = h.room; s.day = h.day;
                s.kind = dm ? "dm" : "room";
                s.channel = dm ? baseOf(h.origin) : h.room;
                s.baseline = s.highest = h.seq;
            } else if (s.got.contains(h.seq)) {
                continue;                        // this side already has it
            } else if (h.seq < s.baseline) {
                late = true;                     // from before we first listened
            } else if (h.seq <= s.highest) {
                late = true;                     // fills a hole between numbers we have
            }
            if (h.seq > s.highest) s.highest = h.seq;
            if (h.seq < s.baseline) s.baseline = h.seq;
            s.got.insert(h.seq);
            s.missing.remove(h.seq);
            s.since.remove(h.seq);
            if (dm || m_joined.contains(h.room))
                emitEvent("rx", {{"from", h.origin}, {"to", dest}, {"channel", s.channel},
                          {"kind", s.kind}, {"message", h.text}, {"verification", verification},
                          {"seq", h.seq}, {"day", h.day}, {"late", late},
                          {"via", src == h.origin ? QString() : src}, {"sent", h.sentMs},
                          {"bridge", true}});
        }
        scheduleStreamSave();
    }
    else if (message.startsWith(DACK_PREFIX)) {
        const QStringList p = message.mid(DACK_PREFIX.size()).split(SEP);
        const QString to = p.value(0).toUpper(), acker = p.value(1).toUpper(), day = p.value(2);
        if (isMeAddr(to)) {                      // an ACK for lines typed on this instance
            for (const QString &nn : p.value(3).split(',', Qt::SkipEmptyParts)) {
                const QString key = acker + '|' + day + '|' + nn;
                if (m_dmPend.contains(key)) {
                    DmPend dp = m_dmPend.take(key);
                    if (dp.timer) { dp.timer->stop(); dp.timer->deleteLater(); }
                    if (dp.hopTimer) { dp.hopTimer->stop(); dp.hopTimer->deleteLater(); }
                    emitEvent("dm-acked", {{"channel", acker}, {"day", day}, {"seq", nn.toInt()},
                              {"tries", dp.tries + 1}, {"via", src}, {"bridge", true}});
                } else if (m_dmGaveUp.remove(key)) {   // a LATE ACK crossing the bridge
                    emitEvent("dm-acked", {{"channel", acker}, {"day", day}, {"seq", nn.toInt()},
                              {"via", src}, {"late", true}, {"bridge", true}});
                }
            }
            suppressTx = true;
        } else if (isMeAddr(dest) && !to.isEmpty()) {
            txDest = to;                         // the station is the named relay: forward here
            suppressTx = false;
        }
    }
    else if (message.startsWith(QRT_PREFIX)) {
        handleQrt(src, message.mid(QRT_PREFIX.size()));
    }
    // A resend request addressed to the station stays local: the off-air side
    // answers from its held copies (so does this side, for ITS band's askers).
    else if (message.startsWith(RREQ_PREFIX) && isMeAddr(dest)) {
        suppressTx = true;
    }

    if (suppressTx) return;
    PacedState *st = new PacedState{ txDest, QString(), false, now() + MAX_DEFER_MS, info };
    st->heardKey = heardKey;                 // a copy heard on this band first stands us down
    st->askedAt = now();
    emitEvent("cluster-bridged", {{"src", src}, {"dest", txDest}, {"bytes", info.size()}});
    pacedAttempt(st);
}

void MeshEngine::clusterRosterRx(const QVariantMap &d)
{
    if (!m_clusterOn) return;
    const qint64 n = now();
    QVariantList forGui;
    for (const QVariant &v : d.value("stations").toList()) {
        const QVariantMap m = v.toMap();
        const QString call = m.value("call").toString().toUpper();
        if (call.isEmpty() || call == m_addr) continue;
        const qint64 ts = n - qMin<qint64>(m.value("age").toLongLong(), HEARD_WINDOW_S) * 1000;
        const bool fresh = !m_heard.contains(call);  // first time we learn this station at all
        if (ts > m_heard.value(call, 0)) {
            m_heard.insert(call, ts);            // the station hears it (other antenna)
            m_clusterHeard.insert(call);         // ...but it never crosses back out
        }
        // New to us from the peer: bring our beacon forward so THIS band's
        // stations see the other band's station in seconds, not a beacon
        // interval later (the two-interval stack that made it "take forever").
        if (fresh) nudgeBeacon(call);
        const QString grid = m.value("grid").toString();
        if (!grid.isEmpty()) learnGrid(call, grid, false);   // map + gossip, existing path
        forGui << QVariantMap{{"call", call}, {"grid", grid}, {"age", m.value("age")}};
    }
    if (!forGui.isEmpty())
        emitEvent("cluster-roster", {{"stations", forGui}});
}

void MeshEngine::scheduleClusterRoster()
{
    if (!m_clusterOn) return;
    if (!m_clusterRosterTimer) {
        m_clusterRosterTimer = new QTimer(this);
        m_clusterRosterTimer->setSingleShot(true);
        connect(m_clusterRosterTimer, &QTimer::timeout, this, [this]{ clusterRosterOut(); });
    }
    if (!m_clusterRosterTimer->isActive()) m_clusterRosterTimer->start(2000);
}

void MeshEngine::clusterRosterOut()
{
    if (!m_clusterOn) return;
    const qint64 n = now();
    QVariantList sts;
    for (auto it = m_heard.constBegin(); it != m_heard.constEnd(); ++it) {
        // Only stations THIS band hears cross — peer-fed entries never bounce
        // back (that ping-pong would keep ghosts fresh forever).
        if (it.key() == m_addr || m_clusterHeard.contains(it.key())) continue;
        if (n - it.value() > (qint64)HEARD_WINDOW_S * 1000) continue;
        sts << QVariantMap{{"call", it.key()},
                           {"grid", m_gridTable.value(baseOf(it.key())).grid},
                           {"age", (qlonglong)((n - it.value()) / 1000)}};
    }
    emitEvent("cluster-roster-out", {{"stations", sts}});
}

// ---- parking persistence ---------------------------------------------------
static QString parkFilePath(const QString &call)
{
    const QString dir = mesh25::dataDir();
    return dir + "/parked-" + call + ".txt";
}
void MeshEngine::loadParked()
{
    m_parkStore.clear();
    QFile f(parkFilePath(m_addr));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine());
        const QStringList p = line.split(SEP);
        if (p.size() >= 6)
            m_parkStore.append({ p[0], p[1], p[2], p[3],
                                 p.mid(5).join(SEP).trimmed(), p[4].toLongLong() });
    }
}
void MeshEngine::saveParked() const
{
    QDir().mkpath(QFileInfo(parkFilePath(m_addr)).absolutePath());
    QFile f(parkFilePath(m_addr));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
    for (const auto &e : m_parkStore) {
        const QString line = QStringList{ e.id, e.from, e.to, e.subject,
                                          QString::number(e.ts), e.body }.join(SEP);
        f.write(line.toUtf8()); f.write("\n");
    }
}
QStringList MeshEngine::parkRecipients() const
{
    QStringList who;
    for (const auto &e : m_parkStore) if (!who.contains(e.to)) who << e.to;
    return who;
}
void MeshEngine::announceParked()
{
    if (!m_parkingEnabled) return;
    const QStringList who = parkRecipients();
    if (who.isEmpty()) return;
    sendPaced(MAILBOX_ADDR, PAVL_PREFIX + who.join(","), false);
    emitEvent("park-announced", {{"recipients", who}});
}
void MeshEngine::scheduleParkAnnounce()
{
    if (!m_parkAnnounceTimer) {
        m_parkAnnounceTimer = new QTimer(this);
        connect(m_parkAnnounceTimer, &QTimer::timeout, this, [this]{ announceParked(); });
    }
    m_parkAnnounceTimer->stop();
    if (m_parkingEnabled) m_parkAnnounceTimer->start((int)PARK_ANNOUNCE_MS);
}

// ---- SAR objects -------------------------------------------------------------
// Operator-placed evidence markers (the LiaisonSAR catalog): placed once on the
// map, broadcast to OBJ, stored by every station that hears them, re-announced
// by their FINDER one per beacon cycle, passed on once by a station in relay
// position, and deleted net-wide with a tombstone.
static QString objFilePath()
{
    return mesh25::dataDir() + "/objects.txt";
}
void MeshEngine::loadObjects()
{
    m_objects.clear();
    m_objTombs.clear();
    QFile f(objFilePath());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    const qint64 tombCut = now() - OBJ_TOMB_KEEP_MS;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.startsWith('!')) {                  // tombstone: !id<SEP>ts
            const QString id = line.mid(1).section(SEP, 0, 0);
            const qint64 ts  = line.mid(1).section(SEP, 1, 1).toLongLong();
            if (!id.isEmpty() && ts >= tombCut) m_objTombs.insert(id, ts);
            continue;
        }
        const bool mine = line.startsWith('*');      // '*' = placed at this station
        const QStringList p = (mine ? line.mid(1) : line).split(SEP);
        if (p.size() < 7) continue;
        SarObj o;
        o.id = p[0];              o.ts  = p[1].toLongLong();
        o.lat = p[2].toDouble();  o.lon = p[3].toDouble();
        o.category = p[4];        o.type = p[5];     o.foundBy = p[6];
        o.notes = p.mid(7).join(SEP);
        o.mine = mine;
        if (!o.id.isEmpty()) m_objects.insert(o.id, o);
    }
}
void MeshEngine::saveObjects() const
{
    QDir().mkpath(QFileInfo(objFilePath()).absolutePath());
    QFile f(objFilePath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
    for (const SarObj &o : m_objects) {
        const QString line = QStringList{ o.id, QString::number(o.ts),
            QString::number(o.lat, 'f', 5), QString::number(o.lon, 'f', 5),
            o.category, o.type, o.foundBy, o.notes }.join(SEP);
        if (o.mine) f.write("*");                    // '*' = ours to re-announce
        f.write(line.toUtf8());
        f.write("\n");
    }
    for (auto it = m_objTombs.cbegin(); it != m_objTombs.cend(); ++it)
        f.write((QString('!') + it.key() + SEP + QString::number(it.value()) + '\n').toUtf8());
}
void MeshEngine::emitObjects()
{
    QList<SarObj> objs = m_objects.values();
    std::sort(objs.begin(), objs.end(),
              [](const SarObj &a, const SarObj &b){ return a.ts < b.ts; });
    QVariantList l;
    for (const SarObj &o : objs)
        l << QVariantMap{ {"id", o.id}, {"category", o.category}, {"type", o.type},
                          {"lat", o.lat}, {"lon", o.lon}, {"foundBy", o.foundBy},
                          {"notes", o.notes}, {"ts", o.ts} };
    emitEvent("objects", {{"list", l}});
}
void MeshEngine::txObject(const SarObj &o)
{
    const QString pos = QString::number(o.lat, 'f', 5) + ';'
                      + QString::number(o.lon, 'f', 5);
    sendPaced(OBJ_ADDR, OBJ_PREFIX + QStringList{ o.id, QString::number(o.ts), pos,
              o.category, o.type, o.foundBy, o.notes }.join(SEP), false);
}
// A station that hears us but not the object's reporter gets the EXACT signed
// frame passed on once — same stand-down as a room relay: a copy heard while
// we wait means someone else already did it.
void MeshEngine::planObjRelay(const QString &key, const QString &fromStr, const QByteArray &info)
{
    if (m_objRelay.contains(key) || !needsRoomRelay(fromStr)) return;
    m_objRelay.insert(key, true);
    int ranked = 0;
    const int rank = relayRank(fromStr, &ranked);
    const int jitter = rank >= 0
        ? 1500 + rank * 2000 + (int)QRandomGenerator::global()->bounded(600)
        : 1500 + ranked * 2000 + (int)QRandomGenerator::global()->bounded(3500);
    QTimer::singleShot(jitter, this, [this, key, info]{
        const bool standDown = !m_objRelay.value(key, false);
        m_objRelay.remove(key);
        if (standDown) return;
        pacedAttempt(new PacedState{ OBJ_ADDR, QString(), false, now() + MAX_DEFER_MS, info });
    });
}
void MeshEngine::handleObject(const QString &fromStr, const QString &message, const QByteArray &info)
{
    if (message.startsWith(OBJD_PREFIX)) {           // a delete: tombstone + relay once
        const QString id = message.mid(OBJD_PREFIX.size()).section(SEP, 0, 0);
        if (id.isEmpty()) return;
        if (m_objTombs.contains(id)) {               // already dead: a relayed copy
            if (m_objRelay.contains("d:" + id)) m_objRelay["d:" + id] = false;
            return;
        }
        m_objTombs.insert(id, now());
        const bool had = m_objects.remove(id) > 0;
        saveObjects();
        if (had) {
            emitObjects();
            emitEvent("object-deleted", {{"id", id}, {"by", fromStr}});
        }
        planObjRelay("d:" + id, fromStr, info);
        return;
    }
    if (!message.startsWith(OBJ_PREFIX)) return;
    const QStringList p = message.mid(OBJ_PREFIX.size()).split(SEP);
    if (p.size() < 6) return;
    SarObj o;
    o.id = p.value(0);
    o.ts = p.value(1).toLongLong();
    const QString pos = p.value(2);
    o.lat = pos.section(';', 0, 0).toDouble();
    o.lon = pos.section(';', 1, 1).toDouble();
    o.category = p.value(3);
    o.type     = p.value(4);
    o.foundBy  = p.value(5);
    o.notes    = p.mid(6).join(SEP);
    if (o.id.isEmpty() || o.type.isEmpty() || (o.lat == 0.0 && o.lon == 0.0)) return;
    if (m_objTombs.contains(o.id)) {                 // deleted: never comes back
        if (m_objRelay.contains(o.id)) m_objRelay[o.id] = false;
        return;
    }
    if (m_objects.contains(o.id)) {                  // known: a re-announce or a relay copy
        if (m_objRelay.contains(o.id)) m_objRelay[o.id] = false;
        return;
    }
    m_objects.insert(o.id, o);
    saveObjects();
    emitObjects();
    emitEvent("object-heard", {{"id", o.id}, {"category", o.category}, {"type", o.type},
              {"lat", o.lat}, {"lon", o.lon}, {"foundBy", o.foundBy},
              {"notes", o.notes}, {"ts", o.ts}, {"heardFrom", fromStr}});
    planObjRelay(o.id, fromStr, info);
}
// One of OUR OWN objects re-broadcast per beacon cycle: a station that joined
// the net after the object was placed still learns it, at beacon pace.
void MeshEngine::announceOwnObject()
{
    QList<SarObj> own;
    for (const SarObj &o : m_objects)
        if (o.mine && now() - o.ts > OBJ_FRESH_MS) own << o;
    if (own.isEmpty()) return;
    std::sort(own.begin(), own.end(),
              [](const SarObj &a, const SarObj &b){ return a.id < b.id; });
    txObject(own.at(m_objAnnCursor++ % own.size()));
}

// ---- numbered chat, gap recovery, QRT ---------------------------------------
//
// Each station numbers its own messages per room (and per DM conversation):
// CQ-1, CQ-2... The counter survives restarts and goes back to 1 at 00:00 UTC
// by the sender's clock. A receiver starts at the first number it hears from
// a station; a hole after that is requested, and anyone holding the original
// frame (signature intact) may resend it.
static int rnd(int lo, int hi) { return lo + (int)QRandomGenerator::global()->bounded(hi - lo + 1); }

// The counters of a station (its address) are ONE file for every copy of
// Mesh25 on this computer: the two halves of a cluster are one station, and
// must never give the same number twice. (Each copy had its own file: the
// half started later began again at 1.)
static QString seqFilePath(const QString &call)
{
    return mesh25::seqDir() + "/seq-" + call + ".txt";
}
static QString oldSeqFilePath(const QString &call)
{
    return mesh25::dataDir() + "/seq-" + call + ".txt";
}
// Read one counter file: today's numbers only (an earlier UTC day = start at 1).
static void readSeqFile(const QString &path, const QString &today, QMap<QString, int> &into)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    if (QString::fromUtf8(f.readLine()).trimmed() != today) return;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        const int eq = line.lastIndexOf('=');
        if (eq <= 0) continue;
        const int n = line.mid(eq + 1).toInt();
        if (n > into.value(line.left(eq), 0)) into.insert(line.left(eq), n);
    }
}

bool MeshEngine::parseChat(const QString &msg, ChatHdr &h)
{
    if (!msg.startsWith(CHAT_PREFIX)) return false;
    const QString body = msg.mid(CHAT_PREFIX.size());
    int pos[4];
    int from = 0;
    for (int i = 0; i < 4; ++i) {
        pos[i] = body.indexOf('|', from);
        if (pos[i] < 0) return false;
        from = pos[i] + 1;
    }
    bool ok = false;
    h.origin = body.left(pos[0]).trimmed().toUpper();
    h.room   = body.mid(pos[0] + 1, pos[1] - pos[0] - 1).trimmed().toUpper();
    const QString when = body.mid(pos[1] + 1, pos[2] - pos[1] - 1);   // MMDD or MMDDhhmmss
    h.day    = when.left(4);
    h.seq    = body.mid(pos[2] + 1, pos[3] - pos[2] - 1).toInt(&ok);
    h.text   = body.mid(pos[3] + 1);
    h.sentMs = 0;
    if (when.size() == 10) {
        const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
        QDateTime t(QDate(nowUtc.date().year(), when.mid(0, 2).toInt(), when.mid(2, 2).toInt()),
                    QTime(when.mid(4, 2).toInt(), when.mid(6, 2).toInt(), when.mid(8, 2).toInt()),
                    QTimeZone::UTC);
        if (t.isValid() && t > nowUtc.addDays(1)) t = t.addYears(-1);   // sent last Dec 31
        if (t.isValid()) h.sentMs = t.toMSecsSinceEpoch();
    }
    return ok && h.seq > 0 && !h.origin.isEmpty() && !h.room.isEmpty()
              && (when.size() == 4 || when.size() == 10);
}

QString MeshEngine::todayUtc() { return QDateTime::currentDateTimeUtc().toString("MMdd"); }

int MeshEngine::nextSeq(const QString &room)
{
    const QString day = todayUtc();
    if (day != m_seqDay) { m_seqDay = day; m_seq.clear(); }   // 00:00 UTC: back to 1
    // Under the lock: what another copy of this station numbered meanwhile is
    // read first, then the next number is taken and written.
    QDir().mkpath(mesh25::seqDir());
    QLockFile lock(seqFilePath(m_addr) + ".lock");
    lock.setStaleLockTime(10000);
    const bool locked = lock.tryLock(2000);
    {
        QMap<QString, int> disk;
        readSeqFile(seqFilePath(m_addr), m_seqDay, disk);
        for (auto it = disk.cbegin(); it != disk.cend(); ++it)
            if (it.value() > m_seq.value(it.key(), 0)) m_seq.insert(it.key(), it.value());
    }
    const int n = m_seq.value(room, 0) + 1;
    m_seq.insert(room, n);
    saveSeq();
    if (locked) lock.unlock();
    return n;
}

void MeshEngine::loadSeq()
{
    m_seq.clear();
    m_seqDay = todayUtc();
    // The station's shared file, and the file this copy kept on its own
    // before: the highest number of each room wins.
    QMap<QString, int> got;
    readSeqFile(seqFilePath(m_addr), m_seqDay, got);
    readSeqFile(oldSeqFilePath(m_addr), m_seqDay, got);
    for (auto it = got.cbegin(); it != got.cend(); ++it) m_seq.insert(it.key(), it.value());
}

void MeshEngine::saveSeq() const
{
    QDir().mkpath(QFileInfo(seqFilePath(m_addr)).absolutePath());
    QFile f(seqFilePath(m_addr));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
    f.write((m_seqDay + "\n").toUtf8());
    for (auto it = m_seq.cbegin(); it != m_seq.cend(); ++it)
        f.write(QString("%1=%2\n").arg(it.key()).arg(it.value()).toUtf8());
}

// ---- receive-stream persistence (the battery-change memory) ------------------
// What this station HEARD, per author/room/UTC-day: baseline, highest and the
// numbers it has. Reloaded on start, so a hole that spans a restart is still a
// hole — detected, asked for, and filled from whoever holds the frames (on a
// cluster band, the cluster itself). Yesterday's state dies with the day.
static QString streamsFilePath(const QString &call)
{
    const QString dir = mesh25::dataDir();
    return dir + "/streams-" + call + ".txt";
}

// Engine state-schema version. Bump it when a persisted format changes in a way
// that must NOT carry across an upgrade. v2 (2026-12-06): chat dedup became
// content-addressed — streams-*.txt entries gained ":fingerprint", and the old
// fingerprint-less entries are purged on first run so reset-detection starts
// from a clean slate on every station, in any rollout order. The counter file
// (seq-*) is deliberately NOT purged: it is live state the fix relies on, not
// legacy — wiping it mid-rollout would re-create the very bug we fixed.
static const int STATE_VERSION = 2;
static QString stateVerFilePath()
{
    return mesh25::dataDir() + "/statever.txt";
}

void MeshEngine::purgeLegacyState()
{
    int have = 0;
    QFile vf(stateVerFilePath());
    if (vf.open(QIODevice::ReadOnly | QIODevice::Text)) {
        have = QString::fromUtf8(vf.readAll()).trimmed().toInt();
        vf.close();
    }
    if (have >= STATE_VERSION) return;             // already clean; run once per upgrade
    QFile::remove(streamsFilePath(m_addr));        // drop the legacy dedup file (safe: refilled)
    QDir().mkpath(QFileInfo(stateVerFilePath()).absolutePath());
    if (vf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        vf.write(QByteArray::number(STATE_VERSION));
        vf.close();
    }
}

void MeshEngine::saveStreams() const
{
    QDir().mkpath(QFileInfo(streamsFilePath(m_addr)).absolutePath());
    QFile f(streamsFilePath(m_addr));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
    const QString today = todayUtc();
    for (auto it = m_streams.cbegin(); it != m_streams.cend(); ++it) {
        const Stream &s = it.value();
        if (s.day != today || s.baseline == 0) continue;
        QList<int> got(s.got.cbegin(), s.got.cend());
        std::sort(got.begin(), got.end());
        QStringList nums;                          // each entry "seq" or "seq:fingerprint"
        for (int v : got) {
            const quint32 f = s.fp.value(v, 0);
            nums << (f ? QString::number(v) + ':' + QString::number(f)
                       : QString::number(v));
        }
        f.write((QStringList{ s.origin, s.room, s.day, s.channel, s.kind,
                              QString::number(s.baseline), QString::number(s.highest),
                              nums.join(',') }.join('|') + "\n").toUtf8());
    }
}

void MeshEngine::loadStreams()
{
    QFile f(streamsFilePath(m_addr));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    const QString today = todayUtc();
    int armed = 0;
    while (!f.atEnd()) {
        const QStringList p = QString::fromUtf8(f.readLine()).trimmed().split('|');
        if (p.size() < 8 || p[2] != today) continue;
        const QString skey = p[0] + '|' + p[1] + '|' + p[2];
        Stream &s = m_streams[skey];
        if (s.baseline != 0) continue;             // live state wins over the file
        s.origin = p[0]; s.room = p[1]; s.day = p[2];
        s.channel = p[3]; s.kind = p[4];
        s.baseline = p[5].toInt(); s.highest = p[6].toInt();
        for (const QString &n : p[7].split(',', Qt::SkipEmptyParts)) {
            const int c = n.indexOf(':');         // "seq" (old files) or "seq:fingerprint"
            const int seq = (c < 0 ? n : n.left(c)).toInt();
            s.got.insert(seq);
            if (c >= 0) s.fp.insert(seq, n.mid(c + 1).toUInt());   // fingerprint survives restart
        }
        // The holes come back as holes — including the ones the outage made.
        int holes = 0;
        for (int v = s.baseline + 1; v < s.highest && holes < 50; ++v)
            if (!s.got.contains(v)) {
                s.missing.insert(v, 0);
                s.since.insert(v, now());
                ++holes;
            }
        if (holes)                                  // ask, staggered per stream
            armRequest(skey, scaled(rnd(REQ_RETRY_MIN, REQ_RETRY_MAX)) + (++armed) * 2000);
    }
}

void MeshEngine::scheduleStreamSave()
{
    if (!m_streamSaveTimer) {
        m_streamSaveTimer = new QTimer(this);
        m_streamSaveTimer->setSingleShot(true);
        m_streamSaveTimer->setInterval(3000);
        connect(m_streamSaveTimer, &QTimer::timeout, this, [this]{ saveStreams(); });
    }
    if (!m_streamSaveTimer->isActive()) m_streamSaveTimer->start();
}

// ---- room relay for a hidden station ----------------------------------------

bool MeshEngine::needsRoomRelay(const QString &originIn) const
{
    const QString me = myAddr().toUpper(), origin = originIn.toUpper();
    const qint64 cut = now() - (qint64)HEARD_WINDOW_S * 1000;
    for (auto it = m_beaconHeard.cbegin(); it != m_beaconHeard.cend(); ++it) {
        if (it.key() == origin || it.key() == me || it->ts < cut) continue;
        // it.key() hears us (we are in its beacon) but not the author.
        if (it->calls.contains(me) && !it->calls.contains(origin)) return true;
    }
    return false;
}

int MeshEngine::relayRank(const QString &originIn, int *ranked) const
{
    if (ranked) *ranked = 0;
    const QString me = myAddr().toUpper(), origin = originIn.toUpper();
    double oLat, oLon, mLat, mLon;
    const QString oGrid = m_beaconHeard.value(origin).grid;
    const bool haveO = Geo::gridToLatLon(oGrid, oLat, oLon);
    const bool haveMe = Geo::gridToLatLon(m_beaconGrid, mLat, mLon);
    const qint64 cut = now() - (qint64)HEARD_WINDOW_S * 1000;
    QList<QPair<double, QString>> others;             // stations that also hear origin, by distance
    if (haveO)
        for (auto it = m_beaconHeard.cbegin(); it != m_beaconHeard.cend(); ++it) {
            if (it.key() == me || it.key() == origin || it->ts < cut || !it->calls.contains(origin)) continue;
            double la, lo;
            if (Geo::gridToLatLon(it->grid, la, lo)) others.append({ Geo::distanceKm(oLat, oLon, la, lo), it.key() });
        }
    if (ranked) *ranked = others.size();
    if (!haveO || !haveMe) return -1;
    const double myD = Geo::distanceKm(oLat, oLon, mLat, mLon);
    int rank = 0;
    for (const auto &o : others)                      // ahead of us: farther, or as far with a lower call
        if (o.first > myD + 0.05 || (std::abs(o.first - myD) <= 0.05 && o.second < me)) ++rank;
    return rank;
}

void MeshEngine::planRoomRelay(const QString &mkey, const QString &room, const QByteArray &info,
                               const QString &origin)
{
    if (m_roomRelayAt.contains(mkey)) return;
    // Lines sharing this frame are passed on with it: plan the frame once.
    for (auto it = m_roomRelayAt.cbegin(); it != m_roomRelayAt.cend(); ++it)
        if (m_held.contains(it.key()) && m_held.value(it.key()).info == info) return;
    const qint64 at = now();
    m_roomRelayAt.insert(mkey, at);
    // Farthest from the author first, 2 s apart; unranked stations after them.
    int ranked = 0;
    const int rank = relayRank(origin, &ranked);
    const int jitter = rank >= 0 ? 1500 + rank * 2000 + (int)QRandomGenerator::global()->bounded(600)
                                 : 1500 + ranked * 2000 + (int)QRandomGenerator::global()->bounded(3500);
    emitEvent("room-relay-plan", {{"line", mkey}, {"rank", rank}, {"ranked", ranked}, {"delayMs", jitter},
                                  {"myGrid", m_beaconGrid}, {"originGrid", m_beaconHeard.value(origin.toUpper()).grid}});
    QTimer::singleShot(jitter, this, [this, mkey, room, info, origin]{
        const bool standDown = m_roomRelayAt.value(mkey, 0) < 0;
        m_roomRelayAt.remove(mkey);
        if (standDown) {                                // someone passed it on first
            emitEvent("room-relay-cancelled", {{"line", mkey}});
            return;
        }
        // Still stands down if a copy is heard while it waits for a clear channel.
        PacedState *st = new PacedState{ room, QString(), false, now() + MAX_DEFER_MS, info };
        st->heardKey = mkey;
        st->askedAt = now();
        st->relayOrigin = origin;
        pacedAttempt(st);
    });
}

// ---- DM delivery: ACK + resend ---------------------------------------------

void MeshEngine::armDmTimer(const QString &key)
{
    if (!m_dmPend.contains(key)) return;
    DmPend &p = m_dmPend[key];
    if (!p.timer) {
        p.timer = new QTimer(this);
        p.timer->setSingleShot(true);
        connect(p.timer, &QTimer::timeout, this, [this, key]{ dmTimeout(key); });
    }
    // Longer through a relay; stretched when the channel is busy.
    const int base = DM_ACK_WAIT_MS + (p.via.isEmpty() ? 0 : DM_ACK_RELAY_EXTRA_MS);
    const double load = 1.0 + std::min(2.0, channelLoad() / 20.0);
    p.timer->start((int)(base * load));
}

void MeshEngine::armHopTimer(const QString &key)
{
    if (!m_dmPend.contains(key)) return;
    DmPend &p = m_dmPend[key];
    p.hopSeen = false;
    if (!p.hopTimer) {
        p.hopTimer = new QTimer(this);
        p.hopTimer->setSingleShot(true);
        connect(p.hopTimer, &QTimer::timeout, this, [this, key]{
            // The relay never passed it on: the first hop failed - resend now
            // rather than wait for the end-to-end ACK time.
            if (!m_dmPend.contains(key) || m_dmPend[key].hopSeen) return;
            emitEvent("dm-hop-missed", {{"channel", m_dmPend[key].room}, {"seq", m_dmPend[key].seq},
                                        {"via", m_dmPend[key].via}});
            dmTimeout(key);
        });
    }
    const double load = 1.0 + std::min(2.0, channelLoad() / 20.0);
    p.hopTimer->start((int)(DM_HOP_WAIT_MS * load));
}

void MeshEngine::dmTimeout(const QString &key)
{
    if (!m_dmPend.contains(key)) return;
    DmPend &p = m_dmPend[key];
    const QString mkey = m_addr + '|' + p.room + '|' + p.day + '|' + QString::number(p.seq);
    if (p.tries >= DM_MAX_RETRIES || !m_held.contains(mkey)) {
        DmPend d = m_dmPend.take(key);
        if (d.timer) d.timer->deleteLater();
        if (d.hopTimer) { d.hopTimer->stop(); d.hopTimer->deleteLater(); }
        // Route health: blame the hop that failed. Direct: us -> them. Through
        // a relay heard passing it on: relay -> them; else us -> relay.
        if (d.via.isEmpty())  noteLinkFail(myAddr(), d.room, "DM not delivered");
        else if (d.hopSeen)   noteLinkFail(d.via, d.room, "DM not delivered past the relay");
        else                  noteLinkFail(myAddr(), d.via, "DM not delivered to the relay");
        // Remember it (pruned by age): a late ACK can still turn ✗ into
        // delivered when the recipient comes back and gets the line.
        const qint64 tn = now();
        for (auto it = m_dmGaveUp.begin(); it != m_dmGaveUp.end(); )
            if (tn - it.value() > DM_GAVEUP_KEEP_MS) it = m_dmGaveUp.erase(it); else ++it;
        m_dmGaveUp.insert(key, tn);
        emitEvent("dm-failed", {{"channel", d.room}, {"day", d.day}, {"seq", d.seq},
                  {"tries", d.tries + 1}, {"via", d.via}, {"hopSeen", d.hopSeen}});
        return;
    }
    const QByteArray info = m_held.value(mkey).info;
    // Lines that shared this frame are resent with it: one frame, not one per line.
    QStringList together;
    for (auto it = m_dmPend.begin(); it != m_dmPend.end(); ++it) {
        const QString k2 = m_addr + '|' + it->room + '|' + it->day + '|' + QString::number(it->seq);
        if (it.key() == key || (m_held.contains(k2) && m_held.value(k2).info == info)) together << it.key();
    }
    pacedAttempt(new PacedState{ p.via.isEmpty() ? p.room : p.via, QString(), false,
                                 now() + MAX_DEFER_MS, info });
    for (const QString &k : together) {
        DmPend &q = m_dmPend[k];
        ++q.tries;
        emitEvent("dm-retry", {{"channel", q.room}, {"day", q.day}, {"seq", q.seq},
                  {"try", q.tries}, {"of", DM_MAX_RETRIES}});
        armDmTimer(k);
        if (!q.via.isEmpty()) armHopTimer(k);
    }
}

// room = the address the line was sent to (as the sender keyed it, SSID or not)
void MeshEngine::owe(const QString &origin, const QString &room, const QString &day, const QString &via, int seq)
{
    QList<int> &l = m_ackOwed[origin.toUpper() + '|' + room.toUpper() + '|' + day + '|' + via.toUpper()];
    if (!l.contains(seq)) l << seq;
    if (!m_ackTimer) {
        m_ackTimer = new QTimer(this);
        m_ackTimer->setSingleShot(true);
        connect(m_ackTimer, &QTimer::timeout, this, &MeshEngine::flushAcks);
    }
    if (!m_ackTimer->isActive()) m_ackTimer->start(400);   // the rest of the frame first
}

void MeshEngine::flushAcks()
{
    const auto owed = m_ackOwed;
    m_ackOwed.clear();
    for (auto it = owed.cbegin(); it != owed.cend(); ++it) {
        const QStringList k = it.key().split('|');
        const QString origin = k.value(0), room = k.value(1), day = k.value(2), via = k.value(3);
        QStringList nums;
        for (int n : it.value()) nums << QString::number(n);
        sendPaced(via.isEmpty() ? origin : via,
                  DACK_PREFIX + origin + SEP + room + SEP + day + SEP + nums.join(','), false);
        emitEvent("dm-ack-sent", {{"to", origin}, {"via", via}, {"seqs", nums}});
    }
}

void MeshEngine::holdFrame(const QString &mkey, const QByteArray &info)
{
    const qint64 n = now();
    m_held.insert(mkey, Held{ info, n });
    m_lastOnAir.insert(mkey, n);
    if (m_held.size() > 300) {
        for (auto it = m_held.begin(); it != m_held.end(); ) {
            if (n - it->ts > HELD_KEEP_MS) { m_lastOnAir.remove(it.key()); it = m_held.erase(it); }
            else ++it;
        }
    }
}

void MeshEngine::handleChat(const QString &fromStr, const QString &toCall, const ChatHdr &h,
                            const QByteArray &info, const QString &verification)
{
    const QString skey = h.origin + '|' + h.room + '|' + h.day;
    const QString mkey = skey + '|' + QString::number(h.seq);
    m_lastOnAir.insert(mkey, now());           // a resend we planned can stand down
    if (fromStr != h.origin && m_roomRelayAt.contains(mkey))
        m_roomRelayAt[mkey] = -1;              // a room relay we planned stands down
    if (fromStr != h.origin) noteLink(h.origin, fromStr);   // passed on: the relay heard the author
    if (h.origin == m_addr) {                  // our own line, resent by someone
        // Implicit hop ACK: our DM line heard passed on by its relay - the
        // first hop worked (the end-to-end ACK still has to come back).
        const QString pk = h.room + '|' + h.day + '|' + QString::number(h.seq);
        if (m_dmPend.contains(pk)) {
            DmPend &d = m_dmPend[pk];
            if (!d.via.isEmpty() && fromStr.toUpper() == d.via.toUpper() && !d.hopSeen) {
                d.hopSeen = true;
                if (d.hopTimer) d.hopTimer->stop();
                emitEvent("dm-hop", {{"channel", d.room}, {"day", d.day}, {"seq", d.seq}, {"via", fromStr}});
            }
        }
        return;
    }

    const bool dm = isMeAddr(h.room);
    if (!dm && !m_joined.contains(h.room)) return;
    // A DM line to us: ACK it - a copy we already have too (our first ACK may
    // have been lost). Back the way it came: through the relay if relayed.
    if (dm) owe(h.origin, h.room, h.day, fromStr != h.origin ? fromStr : QString(), h.seq);

    // A copy relayed by someone else: if we had planned to pass it on, the
    // m_lastOnAir stamp above makes our planned copy stand down.
    if (!dm && fromStr == h.origin && !m_streams.value(skey).got.contains(h.seq)
        && needsRoomRelay(h.origin))
        planRoomRelay(mkey, h.room, info, h.origin);

    Stream &s = m_streams[skey];
    // Content fingerprint of THIS message: send-time + text. Two genuinely
    // different messages won't share both; a replay reproduces both exactly.
    const quint32 fp = quint32(qHash(QString::number(h.sentMs) + QStringLiteral("\x1f") + h.text));
    bool late = false;
    if (s.baseline == 0) {                     // first number heard from this station
        s.origin  = h.origin;
        s.room    = h.room;
        s.day     = h.day;
        s.kind    = dm ? "dm" : "room";
        s.channel = dm ? baseOf(h.origin) : h.room;
        s.baseline = s.highest = h.seq;
    } else if (s.got.contains(h.seq)) {
        // CONTENT-ADDRESSED DEDUP / RESET DETECTION. Every message we accept is
        // fingerprinted (send-time + text). When a seq we already hold turns up
        // again we compare fingerprints:
        //   SAME     -> a true RF duplicate or a gap re-fill: drop it.
        //   DIFFERENT-> that station restarted its counter (reboot / reinstall /
        //               new device): a brand-new message is reusing an old
        //               number. Start a fresh epoch here and show it. PERIOD.
        // No clocks, no "was it direct" guess — the content itself decides.
        // A seq reloaded from the streams file across OUR OWN restart may carry
        // no stored fingerprint; then we can't compare, so we treat it as a
        // duplicate (never a false reset).
        const auto fit = s.fp.constFind(h.seq);
        if (fit != s.fp.constEnd() && fit.value() != fp) {
            s.got.clear(); s.fp.clear(); s.missing.clear(); s.since.clear();
            if (s.timer) s.timer->stop();
            s.baseline = s.highest = h.seq;
            // fall through to the display code below (do NOT return)
        } else {
            // Genuine duplicate: we already logged this sequence. But if the GUI
            // lost its room/tab (e.g. a restart — tabs aren't persisted, the seq
            // memory is), surface it ONCE this session so the room comes back.
            if (!s.shown) {
                s.shown = true;
                const QString ch  = dm ? baseOf(h.origin) : h.room;
                const QString vdup = (baseOf(fromStr) == baseOf(h.origin) && ssidOf(fromStr) == ssidOf(h.origin))
                                     ? QString() : fromStr;
                emitEvent("rx", {{"from", h.origin}, {"to", toCall}, {"channel", ch},
                          {"kind", dm ? "dm" : "room"}, {"message", h.text}, {"verification", verification},
                          {"seq", h.seq}, {"day", h.day}, {"late", true}, {"via", vdup},
                          {"sent", h.sentMs}});
            }
            return;                            // already have it: don't re-count
        }
    } else if (h.seq < s.baseline) {
        late = true;                           // from before we listened: an SMA resend
        s.baseline = h.seq;
    } else if (h.seq > s.highest) {
        const int prev = s.highest;
        s.highest = h.seq;
        for (int k = prev + 1; k < h.seq; ++k)
            if (!s.got.contains(k)) noteMissing(skey, k, h.seq, false);
    } else {
        late = true;                           // fills a hole
    }
    Stream &st = m_streams[skey];
    st.got.insert(h.seq);
    st.fp.insert(h.seq, fp);                   // remember this seq's content fingerprint
    st.shown = true;                           // surfaced to the GUI this session
    st.missing.remove(h.seq);
    st.since.remove(h.seq);
    if (st.missing.isEmpty() && st.timer) st.timer->stop();
    holdFrame(mkey, info);
    scheduleStreamSave();

    const QString via = (baseOf(fromStr) == baseOf(h.origin) && ssidOf(fromStr) == ssidOf(h.origin))
                        ? QString() : fromStr;
    emitEvent("rx", {{"from", h.origin}, {"to", toCall}, {"channel", st.channel},
              {"kind", st.kind}, {"message", h.text}, {"verification", verification},
              {"seq", h.seq}, {"day", h.day}, {"late", late}, {"via", via},
              {"sent", h.sentMs}});
}

void MeshEngine::noteMissing(const QString &skey, int seq, int beforeSeq, bool urgent)
{
    auto it = m_streams.find(skey);
    if (it == m_streams.end() || it->got.contains(seq) || it->missing.contains(seq)) return;
    it->missing.insert(seq, 0);
    it->since.insert(seq, now());
    m_holes.append(now());
    scheduleStreamSave();
    emitEvent("chat-gap", {{"from", it->origin}, {"channel", it->channel}, {"kind", it->kind},
              {"seq", seq}, {"day", it->day}, {"before", beforeSeq}});
    it = m_streams.find(skey);
    const int wait = urgent ? rnd(REQ_URGENT_MIN, REQ_URGENT_MAX)
                            : scaled(rnd(REQ_DELAY_MIN, REQ_DELAY_MAX));
    if (!it->timer || !it->timer->isActive() || (urgent && it->timer->remainingTime() > wait))
        armRequest(skey, wait);
}

void MeshEngine::armRequest(const QString &skey, int delayMs)
{
    auto it = m_streams.find(skey);
    if (it == m_streams.end()) return;
    if (!it->timer) {
        it->timer = new QTimer(this);
        it->timer->setSingleShot(true);
        connect(it->timer, &QTimer::timeout, this, [this, skey]{ sendRequest(skey); });
    }
    it->timer->start(delayMs);
}

// Numbers of one stream to ask for now; those asked too often or waiting too
// long are given up here.
QList<int> MeshEngine::dueSeqs(const QString &skey)
{
    auto it = m_streams.find(skey);
    if (it == m_streams.end()) return {};
    QList<int> ask, lost;
    for (auto m = it->missing.cbegin(); m != it->missing.cend(); ++m)
        (m.value() >= REQ_MAX_TRIES || now() - it->since.value(m.key(), now()) > REQ_GIVE_UP_MS
             ? lost : ask) << m.key();
    std::sort(ask.begin(), ask.end());
    std::sort(lost.begin(), lost.end());
    const QString origin = it->origin, day = it->day, channel = it->channel, kind = it->kind;
    for (int q : lost) {
        it->missing.remove(q);
        it->since.remove(q);
        emitEvent("chat-lost", {{"from", origin}, {"channel", channel}, {"kind", kind},
                  {"seq", q}, {"day", day}});
        it = m_streams.find(skey);
    }
    return ask.mid(0, 20);
}

void MeshEngine::sendRequest(const QString &skey)
{
    auto it = m_streams.find(skey);
    if (it == m_streams.end()) return;
    const QList<int> first = dueSeqs(skey);
    if (first.isEmpty()) return;
    it = m_streams.find(skey);
    const bool dm = (it->kind == "dm");
    const QString dest = dm ? it->origin : it->room;

    auto entry = [](const Stream &st, const QList<int> &seqs) {
        QStringList n;
        for (int q : seqs) n << QString::number(q);
        return st.origin + '|' + st.room + '|' + st.day + '|' + n.join(',');
    };
    QStringList entries { entry(*it, first) };
    QList<QPair<QString, QList<int>>> reqs { { skey, first } };

    // One request for everything this station is missing in the rooms: every
    // other author and room goes in the same frame (a DM asks its author alone).
    if (!dm) {
        const QStringList keys = m_streams.keys();
        for (const QString &k : keys) {
            if (k == skey || reqs.size() >= REQ_MAX_ENTRIES) continue;
            auto o = m_streams.find(k);
            if (o == m_streams.end() || o->kind != "room" || o->missing.isEmpty()) continue;
            const QList<int> seqs = dueSeqs(k);
            if (seqs.isEmpty()) continue;
            o = m_streams.find(k);
            const QString e = entry(*o, seqs);
            if (entries.join(';').size() + 1 + e.size() > REQ_MAX_CHARS) break;
            entries << e;
            reqs.append({ k, seqs });
        }
    }
    // It only counts as a try once it is actually transmitted (see pacedAttempt).
    auto *ps = new PacedState{ dest, RREQ_PREFIX + entries.join(';'), false,
                               now() + RECOVERY_DEFER_MS, QByteArray(), QString(), 0, true };
    ps->reqs = reqs;
    pacedAttempt(ps);
    for (const auto &r : reqs) armRequest(r.first, scaled(rnd(REQ_RETRY_MIN, REQ_RETRY_MAX)));
}

void MeshEngine::handleRequest(const QString &fromStr, const QString &toCall, const QString &body)
{
    Q_UNUSED(fromStr);
    // A cluster carries rooms (and DMs) it is no member of — a private room's
    // lines crossed the bridge and their copies live HERE, on the asker's own
    // band. So with the cluster on, every request is looked at: it answers
    // only what m_held actually contains, nothing else changes.
    if (!isMeAddr(toCall) && !m_joined.contains(baseOf(toCall)) && !m_clusterOn) return;
    const QStringList entries = body.split(';', Qt::SkipEmptyParts);
    for (int i = 0; i < entries.size() && i < REQ_MAX_ENTRIES; ++i)
        handleRequestEntry(toCall, entries[i]);
}

void MeshEngine::handleRequestEntry(const QString &toCall, const QString &body)
{
    Q_UNUSED(toCall);
    const QStringList p = body.split('|');
    if (p.size() < 4) return;
    const QString origin = p[0].trimmed().toUpper(), room = p[1].trimmed().toUpper(), day = p[2];
    const QString skey = origin + '|' + room + '|' + day;
    QList<int> seqs;
    for (const QString &n : p[3].split(',', Qt::SkipEmptyParts)) {
        const int v = n.toInt();
        if (v > 0 && seqs.size() < 20) seqs << v;
    }

    // Another station already asked for what we are missing too: wait for
    // the answer instead of asking again. Only our OWN asks count toward
    // giving up, so a net full of requests can't give up a line for us.
    auto it = m_streams.find(skey);
    if (it != m_streams.end()) {
        bool shared = false;
        for (int v : seqs) if (it->missing.contains(v)) shared = true;
        if (shared) armRequest(skey, scaled(rnd(REQ_RETRY_MIN, REQ_RETRY_MAX)));
    }

    // Answer from what we hold. The author goes first; others wait, and stay
    // quiet if the message is heard on the air meanwhile.
    const qint64 asked = now();
    const bool author = (origin == m_addr);
    for (int v : seqs) {
        const QString mkey = skey + '|' + QString::number(v);
        if (!m_held.contains(mkey) || m_answering.contains(mkey)) continue;
        m_answering.insert(mkey);
        const int wait = scaled(author ? rnd(ANSWER_AUTHOR_MIN, ANSWER_AUTHOR_MAX)
                                       : rnd(ANSWER_OTHER_MIN, ANSWER_OTHER_MAX));
        QTimer::singleShot(wait, this, [this, mkey, room, asked]() {
            m_answering.remove(mkey);
            const auto h = m_held.constFind(mkey);
            if (h == m_held.cend() || !m_tnc) return;
            // Into the quiet-channel queue; dropped there if heard meanwhile.
            pacedAttempt(new PacedState{ room, QString(), false, now() + RECOVERY_DEFER_MS,
                                         h->info, mkey, asked, true });
        });
    }
}

void MeshEngine::sendQrt()
{
    if (!m_tnc || !m_tnc->isConnected()) { emitEvent("qrt-done", {{"sent", false}}); return; }
    // Nothing said this session and nobody heard lately: there is no last
    // line anyone could be missing and no one to tell - stay off the air.
    // (Said something: a silent listener may need the QRT to ask for a lost
    // last line, so it goes out even if we heard no one.)
    bool anyone = false;
    const qint64 cut = now() - (qint64)HEARD_WINDOW_S * 1000;
    for (auto it = m_heard.cbegin(); it != m_heard.cend() && !anyone; ++it)
        anyone = it.value() >= cut;
    if (!anyone && !m_sentChat) {
        emitEvent("qrt-done", {{"sent", false}, {"why", "nothing sent, no station heard in 30 min"}});
        return;
    }
    // Lines still waiting for a clear moment go now: the operator pressed
    // Send, and the QRT must announce the true last number of each room.
    while (!m_outbox.isEmpty()) {
        const Queued q = m_outbox.takeFirst();
        sendChatNow(q.to, q.text, q.qid, q.at);
    }
    if (m_outTimer) m_outTimer->stop();
    QStringList items;
    for (auto it = m_seq.cbegin(); it != m_seq.cend(); ++it)
        items << QString("%1:%2:%3").arg(it.key(), m_seqDay).arg(it.value());
    const QString payload = QRT_PREFIX + items.join(',');
    rawSend(QRT_ADDR, payload);
    emitEvent("qrt-sent", {{"copy", 1}});
    QTimer::singleShot(QRT_REPEAT_MS, this, [this, payload]() {
        const bool up = m_tnc && m_tnc->isConnected();
        if (up) rawSend(QRT_ADDR, payload);
        emitEvent("qrt-done", {{"sent", up}});
    });
}

void MeshEngine::handleQrt(const QString &fromStr, const QString &body)
{
    const QString who = fromStr.toUpper();
    // Its last number per room: a final line we never got is asked for now,
    // while the station is still on the air.
    for (const QString &item : body.split(',', Qt::SkipEmptyParts)) {
        const QStringList f = item.split(':');
        if (f.size() != 3) continue;
        const QString skey = who + '|' + f[0].trimmed().toUpper() + '|' + f[1];
        const int last = f[2].toInt();
        auto it = m_streams.find(skey);
        if (it == m_streams.end() || last <= it->highest) continue;
        const int prev = it->highest;
        it->highest = last;
        for (int k = prev + 1; k <= last; ++k) noteMissing(skey, k, 0, true);
    }
    if (now() - m_qrtSeen.value(who, 0) < 60 * 1000) return;   // the repeat copy
    m_qrtSeen.insert(who, now());
    QStringList channels;
    for (auto it = m_streams.cbegin(); it != m_streams.cend(); ++it)
        if (it->origin == who && !channels.contains(it->channel)) channels << it->channel;
    emitEvent("qrt", {{"from", who}, {"channels", channels}});
}

int MeshEngine::channelLoad()
{
    const qint64 cut = now() - 60 * 1000;
    while (!m_rxTimes.isEmpty() && m_rxTimes.first() < cut) m_rxTimes.removeFirst();
    return m_rxTimes.size();
}

int MeshEngine::scaled(int ms)
{
    const double over = channelLoad() - BUSY_FRAMES_PER_MIN;
    const double k = qBound(1.0, 1.0 + over / 15.0, BUSY_MAX_SCALE);
    return (int)(ms * k);
}

// ---- pacing: slow down by design on a busy frequency -------------------------

int MeshEngine::airMs(int infoBytes)
{
    return TXDELAY_EST_MS + (infoBytes + AX25_OVERHEAD) * 8 * 1000 / 1200;
}

void MeshEngine::noteAir(int infoBytes, bool own, bool chat)
{
    const int ms = airMs(infoBytes);
    m_air.append(AirRec{ now(), ms, own, chat });
    if (own) m_ownAirEnd = now() + ms;
    occupancy();                                        // trims the window
}

double MeshEngine::occupancy()
{
    const qint64 cut = now() - AIR_WINDOW_MS;
    while (!m_air.isEmpty() && m_air.first().ts < cut) m_air.removeFirst();
    qint64 ms = 0;
    for (const AirRec &a : m_air) ms += a.ms;
    return qMin(1.0, ms / (double)AIR_WINDOW_MS);
}

int MeshEngine::holesPerMin()
{
    const qint64 cut = now() - 60 * 1000;
    while (!m_holes.isEmpty() && m_holes.first() < cut) m_holes.removeFirst();
    return m_holes.size();
}

int MeshEngine::activeStations() const
{
    int n = 0;
    const qint64 cut = QDateTime::currentMSecsSinceEpoch() - 2 * 60 * 1000;
    for (auto it = m_heard.cbegin(); it != m_heard.cend(); ++it)
        if (it.value() >= cut && it.key() != m_addr) ++n;   // VA2OPS-2 counts for VA2OPS-1
    return n;
}

int MeshEngine::ownChatAirMs()
{
    occupancy();
    int ms = 0;
    for (const AirRec &a : m_air) if (a.own && a.chat) ms += a.ms;
    return ms;
}

// Our share of the air right now: what we've earned by pacing (slower/faster),
// never more than a fair split with everyone else who is on the frequency.
int MeshEngine::budgetMs()
{
    if (m_chan == Chan::Normal) return ALLOW_MAX;
    const int fair = (int)(TARGET_UTIL * AIR_WINDOW_MS / (activeStations() + 1));
    // Never below half a fair share: a station that hears more (and so judges
    // the frequency busier) must not be squeezed out by those that hear less.
    return qMax(qMax(ALLOW_MIN, fair / 2), qMin(m_allowMs, fair));
}

QString MeshEngine::chanName() const
{
    return m_chan == Chan::Normal ? "normal" : m_chan == Chan::Busy ? "busy" : "congested";
}

void MeshEngine::evaluateChannel()
{
    const double occ = occupancy();
    const int holes = holesPerMin();
    const Chan before = m_chan;

    // State, with a margin so it doesn't flip back and forth.
    // Lines lost on a quiet frequency are radio losses, not congestion -
    // slowing down would not help them (recovery does). They only count as
    // congestion when the frequency is also busy.
    const bool congested = occ >= OCC_CONG_IN || (holes >= HOLES_CONG_IN && occ >= OCC_BUSY_IN);
    switch (m_chan) {
    case Chan::Normal:
        if (congested)               m_chan = Chan::Congested;
        else if (occ >= OCC_BUSY_IN) m_chan = Chan::Busy;
        break;
    case Chan::Busy:
        if (congested)                                      m_chan = Chan::Congested;
        else if (occ < OCC_BUSY_OUT && holes <= HOLES_CONG_OUT) m_chan = Chan::Normal;
        break;
    case Chan::Congested:
        if (holes <= HOLES_CONG_OUT && occ < OCC_CONG_OUT)
            m_chan = occ < OCC_BUSY_OUT ? Chan::Normal : Chan::Busy;
        break;
    }

    // Slower fast, faster gently.
    if (m_chan == Chan::Congested) {
        if (now() - m_lastCut >= AIR_WINDOW_MS) {     // at most once per window
            m_allowMs = qMax(ALLOW_MIN, m_allowMs / 2);
            m_lastCut = now();
        }
    }
    else if (m_chan == Chan::Busy)   m_allowMs = qMin(ALLOW_MAX, m_allowMs + (holes == 0 ? ALLOW_STEP / 2 : 0));
    else                             m_allowMs = qMin(ALLOW_MAX, m_allowMs + ALLOW_STEP);

    if (m_chan != before || m_chan != Chan::Normal || !m_outbox.isEmpty()) emitChannel();
    if (!m_outbox.isEmpty() && !m_outTimer->isActive()) m_outTimer->start();
}

void MeshEngine::emitChannel()
{
    emitEvent("channel", {{"state", chanName()}, {"occupancy", (int)std::lround(occupancy() * 100)},
                          {"holes", holesPerMin()}, {"active", activeStations()},
                          {"allowance", budgetMs()}, {"waiting", m_outbox.size()}});
}

void MeshEngine::sendChatNow(const QString &to, const QString &text, const QString &qid, qint64 queuedAt)
{
    sendChatLines({ Queued{ qid, to, text, queuedAt } });
}

void MeshEngine::sendChatLines(const QList<Queued> &lines)
{
    if (lines.isEmpty()) return;
    m_sentChat = true;
    const QString to = lines.first().to;
    const QString room = to.toUpper();
    const QString when = QDateTime::currentDateTimeUtc().toString("HHmmss");
    QStringList chunks;
    QList<int> seqs;
    for (const Queued &q : lines) {
        const int seq = nextSeq(room);
        seqs << seq;
        chunks << CHAT_PREFIX + m_addr + '|' + room + '|' + m_seqDay + when + '|'
                  + QString::number(seq) + '|' + q.text;
    }
    const QString kind = (to == "CQ" || m_joined.contains(to.toUpper())) ? "room" : "dm";
    const QString via = kind == "dm" ? m_dmVia.value(room) : QString();
    rawSend(via.isEmpty() ? to : via, chunks.join(LINE_SEP));   // through the relay, if any
    for (int i = 0; i < lines.size(); ++i) {
        emitEvent("tx", {{"to", to}, {"channel", to}, {"kind", kind}, {"message", lines[i].text},
                         {"seq", seqs[i]}, {"day", m_seqDay}, {"qid", lines[i].qid},
                         {"waited", lines[i].at > 0 ? (qlonglong)(now() - lines[i].at) : 0LL},
                         {"waiting", m_outbox.size()}, {"bundle", (int)lines.size()},
                         {"via", via}, {"ack", kind == "dm"}});
        if (kind == "dm") {                     // wait for the receiver's ACK
            const QString key = room + '|' + m_seqDay + '|' + QString::number(seqs[i]);
            DmPend &p = m_dmPend[key];
            p.room = room; p.day = m_seqDay; p.via = via; p.seq = seqs[i]; p.tries = 0;
            armDmTimer(key);
            if (!via.isEmpty()) armHopTimer(key);
        }
    }
}

// Held lines leave one at a time: when the frequency has been clear for a
// moment, within our share of the air, and with a random pause so stations
// that were all waiting don't jump in at the same instant.
void MeshEngine::pumpOutbox()
{
    if (m_outbox.isEmpty()) { m_outTimer->stop(); return; }
    Queued &q = m_outbox.first();
    const qint64 n = now();
    const bool forced = (n - q.at) >= OUTBOX_MAX_WAIT_MS;
    // This line's random slot, drawn once when it was queued: more slots the
    // busier the frequency and the more stations are on it.
    const int stations = activeStations() + 1;
    const int nSlots = m_chan == Chan::Normal ? 2
                    : qMin(SLOT_MAX, m_chan == Chan::Busy ? stations : 2 * stations);
    const double r = q.jitterMs / (double)(LBT_JITTER_MS + 1);         // 0..1, fixed per line
    const int backoff = (int)(r * nSlots) * SLOT_MS + (int)(r * nSlots * 1000) % 300;
    const qint64 othersQuiet = n - m_lastHeardTs;
    const bool ownDone = n >= m_ownAirEnd;
    // The slot is counted down only while the frequency is clear, and the count
    // is kept when someone keys up (like Wi-Fi): a line that has waited long
    // is next - it never starts over, so no line starves behind newer ones.
    const bool clearNow = (m_chan == Chan::Normal)
                          ? othersQuiet >= LBT_CLEAR_MS
                          : (n - qMax(m_lastHeardTs, m_ownAirEnd)) >= QUIET_GAP_MS;
    if (clearNow) q.idleMs += OUTBOX_TICK_MS;
    const bool slotDone = clearNow && q.idleMs >= backoff;
    bool go = false;
    if (m_chan == Chan::Normal) {
        // Listen before talk: the others silent for a moment, plus this line's slot.
        go = slotDone || (forced && othersQuiet >= QUIET_GAP_MS);
    } else {
        // Like an operator listening: once the others have been silent for a
        // while, it IS clear - no need to wait for the averages to come down.
        const bool calm = othersQuiet >= CLEAR_RELEASE_MS && ownDone;
        const int est = airMs(q.text.toUtf8().size() + 110);   // header + signature
        const bool share = ownChatAirMs() + est <= budgetMs();
        go = slotDone && (share || forced || calm);
    }
    if (!go) return;
    // The line leaves - and other lines of ours waiting for the same room ride
    // along in the same frame, under one signature, while it stays small.
    QList<Queued> batch { m_outbox.takeFirst() };
    const QString room = batch.first().to.toUpper();
    int next = m_seq.value(room, 0) + 1;
    auto payloadFor = [&](const QList<Queued> &b) {
        QStringList c;
        int n = next;
        for (const Queued &q : b)
            c << CHAT_PREFIX + m_addr + '|' + room + '|' + m_seqDay + "000000|"
                 + QString::number(n++) + '|' + q.text;
        return c.join(LINE_SEP);
    };
    for (int i = 0; i < m_outbox.size() && batch.size() < BUNDLE_MAX_LINES; ) {
        if (m_outbox[i].to.toUpper() != room) { ++i; continue; }
        QList<Queued> trial = batch;
        trial << m_outbox[i];
        if (buildFrame(payloadFor(trial)).size() > m_maxFrame) break;
        batch << m_outbox.takeAt(i);
    }
    sendChatLines(batch);
    if (m_outbox.isEmpty()) m_outTimer->stop();
}

// ---------------------------------------------------------------------------
// APRS interop (PLAN-aprs.md): the HTs on our frequency. Decode is in
// Aprs.cpp (BlueMap-proven); here is only what to DO with each packet.
// APRS traffic is unsigned plain text and stays out of every mesh path.

void MeshEngine::handleAprs(const QString &src, const QString &dest,
                            const QByteArray &info)
{
    using namespace mesh25;
    if (!aprsLooksLike(info)) return;
    const unsigned char dti = (unsigned char) info.at(0);

    if (dti == ':') {
        const AprsMsg m = aprsMessage(info);
        if (!m.ok) return;
        const bool forUs = m.addressee.compare(myAddr(), Qt::CaseInsensitive) == 0
                        || m.addressee.compare(m_call, Qt::CaseInsensitive) == 0;
        if (m.isAck || m.isRej) {
            if (!forUs) return;
            for (int i = 0; i < m_aprsOut.size(); ++i)
                if (m_aprsOut.at(i).id == m.id) {
                    const AprsOut done = m_aprsOut.takeAt(i);
                    emitEvent(m.isAck ? "aprs-msg-acked" : "aprs-msg-rejected",
                              {{"to", done.to}, {"id", done.id}, {"text", done.text}});
                    if (m_aprsOut.isEmpty() && m_aprsTimer) m_aprsTimer->stop();
                    return;
                }
            // An ack that matches nothing we are waiting for (late, or an id
            // written in a dialect the match missed) must still be SEEN —
            // a silently swallowed ack cost a bench afternoon (2026-12-11).
            emitEvent("aprs-ack-unmatched", {{"from", src}, {"id", m.id},
                                             {"rej", m.isRej}});
            return;
        }
        emitEvent("aprs-msg", {{"from", src}, {"to", m.addressee},
                               {"text", m.text}, {"id", m.id},
                               {"bulletin", m.bulletin}, {"forUs", forUs}});
        // APRS convention: a directed, numbered message gets an ack — the
        // HT keeps retrying until it hears one. Bulletins never ack.
        if (forUs && !m.bulletin && !m.id.isEmpty())
            aprsRawSend(aprsMakeAck(src, m.id));
        return;
    }

    const AprsPos p = aprsPosition(dest, info);
    if (p.ok) {
        emitEvent("aprs-pos", {{"call", src}, {"lat", p.lat}, {"lon", p.lon},
                               {"symbol", QString(p.table) + QString(p.symbol)},
                               {"comment", p.comment}, {"course", p.course},
                               {"speed", p.speedKn}, {"mice", p.mice}});
        return;
    }
    if (dti == '>')                                  // status text, shown as-is
        emitEvent("aprs-raw", {{"call", src},
                               {"text", QString::fromLatin1(info.mid(1)).trimmed()}});
}

// One plain AX.25 UI frame, no Mesh25 wrapper, no signature — APRS radios
// must read it. Tocall APZM25 (APZ = experimental, per the APRS spec).
// WIDE1-1: BlueMap's Kenwood-proven message frames carry this hop and it is
// the one remaining byte difference after the C-bit fix (bench 2026-12-11:
// D75 still refused the pathless frame) — match the proven layout exactly.
// On simplex the hop changes nothing; near a digi it widens the reach.
void MeshEngine::aprsRawSend(const QByteArray &info)
{
    if (!m_tnc->send(myAddr(), QStringLiteral("APZM25"), info,
                     { QStringLiteral("WIDE1-1") }))
        emitEvent("tx-failed", {{"to", "APRS"}, {"why", m_tnc->status()}});
    noteAir(info.size(), true, false);
}

// Outgoing APRS messages: the APRS convention is retry-until-ack, a few
// tries half a minute apart. Progress and the final verdict are events —
// a message that dies does so LOUDLY in the tab, never silently.
void MeshEngine::aprsTick()
{
    const qint64 n = now();
    for (int i = m_aprsOut.size() - 1; i >= 0; --i) {
        AprsOut &o = m_aprsOut[i];
        if (o.nextMs > n) continue;
        if (o.tries >= 3) {
            emitEvent("aprs-msg-failed", {{"to", o.to}, {"id", o.id},
                      {"text", o.text}, {"why", "no ack after 3 tries"}});
            m_aprsOut.removeAt(i);
            continue;
        }
        aprsRawSend(mesh25::aprsMakeMessage(o.to, o.text, o.id));
        ++o.tries;
        o.nextMs = n + 30000;
        emitEvent("aprs-msg-sent", {{"to", o.to}, {"id", o.id},
                  {"text", o.text}, {"try", o.tries}});
    }
    if (m_aprsOut.isEmpty() && m_aprsTimer) m_aprsTimer->stop();
}
