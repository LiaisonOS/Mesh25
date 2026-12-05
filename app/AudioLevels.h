// AudioLevels - how loud each station arrives here, read from Direwolf's own
// output (one "CALL audio level = 48(24/13)" line per decoded frame).
// Direwolf (soundcard) modes only: a radio's built-in KISS TNC reports none.
// Author: Sylvain Deguire (VA2OPS)
#pragma once

#include <QObject>
#include <QHash>
#include <QList>
#include <QString>
#include <QTimer>

class AudioLevels : public QObject
{
    Q_OBJECT
public:
    struct Sample { qint64 ts = 0; int level = 0, mark = 0, space = 0; };
    struct Station {
        QList<Sample> last;          // newest last, at most 10
        int frames = 0;              // decoded since Mesh25 started
        int average() const;         // of the last 5
    };

    explicit AudioLevels(QObject *parent = nullptr);

    // Follow this log (default: ~/.local/share/emcomm-tools/logs/direwolf.log).
    // What it already holds is read once at start (time unknown: "earlier").
    void start(const QString &path = QString());
    bool active() const { return m_seen; }       // a Direwolf log exists
    QString path() const { return m_path; }

    const QHash<QString, Station> &stations() const { return m_st; }
    int median() const;                          // of the stations' averages (0 = none)

    // Low / OK / High, relative to the other stations heard by this same
    // receiver (levels depend on the receiving radio too).
    enum class Verdict { Unknown, Low, Ok, High };
    Verdict verdict(const QString &call) const;
    static QString verdictText(Verdict v);

    // One line of Direwolf output (public for tests).
    bool feedLine(const QString &line);

signals:
    void levelHeard(const QString &call, int level, int mark, int space);

private:
    void poll();
    QString m_path;
    QTimer  m_timer;
    qint64  m_pos = -1;
    bool    m_seen = false;
    bool    m_backlog = false;   // reading what Direwolf logged before we started
    QByteArray m_partial;
    QHash<QString, Station> m_st;
};
