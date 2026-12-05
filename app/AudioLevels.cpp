// AudioLevels - how loud each station arrives here, from Direwolf's output.
// Author: Sylvain Deguire (VA2OPS)
#include "AudioLevels.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <algorithm>

int AudioLevels::Station::average() const
{
    if (last.isEmpty()) return 0;
    int n = 0, sum = 0;
    for (int i = last.size() - 1; i >= 0 && n < 5; --i, ++n) sum += last.at(i).level;
    return n ? (sum + n / 2) / n : 0;
}

AudioLevels::AudioLevels(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &AudioLevels::poll);
}

void AudioLevels::start(const QString &path)
{
    m_path = path.isEmpty() ? QDir::homePath() + "/.local/share/emcomm-tools/logs/direwolf.log" : path;
    m_pos = -1;
    m_partial.clear();
    poll();
    m_timer.start();
}

void AudioLevels::poll()
{
    QFile f(m_path);
    if (!f.exists()) return;
    m_seen = true;
    const qint64 size = f.size();
    if (m_pos < 0) {
        // First look: what Direwolf already decoded (its log keeps it) - no
        // time in that log, so those count as "earlier". Last 256 KB only.
        if (f.open(QIODevice::ReadOnly)) {
            const qint64 from = qMax<qint64>(0, size - 256 * 1024);
            f.seek(from);
            QList<QByteArray> lines = f.read(size - from).split('\n');
            if (from > 0 && !lines.isEmpty()) lines.removeFirst();   // a cut line
            m_backlog = true;
            for (const QByteArray &l : lines) feedLine(QString::fromUtf8(l));
            m_backlog = false;
            f.close();
        }
        m_pos = size;
        return;
    }
    if (size < m_pos) { m_pos = 0; m_partial.clear(); }   // log was trimmed: read it again from the top
    if (size == m_pos) return;
    if (!f.open(QIODevice::ReadOnly)) return;
    f.seek(m_pos);
    QByteArray data = m_partial + f.read(qMin<qint64>(size - m_pos, 1 << 20));
    m_pos = f.pos();
    const int cut = data.lastIndexOf('\n');
    if (cut < 0) { m_partial = data; return; }
    m_partial = data.mid(cut + 1);
    for (const QByteArray &l : data.left(cut).split('\n'))
        feedLine(QString::fromUtf8(l));
}

bool AudioLevels::feedLine(const QString &line)
{
    // "VA2OPS-1 audio level = 48(24/13)   [NONE]   ___|||||" - the station
    // heard DIRECTLY (a digipeater, if the frame was digipeated).
    static const QRegularExpression re(
        R"(^\s*(?:\[[^\]]*\]\s*)?([A-Za-z0-9]{1,6}(?:-\d{1,2})?)\s+audio level\s*=\s*(\d+)\((\d+)/(\d+)\))");
    const auto m = re.match(line);
    if (!m.hasMatch()) return false;
    const QString call = m.captured(1).toUpper();
    Sample s;
    s.ts = m_backlog ? 0 : QDateTime::currentMSecsSinceEpoch();   // 0 = before Mesh25 started
    s.level = m.captured(2).toInt();
    s.mark = m.captured(3).toInt();
    s.space = m.captured(4).toInt();
    Station &st = m_st[call];
    st.last.append(s);
    while (st.last.size() > 10) st.last.removeFirst();
    ++st.frames;
    if (!m_backlog) emit levelHeard(call, s.level, s.mark, s.space);
    return true;
}

int AudioLevels::median() const
{
    QList<int> v;
    for (const Station &s : m_st) if (!s.last.isEmpty()) v << s.average();
    if (v.isEmpty()) return 0;
    std::sort(v.begin(), v.end());
    return v.size() % 2 ? v.at(v.size() / 2) : (v.at(v.size() / 2 - 1) + v.at(v.size() / 2)) / 2;
}

AudioLevels::Verdict AudioLevels::verdict(const QString &callIn) const
{
    const auto it = m_st.constFind(callIn.toUpper());
    if (it == m_st.cend() || it->last.isEmpty()) return Verdict::Unknown;
    const int a = it->average();
    // Absolute limits first: Direwolf decodes best around 50.
    if (a < 15) return Verdict::Low;
    if (a > 110) return Verdict::High;
    // Then against the others heard by this receiver (needs 3+ stations).
    int others = 0;
    for (const Station &s : m_st) if (!s.last.isEmpty()) ++others;
    if (others >= 3) {
        const int med = median();
        if (med > 0 && a < med * 0.6) return Verdict::Low;
        if (med > 0 && a > med * 1.6) return Verdict::High;
    } else {
        if (a < 25) return Verdict::Low;
        if (a > 90) return Verdict::High;
    }
    return Verdict::Ok;
}

QString AudioLevels::verdictText(Verdict v)
{
    switch (v) {
    case Verdict::Low:  return "low";
    case Verdict::Ok:   return "OK";
    case Verdict::High: return "high";
    default:            return "—";
    }
}
