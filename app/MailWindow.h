//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : QtChattervox mailbox — store-and-forward mail (subject + body) to a
//           callsign. Inbox / Sent folders, persisted to JSON. Compose with a
//           500-char body cap. Transport is handled by the bridge (mail cmd);
//           this window only composes, displays, and stores.
//

#pragma once

#include <QDialog>
#include <QVector>
#include <QString>
#include <QStringList>
#include <QJsonArray>
#include <QHash>
#include <QByteArray>

class QListWidget;
class QTextEdit;
class QPushButton;
class QLabel;

class MailWindow : public QDialog
{
    Q_OBJECT

public:
    explicit MailWindow(const QString &myCall, QWidget *parent = nullptr);

    // The mailbox belongs to the CALLSIGN (the operator), not to a net: when
    // the callsign changes, the mailbox shown changes with it.
    void setMyCall(const QString &c);
    void addIncoming(const QString &from, const QString &subject, const QString &body,
                     const QString &verification, qint64 ts,
                     const QString &parkedVia = QString());
    void markAcked(const QString &id);                 // a Sent item was delivered
    // A mail sent without the Compose window (a scripted drill): file it in
    // Sent so it shows, gets its delivery mark and is retried like any other.
    void recordSent(const QString &to, const QString &id, const QString &subject,
                    const QString &body, bool mesh);
#ifdef MESH25_DRILL
    // Scripted drills, acted on screen for a recording: Compose opens, the
    // fields are typed, Send is clicked. For a reply ("Re: ...") the received
    // mail is first selected in the Inbox, then Compose opens addressed to it.
    void scriptedSend(const QString &to, const QString &subject, const QString &body);
    void revealNewestInbox();    // a mail just arrived: Inbox forward, open it
    // The scenario is over for this station: once our last mail shows
    // delivered, finish on the Inbox with the newest received mail open.
    void endInInboxAfterDelivery();
#endif
    void openCompose(const QString &to = QString());   // from the main window's menu
    int  unreadCount() const;
    // Known stations the operator can pin as a mesh relay (roster callsigns).
    void setRelayStations(const QStringList &calls) { m_relayStations = calls; }
    void setParkItems(const QJsonArray &items);        // mail we're holding for others
    void showParkFolder();                             // switch to the Park folder
    // The folders as JSON, for a remote head to read the mailbox over the wire.
    QJsonArray inboxJson() const;
    QJsonArray sentJson() const;
    QJsonArray parkJson() const;
    // Compose + send from a remote head: files a Sent item and transmits it
    // through the same path (and retry) as the Compose window's Send button.
    void composeAndSend(const QString &to, const QString &subject, const QString &body,
                        bool viaMesh = false, const QString &relayVia = QString(),
                        const QString &parkHost = QString());

signals:
    // id lets the sender match the ACK back to this message and retry it.
    // relayVia = a pinned relay station (empty = let the mesh auto-route).
    // parkHost non-empty = leave it at that mailbox station (store-and-forward),
    // which overrides viaMesh/relayVia.
    void sendRequested(const QString &to, const QString &id,
                       const QString &subject, const QString &body,
                       bool viaMesh, const QString &relayVia, const QString &parkHost);
    void unreadChanged(int n);
    void changed();                             // any folder changed (for remote-head sync)
    void purgeRequested(const QString &id);     // drop a held (Park) message
    void sendHeldRequested(const QString &id);  // force-deliver a held (Park) message now
    void checkParkedRequested();                // "any station holding my mail, send it"

private slots:
    void showInbox();
    void showSent();
    void showPark();
    void onCompose();
    void onReply();
    void onDelete();
    void onRetry();
    void onSelectionChanged();
    void retryTick();      // auto-retry timer

private:
    enum Folder { FInbox, FSent, FPark };
    struct Mail {
        QString peer;          // inbox: sender; sent: recipient; park: recipient (to)
        QString from;          // park: the original sender (held-for-others)
        QString id;            // message id (sent items; matched by ACK)
        QString subject, body, verification;
        qint64  ts = 0;
        bool    read = false;
        bool    acked = false; // sent: delivery confirmed
        int     attempts = 0;  // sent: transmit count (1 = initial)
        qint64  lastAttempt = 0;
        bool    mesh = false;  // sent: route via the mesh (reach up to 2 hops)
        QString via;           // sent: pinned relay callsign (empty = auto-route)
                               // inbox: the host it was parked via (if any)
        QString parkHost;      // sent: parked at this mailbox station (store-and-forward)
        QString net;           // sent: the copy of Mesh25 (the net) it was sent on -
                               // only that copy re-sends it by itself
    };
#ifdef MESH25_DRILL
    struct Script { bool on = false; bool typeTo = false; QString to, subject, body; };
    Script m_script;                 // consumed by the next openCompose()
    QString m_lastScriptedId;        // the last mail a drill sent from here
    bool    m_endPending = false;    // finish on the Inbox once it is delivered
    bool    m_scriptBusy = false;    // a scripted mail is being typed / sent
#endif
    void load();
    void save();
    // One mailbox per callsign, shared by every copy of Mesh25 running under
    // that callsign (two nets, one operator). Two programs may write it: each
    // save first takes in what the other wrote, and each copy re-reads the
    // file when the other changes it. A deletion is remembered so the other
    // copy does not bring the mail back.
    QString baseCall() const;
    static QString keyOf(const Mail &m, bool sent);
    bool readDisk(QVector<Mail> &inbox, QVector<Mail> &sent,
                  QHash<QString, qint64> &gone, QByteArray *raw = nullptr) const;
    static bool mergeInto(QVector<Mail> &inbox, QVector<Mail> &sent, QHash<QString, qint64> &gone,
                          const QVector<Mail> &dInbox, const QVector<Mail> &dSent,
                          const QHash<QString, qint64> &dGone);
    void watchDisk();
    void onDiskChanged();
    void refresh();
    void transmit(Mail &m);    // (re)send a sent-item + bump attempts
    QString newId() const;
    QString dataPath() const;
    QVector<Mail> &folder() { return m_folder == FSent ? m_sent
                                   : m_folder == FPark ? m_park : m_inbox; }

    static const int kMaxAttempts = 4;         // initial + 3 auto-retries
    static const int kRetrySecs   = 300;       // 5 min between auto-retries

    QVector<Mail> m_inbox, m_sent, m_park;     // m_park = held for others (not persisted)
    Folder        m_folder = FInbox;
    QString       m_myCall;
    QString       m_net;             // this copy's name (empty = unnamed copy)
    QHash<QString, qint64> m_gone;   // deleted mails: key -> when (shared with the other copy)
    QByteArray    m_diskHash;        // what the mailbox file held when we last read / wrote it
    bool       m_saveLater = false;   // the mailbox lock was busy: a save is waiting to be redone
    class QFileSystemWatcher *m_watch = nullptr;
    QStringList   m_relayStations;   // roster callsigns offered as pinned relays

    QListWidget *m_list     = nullptr;
    QTextEdit   *m_reader   = nullptr;
    QPushButton *m_inboxBtn = nullptr;
    QPushButton *m_sentBtn  = nullptr;
    QPushButton *m_parkBtn  = nullptr;
    QPushButton *m_replyBtn = nullptr;
    QPushButton *m_retryBtn = nullptr;
    QPushButton *m_delBtn   = nullptr;
    class QTimer *m_retryTimer = nullptr;
};
