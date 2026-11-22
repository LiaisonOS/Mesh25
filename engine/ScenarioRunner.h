//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Executes a SCRIPTED scenario file as one station, inside Mesh25
//           itself. One station per Mesh25 instance.
//
//           It cannot compose text. Every transmission is a cue's action,
//           passed verbatim to MeshEngine::command(). Cues are EVENT-driven:
//           a cue fires only once its expected engine event has actually been
//           observed. If that event never arrives the runner HALTS and says so
//           — it never invents traffic to fill silence.
//
//           Only cues whose station matches ours are ever executed; the rest
//           of the script is read-only context.
//
//           Lifecycle:  load()  ->  roll()  ->  (runs)  ->  stop()
//           ARMED means loaded but not rolling: nothing is sent until roll().
//

#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QList>
#include <QTimer>
#include <QJsonObject>
#include <QVariantMap>
#include <functional>

class MeshEngine;

class ScenarioRunner : public QObject
{
    Q_OBJECT
public:
    explicit ScenarioRunner(MeshEngine *engine, QObject *parent = nullptr);

    enum class State { Empty, Armed, Running, Halted, Finished };

    // Load a scenario for this station. Returns false and sets *err on a bad
    // file, or when the station has no cues in it (wrong machine).
    bool load(const QString &file, const QString &station, QString *err);

    void roll();      // begin executing our cues (no-op unless Armed)
    void stop();      // operator stop; transmits nothing further

    State   state() const { return m_state; }
    QString title() const { return m_title; }
    QString station() const { return m_station; }
    QString room() const { return m_room; }
    QString statusLine() const { return m_status; }
    int     cueCount() const { return m_mineCount; }

    // Feed every engine event here.
    void onEvent(const QString &type, const QVariantMap &data);

    // Optional delegate that carries out a cue's action instead of the engine
    // being commanded directly. The GUI uses this to TYPE a scripted chat line
    // into the real input box, character by character, and send it through the
    // normal path — so a screen recording shows an operator at the keyboard,
    // not messages appearing out of nowhere. The delegate receives the action
    // verbatim; it must not alter the text.
    void setPerformer(std::function<void(const QJsonObject &)> f) { m_performer = std::move(f); }

signals:
    // A one-line human status for the UI strip, e.g.
    //   "ARMED - 9 cues for VA2GWM - Ctrl+Shift+R to roll"
    //   "scene 3 - waiting for rx from VA2GWM (142s)"
    //   "SENT s3c4"
    //   "HALTED - cue s3c4 timed out"
    void statusChanged(const QString &text);
    // Verbose log line, for a scenario pane or stdout.
    void logLine(const QString &text);

private:
    struct Cue {
        QString     id, station, note;
        QJsonObject action, expect;
        int         scene = 0;
        int         delayMs = 0;   // pause after the gate opens, before acting
    };

    bool mine(const Cue &c) const;
    bool matches(const QString &type, const QVariantMap &d) const;
    void advance();
    void perform();
    void act();                 // perform() after the cue's delay_ms
    void onTimeout();
    void onTick();
    bool rateOk();
    void halt(const QString &why);
    void setStatus(const QString &s);

    MeshEngine *m_eng = nullptr;
    QString     m_station, m_title, m_room, m_abort, m_status;
    QList<Cue>  m_cues;
    int         m_mineCount = 0;
    int         m_idx = -1;
    bool        m_waiting = false;
    State       m_state = State::Empty;
    int         m_timeoutSec = 180;
    int         m_maxTxPerMin = 4;
    QTimer      m_timer;      // cue timeout
    QTimer      m_tick;       // 1s countdown for the status strip
    int         m_remaining = 0;
    QList<qint64> m_txTimes;
    std::function<void(const QJsonObject &)> m_performer;
};
