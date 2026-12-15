//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : WX room service (PLAN-wx.md). Polls Environment Canada and
//           NOAA/NWS for ACTIVE weather alerts over a watch list, strips
//           them down for packet, and posts them into the WX room as
//           ordinary numbered chat lines. Airtime is spent only on CHANGE,
//           and the channel itself is the source of truth: every line
//           carries a WX#tag identity, and a tag heard on the air — from
//           ANY station — suppresses our own copy (first heard wins).
//           Desktop only; the engine is untouched, so every existing
//           station reads WX by just joining the room.
//

#pragma once

#include <QObject>
#include <QDialog>
#include <QHash>
#include <QVector>
#include <QStringList>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <functional>

class QNetworkReply;
class QTimer;
class QTableWidget;
class QCheckBox;
class QComboBox;
class QSpinBox;
class QLabel;

// One watched place. EC entries carry province + citypage site code; NWS
// entries a point (the API returns every alert whose zone contains it).
// Alerts are REGIONAL at both providers: one entry per operational area is
// enough — duplicates across nearby entries dedupe by text anyway.
struct WxPlace {
    QString name;                 // display name, e.g. "Shawinigan"
    QString source;               // "ec" | "nws"
    QString prov;                 // EC: province dir, e.g. "QC"
    QString code;                 // EC: site code, e.g. "s0000635"
    double  lat = 0.0, lon = 0.0; // NWS point
};

class WxService : public QObject
{
    Q_OBJECT
public:
    explicit WxService(QObject *parent = nullptr);

    // MainWindow hands the actual TX over (checks the TNC link, joins WX,
    // sends through the normal chat path — outbox, pacing, numbering).
    // Returns false when the line cannot leave now: the alert stays
    // pending and is offered again, never dropped silently.
    void setSender(std::function<bool(const QString &line)> fn) { m_send = std::move(fn); }

    // Per-callsign jitter band, so two stations serving WX never post the
    // same new alert at the same instant — the loser hears it and stands down.
    void setJitterSeed(const QString &callsign);

    // Every engine event passes through here: WX room lines (ours and
    // received, gap-recovered included) feed the on-air suppression.
    void observe(const QString &type, const QJsonObject &o);

    bool    enabled() const { return m_enabled; }
    QString lang() const { return m_lang; }          // "e" | "f" (EC fetches)
    int     pollMin() const { return m_pollMin; }
    int     maxPerCycle() const { return m_maxPerCycle; }
    int     minSev() const { return m_minSev; }      // 1 all, 2 medium+, 3 high only
    QVector<WxPlace> places() const { return m_places; }

    void setEnabled(bool on);
    void setLang(const QString &l);
    void setPollMin(int m);
    void setMaxPerCycle(int n);
    void setMinSev(int s);
    void setPlaces(const QVector<WxPlace> &p);

    QString statusText() const;                      // for the dialog
    void openDialog(QWidget *parent);

public slots:
    void pollNow();

signals:
    void statusChanged();
    void enabledChanged(bool on);
    void trouble(const QString &msg);    // repeated failures, surfaced LOUDLY

private slots:
    void onFinished(QNetworkReply *reply);
    void pendTick();

private:
    struct Alert {                       // one active alert, packet-ready
        QString tag;                     // 6 hex chars of the canonical key
        QString event;                   // short name, reused on the ENDED line
        QString line;                    // text WITHOUT the "WX#tag " prefix
        int     sev = 1;                 // 3 high / 2 medium / 1 low-unknown
    };
    struct Known {                       // what the net already knows (persisted)
        QString event;
        qint64  firstMs = 0;
        bool    seen = false;            // OUR OWN feed showed it active once —
                                         // only then may its absence mean ENDED
        bool    announced = false;       // its WX#tag line was on the air
        bool    ended = false;           // its ENDED line was on the air
        qint64  endedMs = 0;
    };
    struct Pend {                        // waiting out the jitter hold-off
        Alert  a;
        bool   endedLine = false;
        qint64 dueMs = 0;
    };

    void loadConfig();
    void loadPlaces();
    void savePlaces() const;
    void loadState();
    void saveState() const;
    static QString dataDir();
    static QString tagOf(const QString &key);
    static QString shrink(QString t);    // MAX/MIN + 3-letter weekdays + collapse
    static int     ecSev(const QString &priority);
    static int     nwsSev(const QString &severity);

    void startEcDir(int placeIdx, int hourBack);
    void parseEcXml(int placeIdx, const QByteArray &xml);
    void parseNws(int placeIdx, const QByteArray &json);
    void cycleDone(const QString &err);
    void finishCycle();
    int  holdoffMs() const;
    void queuePost(const Alert &a, bool endedLine);
    void markOnAir(const QString &tag, bool endedLine, const QString &eventHint);

    // config (QSettings wx/*)
    bool    m_enabled = false;
    QString m_lang = QStringLiteral("f");
    int     m_pollMin = 10;
    int     m_maxPerCycle = 5;
    int     m_minSev = 1;
    QVector<WxPlace> m_places;

    // state
    QHash<QString, Known> m_known;
    QVector<Pend> m_pend;
    bool m_skipEndedOnce = false;        // language change rewrites EC tags:
                                         // one cycle must not read that as ENDED

    // one poll cycle
    bool m_cycleActive = false;
    int  m_cycleOutstanding = 0;
    bool m_cycleFetchFailed = false;     // any place failed -> no ENDED calls
    QHash<QString, Alert> m_cycleAlerts;
    QStringList m_cycleErrors;

    // status (shown in the dialog — failures are never silent)
    qint64  m_lastPollMs = 0;
    QString m_lastResult;
    int     m_failStreak = 0;
    int     m_postedToday = 0;
    QString m_postedDay;

    QNetworkAccessManager m_nam;
    QTimer *m_pollTimer = nullptr;
    QTimer *m_pendTimer = nullptr;
    int     m_jitterBand = 0;
    std::function<bool(const QString &)> m_send;
};

// Network ▸ "WX alerts…" — enable, language, cadence, severity floor and the
// watch list. Status shows the last poll result loudly, success or failure.
class WxDialog : public QDialog
{
    Q_OBJECT
public:
    explicit WxDialog(WxService *svc, QWidget *parent = nullptr);

private:
    void refreshTable();
    void refreshStatus();
    void addEc();
    void addNws();
    void removeRow();

    WxService    *m_svc;
    QCheckBox    *m_on;
    QComboBox    *m_lang;
    QSpinBox     *m_poll;
    QSpinBox     *m_max;
    QComboBox    *m_sev;
    QTableWidget *m_table;
    QLabel       *m_status;
};
