//
// Author : Sylvain Deguire (VA2OPS)
//
#include "CotBridge.h"
#include "MeshEngine.h"
#include "TakIdentity.h"
#include "ObjectManagerDialog.h"

#include <QFileInfo>

#include <QDebug>
// Temporary field diagnostic → run from a terminal and grep MESH25COT. Remove once solid.
#define COTLOG(...) qWarning().noquote() << "MESH25COT" << __VA_ARGS__

#include <QCryptographicHash>
#include <QDateTime>
#include <QHostAddress>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <utility>

CotBridge::CotBridge(QObject *parent) : QObject(parent)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &CotBridge::refresh);
}

void CotBridge::setPort(int port)
{
    m_takPort = (port > 0 && port < 65536) ? port : kDefaultPort;
}

bool CotBridge::isListening() const
{
    return m_takServer != nullptr;
}

void CotBridge::setEnabled(bool on)
{
    if (m_enabled == on) return;
    m_enabled = on;

    // Tear down whatever is open, then rebuild from scratch. Destroy the server
    // SYNCHRONOUSLY (not deleteLater) so its port is freed before a rebind —
    // otherwise a quick off→on leaves the old socket holding the port ("in use").
    m_timer->stop();
    if (m_takServer) { m_takServer->close(); delete m_takServer; m_takServer = nullptr; }
    for (QTcpSocket *c : m_takClients) c->abort();
    m_takClients.clear();
    emit clientsChanged();

    if (!on) { emit statusChanged("ATAK bridge off"); return; }

    // Local TAK SERVER. ATAK/WinTAK devices on the LAN plug in here and stream
    // their chat (All Chat Rooms) to us over ONE TLS link; we stream markers +
    // GeoChat back. ATAK FORCES SSL on TAK-server connections, so the identity
    // TakIdentity generates (and re-mints when the station's address changes)
    // is what lets devices connect — fully offline, no infrastructure.
    m_takServer = new QSslServer(this);
    QString idErr;
    if (TakIdentity::ensure(&idErr)) {
        QSslConfiguration cfg = QSslConfiguration::defaultConfiguration();
        // Serve the full chain (leaf + Mesh25-CA): ATAK validates the leaf
        // against the CA it imported from the truststore.
        cfg.setLocalCertificateChain(
            QSslCertificate::fromData(TakIdentity::certChainPem(), QSsl::Pem));
        cfg.setPrivateKey(QSslKey(TakIdentity::keyPem(), QSsl::Rsa, QSsl::Pem));
        cfg.setPeerVerifyMode(QSslSocket::VerifyNone);   // accept any client cert without checking
        m_takServer->setSslConfiguration(cfg);
    } else {
        emit inboundNote("TAK TLS identity: " + idErr);
        delete m_takServer; m_takServer = nullptr;
        m_enabled = false;
        emit statusChanged("ATAK bridge off (no TLS identity)");
        return;
    }
    connect(m_takServer, &QTcpServer::newConnection, this, &CotBridge::onTakConnection);
    // QSslServer may surface the (post-handshake) socket via pendingConnectionAvailable
    // rather than newConnection depending on Qt build — catch both so onTakConnection
    // always runs and the keepalive actually starts.
    connect(m_takServer, &QTcpServer::pendingConnectionAvailable, this, &CotBridge::onTakConnection);
    connect(m_takServer, &QSslServer::startedEncryptionHandshake, this,
            [this](QSslSocket *){ emit inboundNote("ATAK: TLS handshake…"); });
    connect(m_takServer, &QSslServer::errorOccurred, this,
            [this](QSslSocket *, QAbstractSocket::SocketError e){
                emit inboundNote("TAK TLS socket error " + QString::number(int(e))); });
    connect(m_takServer, &QSslServer::sslErrors, this,
            [this](QSslSocket *, const QList<QSslError> &errs){
                for (const QSslError &er : errs) emit inboundNote("TAK TLS: " + er.errorString()); });

    if (!m_takServer->listen(QHostAddress::Any, quint16(m_takPort))) {
        emit inboundNote("TAK server :" + QString::number(m_takPort) + " busy — "
                         + m_takServer->errorString());
        delete m_takServer; m_takServer = nullptr;
        m_enabled = false;
        emit statusChanged("ATAK bridge off (port busy)");
        return;
    }
    emit statusChanged("ATAK bridge on — TAK server (TLS) listening on port "
                       + QString::number(m_takPort));
}

void CotBridge::setStations(const QVariantList &stations)
{
    m_stations = stations;
    if (!m_takClients.isEmpty()) refresh();         // a station appeared / moved → push
}

void CotBridge::setLocal(const QVariantMap &me)
{
    m_local = me;
}

// The ACTIVE object library (organization-customized or built-in), reloaded
// whenever its file changes — the Object Library manager may edit it live.
const mesh25::SarCatalogData &CotBridge::sarCatalog()
{
    const QString path = ObjectManagerDialog::catalogPath();
    const QFileInfo fi(path);
    const QDateTime mt = fi.exists() ? fi.lastModified() : QDateTime();
    if (!m_sarCatLoaded || mt != m_sarCatSeen) {
        m_sarCat = mesh25::sarLoadCatalog(path);
        m_sarCatSeen = mt;
        m_sarCatLoaded = true;
    }
    return m_sarCat;
}

void CotBridge::setObjects(const QVariantList &objs)
{
    // An object that just DISAPPEARED was deleted net-wide: force-delete its
    // marker in ATAK too, instead of letting it sit until stale. One born in
    // ATAK is deleted under its ORIGINAL uid (we never echoed a copy).
    QSet<QString> nowIds;
    for (const QVariant &v : objs) nowIds.insert(v.toMap().value("id").toString());
    for (const QString &gone : std::as_const(m_knownObjIds)) {
        if (nowIds.contains(gone)) continue;
        QString uid = m_uidPrefix + "OBJ-" + gone;
        if (m_atakIds.remove(gone)) {
            uid.clear();
            for (auto it = m_atakObjId.begin(); it != m_atakObjId.end(); ++it)
                if (it.value() == gone) { uid = it.key(); m_atakObjId.erase(it); break; }
        }
        if (!uid.isEmpty()) sendDeleteEvent(uid);
    }
    m_knownObjIds = nowIds;
    m_objects = objs;
    if (!m_takClients.isEmpty()) refresh();         // an object appeared/died → push
}

int CotBridge::ceForGrid(const QString &grid)
{
    switch (grid.trimmed().size()) {
        case 4:  return 100000;     // 2° × 1°
        case 8:  return 400;        // ~650 × 460 m
        case 6:  default: return 4000;   // ~6.5 × 4.6 km
    }
}

void CotBridge::refresh()
{
    if (m_takClients.isEmpty()) return;             // nobody listening
    // Heard stations (locator-grade position → estimated, larger ce).
    for (const QVariant &v : m_stations) {
        const QVariantMap s = v.toMap();
        const QString call = s.value("call").toString();
        if (call.isEmpty()) continue;
        const QString grid = s.value("grid").toString();
        const QString comment = s.value("comment").toString();
        QString remarks = "Mesh25 · " + grid;
        if (!comment.isEmpty()) remarks += " · " + comment;
        sendEvent(call, s.value("lat").toDouble(), s.value("lon").toDouble(),
                  ceForGrid(grid), /*gps=*/false, remarks);
    }
    // Local station.
    if (m_sendLocal && !m_local.isEmpty()) {
        const QString call = m_local.value("call").toString();
        if (!call.isEmpty() && call.toUpper() != "N0CALL") {
            const bool gps = m_local.value("hasFix").toBool();
            const QString grid = m_local.value("grid").toString();
            sendEvent(call, m_local.value("lat").toDouble(), m_local.value("lon").toDouble(),
                      gps ? 50 : ceForGrid(grid), gps,
                      gps ? QStringLiteral("Mesh25 · this station · GPS")
                          : ("Mesh25 · this station · " + grid));
        }
    }
    // SAR objects (evidence markers placed over Mesh25): unknown-ground points,
    // named by what was found. They re-send with every refresh, so they never
    // go stale on the TAK side while the bridge is up.
    for (const QVariant &v : m_objects)
        sendObjectEvent(v.toMap());
    // Heartbeat so ATAK ALWAYS receives bytes — even with no marker to send —
    // and never declares a "data reception timeout". t-x-c-t = CoT ping.
    const QString now = QDateTime::currentDateTimeUtc().toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    const QString stale = QDateTime::currentDateTimeUtc().addSecs(60)
                              .toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    writeToTak(("<event version=\"2.0\" uid=\"MESH25-keepalive\" type=\"t-x-c-t\" how=\"m-g\""
                " time=\"" + now + "\" start=\"" + now + "\" stale=\"" + stale + "\">"
                "<point lat=\"0\" lon=\"0\" hae=\"9999999\" ce=\"9999999\" le=\"9999999\"/>"
                "<detail/></event>").toUtf8());
}

void CotBridge::sendEvent(const QString &call, double lat, double lon, int ce,
                          bool gps, const QString &remarks)
{
    if (lat == 0.0 && lon == 0.0) return;           // no position → no marker
    const QString now   = QDateTime::currentDateTimeUtc().toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    const QString stale = QDateTime::currentDateTimeUtc().addSecs(m_staleMin * 60)
                              .toString("yyyy-MM-ddThh:mm:ss.zzzZ");

    QByteArray xml;
    QXmlStreamWriter w(&xml);                        // escapes every value properly
    w.writeStartDocument();
    w.writeStartElement("event");
    w.writeAttribute("version", "2.0");
    w.writeAttribute("uid", m_uidPrefix + call.toUpper());
    w.writeAttribute("type", m_cotType);
    w.writeAttribute("how", gps ? "m-g" : "h-e");   // GPS vs estimated-from-locator
    w.writeAttribute("time", now);
    w.writeAttribute("start", now);
    w.writeAttribute("stale", stale);
    w.writeEmptyElement("point");
    w.writeAttribute("lat", QString::number(lat, 'f', 6));
    w.writeAttribute("lon", QString::number(lon, 'f', 6));
    w.writeAttribute("hae", "9999999.0");
    w.writeAttribute("ce", QString::number(ce));
    w.writeAttribute("le", "9999999.0");
    w.writeStartElement("detail");
    w.writeEmptyElement("contact");
    w.writeAttribute("callsign", call);
    w.writeEmptyElement("__group");
    w.writeAttribute("name", m_team);
    w.writeAttribute("role", "Team Member");
    w.writeTextElement("remarks", remarks);
    w.writeEndElement();                            // detail
    w.writeEndElement();                            // event
    w.writeEndDocument();

    writeToTak(xml);                                // live stream to the connected TAK devices
}

// One SAR object → one CoT marker. Type a-u-G (unknown, ground) so ATAK draws a
// neutral point — these are found THINGS, not stations. The uid rides on the
// Mesh25 object id, so every refresh UPDATES the same marker instead of
// stacking a new one.
void CotBridge::sendObjectEvent(const QVariantMap &o)
{
    const double lat = o.value("lat").toDouble(), lon = o.value("lon").toDouble();
    if (lat == 0.0 && lon == 0.0) return;
    const QString id   = o.value("id").toString();
    if (m_atakIds.contains(id)) return;             // born in THIS ATAK — it has the original
    const QString typ  = o.value("type").toString();
    const QString cat  = o.value("category").toString();
    const QString who  = o.value("foundBy").toString();
    const QString note = o.value("notes").toString();
    const QString when = QDateTime::fromMSecsSinceEpoch((qint64) o.value("ts").toDouble())
                             .toUTC().toString("yyyy-MM-dd hh:mm") + "Z";
    const QString now   = QDateTime::currentDateTimeUtc().toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    const QString stale = QDateTime::currentDateTimeUtc().addSecs(m_staleMin * 60)
                              .toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    QString remarks = "Mesh25 SAR object · " + cat + " / " + typ
                    + " · found by " + who + " · " + when;
    if (!note.isEmpty()) remarks += " · " + note;

    QByteArray xml;
    QXmlStreamWriter w(&xml);                       // escapes every value properly
    w.writeStartDocument();
    w.writeStartElement("event");
    w.writeAttribute("version", "2.0");
    w.writeAttribute("uid", m_uidPrefix + "OBJ-" + id);
    w.writeAttribute("type", "a-u-G");
    w.writeAttribute("how", "h-e");                 // hand-entered
    w.writeAttribute("time", now);
    w.writeAttribute("start", now);
    w.writeAttribute("stale", stale);
    w.writeEmptyElement("point");
    w.writeAttribute("lat", QString::number(lat, 'f', 6));
    w.writeAttribute("lon", QString::number(lon, 'f', 6));
    w.writeAttribute("hae", "9999999.0");
    w.writeAttribute("ce", "10");
    w.writeAttribute("le", "9999999.0");
    w.writeStartElement("detail");
    w.writeEmptyElement("contact");
    w.writeAttribute("callsign", typ + " (" + who + ")");
    // Catalog icon: a device that imported our iconset draws the real symbol;
    // the a-u-G event type stays as the fallback for one that did not.
    const QString icon = mesh25::sarIconPath(sarCatalog(), cat, typ);
    if (!icon.isEmpty()) {
        w.writeEmptyElement("usericon");
        w.writeAttribute("iconsetpath", icon);
    }
    w.writeTextElement("remarks", remarks);
    w.writeEndElement();                            // detail
    w.writeEndElement();                            // event
    w.writeEndDocument();

    writeToTak(xml);
}

// A TAK device plugged into our LOCAL TAK SERVER. One TLS link carries the chat
// its operator types. That chat goes on the air as OUR OWN identity — a normal
// signed message, no "[TAK]" tag, no messaging yourself.
void CotBridge::onTakConnection()
{
    while (m_takServer && m_takServer->hasPendingConnections()) {
        QTcpSocket *c = m_takServer->nextPendingConnection();
        m_takClients << c;
        COTLOG("TAK connect from" << c->peerAddress().toString());
        emit inboundNote("✓ TAK device connected (" + c->peerAddress().toString() + ")");
        emit clientsChanged();
        m_timer->start(m_refreshS * 1000);          // keepalive: feed ATAK so it won't time out
        refresh();                                  // push our station(s) immediately
        auto *buf = new QByteArray();
        auto *lastType = new QString();             // de-dup repeated SA so we don't spam
        connect(c, &QTcpSocket::readyRead, this, [this, c, buf, lastType] {
            buf->append(c->readAll());
            // ATAK speaking TAK Protocol (protobuf) starts with 0xBF; we read XML.
            if (!buf->isEmpty() && quint8(buf->at(0)) == 0xBF) {
                if (!m_warnedProtobuf) { m_warnedProtobuf = true;
                    emit inboundNote("ATAK is streaming protobuf, not XML — set its server "
                                     "pref to CoT/XML (or we add protobuf later)."); }
                buf->clear();
                return;
            }
            int end;
            while ((end = buf->indexOf("</event>")) >= 0) {
                const QByteArray ev = buf->left(end + 8);
                buf->remove(0, end + 8);
                // VISIBLE: show what ATAK actually streams, so we can see chat arrive.
                const int tp = ev.indexOf("type=\"");
                QString type = QStringLiteral("?");
                if (tp >= 0) { const int q = ev.indexOf('"', tp + 6);
                               if (q > tp + 6) type = QString::fromUtf8(ev.mid(tp + 6, q - tp - 6)); }
                if (type != *lastType) { *lastType = type;
                    emit inboundNote("ATAK event: " + type + " (" + QString::number(ev.size()) + " B)"); }
                handleInboundCot(ev);
            }
        });
        connect(c, &QTcpSocket::disconnected, this, [this, c, buf, lastType] {
            m_takClients.removeAll(c); delete buf; delete lastType; c->deleteLater();
            if (m_takClients.isEmpty()) m_timer->stop();
            emit inboundNote("TAK device disconnected");
            emit clientsChanged();
        });
    }
}

// Filter + relay one CoT event (from the server stream) to RF. The device's
// operator typed it, so it goes out as OUR OWN chat — the station and the
// tablet are the same human.
void CotBridge::handleInboundCot(const QByteArray &xml)
{
    if (xml.isEmpty()) return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    // TAK Protocol (protobuf) — magic 0xBF. Do not decode; hint once.
    if (quint8(xml.at(0)) == 0xBF) {
        if (!m_warnedProtobuf) {
            m_warnedProtobuf = true;
            emit inboundNote("ATAK is sending TAK Protocol. Set its output to XML (CoT).");
        }
        return;
    }

    // A point the ATAK operator PLACED (or deleted) → a Mesh25 SAR object. The
    // device's own position beacon and our own echoes never pass parseMarker.
    {
        QString mUid, mType, mName, mRemarks, mPlacer, mIcon, mDel;
        double mLat = 0, mLon = 0;
        if (parseMarker(xml, &mUid, &mType, &mLat, &mLon, &mName, &mRemarks, &mPlacer,
                        &mIcon, &mDel)) {
            if (!mDel.isEmpty()) {                  // marker deleted in ATAK
                // Ours (MESH25-OBJ-…) or one we ingested → delete it net-wide.
                QString objId;
                const QString objPrefix = m_uidPrefix + "OBJ-";
                if (mDel.startsWith(objPrefix)) objId = mDel.mid(objPrefix.size());
                else objId = m_atakObjId.take(mDel);
                if (!objId.isEmpty() && m_engine) {
                    m_atakIds.remove(objId);
                    QMetaObject::invokeMethod(m_engine, [eng = m_engine, objId]{
                        eng->command(QVariantMap{ {"type", "object-del"}, {"id", objId} });
                    }, Qt::QueuedConnection);
                    emit inboundNote("⌖ ATAK deleted a marker → SAR object deleted net-wide");
                }
            } else {
                ingestMarker(mUid, mType, mLat, mLon, mName, mRemarks, mPlacer, mIcon);
            }
            return;
        }
    }

    QString sender, text, uid;
    if (!parseGeoChat(xml, &sender, &text, &uid)) {              // not GeoChat / malformed
        COTLOG("not-geochat, dropped");
        return;
    }
    COTLOG("geochat from" << sender << "uid" << uid << "text" << text);
    if (!sender.isEmpty()) m_atakCall = sender;     // learn the ATAK callsign

    // Loop guard: never re-send our own echoes (uid "GeoChat.MESH25-…").
    if (uid.contains("GeoChat." + m_uidPrefix)) return;
    // de-dup (10-minute window).
    for (auto it = m_seenUids.begin(); it != m_seenUids.end(); ) {
        if (nowMs - it.value() > 600000) it = m_seenUids.erase(it); else ++it;
    }
    if (!uid.isEmpty()) {
        if (m_seenUids.contains(uid)) return;
        m_seenUids.insert(uid, nowMs);
    }
    text = text.simplified();
    if (text.isEmpty()) return;
    if (text.size() > m_inMaxChars) text = text.left(m_inMaxChars - 1) + QStringLiteral("…");

    // Send on RF through the engine. The engine's own outbox paces it, so what
    // the operator types in ATAK is not throttled here.
    if (!m_identityValid || !m_engine) {
        emit inboundNote("TAK msg blocked: set your callsign first");
        return;
    }
    // Put it on RF as OUR OWN chat, plain, to the room. Remember it briefly so
    // our RF→ATAK echo doesn't bounce it back.
    m_recentSelf.insert(text.trimmed(), nowMs);
    const QString line = text;
    const QString room = m_inRoom;
    QMetaObject::invokeMethod(m_engine, [eng = m_engine, room, line]{
        eng->command(QVariantMap{ {"type", "tx"}, {"to", room}, {"text", line} });
    }, Qt::QueuedConnection);
    emit inboundNote("↑ ATAK → air: " + line);
}

// Accept ONLY CoT GeoChat (type b-t-f). Returns false on anything else.
bool CotBridge::parseGeoChat(const QByteArray &xml, QString *sender,
                             QString *text, QString *uid) const
{
    QXmlStreamReader r(xml);
    bool isChat = false, inRemarks = false;
    QString evUid, chatSender, linkUid, remarks;
    while (!r.atEnd() && !r.hasError()) {
        const auto t = r.readNext();
        if (t == QXmlStreamReader::StartElement) {
            const QStringView name = r.name();
            if (name == u"event") {
                const auto a = r.attributes();
                if (a.value("type").toString() != QLatin1String("b-t-f")) return false;
                isChat = true;
                evUid = a.value("uid").toString();
            } else if (name == u"__chat") {
                chatSender = r.attributes().value("senderCallsign").toString();
            } else if (name == u"link") {
                linkUid = r.attributes().value("uid").toString();
            } else if (name == u"remarks") {
                inRemarks = true;
            }
        } else if (t == QXmlStreamReader::Characters && inRemarks) {
            remarks += r.text().toString();
        } else if (t == QXmlStreamReader::EndElement && r.name() == u"remarks") {
            inRemarks = false;
        }
    }
    if (r.hasError() || !isChat) return false;
    *sender = (chatSender.isEmpty() ? linkUid : chatSender).trimmed().toUpper();
    *text   = remarks.trimmed();
    *uid    = evUid;
    return true;
}

// One inbound CoT event → is it a map marker the ATAK operator PLACED, or a
// delete of one? The device's own position beacon (PLI) carries <takv> — that
// is the phone itself, not a find — and our own markers carry the MESH25- uid
// prefix; both are rejected. True for a placed marker (uid/type/pos/name/remarks
// filled) or a marker delete (delUid filled); false for everything else.
bool CotBridge::parseMarker(const QByteArray &xml, QString *uid, QString *cotType,
                            double *lat, double *lon, QString *name,
                            QString *remarks, QString *placer, QString *iconPath,
                            QString *delUid) const
{
    QXmlStreamReader r(xml);
    QString evUid, evType, linkUid, callsign, rem, creatorCall, parentCall, iconp;
    double la = 0, lo = 0;
    bool hasTakv = false, inRemarks = false, havePoint = false;
    while (!r.atEnd() && !r.hasError()) {
        const auto t = r.readNext();
        if (t == QXmlStreamReader::StartElement) {
            const QStringView n = r.name();
            if (n == u"event") {
                const auto a = r.attributes();
                evUid  = a.value("uid").toString();
                evType = a.value("type").toString();
            } else if (n == u"point") {
                la = r.attributes().value("lat").toDouble();
                lo = r.attributes().value("lon").toDouble();
                havePoint = true;
            } else if (n == u"contact") {
                callsign = r.attributes().value("callsign").toString();
            } else if (n == u"takv") {
                hasTakv = true;
            } else if (n == u"link") {
                const auto a = r.attributes();
                if (linkUid.isEmpty()) linkUid = a.value("uid").toString();
                if (parentCall.isEmpty())
                    parentCall = a.value("parent_callsign").toString();
            } else if (n == u"creator") {           // newer ATAK: who made the marker
                creatorCall = r.attributes().value("callsign").toString();
            } else if (n == u"usericon") {          // which palette icon it wears
                iconp = r.attributes().value("iconsetpath").toString();
            } else if (n == u"remarks") {
                inRemarks = true;
            }
        } else if (t == QXmlStreamReader::Characters && inRemarks) {
            rem += r.text().toString();
        } else if (t == QXmlStreamReader::EndElement && r.name() == u"remarks") {
            inRemarks = false;
        }
    }
    if (r.hasError() || evUid.isEmpty()) return false;
    if (evUid.startsWith(m_uidPrefix) || evUid.contains("GeoChat.")) return false;
    if (evType == QLatin1String("t-x-d-d")) {       // ATAK deleted a marker
        if (linkUid.isEmpty()) return false;
        *delUid = linkUid;
        return true;
    }
    if (hasTakv) return false;                      // device PLI, not a placed point
    const bool marker = evType.startsWith(QLatin1String("a-"))
                     || evType == QLatin1String("b-m-p-s-m");   // ATAK "dot" marker
    if (!marker || !havePoint || (la == 0.0 && lo == 0.0)) return false;
    *uid = evUid; *cotType = evType;
    *lat = la; *lon = lo;
    *name = callsign.trimmed();
    *remarks = rem.trimmed();
    *placer = (creatorCall.isEmpty() ? parentCall : creatorCall).trimmed();
    *iconPath = iconp;
    return true;
}

// A marker placed in ATAK → a Mesh25 SAR object (category ATAK, type = the name
// the operator typed, notes = their remarks), so it travels on RF like one of
// ours. The object id is a HASH of the marker (uid + position + name): the same
// marker replayed by a TAK client is idempotent (the engine ignores a known id),
// while a moved or renamed marker becomes a fresh id — the previous one is then
// deleted net-wide. We never echo these back to this ATAK: it has the original.
void CotBridge::ingestMarker(const QString &uid, const QString &cotType,
                             double lat, double lon,
                             const QString &name, const QString &remarks,
                             const QString &placer, const QString &iconPath)
{
    if (!m_engine) return;
    const QByteArray key = (uid + "|" + QString::number(lat, 'f', 5) + "|"
                            + QString::number(lon, 'f', 5) + "|" + name).toUtf8();
    const QString id = "atk-" + QString::fromLatin1(
        QCryptographicHash::hash(key, QCryptographicHash::Md5).toHex().left(12));
    const QString prev = m_atakObjId.value(uid);
    if (prev == id) return;                         // same marker replayed → nothing to do
    QString kind = QStringLiteral("Marker");        // affiliation, if the name box was left empty
    if      (cotType.startsWith(QLatin1String("a-h"))) kind = QStringLiteral("Hostile point");
    else if (cotType.startsWith(QLatin1String("a-n"))) kind = QStringLiteral("Neutral point");
    else if (cotType.startsWith(QLatin1String("a-u"))) kind = QStringLiteral("Unknown point");
    else if (cotType.startsWith(QLatin1String("a-f"))) kind = QStringLiteral("Friendly point");
    QString typ = name.isEmpty() ? kind : name;
    QString category = QStringLiteral("ATAK");
    QString notes = remarks;
    // Placed from OUR iconset palette in ATAK → a proper catalog object, the
    // same category/type as one placed in Mesh25; a renamed marker keeps the
    // operator's name in the notes. Any other icon → category "ATAK".
    QString cCat, cTyp;
    if (!iconPath.isEmpty() && mesh25::sarFromIconPath(sarCatalog(), iconPath, &cCat, &cTyp)) {
        category = cCat;
        if (!name.isEmpty() && name.compare(cTyp, Qt::CaseInsensitive) != 0)
            notes = notes.isEmpty() ? name : (name + " · " + notes);
        typ = cTyp;
    }
    // Credit the FINDER: the ATAK callsign that placed the marker (its
    // creator/parent_callsign), else the one learned from its chat; empty →
    // the engine credits this station.
    const QString foundBy = (placer.isEmpty() ? m_atakCall : placer).toUpper();
    if (!prev.isEmpty()) {                          // marker moved/renamed → replace
        QMetaObject::invokeMethod(m_engine, [eng = m_engine, prev]{
            eng->command(QVariantMap{ {"type", "object-del"}, {"id", prev} });
        }, Qt::QueuedConnection);
    }
    m_atakObjId.insert(uid, id);
    m_atakIds.insert(id);
    // "objtype": the engine command's own selector already uses the "type" key.
    QMetaObject::invokeMethod(m_engine, [eng = m_engine, id, typ, category, lat, lon,
                                         notes, foundBy]{
        eng->command(QVariantMap{ {"type", "object-add"}, {"id", id},
                                  {"category", category},
                                  {"objtype", typ}, {"foundBy", foundBy},
                                  {"lat", lat}, {"lon", lon}, {"notes", notes} });
    }, Qt::QueuedConnection);
    emit inboundNote("⌖ ATAK marker → SAR object on RF: " + typ
                     + (foundBy.isEmpty() ? QString() : " (by " + foundBy + ")"));
}

// Tell connected TAK devices to REMOVE a marker right now (ATAK "force delete"
// tasking) instead of waiting for it to go stale.
void CotBridge::sendDeleteEvent(const QString &targetUid)
{
    const QString now   = QDateTime::currentDateTimeUtc().toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    const QString stale = QDateTime::currentDateTimeUtc().addSecs(60)
                              .toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    QByteArray xml;
    QXmlStreamWriter w(&xml);
    w.writeStartDocument();
    w.writeStartElement("event");
    w.writeAttribute("version", "2.0");
    w.writeAttribute("uid", targetUid + "-del");
    w.writeAttribute("type", "t-x-d-d");
    w.writeAttribute("how", "m-g");
    w.writeAttribute("time", now);
    w.writeAttribute("start", now);
    w.writeAttribute("stale", stale);
    w.writeEmptyElement("point");
    w.writeAttribute("lat", "0");
    w.writeAttribute("lon", "0");
    w.writeAttribute("hae", "9999999.0");
    w.writeAttribute("ce", "9999999.0");
    w.writeAttribute("le", "9999999.0");
    w.writeStartElement("detail");
    w.writeEmptyElement("link");
    w.writeAttribute("uid", targetUid);
    w.writeAttribute("relation", "p-p");
    w.writeAttribute("type", "none");
    w.writeEmptyElement("__forcedelete");
    w.writeEndElement();                            // detail
    w.writeEndElement();                            // event
    w.writeEndDocument();

    writeToTak(xml);
}

// RF chat heard → a GeoChat CoT event so TAK users see it in "All Chat Rooms".
// Outbound only; the UID carries the MESH25- prefix so the inbound loop guard
// never sends it back to RF.
void CotBridge::sendChat(const QString &sender, const QString &text)
{
    if (m_takClients.isEmpty() || sender.isEmpty() || text.trimmed().isEmpty()) return;
    // Loop guard: if this is the echo of a line the operator just typed in ATAK (we
    // already TX'd it), don't send it back to ATAK — they already see it.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_recentSelf.begin(); it != m_recentSelf.end(); )
        if (nowMs - it.value() > 20000) it = m_recentSelf.erase(it); else ++it;
    if (m_recentSelf.contains(text.trimmed())) { m_recentSelf.remove(text.trimmed()); return; }

    // Place the chat at the sender's known position, else our own (else nowhere).
    double lat = 0, lon = 0; bool havePos = false;
    for (const QVariant &v : m_stations) {
        const QVariantMap s = v.toMap();
        if (s.value("call").toString().compare(sender, Qt::CaseInsensitive) == 0) {
            lat = s.value("lat").toDouble(); lon = s.value("lon").toDouble(); havePos = true; break;
        }
    }
    if (!havePos && !m_local.isEmpty()) {
        lat = m_local.value("lat").toDouble(); lon = m_local.value("lon").toDouble();
        havePos = (lat != 0.0 || lon != 0.0);
    }

    const QString now   = QDateTime::currentDateTimeUtc().toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    const QString stale = QDateTime::currentDateTimeUtc().addSecs(300)
                              .toString("yyyy-MM-ddThh:mm:ss.zzzZ");
    const QString uid   = "GeoChat." + m_uidPrefix + sender.toUpper() + ".All Chat Rooms."
                          + QUuid::createUuid().toString(QUuid::WithoutBraces);

    QByteArray xml;
    QXmlStreamWriter w(&xml);
    w.writeStartDocument();
    w.writeStartElement("event");
    w.writeAttribute("version", "2.0");
    w.writeAttribute("uid", uid);
    w.writeAttribute("type", "b-t-f");              // GeoChat
    w.writeAttribute("how", "h-g-i-g-o");
    w.writeAttribute("time", now);
    w.writeAttribute("start", now);
    w.writeAttribute("stale", stale);
    w.writeEmptyElement("point");
    w.writeAttribute("lat", QString::number(lat, 'f', 6));
    w.writeAttribute("lon", QString::number(lon, 'f', 6));
    w.writeAttribute("hae", "9999999.0");
    w.writeAttribute("ce", havePos ? "4000" : "9999999.0");
    w.writeAttribute("le", "9999999.0");
    w.writeStartElement("detail");
    w.writeStartElement("__chat");
    w.writeAttribute("parent", "RootContactGroup");
    w.writeAttribute("groupOwner", "false");
    w.writeAttribute("chatroom", "All Chat Rooms");
    w.writeAttribute("id", "All Chat Rooms");
    w.writeAttribute("senderCallsign", sender);
    w.writeEmptyElement("chatgrp");
    w.writeAttribute("uid0", sender);
    w.writeAttribute("uid1", "All Chat Rooms");
    w.writeAttribute("id", "All Chat Rooms");
    w.writeEndElement();                            // __chat
    w.writeEmptyElement("link");
    w.writeAttribute("uid", m_uidPrefix + sender.toUpper());
    w.writeAttribute("type", m_cotType);
    w.writeAttribute("relation", "p-p");
    w.writeStartElement("remarks");
    w.writeAttribute("source", "Mesh25");
    w.writeAttribute("to", "All Chat Rooms");
    w.writeAttribute("time", now);
    w.writeCharacters(text);
    w.writeEndElement();                            // remarks
    w.writeEndElement();                            // detail
    w.writeEndElement();                            // event
    w.writeEndDocument();

    writeToTak(xml);
}

// Push one CoT event to every connected TAK device. A stream is concatenated
// <event>…</event>, so strip the XML prolog and newline-terminate.
void CotBridge::writeToTak(const QByteArray &xml)
{
    if (m_takClients.isEmpty()) return;
    QByteArray ev = xml;
    const int p = ev.indexOf("?>");
    if (ev.startsWith("<?xml") && p >= 0) ev = ev.mid(p + 2);
    ev = ev.trimmed();
    ev.append('\n');
    for (QTcpSocket *c : m_takClients)
        if (c->state() == QAbstractSocket::ConnectedState) c->write(ev);
}
