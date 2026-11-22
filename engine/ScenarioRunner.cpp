//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : ScenarioRunner implementation (see ScenarioRunner.h).
//

#include "ScenarioRunner.h"
#include "MeshEngine.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDateTime>

ScenarioRunner::ScenarioRunner(MeshEngine *engine, QObject *parent)
    : QObject(parent), m_eng(engine)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &ScenarioRunner::onTimeout);
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, &ScenarioRunner::onTick);
}

void ScenarioRunner::setStatus(const QString &s)
{
    m_status = s;
    emit statusChanged(s);
}

bool ScenarioRunner::load(const QString &file, const QString &station, QString *err)
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = QObject::tr("Cannot read %1").arg(file);
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (err) *err = QObject::tr("Not valid JSON: %1").arg(pe.errorString());
        return false;
    }
    const QJsonObject root = doc.object();

    QList<Cue> cues;
    for (const QJsonValue &sv : root.value("scenes").toArray()) {
        const QJsonObject sc = sv.toObject();
        const int num = sc.value("scene").toInt();
        for (const QJsonValue &cv : sc.value("cues").toArray()) {
            const QJsonObject co = cv.toObject();
            Cue c;
            c.scene   = num;
            c.id      = co.value("id").toString();
            c.station = co.value("station").toString();
            c.note    = co.value("note").toString();
            c.action  = co.value("action").toObject();
            c.expect  = co.value("expect").toObject();
            c.delayMs = qMax(0, co.value("delay_ms").toInt(0));
            if (c.id.isEmpty() || c.station.isEmpty()) {
                if (err) *err = QObject::tr("A cue is missing its id or station");
                return false;
            }
            cues.append(c);
        }
    }
    if (cues.isEmpty()) {
        if (err) *err = QObject::tr("Scenario contains no cues");
        return false;
    }

    const QString me = station.toUpper();
    int mineCount = 0;
    for (const Cue &c : cues) if (c.station.toUpper() == me) ++mineCount;
    if (mineCount == 0) {
        if (err) *err = QObject::tr("No cues for station %1 in this scenario — "
                                    "is this the right machine?").arg(station);
        return false;
    }

    const QJsonObject limits = root.value("limits").toObject();
    m_timeoutSec  = limits.value("cue_timeout_seconds").toInt(180);
    m_maxTxPerMin = limits.value("max_tx_per_station_per_minute").toInt(4);
    m_abort       = root.value("abort_phrase").toString().toUpper();
    m_room        = root.value("room").toString();
    m_title       = root.value("title").toString();
    m_station     = me;
    m_cues        = cues;
    m_mineCount   = mineCount;
    m_idx         = -1;
    m_waiting     = false;
    m_txTimes.clear();
    m_timer.stop();
    m_tick.stop();
    m_state       = State::Armed;

    emit logLine(tr("Loaded: %1").arg(m_title));
    emit logLine(tr("Station %1 — %2 of %3 cues are ours. Room %4.")
                     .arg(m_station).arg(m_mineCount).arg(m_cues.size()).arg(m_room));
    emit logLine(tr("Armed. Nothing is transmitted until either this station's "
                    "first cue has no precondition (then it waits for a roll), "
                    "or the event its first cue waits for is heard."));
    setStatus(tr("ARMED · %1 cues for %2").arg(m_mineCount).arg(m_station));

    // Position at our first cue and, if it is gated on an event, start
    // LISTENING straight away. That is what lets the operator roll ONE station
    // and have every other station join in on its own when it hears its cue.
    advance();
    return true;
}

void ScenarioRunner::roll()
{
    if (m_state == State::Running) {
        emit logLine(tr("Roll ignored: already running."));
        return;
    }
    if (m_state != State::Armed) {
        emit logLine(tr("Roll ignored: nothing armed (load a scenario first)."));
        return;
    }
    m_state = State::Running;
    emit logLine(tr("ROLLING as %1.").arg(m_station));
    // If we were already parked on a gated cue, keep waiting for it (now with a
    // timeout). Otherwise send the un-gated cue we were holding.
    if (m_waiting) { m_timer.start(m_timeoutSec * 1000); m_tick.start(); onTick(); }
    else           { perform(); }
}

void ScenarioRunner::stop()
{
    if (m_state != State::Running && m_state != State::Armed) return;
    m_timer.stop();
    m_tick.stop();
    m_waiting = false;
    m_state = State::Halted;
    emit logLine(tr("STOPPED by the operator. Nothing further will be sent."));
    setStatus(tr("STOPPED"));
}

void ScenarioRunner::halt(const QString &why)
{
    if (m_state == State::Halted) return;
    m_timer.stop();
    m_tick.stop();
    m_waiting = false;
    m_state = State::Halted;
    emit logLine(tr("HALTED: %1").arg(why));
    emit logLine(tr("This station will transmit nothing further."));
    setStatus(tr("HALTED · %1").arg(why));
}

bool ScenarioRunner::mine(const Cue &c) const
{
    return c.station.toUpper() == m_station;
}

bool ScenarioRunner::matches(const QString &type, const QVariantMap &d) const
{
    if (m_idx < 0 || m_idx >= m_cues.size()) return false;
    const QJsonObject &e = m_cues[m_idx].expect;
    if (e.isEmpty()) return false;
    if (e.value("event").toString() != type) return false;

    const QString from = e.value("from").toString();
    if (!from.isEmpty()) {
        const QString actual = d.value("from").toString().toUpper();
        // match on the base callsign so an SSID doesn't break it
        if (!actual.startsWith(from.section('-', 0, 0).toUpper())) return false;
    }
    const QString needle = e.value("contains").toString();
    if (!needle.isEmpty()) {
        // "text" carries a received beacon's comment (event "beacon").
        const QString hay = d.value("text").toString() + " "
                            + d.value("message").toString() + " "
                            + d.value("subject").toString() + " "
                            + d.value("body").toString();
        if (!hay.contains(needle, Qt::CaseInsensitive)) return false;
    }
    return true;
}

void ScenarioRunner::onEvent(const QString &type, const QVariantMap &d)
{
    // The abort phrase heard on the air stops this station, whatever it is doing.
    if (!m_abort.isEmpty() && type == "rx"
        && d.value("message").toString().toUpper().contains(m_abort)) {
        if (m_state == State::Running || m_state == State::Armed)
            halt(tr("abort phrase \"%1\" heard on air").arg(m_abort));
        return;
    }
    // An ARMED station is LISTENING. Hearing the event its first cue waits for
    // starts it — no roll needed. Only the lead station is rolled by hand.
    if (m_state != State::Running && m_state != State::Armed) return;
    if (!m_waiting) return;
    if (!matches(type, d)) return;

    if (m_state == State::Armed) {
        m_state = State::Running;
        emit logLine(tr("Joined the drill on hearing its cue — no roll needed."));
    }
    m_waiting = false;
    m_timer.stop();
    m_tick.stop();
    emit logLine(tr("cue %1: expected %2 observed").arg(m_cues[m_idx].id, type));
    perform();
}

void ScenarioRunner::onTick()
{
    if (!m_waiting || m_idx < 0) return;
    if (m_remaining > 0) --m_remaining;
    const Cue &c = m_cues[m_idx];
    setStatus(tr("scene %1 · %2 · waiting for %3 from %4 (%5s)")
                  .arg(c.scene)
                  .arg(c.id,
                       c.expect.value("event").toString(),
                       c.expect.value("from").toString().isEmpty()
                           ? tr("anyone") : c.expect.value("from").toString())
                  .arg(m_remaining));
}

void ScenarioRunner::advance()
{
    while ((m_state == State::Running || m_state == State::Armed)
           && m_idx + 1 < m_cues.size()) {
        ++m_idx;
        const Cue &c = m_cues[m_idx];
        if (!mine(c)) continue;            // another station's line

        emit logLine(tr("── scene %1 · cue %2 ──").arg(c.scene).arg(c.id));
        if (!c.note.isEmpty()) emit logLine(tr("note: %1").arg(c.note));

        if (c.expect.isEmpty()) {
            // Un-gated: nothing to listen for, so this needs a deliberate roll.
            // That is the lead station opening the net, or a station the
            // operator brings in on purpose (e.g. one that was powered off).
            if (m_state == State::Armed) {
                m_waiting = false;
                emit logLine(tr("cue %1 has no precondition — waiting for a roll.").arg(c.id));
                setStatus(tr("ARMED · %1 · waiting for a roll").arg(c.id));
                return;
            }
            perform();
            return;
        }

        m_waiting   = true;
        m_remaining = m_timeoutSec;
        // While merely ARMED we wait INDEFINITELY: the net may not have started
        // yet, and timing out before our cue could ever arrive would halt the
        // station for no reason. The timeout only applies once we are running.
        if (m_state == State::Running) { m_timer.start(m_timeoutSec * 1000); m_tick.start(); }
        onTick();
        return;
    }
    if (m_state == State::Running) {
        m_state = State::Finished;
        m_tick.stop();
        emit logLine(tr("Scenario complete for this station."));
        setStatus(tr("COMPLETE · %1").arg(m_station));
    }
}

void ScenarioRunner::onTimeout()
{
    if (m_idx < 0 || m_idx >= m_cues.size()) return;
    const Cue &c = m_cues[m_idx];
    m_waiting = false;
    m_tick.stop();

    // Some cues are MEANT to time out: a deliberately unreachable path, marked
    // in the scenario with an action type of "none".
    if (c.action.value("type").toString() == "none") {
        emit logLine(tr("cue %1: expected event did NOT arrive — this cue is an "
                        "observation-only beat, continuing as scripted.").arg(c.id));
        setStatus(tr("scene %1 · %2 · expected silence confirmed").arg(c.scene).arg(c.id));
        advance();
        return;
    }
    halt(tr("cue %1 timed out after %2s waiting for %3 — nothing sent")
             .arg(c.id).arg(m_timeoutSec).arg(c.expect.value("event").toString()));
}

bool ScenarioRunner::rateOk()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    while (!m_txTimes.isEmpty() && now - m_txTimes.first() > 60000) m_txTimes.removeFirst();
    if (m_txTimes.size() >= m_maxTxPerMin) return false;
    m_txTimes.append(now);
    return true;
}

// Waits the cue's delay_ms (if any) before acting. Used to space events on
// screen — e.g. stations appearing one by one on a network map. A stop or halt
// during the wait cancels the cue.
void ScenarioRunner::perform()
{
    if (m_idx < 0 || m_idx >= m_cues.size()) return;
    const int d = m_cues[m_idx].delayMs;
    if (d <= 0) { act(); return; }
    const int idx = m_idx;
    emit logLine(tr("cue %1: waiting %2 ms before acting").arg(m_cues[idx].id).arg(d));
    QTimer::singleShot(d, this, [this, idx] {
        if (m_state != State::Running || m_idx != idx) return;
        act();
    });
}

void ScenarioRunner::act()
{
    if (m_idx < 0 || m_idx >= m_cues.size()) return;
    const Cue &c = m_cues[m_idx];
    const QString type = c.action.value("type").toString();

    if (type == "none") {
        emit logLine(tr("cue %1: observation only, nothing transmitted.").arg(c.id));
        advance();
        return;
    }
    const bool onAir = (type != "join" && type != "leave" && type != "parking");
    if (onAir && !rateOk()) {
        halt(tr("cue %1 blocked: TX rate limit (%2/min) reached")
                 .arg(c.id).arg(m_maxTxPerMin));
        return;
    }
    if (!m_eng) { halt(tr("no engine")); return; }

    // The action is passed VERBATIM — either to the performer (the GUI types
    // it on screen and sends it through the normal path) or straight to the
    // engine. Neither path can compose, alter or substitute message text.
    if (m_performer) m_performer(c.action);
    else             m_eng->command(c.action.toVariantMap());
    emit logLine(tr("cue %1: performed (%2)").arg(c.id, type));
    setStatus(tr("scene %1 · SENT %2").arg(c.scene).arg(c.id));

    // Let the engine pace the frame out before the next cue is considered.
    QTimer::singleShot(400, this, [this] { advance(); });
}
