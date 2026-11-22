//
// Mesh25 — MeshEngine.cpp   (faithful C++/Qt port of the Node chattervox bridge)
//
// Control-char sentinels use OCTAL escapes (\001, \002): a hex escape like
// "\x01B" would greedily eat the 'B' as a hex digit. Octal is fixed-length.
//
#include "MeshEngine.h"
#include "KissTnc.h"
#include "Keystore.h"
#include "Packet.h"
#include "Crypto.h"
#include <QTimer>
#include <QRandomGenerator>
#include <QPair>
#include <QRegularExpression>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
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
static const QString MESH_PREFIX  = QStringLiteral("\001MESH\001");
static const QString MESH_ACK_PREFIX = QStringLiteral("\002MACK\002");

static const int HEARD_WINDOW_S = 30 * 60;
static const int QUIET_GAP_MS = 2000, MAX_DEFER_MS = 8000;
static const int TX_CAPACITY = 6, TX_REFILL_MS = 10000;
static const int MESH_MAX_HOPS = 2;
static const int MESH_JITTER_MIN = 500, MESH_JITTER_MAX = 3000, MESH_JITTER_FLOOR = 300;
static const int SLOT_WIDTH_MS = 5000, BEACON_WARMUP_MS = 8000;
static const int BEACON_WARMUP_SPREAD = 20000, BEACON_TARGET_DENSITY = 8;
static const int MAIL_SUBJ_MAX = 60, MAIL_BODY_MAX = 500;
static const qint64 PARK_ANNOUNCE_MS = 5 * 60 * 1000;
static const qint64 PUSH_COOLDOWN_MS = 2 * 60 * 1000;   // don't re-push the same item < 2 min

struct PacedState { QString dest, payload; bool urgent; qint64 deadline; };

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
void MeshEngine::rawSend(const QString &dest, const QString &payload)
{
    mesh25::Packet p;
    p.message = payload.toStdString();
    if (m_signDefault && m_ks && m_ks->hasPrivateKey(m_call.toStdString())) {
        try { p.signature = m_ks->sign(m_call.toStdString(), p.message); } catch (...) {}
    }
    auto bytes = p.assemble();
    m_tnc->send(myAddr(), dest,
                QByteArray(reinterpret_cast<const char *>(bytes.data()), (int)bytes.size()));
}

void MeshEngine::sendPaced(const QString &dest, const QString &payload, bool urgent)
{
    pacedAttempt(new PacedState{ dest, payload, urgent, now() + MAX_DEFER_MS });
}
void MeshEngine::pacedAttempt(PacedState *st)
{
    const qint64 n = now();
    const bool forced = n >= st->deadline;
    const bool quiet  = (n - m_lastHeardTs) >= QUIET_GAP_MS;
    if (st->urgent || forced || (quiet && m_txTokens > 0)) {
        if (!st->urgent && m_txTokens > 0) m_txTokens--;
        rawSend(st->dest, st->payload);
        delete st;
        return;
    }
    QTimer::singleShot(300, this, [this, st]{ pacedAttempt(st); });
}

// ---- receive ---------------------------------------------------------------
void MeshEngine::onFrame(const QString &source, const QString &dest,
                         const QStringList & /*path*/, const QByteArray &info)
{
    m_heard.insert(source.toUpper(), now());
    m_lastHeardTs = now();

    QString message;
    QString verification = "NotSigned";
    try {
        auto pkt = mesh25::Packet::disassemble(
            std::vector<uint8_t>(info.begin(), info.end()));
        message = QString::fromStdString(pkt.message);
        if (!pkt.signature.empty()) {
            const QString srcBase = baseOf(source);
            const auto ver = m_ks ? m_ks->verify(srcBase.toStdString(), pkt.message, pkt.signature)
                                  : Keystore::Verification::KeyNotFound;
            verification = verName(ver);
            // A valid signature from an unverified (TOFU) key reads as "Seen".
            if (ver == Keystore::Verification::Valid && m_ks && !m_ks->isVerified(srcBase.toStdString()))
                verification = "Seen";
            // We don't have this station's key yet → auto-fetch it (throttled).
            if (ver == Keystore::Verification::KeyNotFound)
                requestKey(source);
        }
    } catch (...) {
        return;   // not a Mesh25 packet / corrupt — ignore
    }
    processMessage(source, dest, message, verification);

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
    const QString who = baseOf(fullCall);
    for (const Parked &e : m_parkStore) {
        if (e.to != who) continue;
        if (now() - m_lastPushed.value(e.id, 0) < PUSH_COOLDOWN_MS) continue;  // throttle re-pushes
        rawSend(fullCall, PMAIL_PREFIX + e.id + SEP + e.from + SEP + e.subject + SEP + e.body);
        m_lastPushed.insert(e.id, now());
        emitEvent("park-served", {{"to", who}, {"count", 1}, {"pushed", true}});
    }
}

void MeshEngine::processMessage(const QString &fromStr, const QString &toCall,
                                const QString &message, const QString &verification)
{
    // --- Public-key exchange ---
    // Someone asks for a public key.  KEYR carries <callsign>\x01<pubhex> so a
    // station can GOSSIP keys it holds for others (relay across a partial mesh).
    if (message.startsWith(KEYQ_PREFIX) && (isMeAddr(toCall) || baseOf(toCall) == KEYS_ADDR)) {
        if (!m_ks) return;
        const QString myPub = QString::fromStdString(m_ks->myPublicKey());
        const QString req = fromStr;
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
        int ageS = -1;
        if (target == m_addr) ageS = 0;
        else if (m_heard.contains(target)) {
            const int a = (int)std::lround((now() - m_heard.value(target)) / 1000.0);
            if (a <= HEARD_WINDOW_S) ageS = a;
        }
        if (ageS >= 0 && !qid.isEmpty())
            rawSend(fromStr, PFR_PREFIX + qid + SEP + target + SEP + QString::number(ageS));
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
        const QString id = p.value(0), dest = baseOf(p.value(1));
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
        const QString who = baseOf(fromStr);
        int count = 0;
        for (const auto &e : m_parkStore)
            if (e.to == who && (wantId.isEmpty() || e.id == wantId)) {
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
        const QString who = baseOf(fromStr);
        QStringList items;
        for (const auto &e : m_parkStore)
            if (e.to == who) items << (e.id + FLD + e.from + FLD + e.subject);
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
        QString grid, text = message; QStringList neighbors;
        if (message.startsWith(BCN_PREFIX)) {
            const QStringList p = message.mid(BCN_PREFIX.size()).split(SEP);
            grid = p.value(0); text = p.value(1);
            neighbors = p.value(2).split(',', Qt::SkipEmptyParts);
        }
        emitEvent("beacon", {{"from", fromStr}, {"grid", grid}, {"text", text},
                  {"neighbors", neighbors}, {"verification", verification}});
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
            if (inner.startsWith(MESH_ACK_PREFIX)) {
                emitEvent("mesh-ack", {{"id", inner.mid(MESH_ACK_PREFIX.size())}, {"from", origin}});
                return;
            }
            if (inner.startsWith(MAIL_PREFIX)) {            // mail over mesh
                const QStringList mp = inner.mid(MAIL_PREFIX.size()).split(SEP);
                const QString mid = mp.value(0), subject = mp.value(1), body = mp.mid(2).join(SEP);
                if (!mid.isEmpty()) {
                    const QString ackId = randId(m_addr + "-a");
                    noteMeshId(ackId);
                    sendPaced(origin, buildMesh(ackId, MESH_MAX_HOPS, prio, m_addr, origin, QString(),
                                                MACK_PREFIX + mid), urgent);
                }
                if (!mid.isEmpty() && m_seenMailIds.contains(mid)) return;
                if (!mid.isEmpty()) m_seenMailIds.insert(mid);
                emitEvent("mail", {{"from", origin}, {"to", m_addr}, {"id", mid},
                          {"subject", subject}, {"body", body}, {"via", "mesh"}});
                return;
            }
            if (inner.startsWith(MACK_PREFIX)) {
                emitEvent("mail-ack", {{"from", origin}, {"id", inner.mid(MACK_PREFIX.size())}});
                return;
            }
            emitEvent("mesh-msg", {{"origin", origin}, {"dest", dest}, {"text", inner},
                      {"path", path}, {"via", fromStr}, {"verification", verification}});
            const QString ackId = randId(m_addr + "-a");
            noteMeshId(ackId);
            sendPaced(origin, buildMesh(ackId, MESH_MAX_HOPS, prio, m_addr, origin, QString(),
                                        MESH_ACK_PREFIX + id), urgent);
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

void MeshEngine::requestKey(const QString &call)
{
    const QString base = baseOf(call);
    if (base == m_addr) return;
    if (now() - m_keyRequested.value(base, 0) < KEY_REQ_COOLDOWN_MS) return;   // throttle
    m_keyRequested.insert(base, now());
    rawSend(call, KEYQ_PREFIX);                 // address the full heard callsign
    emitEvent("key-requested", {{"to", base}});
}

// ---- commands (GUI -> engine) ---------------------------------------------
void MeshEngine::command(const QVariantMap &cmd)
{
    const QString type = cmd.value("type").toString();

    if (type == "tx") {
        const QString to = cmd.value("to").toString().isEmpty() ? "CQ" : cmd.value("to").toString();
        const QString text = cmd.value("text").toString();
        if (text.isEmpty()) return;
        rawSend(to, text);
        const QString kind = (to == "CQ" || m_joined.contains(to.toUpper())) ? "room" : "dm";
        emitEvent("tx", {{"to", to}, {"channel", to}, {"kind", kind}, {"message", text}});
    }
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
                      {"via", relay.isEmpty() ? "mesh" : relay}});
        } else {
            rawSend(to, payload);
            emitEvent("mail-sent", {{"to", to}, {"id", id}, {"subject", subject}});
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
        emitEvent("relay-sent", {{"via", via}, {"target", target}});
    }
    else if (type == "beacon") {
        const QString action = cmd.value("action").toString();
        if (action == "start") {
            if (cmd.contains("text")) m_beaconText = cmd.value("text").toString();
            if (cmd.contains("grid")) m_beaconGrid = cmd.value("grid").toString();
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
            sendBeacon();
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
                m_parkStore.append({ id, m_addr, to, subject, body, now() });   // from = us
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
    sendPaced(BEACON_ADDR, BCN_PREFIX + grid + SEP + comment + SEP + neigh.join(","), false);
    emitEvent("beacon-sent", {{"text", comment}, {"grid", grid}, {"neighbors", neigh}});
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

// ---- parking persistence ---------------------------------------------------
static QString parkFilePath(const QString &call)
{
    const QString dir = QDir::homePath() + "/.local/share/liaisonos/mesh25";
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
