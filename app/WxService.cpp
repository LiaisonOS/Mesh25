//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : WX room service implementation (PLAN-wx.md). The feed handling
//           is a port of the field-proven LinBPQ BBS wx app (bbs-node/wx.py):
//           EC citypage XML warnings (walking the hour directories back),
//           NWS alerts/active?point=, and the hf_optimize() text shrinker.
//

#include "WxService.h"
#include "Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QXmlStreamReader>

// Generic client name on purpose: NWS asks automated clients to identify
// themselves, and this identifies the APP, not the operator.
static const char *kUserAgent = "Mesh25-WX/1.0 (LiaisonOS)";

// One alert = one line = (usually) one frame. The engine's info cap is 250
// and the chat header eats some of it; 180 for the whole line keeps clear.
static const int kMaxLine = 180;

static qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

WxService::WxService(QObject *parent)
    : QObject(parent)
{
    m_nam.setTransferTimeout(20000);
    connect(&m_nam, &QNetworkAccessManager::finished, this, &WxService::onFinished);

    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &WxService::pollNow);
    m_pendTimer = new QTimer(this);
    m_pendTimer->setInterval(2000);
    connect(m_pendTimer, &QTimer::timeout, this, &WxService::pendTick);

    loadConfig();
    loadPlaces();
    loadState();

    m_pollTimer->setInterval(m_pollMin * 60 * 1000);
    if (m_enabled) {
        m_pollTimer->start();
        QTimer::singleShot(5000, this, &WxService::pollNow);  // let the TNC settle
    }
}

// ---------------------------------------------------------------- settings

void WxService::loadConfig()
{
    QSettings s;
    m_enabled     = s.value("wx/enabled", false).toBool();
    m_lang        = s.value("wx/lang", "f").toString() == "e" ? "e" : "f";
    m_pollMin     = qBound(5, s.value("wx/pollMin", 10).toInt(), 60);
    m_maxPerCycle = qBound(1, s.value("wx/maxPerCycle", 5).toInt(), 10);
    m_minSev      = qBound(1, s.value("wx/minSev", 1).toInt(), 3);
}

void WxService::setEnabled(bool on)
{
    if (on == m_enabled) return;
    m_enabled = on;
    QSettings().setValue("wx/enabled", on);
    if (on) {
        m_failStreak = 0;
        m_pollTimer->start();
        QTimer::singleShot(1000, this, &WxService::pollNow);
    } else {
        m_pollTimer->stop();
        m_pendTimer->stop();
        m_pend.clear();
        m_cycleActive = false;     // stale replies are ignored in onFinished
        m_lastResult = QStringLiteral("off");
    }
    emit enabledChanged(on);
    emit statusChanged();
}

void WxService::setLang(const QString &l)
{
    const QString v = (l == "e") ? "e" : "f";
    if (v == m_lang) return;
    m_lang = v;
    QSettings().setValue("wx/lang", v);
    // EC tags hash the localized text: every active EC alert changes identity
    // now. The next cycle must not read the old tags' absence as ENDED.
    m_skipEndedOnce = true;
    emit statusChanged();
}

void WxService::setPollMin(int m)
{
    m_pollMin = qBound(5, m, 60);
    QSettings().setValue("wx/pollMin", m_pollMin);
    m_pollTimer->setInterval(m_pollMin * 60 * 1000);
}

void WxService::setMaxPerCycle(int n)
{
    m_maxPerCycle = qBound(1, n, 10);
    QSettings().setValue("wx/maxPerCycle", m_maxPerCycle);
}

void WxService::setMinSev(int s)
{
    m_minSev = qBound(1, s, 3);
    QSettings().setValue("wx/minSev", m_minSev);
}

void WxService::setPlaces(const QVector<WxPlace> &p)
{
    m_places = p;
    savePlaces();
    emit statusChanged();
}

void WxService::setJitterSeed(const QString &callsign)
{
    unsigned sum = 0;
    for (QChar c : callsign) sum += c.unicode();
    m_jitterBand = int(sum % 3);
}

int WxService::holdoffMs() const
{
    return 10000 + m_jitterBand * 10000
           + int(QRandomGenerator::global()->bounded(10001));
}

// ------------------------------------------------------------------- files

QString WxService::dataDir()
{
    const QString d = QDir::homePath() + "/.local/share/liaisonos/mesh25";
    QDir().mkpath(d);
    return d;
}

void WxService::loadPlaces()
{
    m_places.clear();
    QFile f(dataDir() + "/wx.json");
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonArray arr =
            QJsonDocument::fromJson(f.readAll()).object().value("places").toArray();
        for (const QJsonValue &v : arr) {
            const QJsonObject o = v.toObject();
            WxPlace p;
            p.name   = o.value("name").toString();
            p.source = o.value("source").toString();
            p.prov   = o.value("prov").toString().toUpper();
            p.code   = o.value("code").toString();
            p.lat    = o.value("lat").toDouble();
            p.lon    = o.value("lon").toDouble();
            if (!p.name.isEmpty() && (p.source == "ec" || p.source == "nws"))
                m_places.append(p);
        }
        return;
    }
    // First run: a known-good default so the feature works out of the box.
    WxPlace mtl;
    mtl.name = QStringLiteral("Montréal");
    mtl.source = QStringLiteral("ec");
    mtl.prov = QStringLiteral("QC");
    mtl.code = QStringLiteral("s0000635");
    m_places.append(mtl);
    savePlaces();
}

void WxService::savePlaces() const
{
    QJsonArray arr;
    for (const WxPlace &p : m_places) {
        QJsonObject o{ {"name", p.name}, {"source", p.source} };
        if (p.source == "ec") { o.insert("prov", p.prov); o.insert("code", p.code); }
        else { o.insert("lat", p.lat); o.insert("lon", p.lon); }
        arr.append(o);
    }
    QFile f(dataDir() + "/wx.json");
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(QJsonObject{ {"places", arr} }).toJson());
}

void WxService::loadState()
{
    QFile f(dataDir() + "/wx-state.json");
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    const QJsonObject known = root.value("known").toObject();
    for (auto it = known.constBegin(); it != known.constEnd(); ++it) {
        const QJsonObject o = it.value().toObject();
        Known k;
        k.event     = o.value("event").toString();
        k.firstMs   = qint64(o.value("first").toDouble());
        k.seen      = o.value("seen").toBool();
        k.announced = o.value("announced").toBool();
        k.ended     = o.value("ended").toBool();
        k.endedMs   = qint64(o.value("endedMs").toDouble());
        m_known.insert(it.key(), k);
    }
    m_postedDay   = root.value("postedDay").toString();
    m_postedToday = root.value("postedToday").toInt();
}

void WxService::saveState() const
{
    QJsonObject known;
    for (auto it = m_known.constBegin(); it != m_known.constEnd(); ++it)
        known.insert(it.key(), QJsonObject{
            {"event", it->event}, {"first", double(it->firstMs)},
            {"seen", it->seen}, {"announced", it->announced},
            {"ended", it->ended}, {"endedMs", double(it->endedMs)} });
    QFile f(dataDir() + "/wx-state.json");
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(QJsonObject{
            {"known", known},
            {"postedDay", m_postedDay},
            {"postedToday", m_postedToday} }).toJson());
}

// ------------------------------------------------------------- text helpers

QString WxService::tagOf(const QString &key)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Md5)
            .toHex().left(6));
}

QString WxService::shrink(QString t)
{
    struct Map { QRegularExpression re; QString to; };
    static const QVector<Map> maps = [] {
        const struct { const char *re, *to; } raw[] = {
            { "\\bdimanche\\b", "DIM" }, { "\\blundi\\b", "LUN" },
            { "\\bmardi\\b", "MAR" },    { "\\bmercredi\\b", "MER" },
            { "\\bjeudi\\b", "JEU" },    { "\\bvendredi\\b", "VEN" },
            { "\\bsamedi\\b", "SAM" },
            { "\\bsunday\\b", "SUN" },   { "\\bmonday\\b", "MON" },
            { "\\btuesday\\b", "TUE" },  { "\\bwednesday\\b", "WED" },
            { "\\bthursday\\b", "THU" }, { "\\bfriday\\b", "FRI" },
            { "\\bsaturday\\b", "SAT" },
            { "\\bmaximum\\b", "MAX" },  { "\\bminimum\\b", "MIN" },
        };
        QVector<Map> v;
        for (const auto &r : raw)
            v.append({ QRegularExpression(QString::fromLatin1(r.re),
                       QRegularExpression::CaseInsensitiveOption),
                       QString::fromLatin1(r.to) });
        v.append({ QRegularExpression(QStringLiteral("\\b(MAX|MIN) de\\b")),
                   QStringLiteral("\\1") });
        return v;
    }();
    for (const Map &m : maps) t.replace(m.re, m.to);
    return t.simplified();
}

int WxService::ecSev(const QString &priority)
{
    const QString p = priority.toLower();
    if (p == "urgent" || p == "high") return 3;
    if (p == "medium") return 2;
    return 1;
}

int WxService::nwsSev(const QString &severity)
{
    const QString s = severity.toLower();
    if (s == "extreme" || s == "severe") return 3;
    if (s == "moderate") return 2;
    return 1;
}

// --------------------------------------------------------------- poll cycle

void WxService::pollNow()
{
    if (!m_enabled || m_cycleActive) return;
    if (m_places.isEmpty()) {
        m_lastResult = QStringLiteral("watch list is empty — add a place");
        emit statusChanged();
        return;
    }
    m_cycleActive = true;
    m_cycleOutstanding = m_places.size();
    m_cycleFetchFailed = false;
    m_cycleAlerts.clear();
    m_cycleErrors.clear();
    for (int i = 0; i < m_places.size(); ++i) {
        const WxPlace &p = m_places[i];
        if (p.source == "ec") {
            startEcDir(i, 0);
        } else {
            QNetworkRequest req(QUrl(QStringLiteral(
                "https://api.weather.gov/alerts/active?point=%1,%2")
                .arg(p.lat, 0, 'f', 4).arg(p.lon, 0, 'f', 4)));
            req.setHeader(QNetworkRequest::UserAgentHeader, kUserAgent);
            req.setRawHeader("Accept", "application/geo+json");
            QNetworkReply *r = m_nam.get(req);
            r->setProperty("kind", "nws");
            r->setProperty("idx", i);
        }
    }
    emit statusChanged();
}

// EC uploads citypage files gradually through the hour, so the current hour's
// directory can exist without this site's file yet: walk back up to 4 hours,
// exactly like the BBS wx app.
void WxService::startEcDir(int placeIdx, int hourBack)
{
    const WxPlace &p = m_places[placeIdx];
    const int hour = (QDateTime::currentDateTimeUtc().time().hour() - hourBack + 24) % 24;
    QNetworkRequest req(QUrl(QStringLiteral(
        "https://dd.weather.gc.ca/today/citypage_weather/%1/%2/")
        .arg(p.prov).arg(hour, 2, 10, QLatin1Char('0'))));
    req.setHeader(QNetworkRequest::UserAgentHeader, kUserAgent);
    QNetworkReply *r = m_nam.get(req);
    r->setProperty("kind", "ec-dir");
    r->setProperty("idx", placeIdx);
    r->setProperty("hourBack", hourBack);
}

void WxService::onFinished(QNetworkReply *reply)
{
    reply->deleteLater();
    if (!m_cycleActive) return;                       // disabled mid-flight
    const QString kind = reply->property("kind").toString();
    const int idx = reply->property("idx").toInt();
    if (idx < 0 || idx >= m_places.size()) return;
    const WxPlace &p = m_places[idx];

    if (reply->error() != QNetworkReply::NoError) {
        if (kind == "ec-dir") {
            const int hb = reply->property("hourBack").toInt();
            if (hb < 3) { startEcDir(idx, hb + 1); return; }
        }
        cycleDone(p.name + ": " + reply->errorString());
        return;
    }
    const QByteArray body = reply->readAll();

    if (kind == "ec-dir") {
        const QString fl = (m_lang == "e") ? QStringLiteral("en") : QStringLiteral("fr");
        const QRegularExpression re(QStringLiteral(
            "href=\"([^\"]*_MSC_CitypageWeather_%1_%2\\.xml)\"").arg(p.code, fl));
        QString last;
        auto it = re.globalMatch(QString::fromUtf8(body));
        while (it.hasNext()) last = it.next().captured(1);
        if (last.isEmpty()) {
            const int hb = reply->property("hourBack").toInt();
            if (hb < 3) { startEcDir(idx, hb + 1); return; }
            cycleDone(p.name + ": no EC citypage file found (site code?)");
            return;
        }
        QString dirUrl = reply->url().toString();
        if (!dirUrl.endsWith('/')) dirUrl += '/';
        QNetworkRequest req((QUrl(dirUrl + last)));
        req.setHeader(QNetworkRequest::UserAgentHeader, kUserAgent);
        QNetworkReply *r = m_nam.get(req);
        r->setProperty("kind", "ec-xml");
        r->setProperty("idx", idx);
        return;                                       // outstanding unchanged
    }
    if (kind == "ec-xml") { parseEcXml(idx, body); cycleDone(QString()); return; }
    if (kind == "nws")    { parseNws(idx, body);   cycleDone(QString()); return; }
}

void WxService::parseEcXml(int placeIdx, const QByteArray &xml)
{
    const WxPlace &p = m_places[placeIdx];
    QXmlStreamReader xr(xml);
    while (!xr.atEnd()) {
        xr.readNext();
        if (!xr.isStartElement() || xr.name() != QLatin1String("event"))
            continue;
        const QString type = xr.attributes().value("type").toString();
        const QString prio = xr.attributes().value("priority").toString();
        QString desc = xr.attributes().value("description").toString();
        while (!xr.atEnd()
               && !(xr.isEndElement() && xr.name() == QLatin1String("event"))) {
            xr.readNext();
            if (xr.isStartElement() && xr.name() == QLatin1String("description"))
                desc = xr.readElementText();
        }
        if (desc.trimmed().isEmpty()) continue;
        const QString text = shrink(desc);
        // No site in the key ON PURPOSE: EC repeats the same regional warning
        // text in every covered site's file — one storm must be ONE tag.
        const QString key = "ec|" + type.toLower() + '|' + prio.toLower()
                            + '|' + text.toLower();
        Alert a;
        a.tag   = tagOf(key);
        a.event = text.left(48);
        a.sev   = ecSev(prio);
        a.line  = QStringLiteral("[EC %1] (%2) %3")
                      .arg(p.prov, prio.isEmpty() ? QStringLiteral("alert") : prio, text);
        if (!m_cycleAlerts.contains(a.tag)) m_cycleAlerts.insert(a.tag, a);
    }
}

void WxService::parseNws(int placeIdx, const QByteArray &json)
{
    const WxPlace &p = m_places[placeIdx];
    const QJsonArray features =
        QJsonDocument::fromJson(json).object().value("features").toArray();
    for (const QJsonValue &v : features) {
        const QJsonObject props = v.toObject().value("properties").toObject();
        const QString id = props.value("id").toString();
        if (id.isEmpty()) continue;
        const QString event    = props.value("event").toString();
        const QString severity = props.value("severity").toString();
        QString text = props.value("headline").toString();
        if (text.isEmpty()) text = props.value("description").toString().left(200);
        Alert a;
        a.tag   = tagOf("nws|" + id);     // NWS ids are stable: language-free
        a.event = event;
        a.sev   = nwsSev(severity);
        a.line  = QStringLiteral("[NWS %1] %2 (%3): %4")
                      .arg(p.name, event, severity, shrink(text));
        if (!m_cycleAlerts.contains(a.tag)) m_cycleAlerts.insert(a.tag, a);
    }
}

void WxService::cycleDone(const QString &err)
{
    if (!err.isEmpty()) {
        m_cycleErrors.append(err);
        m_cycleFetchFailed = true;
    }
    if (--m_cycleOutstanding <= 0) finishCycle();
}

void WxService::finishCycle()
{
    m_cycleActive = false;
    m_lastPollMs = nowMs();
    const QString stamp = QDateTime::currentDateTime().toString("HH:mm");

    const QString today = QDateTime::currentDateTime().toString("yyyy-MM-dd");
    if (m_postedDay != today) { m_postedDay = today; m_postedToday = 0; }

    if (m_cycleErrors.size() >= m_places.size()) {
        ++m_failStreak;
        m_lastResult = QStringLiteral("poll FAILED %1: %2")
                           .arg(stamp, m_cycleErrors.first());
        if (m_failStreak == 3)
            emit trouble(QStringLiteral(
                "WX: 3 polls in a row have failed — no alerts are being served. "
                "Last error: %1").arg(m_cycleErrors.first()));
        saveState();
        emit statusChanged();
        return;
    }
    m_failStreak = 0;

    // New alerts: severity floor, severity order, capped per cycle. What the
    // cap postpones stays active and comes back next cycle.
    QVector<Alert> fresh;
    for (auto it = m_cycleAlerts.constBegin(); it != m_cycleAlerts.constEnd(); ++it) {
        Known &k = m_known[it->tag];
        if (k.ended) { k.ended = false; k.announced = false; }  // re-issued
        k.seen = true;
        if (k.event.isEmpty()) k.event = it->event;
        if (!k.firstMs) k.firstMs = nowMs();
        if (k.announced || it->sev < m_minSev) continue;
        bool pending = false;
        for (const Pend &pd : m_pend)
            if (pd.a.tag == it->tag && !pd.endedLine) { pending = true; break; }
        if (!pending) fresh.append(*it);
    }
    std::sort(fresh.begin(), fresh.end(),
              [](const Alert &a, const Alert &b) { return a.sev > b.sev; });
    int budget = m_maxPerCycle - m_pend.size();
    for (const Alert &a : fresh) {
        if (budget <= 0) break;
        queuePost(a, false);
        --budget;
    }

    // ENDED: only for alerts OUR OWN feed showed active before (seen) — a tag
    // heard from a station watching some other region must never be "ended"
    // by us just because we don't watch there. And never off a failed or
    // language-switched cycle: absence proves nothing there.
    if (!m_cycleFetchFailed && !m_skipEndedOnce) {
        for (auto it = m_known.begin(); it != m_known.end(); ++it) {
            if (!it->seen || !it->announced || it->ended
                || m_cycleAlerts.contains(it.key()))
                continue;
            bool pending = false;
            for (const Pend &pd : m_pend)
                if (pd.a.tag == it.key() && pd.endedLine) { pending = true; break; }
            if (pending || budget <= 0) continue;
            Alert a;
            a.tag   = it.key();
            a.event = it->event;
            a.line  = QStringLiteral("ENDED: %1").arg(it->event);
            queuePost(a, true);
            --budget;
        }
    }
    m_skipEndedOnce = false;

    // Prune: ended and cold for 48 h — the tag can leave the book.
    const qint64 cutoff = nowMs() - 48LL * 3600 * 1000;
    for (auto it = m_known.begin(); it != m_known.end();)
        if (it->ended && it->endedMs && it->endedMs < cutoff) it = m_known.erase(it);
        else ++it;

    QString res = QStringLiteral("%1 — %2 active").arg(stamp).arg(m_cycleAlerts.size());
    if (!m_pend.isEmpty()) res += QStringLiteral(", %1 waiting to TX").arg(m_pend.size());
    if (!m_cycleErrors.isEmpty())
        res += QStringLiteral(" (%1/%2 places FAILED: %3)")
                   .arg(m_cycleErrors.size()).arg(m_places.size(), 0, 10)
                   .arg(m_cycleErrors.first());
    m_lastResult = res;
    saveState();
    emit statusChanged();
}

// ------------------------------------------------- posting + on-air dedup

void WxService::queuePost(const Alert &a, bool endedLine)
{
    Pend p;
    p.a = a;
    p.endedLine = endedLine;
    // The hold-off is the multi-server guard: whoever's jitter ends first
    // posts; everyone else hears the tag during their own wait and drops it.
    p.dueMs = nowMs() + holdoffMs();
    m_pend.append(p);
    if (!m_pendTimer->isActive()) m_pendTimer->start();
}

void WxService::pendTick()
{
    bool changed = false;
    for (int i = m_pend.size() - 1; i >= 0; --i) {
        const Pend &p = m_pend[i];
        const Known k = m_known.value(p.a.tag);
        if (p.endedLine ? k.ended : k.announced) {    // heard on air: stand down
            m_pend.removeAt(i);
            changed = true;
            continue;
        }
        if (nowMs() < p.dueMs || !m_send) continue;
        QString full = QStringLiteral("WX#%1 %2").arg(p.a.tag, p.a.line);
        if (full.size() > kMaxLine) full = full.left(kMaxLine - 2) + QStringLiteral("..");
        if (!m_send(full)) {
            // Cannot leave now (TNC link down): held, retried, said out loud.
            m_lastResult = QStringLiteral("TNC link down — %1 alert(s) held")
                               .arg(m_pend.size());
            changed = true;
            break;
        }
        // Handed to the engine outbox: numbered, paced, it WILL leave.
        markOnAir(p.a.tag, p.endedLine, p.a.event);
        ++m_postedToday;
        m_pend.removeAt(i);
        changed = true;
    }
    if (m_pend.isEmpty()) m_pendTimer->stop();
    if (changed) { saveState(); emit statusChanged(); }
}

void WxService::markOnAir(const QString &tag, bool endedLine, const QString &eventHint)
{
    Known &k = m_known[tag];
    if (k.event.isEmpty()) k.event = eventHint;
    if (!k.firstMs) k.firstMs = nowMs();
    if (endedLine) { k.ended = true; k.endedMs = nowMs(); }
    else k.announced = true;
}

void WxService::observe(const QString &type, const QJsonObject &o)
{
    if (type != QLatin1String("rx") && type != QLatin1String("tx")) return;
    if (o.value("channel").toString().toUpper() != QLatin1String("WX")) return;
    const QString msg = o.value("message").toString();
    if (!msg.startsWith(QLatin1String("WX#")) || msg.size() < 10) return;
    const QString tag = msg.mid(3, 6).toLower();
    static const QRegularExpression hex6(QStringLiteral("^[0-9a-f]{6}$"));
    if (!hex6.match(tag).hasMatch()) return;
    const QString rest = msg.mid(9).trimmed();
    const bool ended = rest.startsWith(QLatin1String("ENDED"));
    QString event = rest;
    if (ended) event = rest.mid(5).trimmed();
    if (event.startsWith(':')) event = event.mid(1).trimmed();
    markOnAir(tag, ended, event.left(48));
    // Anything we were still holding for this alert is now redundant.
    for (int i = m_pend.size() - 1; i >= 0; --i)
        if (m_pend[i].a.tag == tag && m_pend[i].endedLine == ended)
            m_pend.removeAt(i);
    saveState();
    emit statusChanged();
}

// ------------------------------------------------------------------ status

QString WxService::statusText() const
{
    int ec = 0, nws = 0;
    for (const WxPlace &p : m_places) (p.source == "ec" ? ec : nws)++;
    int active = 0, announced = 0;
    for (const Known &k : m_known)
        if (!k.ended) { ++active; if (k.announced) ++announced; }
    QString s;
    s += QStringLiteral("Watching %1 place(s) — %2 EC, %3 NWS.\n").arg(m_places.size()).arg(ec).arg(nws);
    s += m_lastPollMs
             ? QStringLiteral("Last poll: %1\n").arg(m_lastResult)
             : QStringLiteral("No poll yet.\n");
    s += QStringLiteral("Alerts known: %1 (%2 on the air), waiting to TX: %3, posted today: %4")
             .arg(active).arg(announced).arg(m_pend.size()).arg(m_postedToday);
    if (m_failStreak >= 3)
        s += QStringLiteral("\n*** POLLING IS FAILING — nothing is being served ***");
    return s;
}

void WxService::openDialog(QWidget *parent)
{
    auto *d = new WxDialog(this, parent);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->show();
    d->raise();
    d->activateWindow();
}

// =========================================================== the dialog ===

WxDialog::WxDialog(WxService *svc, QWidget *parent)
    : QDialog(parent), m_svc(svc)
{
    setWindowTitle("WX alerts — weather into the WX room");
    resize(640, 520);
    // The app themes don't frame inputs: explicit border in both themes,
    // LiaisonOS orange when focused (same treatment as the other dialogs).
    setStyleSheet("QLineEdit, QSpinBox, QComboBox, QTableWidget {"
                  "  border: 1px solid #888888; border-radius: 3px; padding: 2px 4px; }"
                  "QLineEdit:focus, QSpinBox:focus, QComboBox:focus {"
                  "  border: 1px solid " + Mesh25Theme::accent() + "; }");

    auto *lay = new QVBoxLayout(this);

    auto *note = new QLabel(
        "This station polls the internet for ACTIVE weather alerts over the "
        "watch list below and posts them into the <b>WX</b> room — every other "
        "station just joins WX to read them. Airtime is spent only when an "
        "alert appears, changes or ends, and an alert already heard on the "
        "air (from any station) is never sent twice.", this);
    note->setWordWrap(true);
    lay->addWidget(note);

    m_on = new QCheckBox("Serve weather alerts into the WX room", this);
    m_on->setChecked(svc->enabled());
    connect(m_on, &QCheckBox::toggled, this, [this](bool on) {
        m_svc->setEnabled(on);
        refreshStatus();
    });
    lay->addWidget(m_on);

    auto *row = new QHBoxLayout();
    row->addWidget(new QLabel("Language (EC):", this));
    m_lang = new QComboBox(this);
    m_lang->addItem("Français", "f");
    m_lang->addItem("English", "e");
    m_lang->setCurrentIndex(svc->lang() == "e" ? 1 : 0);
    connect(m_lang, &QComboBox::currentIndexChanged, this, [this]() {
        m_svc->setLang(m_lang->currentData().toString());
    });
    row->addWidget(m_lang);
    row->addSpacing(12);
    row->addWidget(new QLabel("Poll every", this));
    m_poll = new QSpinBox(this);
    m_poll->setRange(5, 60);
    m_poll->setValue(svc->pollMin());
    m_poll->setSuffix(" min");
    connect(m_poll, &QSpinBox::valueChanged, this, [this](int v) { m_svc->setPollMin(v); });
    row->addWidget(m_poll);
    row->addSpacing(12);
    row->addWidget(new QLabel("Max", this));
    m_max = new QSpinBox(this);
    m_max->setRange(1, 10);
    m_max->setValue(svc->maxPerCycle());
    m_max->setSuffix(" lines/poll");
    connect(m_max, &QSpinBox::valueChanged, this, [this](int v) { m_svc->setMaxPerCycle(v); });
    row->addWidget(m_max);
    row->addStretch(1);
    lay->addLayout(row);

    auto *sevRow = new QHBoxLayout();
    sevRow->addWidget(new QLabel("Severity floor:", this));
    m_sev = new QComboBox(this);
    m_sev->addItem("All alerts", 1);
    m_sev->addItem("Medium and up", 2);
    m_sev->addItem("High / Severe only", 3);
    m_sev->setCurrentIndex(svc->minSev() - 1);
    connect(m_sev, &QComboBox::currentIndexChanged, this, [this]() {
        m_svc->setMinSev(m_sev->currentData().toInt());
    });
    sevRow->addWidget(m_sev);
    sevRow->addStretch(1);
    lay->addLayout(sevRow);

    m_table = new QTableWidget(0, 3, this);
    m_table->setHorizontalHeaderLabels({"Place", "Source", "Where"});
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    lay->addWidget(m_table, 1);

    auto *codeNote = new QLabel(
        "Alerts are REGIONAL: one place per operational area is enough. "
        "EC site codes (s0000xxx): dd.weather.gc.ca/citypage_weather/docs/"
        "site_list_towns_en.csv", this);
    codeNote->setWordWrap(true);
    codeNote->setStyleSheet("color: #888;");
    lay->addWidget(codeNote);

    auto *btns = new QHBoxLayout();
    auto *addEcBtn = new QPushButton("Add EC site…", this);
    connect(addEcBtn, &QPushButton::clicked, this, &WxDialog::addEc);
    btns->addWidget(addEcBtn);
    auto *addNwsBtn = new QPushButton("Add NWS point…", this);
    connect(addNwsBtn, &QPushButton::clicked, this, &WxDialog::addNws);
    btns->addWidget(addNwsBtn);
    auto *rmBtn = new QPushButton("Remove", this);
    connect(rmBtn, &QPushButton::clicked, this, &WxDialog::removeRow);
    btns->addWidget(rmBtn);
    btns->addStretch(1);
    auto *pollBtn = new QPushButton("Poll now", this);
    connect(pollBtn, &QPushButton::clicked, m_svc, &WxService::pollNow);
    btns->addWidget(pollBtn);
    auto *closeBtn = new QPushButton("Close", this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(closeBtn);
    lay->addLayout(btns);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    lay->addWidget(m_status);

    connect(m_svc, &WxService::statusChanged, this, &WxDialog::refreshStatus);
    refreshTable();
    refreshStatus();
}

void WxDialog::refreshTable()
{
    const QVector<WxPlace> pl = m_svc->places();
    m_table->setRowCount(pl.size());
    for (int i = 0; i < pl.size(); ++i) {
        const WxPlace &p = pl[i];
        m_table->setItem(i, 0, new QTableWidgetItem(p.name));
        m_table->setItem(i, 1, new QTableWidgetItem(
            p.source == "ec" ? "Environment Canada" : "NOAA/NWS"));
        m_table->setItem(i, 2, new QTableWidgetItem(
            p.source == "ec" ? p.prov + " " + p.code
                             : QStringLiteral("%1, %2").arg(p.lat, 0, 'f', 4)
                                                       .arg(p.lon, 0, 'f', 4)));
    }
}

void WxDialog::refreshStatus()
{
    m_status->setText(m_svc->statusText());
}

void WxDialog::addEc()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Add EC site",
        "Place name (shown in the table only):", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const QString prov = QInputDialog::getText(this, "Add EC site",
        "Province directory (QC, ON, NB, …):", QLineEdit::Normal, "QC", &ok)
        .trimmed().toUpper();
    if (!ok || prov.isEmpty()) return;
    const QString code = QInputDialog::getText(this, "Add EC site",
        "EC site code (s0000xxx — see the site list link below the table):",
        QLineEdit::Normal, "s", &ok).trimmed();
    static const QRegularExpression codeRe(QStringLiteral("^s\\d{7}$"));
    if (!ok || !codeRe.match(code).hasMatch()) return;
    WxPlace p;
    p.name = name; p.source = "ec"; p.prov = prov; p.code = code;
    QVector<WxPlace> pl = m_svc->places();
    pl.append(p);
    m_svc->setPlaces(pl);
    refreshTable();
}

void WxDialog::addNws()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Add NWS point",
        "Place name (shown on the alert lines):", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const double lat = QInputDialog::getDouble(this, "Add NWS point",
        "Latitude:", 44.0, -90.0, 90.0, 4, &ok);
    if (!ok) return;
    const double lon = QInputDialog::getDouble(this, "Add NWS point",
        "Longitude:", -73.0, -180.0, 180.0, 4, &ok);
    if (!ok) return;
    WxPlace p;
    p.name = name; p.source = "nws"; p.lat = lat; p.lon = lon;
    QVector<WxPlace> pl = m_svc->places();
    pl.append(p);
    m_svc->setPlaces(pl);
    refreshTable();
}

void WxDialog::removeRow()
{
    const int row = m_table->currentRow();
    if (row < 0) return;
    QVector<WxPlace> pl = m_svc->places();
    if (row >= pl.size()) return;
    pl.removeAt(row);
    m_svc->setPlaces(pl);
    refreshTable();
}
