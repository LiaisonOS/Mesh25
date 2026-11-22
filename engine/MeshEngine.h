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

    // --- receive path ---
    void processMessage(const QString &fromStr, const QString &toCall,
                        const QString &message, const QString &verification);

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
    void startBeaconIfQueued();
    int  beaconIntervalMs();
    int  beaconSlotDelayMs() const;
    quint32 beaconPhase() const;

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
    QSet<QString> m_gossiped;   // "dest>keyCall" pairs already relayed (avoid storms)

    // beacons
    QTimer  *m_beaconTimer = nullptr;
    bool     m_beaconEnabled = false;
    QString  m_beaconText = "QRV";
    QString  m_beaconGrid;
    int      m_beaconBaseMin = 15;
    bool     m_beaconGpsTime = false;

    // parking
    struct Parked { QString id, from, to, subject, body; qint64 ts; };
    QList<Parked> m_parkStore;
    bool          m_parkingEnabled = false;
    QTimer       *m_parkAnnounceTimer = nullptr;
    QHash<QString, qint64> m_lastPushed;   // parked id -> last proactive-push ms (throttle)
};
