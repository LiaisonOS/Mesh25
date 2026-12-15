//
// Mesh25 — MeshEngine.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: the in-process "brain" — the C++/Qt port of the Node chattervox
//          bridge. Owns rooms/DMs, mail (+mesh/pinned-relay/parking), the Tier-3
//          meshcore (routed multi-hop, jitter + overhear-cancellation, ack-
//          through-relay, weighted relay, quiet-hold-off + TX budget + Emergency
//          lane), adaptive/GPS-slotted beacons, Pathfinder, and the heard-table.
//
//          Protocol mirrors the old JSON bridge but in-process:
//            GUI -> engine:  command(QVariantMap)     (same shapes as stdin cmds)
//            engine -> GUI:  event(type, QVariantMap) (same shapes as stdout)
//          so the GUI port is nearly mechanical.
//
#pragma once
#include <QObject>
#include <QVariantMap>
#include <QString>
#include <QStringList>
#include <QByteArray>
#include <QSet>
#include <QHash>
#include <QDateTime>

class KissTnc;
class QTimer;
namespace mesh25 { class Keystore; }

class MeshEngine : public QObject {
    Q_OBJECT
public:
    MeshEngine(KissTnc *tnc, mesh25::Keystore *ks, QObject *parent = nullptr);

    // Base callsign (SSID separate). signDefault auto-set from the keystore.
    void setIdentity(const QString &callsign, int ssid = 0);
    void start();                        // wire the TNC, emit 'ready'

public slots:
    void command(const QVariantMap &cmd);   // GUI -> engine

signals:
    // engine -> GUI (named engineEvent, not event, to avoid hiding QObject::event)
    void engineEvent(const QString &type, const QVariantMap &data);

private slots:
    void onFrame(const QString &source, const QString &dest,
                 const QStringList &path, const QByteArray &info);
    void onTncOpened();
    void onTncClosed();

private:
    // --- emit helpers ---
    void emitEvent(const QString &type, QVariantMap d = QVariantMap());

    // --- send path ---
    void rawSend(const QString &dest, const QString &payload);        // Packet build+sign+TX
    void sendPaced(const QString &dest, const QString &payload, bool urgent);
    void pacedAttempt(struct PacedState *st);                         // quiet-hold-off retry step

    // --- APRS interop (PLAN-aprs.md): hear the HTs on our frequency ---
    // APRS stations are guests, never mesh members: their frames reach
    // handleAprs only (events to the GUI), never processMessage, and their
    // calls never enter m_heard / beacons / routes.
    void handleAprs(const QString &src, const QString &dest, const QByteArray &info);
    void aprsRawSend(const QByteArray &info);        // plain AX.25 UI, tocall APZM25
    void aprsTick();                                 // message retry clock
    bool m_aprsOn = false;                           // operator switch, OFF by default
    struct AprsOut { QString to, text, id; int tries = 0; qint64 nextMs = 0; };
    QList<AprsOut> m_aprsOut;                        // sent, waiting for ack
    int     m_aprsSeq = 0;                           // message id counter {01..
    QTimer *m_aprsTimer = nullptr;

    // --- receive path ---
    void processMessage(const QString &fromStr, const QString &toCall,
                        const QString &message, const QString &verification,
                        const QByteArray &info);

    // --- numbered chat + gap recovery + QRT ---
    struct ChatHdr { QString origin, room, day; int seq = 0; QString text; qint64 sentMs = 0; };
    static bool parseChat(const QString &msg, ChatHdr &h);
    static QString todayUtc();                       // sender's UTC date, "MMDD"
    int  nextSeq(const QString &room);
    void loadSeq();
    void saveSeq() const;
    void holdFrame(const QString &mkey, const QByteArray &info);
    void handleChat(const QString &fromStr, const QString &toCall, const ChatHdr &h,
                    const QByteArray &info, const QString &verification);
    void noteMissing(const QString &skey, int seq, int beforeSeq, bool urgent);
    void armRequest(const QString &skey, int delayMs);
    void sendRequest(const QString &skey);
    void handleRequest(const QString &fromStr, const QString &toCall, const QString &body);
    void handleRequestEntry(const QString &toCall, const QString &entry);
    QList<int> dueSeqs(const QString &skey);         // numbers to ask for now (gives up the rest)
    void handleQrt(const QString &fromStr, const QString &body);
    void sendQrt();
    int    channelLoad();                    // frames heard in the last minute
    int    scaled(int ms);                   // a recovery delay, stretched when busy

    // --- pacing: slow down by design when the frequency gets busy ---
    enum class Chan { Normal, Busy, Congested };
    static int airMs(int infoBytes);          // estimated time on the air for a frame
    void   noteAir(int infoBytes, bool own, bool chat);
    double occupancy();                       // share of the window someone transmitted
    int    holesPerMin();                     // lines detected missing, last minute
    int    activeStations() const;            // heard in the last 2 minutes
    int    budgetMs();                        // own chat air allowed per window right now
    int    ownChatAirMs();                    // own chat air used in the window
    void   evaluateChannel();                 // state + slower/faster, every few seconds
    void   emitChannel();
    QString chanName() const;
    void   sendChatNow(const QString &to, const QString &text, const QString &qid, qint64 queuedAt);
    QByteArray buildFrame(const QString &payload) const;   // Mesh25 packet, signed unless a request
    void   markOnAir(const QByteArray &info);               // every line in a frame we sent
    void   pumpOutbox();

    // --- mesh ---
    QString buildMesh(const QString &id, int ttl, const QString &prio,
                      const QString &origin, const QString &dest,
                      const QString &path, const QString &inner) const;
    void noteMeshId(const QString &id);
    void requestKey(const QString &call);   // auto-fetch an unknown station's public key
    void emitKeyList();                      // emit the 'keys' event for the Keys window
    void relayNewKey(const QString &call, const QString &pub);  // gossip a newly-learned key

    // --- beacons ---
    void sendBeacon();
    void scheduleBeacon(int delayMs);
    // A station our last beacon did not list (heard directly, or learned from
    // the cluster peer): bring the next beacon forward so the net — and the
    // other band — see it in seconds, not a whole interval later.
    void nudgeBeacon(const QString &call);
    qint64 m_lastBeaconTs = 0;               // our last beacon went out
    QSet<QString> m_lastBeaconNeigh;         // the neighbours it listed
    // Each station's last beacon: who it hears (route learning + room relay).
    struct HeardList { qint64 ts = 0; QStringList calls; QString grid; };
    QHash<QString, HeardList> m_beaconHeard; // station (upper) -> its beaconed neighbours
    // Every grid we know: first-hand (the station's own beacon heard here) or
    // second-hand (a neighbour's beacon field 3, or gossip field 4). Feeds our
    // own beacon's fields 3/4 so positions cross any number of hops, and the
    // GUI map ("grid" event). First-hand is never downgraded by second-hand.
    struct KnownGrid { QString grid; qint64 ts = 0; bool firstHand = false; };
    QHash<QString, KnownGrid> m_gridTable;   // base call (upper) -> grid
    void learnGrid(const QString &call, const QString &grid, bool firstHand);
    int m_gossipCursor = 0;                  // round-robin over the table
    // Room relay for a hidden station: a room line heard directly from its
    // author is passed on (exact frame) when a station that hears US does not
    // hear the author (from the beacons). One copy: a copy heard first cancels.
    struct Trace { QString target; qint64 sentAt = 0; };
    QHash<QString, Trace> m_traces;          // traceroute id -> what we asked
    QHash<QString, qint64> m_roomRelayAt;    // line "origin|room|day|seq" -> when we planned it
    bool needsRoomRelay(const QString &origin) const;
    // Relay order by location: among the stations that hear origin, the one
    // farthest from it goes first (its copy covers the most new ground).
    // Returns our rank (0 = first), or -1 when our grid or origin's is unknown;
    // *ranked = how many stations could be ranked.
    int relayRank(const QString &origin, int *ranked = nullptr) const;
    void planRoomRelay(const QString &mkey, const QString &room, const QByteArray &info, const QString &origin);
    void startBeaconIfQueued();
    int  beaconIntervalMs();
    int  beaconSlotDelayMs() const;
    quint32 beaconPhase() const;

    // --- SAR objects: operator-placed evidence markers, shared on the air ---
    // Broadcast to OBJ once when placed; the FINDER re-announces one of its own
    // objects per beacon cycle (late joiners), a station in relay position
    // passes the exact signed frame on once (hidden stations), and a delete is
    // a tombstone so a later re-announce can never resurrect it.
    struct SarObj { QString id, category, type, foundBy, notes;
                    double lat = 0, lon = 0; qint64 ts = 0;
                    // Placed at THIS station → we re-announce it for late joiners.
                    // foundBy is only the finder LABEL (an ATAK user's callsign may
                    // not be a station on the net). Local flag, never on the wire.
                    bool mine = false; };
    QHash<QString, SarObj>  m_objects;     // id -> object (everyone's)
    QHash<QString, qint64>  m_objTombs;    // deleted id -> when
    QHash<QString, bool>    m_objRelay;    // armed relays; overhearing a copy stands down
    int  m_objAnnCursor = 0;               // own-object re-announce round robin
    void loadObjects();
    void saveObjects() const;
    void emitObjects();
    void txObject(const SarObj &o);
    void handleObject(const QString &fromStr, const QString &message, const QByteArray &info);
    void planObjRelay(const QString &key, const QString &fromStr, const QByteArray &info);
    void announceOwnObject();

    // --- cluster (PLAN-cluster.md): two rigs, two bands, ONE station ---
    // Frames cross the LAN bridge byte-identical (signatures stay valid) and
    // go on this band through the same paced path as a room relay. One rule
    // stops loops and double copies: the same bytes go on one band at most
    // once per window.
    bool m_clusterOn = false;
    QHash<QByteArray, qint64> m_clusterSeen;   // hash(frame bytes) -> last carried here
    QSet<QString> m_clusterHeard;              // stations known only through the peer
    QTimer *m_clusterRosterTimer = nullptr;    // debounced roster push to the peer
    static bool clusterBridgeable(const QString &message);
    bool clusterSeenRecently(const QByteArray &info, bool stamp);
    void clusterShare(const QString &source, const QString &dest,
                      const QString &message, const QByteArray &info);
    void clusterRx(const QVariantMap &d);        // a frame from the other band
    void clusterRosterRx(const QVariantMap &d);  // the other band's heard table
    void clusterRosterOut();
    void scheduleClusterRoster();

    // --- parking ---
    void loadParked();
    void saveParked() const;
    void maybePushParked(const QString &fullCall);   // host hears recipient → push held mail
    QStringList parkRecipients() const;
    void announceParked();
    void scheduleParkAnnounce();

    // --- helpers ---
    QString myAddr() const;                      // "CALL" or "CALL-SSID"
    bool    isMeAddr(const QString &dest) const; // AX.25 dest addresses us (call+ssid)
    static QString baseOf(const QString &call);  // strip SSID, upper
public:
    // Learned route from this station to dest: the relays in order (empty =
    // heard directly), or ok=false when no chain of fresh links leads there.
    // A link seen in the right direction is CONFIRMED; the reverse of a link
    // only seen the other way is ASSUMED (same-frequency links are almost
    // always two-way). Confirmed links are preferred; *confirmed tells whether
    // the whole route is confirmed.
    QStringList routeTo(const QString &dest, bool *ok = nullptr, bool *confirmed = nullptr) const;
    QVariantMap routesSnapshot() const;          // links + routes, for the Routes view
private:
    static int     ssidOf(const QString &call);
    static QString randId(const QString &prefix = QString());
    qint64  now() const { return QDateTime::currentMSecsSinceEpoch(); }

    // ================= state =================
    KissTnc           *m_tnc = nullptr;
    mesh25::Keystore  *m_ks  = nullptr;
    // IDENTITY — two distinct notions, deliberately separate:
    //   m_call  base callsign, no SSID. The SIGNING identity: one Ed25519 key
    //           per callsign, shared by all of that operator's stations, so a
    //           base and a mobile under one call verify against one key.
    //   m_addr  full AX.25 address (call, or call-SSID). The ROUTING identity:
    //           mesh origin/dest/path, loop prevention, parking and delivery
    //           all compare on this, so VA2OPS-1 (base, 24/7) and VA2OPS-2
    //           (mobile) are different stations to the mesh — which is normal
    //           amateur practice and MUST work.
    QString  m_call;                 // base callsign, upper
    QString  m_addr;                 // base callsign + SSID, upper
    int      m_ssid = 0;
    bool     m_signDefault = false;

    QSet<QString>          m_joined;          // rooms (CQ always)
    QHash<QString, qint64> m_heard;           // base callsign -> last-heard ms
    bool m_sentChat = false;                  // a numbered line went out this session (QRT has news)

    // Route learning (PLAN-routing.md, step 1 - passive, nothing new on the
    // air). DIRECTED links: "A>B" = B received a frame A transmitted. Links
    // can be one-way (cross-band digipeater, strong station vs weak HT), so
    // a route is only computed over links seen in the right direction.
    struct LinkInfo { qint64 last = 0; int count = 0; int fails = 0; };   // fails: DMs lost over it since last seen working
    QHash<QString, LinkInfo> m_links;         // "FROM>TO" (full addresses, upper)
    void noteLink(const QString &from, const QString &to);
    void noteLinkFail(const QString &from, const QString &to, const QString &why);   // route health
    void learnFromMesh(const QString &origin, const QStringList &path, const QString &heardFrom);
    void learnForward(const QString &dest, const QString &relays);   // from an ACK's path
    qint64                 m_lastHeardTs = 0; // channel-quiet tracking

    // pacing / TX budget
    int      m_txTokens = 6;
    QTimer  *m_refillTimer = nullptr;

    // mesh
    QSet<QString>              m_seenMeshIds;
    QHash<QString, QTimer *>   m_pendingForwards;   // id -> scheduled relay timer

    // mail
    QSet<QString> m_seenMailIds;

    // key exchange: throttle auto key-requests per callsign
    QHash<QString, qint64> m_keyRequested;
    QHash<QString, QStringList> m_keyFor;   // key we were asked to fetch -> who asked (we relay it)
    QSet<QString> m_gossiped;   // "dest>keyCall" pairs already relayed (avoid storms)

    // beacons
    QTimer  *m_beaconTimer = nullptr;
    bool     m_beaconEnabled = false;
    QString  m_beaconText = "QRV";
    QString  m_beaconGrid;
    QString  m_beaconPos;    // precise "lat;lon" (GPS/profile), "" = grid only
    int      m_beaconBaseMin = 15;
    bool     m_beaconGpsTime = false;

    // parking
    struct Parked { QString id, from, to, subject, body; qint64 ts; };
    QList<Parked> m_parkStore;
    bool          m_parkingEnabled = false;
    QTimer       *m_parkAnnounceTimer = nullptr;
    QHash<QString, qint64> m_lastPushed;   // parked id -> last proactive-push ms (throttle)

    // numbered chat — our own counters: room/DM -> last number sent on m_seqDay
    QString             m_seqDay;
    QHash<QString, int> m_seq;
    // what we heard from each station, per room and day ("origin|room|day")
    struct Stream {
        QString origin, room, day, channel, kind;
        int baseline = 0, highest = 0;
        QSet<int> got;
        QHash<int, int> missing;        // seq -> requests actually transmitted for it
        QHash<int, qint64> since;       // seq -> when the hole was noticed
        QTimer *timer = nullptr;
        bool shown = false;             // have we surfaced this stream to the GUI this session?
        QHash<int, quint32> fp;         // seq -> content fingerprint (send-time+text). A
                                        // DIFFERENT fingerprint on an already-seen seq means
                                        // the sender restarted its counter (reboot / reinstall
                                        // / new device) -> a new epoch, not a duplicate.
    };
    QHash<QString, Stream> m_streams;
    // The receive side of numbered chat survives a restart (battery change,
    // reboot): what was heard today is reloaded, so a hole that spans the
    // outage is still detected and asked for. Debounced save on change.
    void loadStreams();
    void saveStreams() const;
    void purgeLegacyState();            // one-time clean slate on a state-schema upgrade
    void scheduleStreamSave();
    QTimer *m_streamSaveTimer = nullptr;
    // original frames (signature intact) so we can answer a request: "origin|room|day|seq"
    struct Held { QByteArray info; qint64 ts; };
    QHash<QString, Held>   m_held;
    QHash<QString, qint64> m_lastOnAir;  // "origin|room|day|seq" -> last time it was on the air
    QSet<QString>          m_answering;  // resends we have scheduled
    QHash<QString, qint64> m_qrtSeen;    // station -> when its QRT was reported
    QList<qint64>          m_rxTimes;    // when each frame was heard (last minute)

    // pacing state
    struct AirRec { qint64 ts; int ms; bool own; bool chat; };
    QList<AirRec>  m_air;                 // every frame on the air, last window
    QList<qint64>  m_holes;               // when each hole was noticed
    Chan    m_chan = Chan::Normal;
    int     m_allowMs = 0;                // own chat air per window (self-paced)
    qint64  m_ownAirEnd = 0;              // our last frame is on the air until then
    qint64  m_lastCut = 0;                // last time our share was halved
    int     m_maxFrame = 250;             // largest frame this station's radio/TNC sends well
    QTimer *m_chanTimer = nullptr;
    QTimer *m_outTimer = nullptr;
    struct Queued { QString qid, to, text; qint64 at; int jitterMs = 0; int idleMs = 0; };
    void   sendChatLines(const QList<Queued> &lines);       // one frame, one signature
    QList<Queued>  m_outbox;              // chat lines held until the frequency clears

    // One-on-one (DM) delivery: every DM line is ACKed by the receiver; no
    // ACK in time -> the same line (same number, same signed frame) is sent
    // again, up to DM_MAX_RETRIES times, then reported not delivered. A DM
    // reached through a relay goes TO the relay, which forwards the exact
    // frame; the ACK comes back the same way, through the relay.
    QHash<QString, QString> m_dmVia;      // DM room (target) -> relay to send through
    struct DmPend { QString room, day, via; int seq = 0; int tries = 0; QTimer *timer = nullptr;
                    QTimer *hopTimer = nullptr; bool hopSeen = false; };   // via a relay: did it pass it on?
    QHash<QString, DmPend> m_dmPend;      // "room|day|seq" -> waiting for its ACK
    // DM lines we gave up on (✗): kept a while so a LATE ACK — the recipient
    // came back (battery change) and finally got the line, maybe recovered
    // over the cluster — still flips ✗ to "delivered (late)" instead of being
    // dropped. key "room|day|seq" -> when we gave up.
    QHash<QString, qint64> m_dmGaveUp;
    static constexpr qint64 DM_GAVEUP_KEEP_MS = 26LL * 3600 * 1000;
    void armDmTimer(const QString &key);
    void armHopTimer(const QString &key);   // implicit hop ACK: the relay must be heard passing it on
    void dmTimeout(const QString &key);
    // ACKs we owe, gathered for a moment so lines of one frame share one ACK.
    QHash<QString, QList<int>> m_ackOwed; // "origin|room|day|via" -> numbers
    QTimer *m_ackTimer = nullptr;
    void owe(const QString &origin, const QString &room, const QString &day, const QString &via, int seq);
    void flushAcks();
#ifdef MESH25_DRILL
    int m_dropPct = -1;                  // stress tests: % of incoming chat discarded
    // Route tests on a bench where every radio hears every other: frames
    // transmitted DIRECTLY by these stations are ignored, as if out of range
    // (copies relayed by someone else still get through). From MESH25_DEAF
    // ("CALL,CALL-1") or ~/.local/share/liaisonos/mesh25/drill-deaf.txt (one
    // per line); a call without SSID matches all its SSIDs.
    QStringList m_deaf;
    bool        m_deafLoaded = false;
    bool        isDeafTo(const QString &source);
#endif
};
