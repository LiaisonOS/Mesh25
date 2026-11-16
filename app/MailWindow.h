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

class QListWidget;
class QTextEdit;
class QPushButton;
class QLabel;

class MailWindow : public QDialog
{
    Q_OBJECT

public:
    explicit MailWindow(const QString &myCall, QWidget *parent = nullptr);

    void setMyCall(const QString &c) { m_myCall = c; }
    void addIncoming(const QString &from, const QString &subject, const QString &body,
                     const QString &verification, qint64 ts,
                     const QString &parkedVia = QString());
    void markAcked(const QString &id);                 // a Sent item was delivered
    void openCompose(const QString &to = QString());   // from the main window's menu
    int  unreadCount() const;
    // Known stations the operator can pin as a mesh relay (roster callsigns).
    void setRelayStations(const QStringList &calls) { m_relayStations = calls; }
    void setParkItems(const QJsonArray &items);        // mail we're holding for others
    void showParkFolder();                             // switch to the Park folder

signals:
    // id lets the sender match the ACK back to this message and retry it.
    // relayVia = a pinned relay station (empty = let the mesh auto-route).
    // parkHost non-empty = leave it at that mailbox station (store-and-forward),
    // which overrides viaMesh/relayVia.
    void sendRequested(const QString &to, const QString &id,
                       const QString &subject, const QString &body,
                       bool viaMesh, const QString &relayVia, const QString &parkHost);
    void unreadChanged(int n);
    void purgeRequested(const QString &id);     // drop a held (Park) message
    void sendHeldRequested(const QString &id);  // force-deliver a held (Park) message now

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
    };
    void load();
    void save();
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
