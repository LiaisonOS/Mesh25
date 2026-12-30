//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : QtChattervox mailbox implementation.
//

#include "MailWindow.h"
#include "Theme.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QListWidget>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QLabel>
#include <QLineEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>
#include <QRegularExpression>
#include <QMessageBox>
#include <QTimer>
#include <QSet>
#include <memory>
#include <QRandomGenerator>
#include <QColor>
#include <QLockFile>
#include <QSaveFile>
#include <QFileSystemWatcher>
#include <QCryptographicHash>
#include <algorithm>
#include "Instance.h"

static const int kSubjectMax = 60;
static const int kBodyMax     = 500;

MailWindow::MailWindow(const QString &myCall, QWidget *parent)
    : QDialog(parent)
    , m_myCall(myCall)
    , m_net(mesh25::netName().isEmpty() ? mesh25::instanceName() : QStringLiteral("net-") + mesh25::netName())
{
    setWindowTitle("Mesh25 — Mailbox");
    resize(640, 460);
    setWindowFlags(Qt::Window);        // plain window type (clears QDialog's
                                       // dialog hint that WMs keep above parent)
    setWindowModality(Qt::NonModal);

    // Top-level window → no longer inherits the main window's stylesheet, so
    // re-apply the green button look here.
    setStyleSheet(
        "QPushButton { background: " + Mesh25Theme::mid() + "; border: none; padding: 6px 12px; color: #fff; }"
        "QPushButton:hover { background: " + Mesh25Theme::accent() + "; }"
        "QPushButton:disabled { background: #555; color: #999; }");

    QVBoxLayout *root = new QVBoxLayout(this);

    // Folder + action toolbar
    QHBoxLayout *bar = new QHBoxLayout();
    m_inboxBtn = new QPushButton("Inbox", this);
    m_sentBtn  = new QPushButton("Sent", this);
    m_parkBtn  = new QPushButton("📦 Park", this);
    m_parkBtn->setToolTip("Mail you're holding for other stations until they pick it up");
    m_inboxBtn->setCheckable(true); m_sentBtn->setCheckable(true); m_parkBtn->setCheckable(true);
    m_inboxBtn->setChecked(true);
    QPushButton *checkParkedBtn = new QPushButton("Check parked", this);
    checkParkedBtn->setToolTip("Ask any mailbox station to send mail it is holding for us");
    QPushButton *composeBtn = new QPushButton("Compose…", this);
    m_replyBtn = new QPushButton("Reply", this);
    m_retryBtn = new QPushButton("Retry", this);
    m_delBtn   = new QPushButton("Delete", this);
    m_replyBtn->setEnabled(false); m_retryBtn->setEnabled(false); m_delBtn->setEnabled(false);
    m_retryBtn->setToolTip("Re-send this message (same id) — for Sent items with no ACK yet");
    bar->addWidget(m_inboxBtn);
    bar->addWidget(m_sentBtn);
    bar->addWidget(m_parkBtn);
    bar->addStretch(1);
    bar->addWidget(checkParkedBtn);
    bar->addWidget(composeBtn);
    bar->addWidget(m_replyBtn);
    bar->addWidget(m_retryBtn);
    bar->addWidget(m_delBtn);
    root->addLayout(bar);

    // List (top) + reader (bottom)
    m_list = new QListWidget(this);
    m_reader = new QTextEdit(this);
    m_reader->setReadOnly(true);
    root->addWidget(m_list, 2);
    root->addWidget(m_reader, 3);

    connect(m_inboxBtn,  &QPushButton::clicked, this, &MailWindow::showInbox);
    connect(m_sentBtn,   &QPushButton::clicked, this, &MailWindow::showSent);
    connect(m_parkBtn,   &QPushButton::clicked, this, &MailWindow::showPark);
    connect(checkParkedBtn, &QPushButton::clicked, this, [this]{ emit checkParkedRequested(); });
    connect(composeBtn,  &QPushButton::clicked, this, &MailWindow::onCompose);
    connect(m_replyBtn,  &QPushButton::clicked, this, &MailWindow::onReply);
    connect(m_retryBtn,  &QPushButton::clicked, this, &MailWindow::onRetry);
    connect(m_delBtn,    &QPushButton::clicked, this, &MailWindow::onDelete);
    connect(m_list, &QListWidget::currentRowChanged, this, &MailWindow::onSelectionChanged);

    // Auto-retry: every minute, re-send pending (un-acked) Sent items that are
    // due, up to kMaxAttempts. Stops as soon as an ACK arrives.
    m_retryTimer = new QTimer(this);
    m_retryTimer->setInterval(60 * 1000);
    connect(m_retryTimer, &QTimer::timeout, this, &MailWindow::retryTick);
    m_retryTimer->start();

    load();
    refresh();
    watchDisk();
}

QString MailWindow::newId() const
{
    // Short, airtime-cheap, collision-resistant enough for a local net.
    quint32 r = QRandomGenerator::global()->generate();
    return QString::number(r, 36).right(5).rightJustified(5, '0');
}

void MailWindow::transmit(Mail &m)
{
    emit sendRequested(m.peer, m.id, m.subject, m.body, m.mesh, m.via, m.parkHost);
    m.attempts += 1;
    m.lastAttempt = QDateTime::currentMSecsSinceEpoch();
}

// The operator's callsign without the station part (VA2OPS-1 -> VA2OPS).
QString MailWindow::baseCall() const
{
    QString out;
    for (const QChar c : m_myCall.section('-', 0, 0).toUpper())
        if (c.isLetterOrNumber()) out += c;
    return out.isEmpty() ? QStringLiteral("NOCALL") : out;
}

// One mailbox file per callsign, in the folder every copy shares.
QString MailWindow::dataPath() const
{
    return mesh25::legacyChatDir() + "/mail-" + baseCall() + ".json";
}

void MailWindow::setMyCall(const QString &c)
{
    const QString before = baseCall();
    m_myCall = c;
    if (baseCall() == before) return;
    m_inbox.clear(); m_sent.clear(); m_gone.clear(); m_diskHash.clear();
    load();
    refresh();
    emit unreadChanged(unreadCount());
    emit changed();
}

// What makes a mail "the same mail" in both copies: a Sent item has its
// message id; a received one is told by who sent what, and when.
QString MailWindow::keyOf(const Mail &m, bool sent)
{
    if (sent && !m.id.isEmpty()) return "S:" + m.id;
    const QByteArray h = QCryptographicHash::hash(
        (m.peer + '|' + QString::number(m.ts) + '|' + m.subject + '|' + m.body).toUtf8(),
        QCryptographicHash::Sha1).toHex().left(20);
    return QString(sent ? "S#" : "I#") + QString::fromLatin1(h);
}

bool MailWindow::readDisk(QVector<Mail> &inbox, QVector<Mail> &sent,
                          QHash<QString, qint64> &gone, QByteArray *raw) const
{
    QFile f(dataPath());
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray bytes = f.readAll();
    f.close();
    if (raw) *raw = bytes;
    const QJsonObject o = QJsonDocument::fromJson(bytes).object();
    auto readArr = [](const QJsonArray &a) {
        QVector<Mail> v;
        for (const QJsonValue &jv : a) {
            const QJsonObject m = jv.toObject();
            Mail x;
            x.peer = m.value("peer").toString();
            x.id = m.value("id").toString();
            x.subject = m.value("subject").toString();
            x.body = m.value("body").toString();
            x.verification = m.value("verification").toString();
            x.ts = (qint64) m.value("ts").toDouble();
            x.read = m.value("read").toBool(true);
            x.acked = m.value("acked").toBool(false);
            x.attempts = m.value("attempts").toInt(0);
            x.lastAttempt = (qint64) m.value("lastAttempt").toDouble();
            x.mesh = m.value("mesh").toBool(false);
            x.via = m.value("via").toString();
            x.parkHost = m.value("parkHost").toString();
            x.net = m.value("net").toString();
            v.append(x);
        }
        return v;
    };
    inbox = readArr(o.value("inbox").toArray());
    sent  = readArr(o.value("sent").toArray());
    gone.clear();
    const QJsonObject g = o.value("gone").toObject();
    for (auto it = g.begin(); it != g.end(); ++it) gone.insert(it.key(), (qint64) it.value().toDouble());
    return true;
}

// Bring what is on disk into (inbox, sent, gone). Returns true if they changed.
bool MailWindow::mergeInto(QVector<Mail> &inbox, QVector<Mail> &sent, QHash<QString, qint64> &gone,
                           const QVector<Mail> &dInbox, const QVector<Mail> &dSent,
                           const QHash<QString, qint64> &dGone)
{
    bool changed = false;
    for (auto it = dGone.begin(); it != dGone.end(); ++it)
        if (!gone.contains(it.key()) || gone.value(it.key()) < it.value()) gone.insert(it.key(), it.value());
    auto one = [&](QVector<Mail> &mem, const QVector<Mail> &disk, bool isSent) {
        QHash<QString, int> at;
        for (int i = 0; i < mem.size(); ++i) at.insert(keyOf(mem[i], isSent), i);
        bool added = false;
        for (const Mail &d : disk) {
            const QString k = keyOf(d, isSent);
            if (gone.contains(k)) continue;                 // deleted in one of the copies
            const auto it = at.constFind(k);
            if (it == at.constEnd()) {                      // the other copy has a mail we do not
                mem.append(d); at.insert(k, mem.size() - 1); added = changed = true;
                continue;
            }
            Mail &m = mem[*it];                             // same mail: keep the furthest state
            if (d.read && !m.read)             { m.read = true;                changed = true; }
            if (d.acked && !m.acked)           { m.acked = true;               changed = true; }
            if (d.attempts > m.attempts)       { m.attempts = d.attempts;      changed = true; }
            if (d.lastAttempt > m.lastAttempt) {
                m.lastAttempt = d.lastAttempt; changed = true;
                // Whoever sent it LAST owns it: a Retry pressed in the other
                // copy hands the mail over to that net. (Without this both
                // copies kept re-sending it.)
                if (m.net != d.net) m.net = d.net;
            }
        }
        for (int i = mem.size() - 1; i >= 0; --i)
            if (gone.contains(keyOf(mem[i], isSent))) { mem.removeAt(i); changed = true; }
        if (added)                                          // newest first, as the folders show them
            std::stable_sort(mem.begin(), mem.end(), [](const Mail &a, const Mail &b) { return a.ts > b.ts; });
    };
    one(inbox, dInbox, false);
    one(sent, dSent, true);
    return changed;
}

void MailWindow::load()
{
    QByteArray raw;
    if (!readDisk(m_inbox, m_sent, m_gone, &raw)) return;
    m_diskHash = QCryptographicHash::hash(raw, QCryptographicHash::Sha1);
    // One Sent entry per message id (an earlier build could file a copy).
    {
        QSet<QString> seen;
        for (int i = 0; i < m_sent.size(); ) {
            const QString id = m_sent[i].id;
            if (!id.isEmpty() && seen.contains(id)) {
                for (Mail &k : m_sent)            // keep the delivered mark if the copy had it
                    if (k.id == id && m_sent[i].acked) { k.acked = true; break; }
                m_sent.removeAt(i);
            } else { seen.insert(id); ++i; }
        }
    }
}

// The other copy of Mesh25 (same callsign, other net) wrote the mailbox:
// take its changes in and show them.
void MailWindow::watchDisk()
{
    QDir().mkpath(mesh25::legacyChatDir());
    m_watch = new QFileSystemWatcher(this);
    m_watch->addPath(mesh25::legacyChatDir());
    connect(m_watch, &QFileSystemWatcher::directoryChanged, this, [this]() {
        QTimer::singleShot(200, this, &MailWindow::onDiskChanged);
    });
}

void MailWindow::onDiskChanged()
{
    QVector<Mail> di, ds; QHash<QString, qint64> dg; QByteArray raw;
    if (!readDisk(di, ds, dg, &raw)) return;
    const QByteArray h = QCryptographicHash::hash(raw, QCryptographicHash::Sha1);
    if (h == m_diskHash) return;                  // our own write, or nothing new
    m_diskHash = h;
    if (!mergeInto(m_inbox, m_sent, m_gone, di, ds, dg)) return;
    // The mail being read stays open and selected: the other copy writing the
    // mailbox used to blank the reader.
    QString keep;
    {
        const int row = m_list->currentRow();
        if (m_folder != FPark && row >= 0 && row < folder().size())
            keep = keyOf(folder()[row], m_folder == FSent);
    }
    refresh();
    if (!keep.isEmpty()) {
        const QVector<Mail> &v = folder();
        for (int i = 0; i < v.size(); ++i)
            if (keyOf(v[i], m_folder == FSent) == keep) { m_list->setCurrentRow(i); break; }
    }
    emit unreadChanged(unreadCount());
    emit changed();
}

void MailWindow::save()
{
    QDir().mkpath(QFileInfo(dataPath()).absolutePath());
    auto toArr = [](const QVector<Mail> &v) {
        QJsonArray a;
        for (const Mail &x : v) {
            QJsonObject m;
            m.insert("peer", x.peer);
            m.insert("id", x.id);
            m.insert("subject", x.subject);
            m.insert("body", x.body);
            m.insert("verification", x.verification);
            m.insert("ts", (double) x.ts);
            m.insert("read", x.read);
            m.insert("acked", x.acked);
            m.insert("attempts", x.attempts);
            m.insert("lastAttempt", (double) x.lastAttempt);
            m.insert("mesh", x.mesh);
            m.insert("via", x.via);
            m.insert("parkHost", x.parkHost);
            if (!x.net.isEmpty()) m.insert("net", x.net);
            a.append(m);
        }
        return a;
    };
    // The other copy may have written since we last read: one writer at a time,
    // and what goes to disk is OUR folders plus anything it added. Our own
    // lists are not touched here (a row may be selected); they catch up through
    // onDiskChanged().
    QLockFile lock(dataPath() + ".lock");
    lock.setStaleLockTime(15000);
    if (!lock.tryLock(3000)) {
        // The other copy is writing (a slow USB stick): this copy does NOT
        // write over it. What is in memory is kept and saved a moment later.
        if (!m_saveLater) {
            m_saveLater = true;
            QTimer::singleShot(2000, this, [this]() { m_saveLater = false; save(); });
        }
        return;
    }
    QVector<Mail> inbox = m_inbox, sent = m_sent;
    QHash<QString, qint64> gone = m_gone;
    bool tookIn = false;                              // did the file hold something we do not have?
    {
        QVector<Mail> di, ds; QHash<QString, qint64> dg;
        if (readDisk(di, ds, dg)) tookIn = mergeInto(inbox, sent, gone, di, ds, dg);
    }
    const qint64 old = QDateTime::currentMSecsSinceEpoch() - qint64(90) * 24 * 3600 * 1000;
    QJsonObject g;                                    // deletions older than 90 days are forgotten
    for (auto it = gone.begin(); it != gone.end(); ++it)
        if (it.value() >= old) g.insert(it.key(), (double) it.value());
    QJsonObject o;
    o.insert("inbox", toArr(inbox));
    o.insert("sent", toArr(sent));
    if (!g.isEmpty()) o.insert("gone", g);
    const QByteArray bytes = QJsonDocument(o).toJson(QJsonDocument::Compact);
    QSaveFile f(dataPath());                          // whole file or nothing
    if (f.open(QIODevice::WriteOnly)) {
        f.write(bytes);
        if (f.commit() && !tookIn)
            m_diskHash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha1);
        // tookIn: the file holds more than we show -> onDiskChanged() brings it in
    }
    lock.unlock();
    // Tell the phone remote head: every change to the mailbox goes through
    // here (new mail, delivered marks, retries, deletions).
    emit changed();
}

int MailWindow::unreadCount() const
{
    int n = 0;
    for (const Mail &m : m_inbox) if (!m.read) ++n;
    return n;
}

QJsonArray MailWindow::inboxJson() const
{
    QJsonArray arr;
    for (const Mail &m : m_inbox)
        arr.append(QJsonObject{
            { "from", m.peer }, { "subject", m.subject }, { "body", m.body },
            { "ts", (double) m.ts }, { "read", m.read }, { "via", m.via },
            { "verification", m.verification },
        });
    return arr;
}

QJsonArray MailWindow::sentJson() const
{
    QJsonArray arr;
    for (const Mail &m : m_sent)
        arr.append(QJsonObject{
            { "to", m.peer }, { "id", m.id }, { "subject", m.subject }, { "body", m.body },
            { "ts", (double) m.ts }, { "acked", m.acked }, { "attempts", m.attempts },
            { "mesh", m.mesh }, { "via", m.via }, { "parkHost", m.parkHost },
        });
    return arr;
}

QJsonArray MailWindow::parkJson() const
{
    QJsonArray arr;
    for (const Mail &m : m_park)
        arr.append(QJsonObject{
            { "to", m.peer }, { "from", m.from }, { "id", m.id },
            { "subject", m.subject }, { "body", m.body }, { "ts", (double) m.ts },
        });
    return arr;
}

void MailWindow::composeAndSend(const QString &to, const QString &subject, const QString &body,
                                bool viaMesh, const QString &relayVia, const QString &parkHost)
{
    if (to.trimmed().isEmpty()) return;
    Mail m;
    m.peer = to.trimmed().toUpper();
    m.id = newId();
    m.subject = subject.left(kSubjectMax);
    m.body = body.left(kBodyMax);
    m.mesh = viaMesh;
    m.via = relayVia;
    m.parkHost = parkHost;
    m.net = m_net;
    m.ts = QDateTime::currentMSecsSinceEpoch();
    m.attempts = 0;
    m_sent.prepend(m);
    transmit(m_sent.first());        // emits sendRequested (→ on the air) + bumps attempts
    save();
    if (m_folder == FSent) refresh();
}

void MailWindow::addIncoming(const QString &from, const QString &subject, const QString &body,
                             const QString &verification, qint64 ts, const QString &parkedVia)
{
    Mail x;
    x.peer = from; x.subject = subject; x.body = body;
    x.verification = verification; x.ts = ts ? ts : QDateTime::currentMSecsSinceEpoch();
    x.via = parkedVia;   // inbox: the mailbox host it came through (if any)
    x.read = false;
    m_gone.remove(keyOf(x, false));        // it came again: it is wanted again
    m_inbox.prepend(x);
    save();
    if (m_folder == FInbox) refresh();
    emit unreadChanged(unreadCount());
}

void MailWindow::markAcked(const QString &id)
{
    bool changed = false;
    for (Mail &m : m_sent)
        if (m.id == id && !m.acked) { m.acked = true; changed = true; }
    if (changed) { save(); if (m_folder == FSent) refresh(); }
#ifdef MESH25_DRILL
    if (m_endPending && id == m_lastScriptedId) {      // last scripted mail delivered
        m_endPending = false;
        if (m_folder == FSent && !m_sent.isEmpty()) m_list->setCurrentRow(0);
        QTimer::singleShot(3000, this, [this] { revealNewestInbox(); });
    }
#endif
}

void MailWindow::recordSent(const QString &to, const QString &id, const QString &subject,
                            const QString &body, bool mesh)
{
    if (id.isEmpty()) return;
    for (const Mail &x : m_sent) if (x.id == id) return;   // composed here: already filed
    Mail m;
    m.peer = to; m.id = id; m.subject = subject; m.body = body; m.mesh = mesh;
    m.net = m_net;
    m.ts = m.lastAttempt = QDateTime::currentMSecsSinceEpoch();
    m.attempts = 1;
    m_sent.prepend(m);
    save();
    if (m_folder == FSent) refresh();
}

#ifdef MESH25_DRILL
void MailWindow::scriptedSend(const QString &to, const QString &subject, const QString &body)
{
    show(); raise(); activateWindow();
    m_scriptBusy = true;
    const bool reply = subject.startsWith("Re:", Qt::CaseInsensitive);
    if (reply) {
        // Find the mail we are answering and show it, like an operator about
        // to press Reply.
        showInbox();
        const QString orig = subject.mid(3).trimmed();
        const QString base = to.section('-', 0, 0).toUpper();
        for (int i = 0; i < m_inbox.size(); ++i)
            if (m_inbox[i].peer.section('-', 0, 0).toUpper() == base
                && m_inbox[i].subject.contains(orig, Qt::CaseInsensitive)) {
                m_list->setCurrentRow(i);
                break;
            }
    }
    QTimer::singleShot(reply ? 2500 : 900, this, [this, to, subject, body, reply]() {
        m_script = Script{ true, !reply, to, subject, body };
        openCompose(reply ? to : QString());
    });
}

void MailWindow::revealNewestInbox()
{
    show(); raise();
    showInbox();
    if (m_list->count() > 0) m_list->setCurrentRow(0);
}

void MailWindow::endInInboxAfterDelivery()
{
    // Still typing or sending the last mail: wait for it, then for its receipt.
    if (m_scriptBusy) {
        m_endPending = true;
        QTimer::singleShot(120000, this, [this] {      // no receipt: finish anyway
            if (m_endPending) { m_endPending = false; revealNewestInbox(); }
        });
        return;
    }
    bool delivered = m_lastScriptedId.isEmpty();
    for (const Mail &m : m_sent)
        if (m.id == m_lastScriptedId && m.acked) delivered = true;
    if (delivered) {                 // let the delivered mark be seen, then go
        QTimer::singleShot(3000, this, [this] { revealNewestInbox(); });
        return;
    }
    m_endPending = true;             // markAcked() finishes it
    QTimer::singleShot(90000, this, [this] {           // no receipt: finish anyway
        if (m_endPending) { m_endPending = false; revealNewestInbox(); }
    });
}
#endif

void MailWindow::retryTick()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool changed = false;
    for (Mail &m : m_sent) {
        if (m.acked || m.attempts <= 0 || m.attempts >= kMaxAttempts) continue;
        // Mail with NO owner (sent before copies had names) is nobody's to
        // re-send unless a copy takes it: this one does, and says so in `net`.
        if (m.net.isEmpty() && !m_net.isEmpty()) m.net = m_net;
        // (a mail marked with this RADIO's name is from before mail followed the net: still ours)
        if (m.net != m_net && m.net != mesh25::instanceName()) continue;      // sent on the OTHER net: that copy re-sends it, not this one
        if (now - m.lastAttempt >= (qint64) kRetrySecs * 1000) {
            transmit(m);
            changed = true;
        }
    }
    if (changed) { save(); if (m_folder == FSent) refresh(); }
}

void MailWindow::onRetry()
{
    if (m_folder != FSent) return;
    const int row = m_list->currentRow();
    if (row < 0 || row >= m_sent.size()) return;
    Mail &m = m_sent[row];
    if (m.acked) return;
    m.net = m_net;                         // the operator re-sends it from here: it is this net's now
    transmit(m);
    save();
    refresh();
    m_list->setCurrentRow(row);
}

void MailWindow::showInbox() { m_folder = FInbox; m_inboxBtn->setChecked(true); m_sentBtn->setChecked(false); m_parkBtn->setChecked(false); refresh(); }
void MailWindow::showSent()  { m_folder = FSent;  m_inboxBtn->setChecked(false); m_sentBtn->setChecked(true);  m_parkBtn->setChecked(false); refresh(); }
void MailWindow::showPark()  { m_folder = FPark;  m_inboxBtn->setChecked(false); m_sentBtn->setChecked(false); m_parkBtn->setChecked(true);  refresh(); }
void MailWindow::showParkFolder() { showPark(); }

void MailWindow::refresh()
{
    m_list->clear();
    const QVector<Mail> &v = folder();
    for (const Mail &m : v) {
        const QString when = QDateTime::fromMSecsSinceEpoch(m.ts).toString("dd MMM HH:mm");
        const QString who = m_folder == FSent ? ("to " + m.peer)
                          : m_folder == FPark ? QString("%1 → %2").arg(m.from, m.peer)
                          : m.peer;
        QString label = QString("%1   %2   —   %3")
                            .arg(who, when, m.subject.isEmpty() ? "(no subject)" : m.subject);
        QListWidgetItem *it = new QListWidgetItem(label, m_list);
        if (m_folder == FInbox && !m.read) {
            QFont f = it->font(); f.setBold(true); it->setFont(f);
        }
        if (m_folder == FPark) {
            const qint64 mins = m.ts ? (QDateTime::currentMSecsSinceEpoch() - m.ts) / 60000 : 0;
            it->setText(label + (mins < 60 ? QString("   ⏳ held %1 min").arg(mins)
                                           : QString("   ⏳ held %1h %2m").arg(mins / 60).arg(mins % 60)));
            it->setForeground(QColor("#6cb6ff"));
        }
        if (m_folder == FSent) {
            const QString route = !m.parkHost.isEmpty() ? QString("  📦 at %1").arg(m.parkHost)
                                : m.mesh ? (m.via.isEmpty() ? "  ⇄ mesh"
                                                            : QString("  ⇄ via %1").arg(m.via))
                                : QString();
            if (m.acked) {
                it->setText(label + route + (m.parkHost.isEmpty() ? "   ✓ delivered"
                                                                  : "   ✓ picked up"));
                it->setForeground(QColor(Mesh25Theme::accent()));
            } else {
                const QString pend = m.parkHost.isEmpty() ? "   ⏳ pending" : "   ⏳ awaiting pickup";
                it->setText(label + route + pend
                            + (m.attempts > 1 ? QString(" (sent %1×)").arg(m.attempts) : QString()));
                it->setForeground(QColor("#e0a33a"));
            }
        }
    }
    m_reader->clear();
    m_replyBtn->setEnabled(false);
    m_retryBtn->setEnabled(false);
    m_delBtn->setEnabled(false);
    m_inboxBtn->setText(unreadCount() > 0 ? QString("Inbox (%1)").arg(unreadCount()) : "Inbox");
    m_parkBtn->setText(m_park.isEmpty() ? "📦 Park" : QString("📦 Park (%1)").arg(m_park.size()));
}

void MailWindow::onSelectionChanged()
{
    const int row = m_list->currentRow();
    QVector<Mail> &v = folder();
    if (row < 0 || row >= v.size()) {
        m_reader->clear();
        m_replyBtn->setEnabled(false);
        m_retryBtn->setEnabled(false);
        m_delBtn->setEnabled(false);
        return;
    }
    Mail &m = v[row];
    const QString when = QDateTime::fromMSecsSinceEpoch(m.ts).toString("ddd dd MMM yyyy HH:mm");
    const QString who = m_folder == FSent ? ("To: " + m.peer)
                      : m_folder == FPark ? QString("From: %1   →   For: %2").arg(m.from, m.peer)
                      : ("From: " + m.peer);
    QString vnote;
    if (m_folder == FInbox) {
        if (m.verification == "Valid") vnote = "  ✓ verified";
        else if (m.verification == "Invalid") vnote = "  ✗ bad signature";
        else if (m.verification == "KeyNotFound") vnote = "  ? unknown key";
        if (!m.via.isEmpty()) vnote += QString("  📦 parked via %1").arg(m.via);
    } else if (m_folder == FPark) {
        vnote = "  🏦 held here until the recipient picks it up";
    } else if (!m.parkHost.isEmpty()) {
        vnote = m.acked ? QString("  ✓ picked up from %1").arg(m.parkHost)
                        : QString("  📦 held at %1 — awaiting pickup (sent %2×)").arg(m.parkHost).arg(m.attempts);
    } else {
        vnote = m.acked ? "  ✓ delivered"
                        : QString("  ⏳ pending — no ACK yet (sent %1×)").arg(m.attempts);
    }
    m_reader->setHtml(QString(
        "<div style='color:#888;'>%1&nbsp;&nbsp;%2%3</div>"
        "<div style='font-weight:bold; margin:4px 0;'>%4</div>"
        "<hr><div style='white-space:pre-wrap;'>%5</div>")
        .arg(who.toHtmlEscaped(), when, vnote.toHtmlEscaped(),
             (m.subject.isEmpty() ? "(no subject)" : m.subject).toHtmlEscaped(),
             m.body.toHtmlEscaped()));
    // In the Park folder the "Reply" button becomes "Send now" (force-deliver).
    if (m_folder == FPark) {
        m_replyBtn->setText("Send now");
        m_replyBtn->setToolTip("Transmit this held message to its recipient now");
        m_replyBtn->setEnabled(true);
    } else {
        m_replyBtn->setText("Reply");
        m_replyBtn->setToolTip(QString());
        m_replyBtn->setEnabled(m_folder == FInbox);
    }
    m_retryBtn->setEnabled(m_folder == FSent && !m.acked);
    m_delBtn->setEnabled(true);
    m_delBtn->setText(m_folder == FPark ? "Drop" : "Delete");
    if (m_folder == FInbox && !m.read) {
        m.read = true;
        save();
        QFont f = m_list->item(row)->font(); f.setBold(false); m_list->item(row)->setFont(f);
        m_inboxBtn->setText(unreadCount() > 0 ? QString("Inbox (%1)").arg(unreadCount()) : "Inbox");
        emit unreadChanged(unreadCount());
    }
}

void MailWindow::onReply()
{
    const int row = m_list->currentRow();
    // In the Park folder this button is "Send now" — force-deliver the held item.
    if (m_folder == FPark) {
        if (row >= 0 && row < m_park.size()) emit sendHeldRequested(m_park[row].id);
        return;
    }
    if (m_folder != FInbox || row < 0 || row >= m_inbox.size()) return;
    const Mail &m = m_inbox[row];
    QString subj = m.subject;
    if (!subj.startsWith("Re:", Qt::CaseInsensitive)) subj = "Re: " + subj;
    openCompose(m.peer);
    // openCompose builds a fresh dialog; pre-filling the subject is handled there
    // via the `to` only, so set subject through a second path:
    // (kept simple: user edits subject in the compose dialog)
    Q_UNUSED(subj);
}

void MailWindow::onDelete()
{
    const int row = m_list->currentRow();
    QVector<Mail> &v = folder();
    if (row < 0 || row >= v.size()) return;
    if (m_folder == FPark) {
        // Held for others — drop it from the host store (engine handles it).
        emit purgeRequested(v[row].id);
        return;   // the engine will reply with the updated Park list
    }
    // Remember the deletion, so the other copy does not bring the mail back.
    m_gone.insert(keyOf(v[row], m_folder == FSent), QDateTime::currentMSecsSinceEpoch());
    v.remove(row);
    save();
    refresh();
}

void MailWindow::setParkItems(const QJsonArray &items)
{
    m_park.clear();
    for (const QJsonValue &jv : items) {
        const QJsonObject o = jv.toObject();
        Mail x;
        x.id      = o.value("id").toString();
        x.from    = o.value("from").toString();   // original sender
        x.peer    = o.value("to").toString();     // recipient we're holding for
        x.subject = o.value("subject").toString();
        x.body    = o.value("body").toString();
        x.ts      = (qint64) o.value("ts").toDouble();
        m_park.append(x);
    }
    if (m_folder == FPark) refresh();
    else m_parkBtn->setText(m_park.isEmpty() ? "📦 Park" : QString("📦 Park (%1)").arg(m_park.size()));
    emit changed();     // park folder changed → mirror to a remote head
}

void MailWindow::onCompose() { openCompose(QString()); }

void MailWindow::openCompose(const QString &to)
{
    QDialog dlg(this);
    dlg.setWindowTitle("Compose mail");
    dlg.resize(460, 360);
    QVBoxLayout *lay = new QVBoxLayout(&dlg);

    QFormLayout *form = new QFormLayout();
    QLineEdit *toEdit = new QLineEdit(to, &dlg);
    toEdit->setPlaceholderText("Callsign, e.g. VA2GWM or VA2GWM-7");
    QLineEdit *subjEdit = new QLineEdit(&dlg);
    subjEdit->setMaxLength(kSubjectMax);
    form->addRow("To:", toEdit);
    form->addRow("Subject:", subjEdit);
    lay->addLayout(form);

    QPlainTextEdit *bodyEdit = new QPlainTextEdit(&dlg);
    bodyEdit->setPlaceholderText("Message (max 500 characters — packet is slow)…");
    lay->addWidget(bodyEdit, 1);
    QLabel *counter = new QLabel(QString("0 / %1").arg(kBodyMax), &dlg);
    counter->setAlignment(Qt::AlignRight);
    counter->setStyleSheet("color:#888; font-size:11px;");
    lay->addWidget(counter);

    // Route choice: mesh reaches stations up to 2 hops away (default on);
    // uncheck for a direct single-frame send to a station we hear directly.
    QCheckBox *meshCheck = new QCheckBox("Relay via mesh (reach stations up to 2 hops away)", &dlg);
    meshCheck->setChecked(true);
    lay->addWidget(meshCheck);

    // Pinned relay: when you heard the recipient's beacon but your own RF to it
    // is too weak, force the mail through a better-placed station you trust.
    QFormLayout *relayForm = new QFormLayout();
    QComboBox *relayCombo = new QComboBox(&dlg);
    relayCombo->setEditable(true);   // pick a heard station OR type any callsign
    relayCombo->addItem("Auto — let the mesh pick the best relay", QString());
    for (const QString &call : m_relayStations)
        if (!call.isEmpty() && call != to.toUpper())   // can't relay through the recipient
            relayCombo->addItem(QString("Through %1").arg(call), call);
    relayCombo->lineEdit()->setPlaceholderText("Auto, or type a relay callsign");
    relayCombo->setToolTip("Pin a relay you trust, even one you haven't heard — "
                           "type its callsign (e.g. VA2BBB).");
    relayForm->addRow("Relay:", relayCombo);

    // Mail parking (store-and-forward): leave the message at a reliable station
    // everyone knows, for the recipient to pick up later. Overrides mesh/relay.
    QLineEdit *parkEdit = new QLineEdit(&dlg);
    parkEdit->setPlaceholderText("(optional) callsign of a mailbox station, e.g. VA2RELAY");
    parkEdit->setToolTip("Leave this message at a reliable \"mailbox\" station. The "
                         "recipient gets notified and picks it up when next on air.\n"
                         "If set, this overrides the mesh/relay choice above.");
    relayForm->addRow("Park at:", parkEdit);
    lay->addLayout(relayForm);
    // The relay choice only applies when going via the mesh AND not parking.
    auto syncRouteEnable = [meshCheck, relayCombo, parkEdit]() {
        const bool parking = !parkEdit->text().trimmed().isEmpty();
        relayCombo->setEnabled(meshCheck->isChecked() && !parking);
        meshCheck->setEnabled(!parking);
    };
    connect(meshCheck, &QCheckBox::toggled, &dlg, [syncRouteEnable](bool){ syncRouteEnable(); });
    connect(parkEdit, &QLineEdit::textChanged, &dlg, [syncRouteEnable](const QString&){ syncRouteEnable(); });

    connect(bodyEdit, &QPlainTextEdit::textChanged, &dlg, [bodyEdit, counter]() {
        QString t = bodyEdit->toPlainText();
        if (t.length() > kBodyMax) {
            t.truncate(kBodyMax);
            const int pos = qMin(bodyEdit->textCursor().position(), t.length());
            bodyEdit->blockSignals(true);
            bodyEdit->setPlainText(t);
            QTextCursor c = bodyEdit->textCursor(); c.setPosition(pos); bodyEdit->setTextCursor(c);
            bodyEdit->blockSignals(false);
        }
        counter->setText(QString("%1 / %2").arg(bodyEdit->toPlainText().length()).arg(kBodyMax));
    });

    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Cancel, &dlg);
    QPushButton *sendBtn = bb->addButton("Send", QDialogButtonBox::AcceptRole);
    lay->addWidget(bb);
    // Label the button for the action: "Park" whenever a Park-at station is set
    // (including your own call = self-park, which files it locally with no TX);
    // plain "Send" for a normal/mesh send.
    auto syncSendLabel = [sendBtn, parkEdit]() {
        sendBtn->setText(parkEdit->text().trimmed().isEmpty() ? "Send" : "Park");
    };
    connect(parkEdit, &QLineEdit::textChanged, &dlg, [syncSendLabel](const QString&){ syncSendLabel(); });
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(sendBtn, &QPushButton::clicked, &dlg, [&]() {
        const QString t = toEdit->text().trimmed().toUpper();
        static const QRegularExpression re("^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$");
        if (!re.match(t).hasMatch()) {
            QMessageBox::warning(&dlg, "Mail", "Enter a valid callsign, e.g. VA2GWM or VA2GWM-7.");
            return;
        }
        const QString subj = subjEdit->text().trimmed();
        const QString body = bodyEdit->toPlainText();
        if (body.isEmpty()) {
            QMessageBox::warning(&dlg, "Mail", "The message body is empty.");
            return;
        }
        Mail m;
        m.peer = t; m.id = newId(); m.subject = subj; m.body = body;
        m.ts = QDateTime::currentMSecsSinceEpoch(); m.read = true;
        m.acked = false; m.attempts = 0; m.lastAttempt = 0;
        m.net = m_net;
        const QString park = parkEdit->text().trimmed().toUpper();
        if (!park.isEmpty() && !re.match(park).hasMatch()) {
            QMessageBox::warning(&dlg, "Mail", "Park-at station must be a valid callsign, e.g. VA2RELAY.");
            return;
        }
        if (!park.isEmpty()) {
            // Store-and-forward: leave it at the mailbox host (overrides mesh).
            m.parkHost = park;
            m.mesh = false;
            m.via.clear();
        } else {
            m.mesh = meshCheck->isChecked();
            m.via.clear();
            if (m.mesh) {
                m.via = relayCombo->currentData().toString();   // picked from the list
                if (m.via.isEmpty()) {
                    // Typed free-form — accept only if it's a valid callsign (so the
                    // "Auto …" descriptive text isn't mistaken for a relay).
                    const QString typed = relayCombo->currentText().trimmed().toUpper();
                    if (re.match(typed).hasMatch()) m.via = typed;
                }
            }
        }
        // File it in Sent BEFORE transmitting: the engine reports the send
        // straight back, and that report must find this mail, not add a copy.
        m_sent.prepend(m);
        transmit(m_sent.first());    // sends + attempts=1
        save();
        showSent();                  // switch to Sent so they see it go pending
        dlg.accept();
    });

#ifdef MESH25_DRILL
    // A scripted drill types the mail into this very dialog, keystroke by
    // keystroke, then presses Send - the normal path does the rest.
    const bool scripted = m_script.on;
    if (scripted) {
        const Script sc = m_script;
        m_script = Script{};
        struct Typing { int stage = 0, pos = 0, wait = 0; };
        auto st = std::make_shared<Typing>();
        QTimer *typer = new QTimer(&dlg);
        typer->setInterval(55);
        connect(typer, &QTimer::timeout, &dlg,
                [st, sc, toEdit, subjEdit, bodyEdit, meshCheck, sendBtn, typer]() {
            if (st->wait > 0) { --st->wait; return; }
            auto typeInto = [&](const QString &text, auto put, int pauseAfter) {
                if (st->pos < text.size()) { put(text.at(st->pos++)); return; }
                st->pos = 0; ++st->stage; st->wait = pauseAfter;
            };
            switch (st->stage) {
            case 0:   // To: (a new mail; a reply already has it)
                if (!sc.typeTo) { ++st->stage; break; }
                toEdit->setFocus();
                typeInto(sc.to, [&](QChar c){ toEdit->insert(QString(c)); }, 8);
                break;
            case 1:
                subjEdit->setFocus();
                typeInto(sc.subject, [&](QChar c){ subjEdit->insert(QString(c)); }, 8);
                break;
            case 2:
                bodyEdit->setFocus();
                typeInto(sc.body, [&](QChar c){ bodyEdit->insertPlainText(QString(c)); }, 12);
                break;
            case 3:   // direct mail: untick the mesh relay, then a beat before Send
                if (meshCheck->isChecked()) meshCheck->click();
                ++st->stage; st->wait = 14;
                break;
            default:
                typer->stop();
                sendBtn->click();
                break;
            }
        });
        QTimer::singleShot(900, typer, [typer]{ typer->start(); });
    }
#endif
    dlg.exec();
#ifdef MESH25_DRILL
    if (scripted) {
        m_scriptBusy = false;
        if (m_folder == FSent && m_list->count() > 0) {
            m_list->setCurrentRow(0);    // show the mail just sent (pending -> delivered)
            m_lastScriptedId = m_sent.first().id;
        }
    }
#endif
}
