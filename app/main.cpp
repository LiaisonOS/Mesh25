//
// Mesh25 — main.cpp
// Author : Sylvain Deguire (VA2OPS)
// A native C++/Qt ham-radio mesh station. Self-contained: no Node, no bridge
// process. Reads the operator callsign from user.json. The KISS device comes
// from --kiss (set by the mode def), else MESH25_KISS, else Direwolf TCP:
//     Mesh25 --kiss /dev/et-kiss --baud 9600      (USB/BT KISS)
//     Mesh25 --kiss kiss://localhost:8001         (Direwolf TCP)
//
#include <algorithm>
#include <QListWidget>
#include <QDoubleValidator>
#include <QLineEdit>
#include <QLockFile>
#include <QApplication>
#include <QCommandLineParser>
#include "MainWindow.h"
#include <QSocketNotifier>
#include <QSettings>
#include <QStandardPaths>
#include <QFile>
#include <QDir>
#include <QDateTime>
#include <QMessageBox>
#include <QPushButton>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QVBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSaveFile>
#include <QSet>
#include <QRegularExpression>
#include "Instance.h"
#include <QFileInfo>
#include <QTimer>
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>

// SIGTERM (the supervisor stopping the mode) or SIGINT closes the window the
// normal way, so Mesh25 still signs off with a QRT. The handler only writes
// one byte; Qt does the rest on its own thread.
static int g_sigFd[2] = { -1, -1 };
static void onStopSignal(int)
{
    const char c = 1;
    (void)!::write(g_sigFd[0], &c, 1);
}

// ---- which NET is this copy on? ---------------------------------------------
// The data follows the net, and a net is its frequency. A radio with CAT tells
// it (the supervisor reads it and passes MESH25_NET). A radio without CAT (an
// HT) cannot: the operator is asked ONCE per radio, and can change it later in
// Station > Net frequency.
static QJsonObject readNets()
{
    QFile f(mesh25::netsFilePath());
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}
static void writeNets(const QJsonObject &o)
{
    QDir().mkpath(QFileInfo(mesh25::netsFilePath()).absolutePath());
    QSaveFile f(mesh25::netsFilePath());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    f.commit();
}

static QLockFile *g_netLock = nullptr;      // held as long as this copy runs

static void resolveNet(const QString &inst)
{
    const QString radio = mesh25::instanceLabel();
    QString net = mesh25::netName();                  // from the radio (CAT), via the supervisor
    QJsonObject nets = readNets();
    const QString lastNet = nets.value(inst).toString();     // where this radio was last time
    QJsonObject names = nets.value("_names").toObject();     // net -> the name the operator gave it
    auto shown = [&names](const QString &k) { return mesh25::netShown(k, names.value(k).toString()); };
    if (net.isEmpty()) {
        // A radio without CAT can be on ANY frequency today: its net is
        // confirmed at EVERY start, not asked once. The last answer is filled
        // in; with no answer the same net is kept and Mesh25 starts.
        const QString before = nets.value(inst).toString();
        net.clear();
        {
            QDialog dlg;
            dlg.setWindowTitle("Mesh25 — " + radio);
            QVBoxLayout *lay = new QVBoxLayout(&dlg);
            const QString text =
                "Mesh25 keeps the messages, the map and the station settings <b>per net</b>, "
                "and a net is its <b>frequency</b>: the same net worked from another radio "
                "finds everything again.<br><br>"
                "This radio (<b>" + radio.toHtmlEscaped() + "</b>) cannot tell its frequency.<br><br>"
                + (before.isEmpty()
                     ? QString("<b>Which frequency is it on?</b> (MHz, for example 145.050)")
                     : "Last time it was on <b>" + shown(before).toHtmlEscaped() + "</b>.<br>"
                       "<b>Is it still on that frequency?</b> If not, type the new one.");
            QLabel *msg = new QLabel(text, &dlg);
            msg->setWordWrap(true); msg->setMinimumWidth(460);
            lay->addWidget(msg);
            QLineEdit *freq = new QLineEdit(&dlg);
            freq->setPlaceholderText("145.050");
            freq->setText(mesh25::netMhzText(before));
            freq->selectAll();
            freq->setMinimumHeight(34);
            lay->addWidget(freq);
            // The nets this station already has: pick one to go on in it.
            QComboBox *pickNet = new QComboBox(&dlg);
            pickNet->setMinimumHeight(34);
            pickNet->addItem("Your nets — pick one, or type a frequency above", QString());
            for (const QString &d : QDir(mesh25::shareRoot()).entryList({ "mesh25-net-*" }, QDir::Dirs, QDir::Time)) {
                const QString k = d.mid(QString("mesh25-net-").size());
                if (QFile::exists(mesh25::shareRoot() + "/" + d + "/.origin")) pickNet->addItem(shown(k), k);
            }
            if (pickNet->count() > 1) lay->addWidget(pickNet); else pickNet->hide();
            QObject::connect(pickNet, &QComboBox::activated, &dlg, [pickNet, freq](int i) {
                const QString k = pickNet->itemData(i).toString();
                if (!k.isEmpty()) freq->setText(mesh25::netMhzText(k));
            });
            QLabel *left = new QLabel(&dlg);
            lay->addWidget(left);
            QDialogButtonBox *bb = new QDialogButtonBox(&dlg);
            QPushButton *ok = bb->addButton(before.isEmpty() ? "This is its net" : "Yes, this is its net",
                                            QDialogButtonBox::AcceptRole);
            if (before.isEmpty()) bb->addButton("Ask me later", QDialogButtonBox::RejectRole);
            lay->addWidget(bb);
            QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            auto khzOf = [freq]() {
                bool good = false;
                const double mhz = QString(freq->text()).replace(',', '.').trimmed().toDouble(&good);
                return (good && mhz >= 1.8 && mhz <= 1300.0) ? QString::number(qRound(mhz * 1000.0)) : QString();
            };
            auto check = [ok, khzOf]() { ok->setEnabled(!khzOf().isEmpty()); };
            QObject::connect(freq, &QLineEdit::textChanged, &dlg, check);
            check();
            // An unattended station must not stay off the air behind this question.
            int secs = before.isEmpty() ? 120 : 30;
            QTimer countdown;
            QObject::connect(&countdown, &QTimer::timeout, &dlg, [&]() {
                if (--secs <= 0) {
                    countdown.stop();
                    if (before.isEmpty()) dlg.reject(); else { freq->setText(mesh25::netMhzText(before)); dlg.accept(); }
                    return;
                }
                left->setText(before.isEmpty()
                    ? QString("(No answer: Mesh25 starts in %1 s with this radio's own data, and asks again next time.)").arg(secs)
                    : QString("(No answer: Mesh25 starts in %1 s on %2 MHz, as last time.)").arg(secs).arg(mesh25::netMhzText(before)));
            });
            QObject::connect(freq, &QLineEdit::textEdited, &dlg, [&]() { countdown.stop(); left->clear(); });
            countdown.start(1000);
            dlg.show(); dlg.raise(); dlg.activateWindow();      // in front, not behind the dashboard
            if (dlg.exec() == QDialog::Accepted) net = khzOf();
            else if (!before.isEmpty()) net = before;           // window closed: the same net as last time
            countdown.stop();
        }
    }
    if (net.isEmpty()) return;                        // not known: files by radio, as before

    // ---- a frequency never worked before: did the NET move here (QSY)? ------
    // A conversation is NEVER left behind without the operator saying so. The
    // net that was worked until now either MOVES here with everything it has
    // (QSY), or stays where it is and this frequency starts as another net.
    {
        auto netDir  = [](const QString &k) { return mesh25::shareRoot() + "/mesh25-net-" + k; };
        auto confOf  = [](const QString &k) {
            return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/liaisonos/Mesh25-net-" + k + ".conf"; };
        auto appDir  = [](const QString &k) { return mesh25::shareRoot() + "/Mesh25-net-" + k; };
        const bool known = QFile::exists(netDir(net) + "/.origin");
        QString prev;
        if (!known) {
            if (!lastNet.isEmpty() && lastNet != net && QFile::exists(netDir(lastNet) + "/.origin")) prev = lastNet;
            else {                                    // this radio has no net yet: the net worked last on this computer
                QDateTime newest;
                for (const QString &d : QDir(mesh25::shareRoot()).entryList({ "mesh25-net-*" }, QDir::Dirs)) {
                    const QString k = d.mid(QString("mesh25-net-").size());
                    if (k == net || !QFile::exists(netDir(k) + "/.origin")) continue;
                    const QDateTime t = QFileInfo(netDir(k) + "/history.json").lastModified();
                    if (prev.isEmpty() || (t.isValid() && t > newest)) { prev = k; newest = t; }
                }
            }
        }
        if (!prev.isEmpty()) {
            // Every net this station already has, the one worked last first.
            QStringList have;
            {
                QList<QPair<QDateTime, QString>> all;
                for (const QString &d : QDir(mesh25::shareRoot()).entryList({ "mesh25-net-*" }, QDir::Dirs)) {
                    const QString k = d.mid(QString("mesh25-net-").size());
                    if (k == net || !QFile::exists(netDir(k) + "/.origin")) continue;
                    all.append({ QFileInfo(netDir(k) + "/history.json").lastModified(), k });
                }
                std::sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
                have << prev;
                for (const auto &e : all) if (e.second != prev) have << e.second;
            }
            const QString fNew = mesh25::netMhzText(net);
            QDialog box;
            box.setWindowTitle("Mesh25 — " + radio);
            QVBoxLayout *lay = new QVBoxLayout(&box);
            QLabel *head = new QLabel("This radio is on <b>" + fNew + " MHz</b>, a frequency Mesh25 has not worked before.<br><br>"
                                      "<b>Which net is this?</b>", &box);
            head->setWordWrap(true); head->setMinimumWidth(480);
            lay->addWidget(head);
            QListWidget *list = new QListWidget(&box);
            for (const QString &k : have) {
                auto *it = new QListWidgetItem(shown(k) + "   —   it moved here (QSY): the conversation comes along", list);
                it->setData(Qt::UserRole, k);
            }
            auto *fresh = new QListWidgetItem("A NEW net   —   starts with empty rooms (SSID and settings kept)", list);
            fresh->setData(Qt::UserRole, QString());
            list->setCurrentRow(0);
            list->setMinimumHeight(qMin(260, 44 + 30 * list->count()));
            lay->addWidget(list);
            QLabel *why = new QLabel("A net that moves here brings its rooms, messages, map and name; nothing stays on its "
                                     "old frequency. The other nets are not touched.", &box);
            why->setWordWrap(true);
            lay->addWidget(why);
            QLabel *left = new QLabel(&box);
            lay->addWidget(left);
            QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok, &box);
            lay->addWidget(bb);
            QObject::connect(bb, &QDialogButtonBox::accepted, &box, &QDialog::accept);
            QObject::connect(list, &QListWidget::itemDoubleClicked, &box, &QDialog::accept);
            // Unattended: with no answer the net worked last is taken as MOVED -
            // a conversation is never left behind by a silence.
            int secs = 120;
            QTimer countdown;
            QObject::connect(&countdown, &QTimer::timeout, &box, [&]() {
                if (--secs <= 0) { countdown.stop(); list->setCurrentRow(0); box.accept(); return; }
                left->setText(QString("(No answer in %1 s: taken as a QSY of %2 - its conversation comes along.)").arg(secs).arg(shown(prev)));
            });
            QObject::connect(list, &QListWidget::currentRowChanged, &box, [&]() { countdown.stop(); left->clear(); });
            countdown.start(1000);
            box.show(); box.raise(); box.activateWindow();
            box.exec();                                   // closing the window = the first line (QSY of the last net)
            countdown.stop();
            const QString picked = list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : prev;
            bool qsy = !picked.isEmpty();
            const QString settingsFrom = prev;            // a new net takes the SSID and settings of the net worked last
            if (qsy) prev = picked;
            const QString fOld = names.value(prev).toString().trimmed().isEmpty()
                                   ? mesh25::netMhzText(prev)
                                   : names.value(prev).toString().trimmed() + ", " + mesh25::netMhzText(prev);
            if (qsy) {
                // Not while that net is open in another Mesh25 window here.
                QLockFile busy(netDir(prev) + "/.in-use.lock");
                busy.setStaleLockTime(0);
                if (!busy.tryLock(0)) {
                    QMessageBox::warning(nullptr, "Mesh25 — " + radio,
                        "The net on " + fOld + " MHz is open in another Mesh25 window on this computer, "
                        "so it cannot be moved now.\n\n" + fNew + " MHz starts as another net. "
                        "Nothing was changed on " + fOld + " MHz.");
                    qsy = false;
                } else {
                    busy.unlock();
                    QFile::remove(netDir(prev) + "/.in-use.lock");
                    QDir(netDir(net)).rmdir(".");                    // an empty folder left by an earlier start
                    QStringList failed;
                    if (!QDir().rename(netDir(prev), netDir(net))) failed << "the messages and map folder";
                    else {
                        if (QFile::exists(confOf(prev)) && !QFile::exists(confOf(net))
                            && !QFile::rename(confOf(prev), confOf(net))) failed << "the settings file";
                        if (QDir(appDir(prev)).exists() && !QDir(appDir(net)).exists()
                            && !QDir().rename(appDir(prev), appDir(net))) failed << "the ATAK identity folder";
                        QFile o(netDir(net) + "/.origin");
                        if (o.open(QIODevice::Append | QIODevice::Text))
                            o.write(QString("QSY: moved here from %1 kHz %2\n").arg(prev, QDateTime::currentDateTime().toString(Qt::ISODate)).toUtf8());
                        for (const QString &k : nets.keys())         // every radio that was on that net follows it
                            if (nets.value(k).toString() == prev) nets.insert(k, net);
                        if (names.contains(prev)) {                  // and so does its name
                            names.insert(net, names.value(prev)); names.remove(prev);
                            nets.insert("_names", names);
                        }
                    }
                    if (!failed.isEmpty())
                        QMessageBox::warning(nullptr, "Mesh25 — " + radio,
                            "The QSY could not be completed: " + failed.join(", ") + " could not be moved.\n\n"
                            "Nothing was removed. What did not move is still under " + fOld + " MHz.");
                }
            }
            if (!qsy && QFile::exists(confOf(settingsFrom)) && !QFile::exists(confOf(net)))
                QFile::copy(confOf(settingsFrom), confOf(net));      // a new net: SSID and settings are kept
        }
    }
    if (nets.value(inst).toString() != net) nets.insert(inst, net);
    writeNets(nets);

    qputenv("MESH25_NET", net.toUtf8());
    QDir().mkpath(mesh25::dataDir());
    // One copy per net at a time. Two radios of this computer on the SAME
    // frequency are two stations talking to each other (a bench): the second
    // one keeps its own files by radio, so the two are never mixed.
    g_netLock = new QLockFile(mesh25::dataDir() + "/.in-use.lock");
    g_netLock->setStaleLockTime(0);
    if (!g_netLock->tryLock(0)) {
        delete g_netLock; g_netLock = nullptr;
        qunsetenv("MESH25_NET");
        qputenv("MESH25_INSTANCE_LABEL",
                (radio + " — own data (net " + shown(net) + " is open on another radio)").toUtf8());
        return;
    }
    qputenv("MESH25_RADIO_LABEL", radio.toUtf8());            // the radio alone (the net name can change)
    qputenv("MESH25_INSTANCE_LABEL", (radio + " — net " + shown(net)).toUtf8());
}

// First start on a NET whose folder is new, from a radio that already had its
// OWN copy (how 3.0 kept the files): that copy's messages, map, counters and
// settings are this net's - they are brought here, the originals stay.
static void bringRadioCopyToNet(const QString &inst)
{
    if (mesh25::netName().isEmpty()) return;
    const QString dir   = mesh25::dataDir();
    const QString radio = mesh25::radioDataDir(inst);
    const QString now   = QDateTime::currentDateTime().toString(Qt::ISODate);
    auto note = [](const QString &path, const QString &text) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Text) && f.write(text.toUtf8()) >= 0;
    };
    const bool radioHasData = QFile::exists(radio + "/.origin") && !QFile::exists(radio + "/.moved-to-net");
    if (QFile::exists(dir + "/.origin")) {
        // The net already has its data. If this radio also has data of its own,
        // it is NOT merged in and NOT lost: said once, with where it is.
        if (radioHasData && QFile::exists(radio + "/history.json") && !QFile::exists(radio + "/.kept-aside")) {
            note(radio + "/.kept-aside", "net " + mesh25::netName() + " already had its data " + now + "\n");
            QMessageBox box(QMessageBox::Information, "Mesh25 — " + mesh25::instanceLabel(),
                "This net already has its messages, map and settings on this computer: they are used.\n\n"
                "The data this radio kept on its own before is not mixed in. Nothing is removed; it stays in:\n"
                + QString(radio).replace(QDir::homePath(), "~"), QMessageBox::Ok);
            QTimer::singleShot(60000, &box, &QMessageBox::accept);
            box.exec();
        }
        return;
    }
    if (!radioHasData) return;                        // nothing of this radio's: the usual first-start question

    int copied = 0;
    QStringList failed;
    for (const QString &f : QDir(radio).entryList(QDir::Files | QDir::Hidden)) {
        if (f.endsWith(".log") || f.endsWith(".lock") || f == ".origin" || f == ".kept-aside") continue;
        if (QFile::exists(dir + "/" + f)) continue;
        if (QFile::copy(radio + "/" + f, dir + "/" + f)) ++copied; else failed << f;
    }
    {   // ATAK / TAK identity of that copy
        const QString newApp = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        const QString oldApp = QFileInfo(newApp).absolutePath() + "/Mesh25-" + inst;
        if (QDir(oldApp).exists() && oldApp != newApp) {
            QDir().mkpath(newApp);
            for (const QString &f : QDir(oldApp).entryList(QDir::Files))
                if (!QFile::exists(newApp + "/" + f)) {
                    if (QFile::copy(oldApp + "/" + f, newApp + "/" + f)) ++copied; else failed << f;
                }
        }
    }
    if (!failed.isEmpty()) {
        QMessageBox::warning(nullptr, "Mesh25 — " + mesh25::instanceLabel(),
            "This radio's earlier Mesh25 data could NOT be brought to its net completely. These files failed:\n\n  "
            + failed.join("\n  ")
            + "\n\nNothing was lost: the files are untouched. Mesh25 starts now and tries again next time (is the disk full?).");
        return;
    }
    {   // station SSID, window places, map options, remote token...
        const QString cfgBase = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        const QString oldConf = cfgBase + "/liaisonos/Mesh25-" + inst + ".conf";
        if (QFile::exists(oldConf)) {
            QSettings old(oldConf, QSettings::IniFormat);
            QSettings neu;
            for (const QString &k : old.allKeys()) neu.setValue(k, old.value(k));
            neu.sync();
        }
    }
    note(radio + "/.moved-to-net", mesh25::netName() + " " + now + "\n");
    note(dir + "/.origin", QString("brought from this radio's own copy (%1, %2 file(s)) %3\n").arg(inst).arg(copied).arg(now));
}

// First start of a NAMED copy (one copy per radio, one net each).
// This PC may hold Mesh25 messages, map and settings from before copies had
// names - they belong to ONE net, and only the operator knows which. Ask;
// never presume. The answer is remembered (".origin" in the copy's folder),
// and once a copy has taken the old data over, no other copy is asked.
static void firstStartOfNamedCopy(const QString &inst)
{
    const QString dir = mesh25::dataDir();
    QDir().mkpath(dir);
    const QString origin = dir + "/.origin";
    if (QFile::exists(origin)) return;

    const QString legacy     = mesh25::legacyDataDir();
    const QString legacyChat = mesh25::legacyChatDir();
    const QString claimed    = legacy + "/.adopted-by";
    // The station settings from before (SSID, beacon settings, remote token...).
    // 3.0 writes them in "liaisonos/"; 2.5.2 wrote "LiaisonOS/" - and the Live
    // USB restore still puts them there at every boot; before that it was
    // "Unknown Organization/". The first one found is the old settings file.
    const QString cfgBase = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    QString oldConf;
    for (const QString &c : { cfgBase + "/liaisonos/Mesh25.conf", cfgBase + "/LiaisonOS/Mesh25.conf",
                              cfgBase + "/Unknown Organization/Mesh25.conf" })
        if (QFile::exists(c)) { oldConf = c; break; }
    const QString now = QDateTime::currentDateTime().toString(Qt::ISODate);
    auto note = [](const QString &path, const QString &text) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Text) && f.write(text.toUtf8()) >= 0;
    };

    QStringList oldFiles;
    for (const QString &f : QDir(legacy).entryList(QDir::Files))
        if (!f.endsWith(".log")) oldFiles << f;
    const bool haveOld = QFile::exists(legacyChat + "/history.json") || !oldConf.isEmpty() || !oldFiles.isEmpty();
    if (!haveOld || QFile::exists(claimed)) {
        note(origin, "new net, started empty " + now + "\n");
        return;
    }

    QMessageBox box;
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle("Mesh25 — " + mesh25::instanceLabel());
    box.setText("This computer already has Mesh25 messages, map and station settings "
                "from before, when it ran a single net.");
    const QString question =
        "This copy of Mesh25 runs on:  " + mesh25::instanceLabel() + "\n\n"
        "Do the existing messages, map and settings belong to THIS net?\n\n"
        "Yes: they are brought here.\n"
        "No: this net starts empty, and the question comes back the first time "
        "Mesh25 starts on another radio.\n"
        "Ask me later: nothing is decided; Mesh25 starts now and asks again next time.";
    box.setInformativeText(question);
    QPushButton *yes   = box.addButton("Yes, they are this net's", QMessageBox::YesRole);
    QPushButton *no    = box.addButton("No, start this net empty", QMessageBox::NoRole);
    // Closing the window (Esc, X) is NOT an answer: it used to count as a
    // permanent "No". It now means "Ask me later".
    QPushButton *later = box.addButton("Ask me later", QMessageBox::RejectRole);
    box.setEscapeButton(later);
    box.setDefaultButton(later);
    // An unattended station must not stay off the air behind this question:
    // with no answer in 2 minutes, Mesh25 starts and asks again next time.
    int left = 120;
    QTimer countdown;
    QObject::connect(&countdown, &QTimer::timeout, &box, [&]() {
        if (--left <= 0) { countdown.stop(); later->click(); return; }
        box.setInformativeText(question + QString("\n\n(No answer: Mesh25 starts in %1 s and asks again next time.)").arg(left));
    });
    countdown.start(1000);
    box.exec();
    countdown.stop();

    if (box.clickedButton() == no) {
        note(origin, "started empty (operator's choice) " + now + "\n");
        return;
    }
    if (box.clickedButton() != yes) return;      // later / closed / no answer: ask again next time

    // Two copies may be asked at the same moment (two radios started together):
    // only ONE can take the old data. The marker is created exclusively, after
    // the answer - whoever creates it has it.
    {
        QFile claim(claimed);
        if (!claim.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Text)) {
            QString who;
            QFile seen(claimed);
            if (seen.open(QIODevice::ReadOnly)) who = QString::fromUtf8(seen.readAll()).trimmed();
            QMessageBox::warning(nullptr, "Mesh25 — " + mesh25::instanceLabel(),
                "The existing Mesh25 data was just taken over by another copy of Mesh25"
                + (who.isEmpty() ? QString(".") : " (" + who + ").")
                + "\n\nThis net starts empty.");
            note(origin, "started empty: the old data went to another copy " + now + "\n");
            return;
        }
        claim.write((inst + " " + now + " (taking over)\n").toUtf8());
    }

    int copied = 0;
    QStringList failed;
    // A file this copy made meanwhile (it was started once with "Ask me later")
    // is put aside, never overwritten or lost: the old data takes its place.
    auto bring = [&copied, &failed, &now](const QString &src, const QString &dst) {
        if (!QFile::exists(src)) return;
        if (QFile::exists(dst)) {
            const QString aside = dst + ".before-takeover-" + QString(now).replace(':', '-');
            if (!QFile::rename(dst, aside)) { failed << QFileInfo(dst).fileName() + " (could not be put aside)"; return; }
        }
        if (QFile::copy(src, dst)) ++copied;
        else failed << QFileInfo(src).fileName();
    };
    bring(legacyChat + "/history.json", dir + "/history.json");
    for (const QString &f : oldFiles) bring(legacy + "/" + f, dir + "/" + f);

    // The ATAK / TAK identity (certificate authority and server keys) lives in
    // the application's own data folder, which has the copy's name in it:
    // without these files every enrolled phone and WinTAK would have to be
    // given new certificates.
    {
        const QString newApp = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        const QString oldApp = QFileInfo(newApp).absolutePath() + "/Mesh25";
        if (QDir(oldApp).exists() && oldApp != newApp) {
            QDir().mkpath(newApp);
            for (const char *n : { "mesh25-ca.crt", "mesh25-ca.key", "tak-server.crt", "tak-server.key",
                                   "mesh25-truststore.p12", "mesh25-client.p12" })
                if (QFile::exists(oldApp + "/" + n) && !QFile::exists(newApp + "/" + n)) {
                    if (QFile::copy(oldApp + "/" + n, newApp + "/" + n)) ++copied;
                    else failed << QString(n);
                }
        }
    }

    if (!failed.isEmpty()) {
        // NOT recorded as done: the question comes back, and the old files are
        // all still where they were.
        QFile::remove(claimed);
        QMessageBox::warning(nullptr, "Mesh25 — " + mesh25::instanceLabel(),
            "The existing data could NOT be brought here completely. These files failed:\n\n  "
            + failed.join("\n  ")
            + "\n\nNothing was lost: the old files are untouched. Mesh25 starts now and will "
              "ask again next time (is the disk full?).");
        return;
    }

    if (!oldConf.isEmpty()) {                     // station SSID, window places, map options...
        QSettings old(oldConf, QSettings::IniFormat);
        QSettings neu;
        // "They are this net's": the old values are the ones wanted, also over
        // defaults this copy wrote if it was started once before the answer.
        for (const QString &k : old.allKeys()) neu.setValue(k, old.value(k));
        neu.sync();
    }
    note(claimed, inst + " " + now + "\n");
    note(origin, QString("took over the existing Mesh25 data (%1 file(s)) %2\n").arg(copied).arg(now));
}

// Mail from before mailboxes went by callsign. The old mailbox is one file with
// no owner written in it, and an operator may have used more than one callsign:
// we cannot know whose mail it is. Ask; never presume. The old file is left
// exactly as it is - its mail is copied into the chosen callsign's mailbox and
// the answer is remembered beside it.
static void legacyMailQuestion()
{
    const QString dir    = mesh25::legacyChatDir();
    const QString oldBox = dir + "/mail.json";
    const QString marker = dir + "/mail.json.assigned-to";
    if (!QFile::exists(oldBox) || QFile::exists(marker)) return;

    QFile in(oldBox);
    if (!in.open(QIODevice::ReadOnly)) return;
    QJsonParseError perr;
    const QJsonDocument oldDoc = QJsonDocument::fromJson(in.readAll(), &perr);
    in.close();
    if (perr.error != QJsonParseError::NoError || !oldDoc.isObject()) {
        // A damaged file is NOT an empty mailbox: nothing is recorded, so the
        // mail is offered again once the file is repaired - and it is said.
        static bool told = false;
        if (!told) {
            told = true;
            QMessageBox::warning(nullptr, "Mesh25",
                "The old Mesh25 mailbox cannot be read:\n" + oldBox + "\n(" + perr.errorString()
                + ")\n\nIts mail is not shown. Nothing was changed; Mesh25 will look again next time.");
        }
        return;
    }
    const QJsonObject old = oldDoc.object();
    const int nIn = old.value("inbox").toArray().size(), nOut = old.value("sent").toArray().size();
    auto remember = [&marker](const QString &text) {
        QFile f(marker);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) f.write(text.toUtf8());
    };
    if (nIn + nOut == 0) { remember("(empty mailbox - nothing to assign)\n"); return; }

    // The callsigns this operator has: the active one first, then the others.
    QStringList calls;
    {
        QFile uj(QDir::homePath() + "/.config/liaisonos/user.json");
        if (uj.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(uj.readAll()).object();
            auto add = [&calls](QString c) {
                c = c.section('-', 0, 0).trimmed().toUpper();
                if (!c.isEmpty() && c != "N0CALL" && !calls.contains(c)) calls << c;
            };
            add(o.value("callsign").toString());
            for (const QJsonValue &v : o.value("callsigns").toArray()) add(v.toString());
        }
    }

    QDialog dlg;
    dlg.setWindowTitle("Mesh25 — whose mail is this?");
    QVBoxLayout *lay = new QVBoxLayout(&dlg);
    QLabel *msg = new QLabel(QString(
        "This computer has Mesh25 mail from before: <b>%1 received, %2 sent</b>.<br><br>"
        "Mail now belongs to a <b>callsign</b>: the same operator has one mailbox on "
        "every net. The old mailbox does not say which callsign it was used with.<br><br>"
        "<b>Which callsign was this mail for?</b>").arg(nIn).arg(nOut), &dlg);
    msg->setWordWrap(true);
    msg->setMinimumWidth(460);
    lay->addWidget(msg);
    QComboBox *pick = new QComboBox(&dlg);
    pick->setEditable(true);
    pick->addItems(calls);
    pick->setMinimumHeight(34);
    lay->addWidget(pick);
    QLabel *note = new QLabel("The old mail is not removed. You can also answer later: "
                              "Mesh25 will ask again the next time it starts.", &dlg);
    note->setWordWrap(true);
    lay->addWidget(note);
    QDialogButtonBox *bb = new QDialogButtonBox(&dlg);
    QPushButton *ok    = bb->addButton("It was for this callsign", QDialogButtonBox::AcceptRole);
    QPushButton *later = bb->addButton("Ask me later", QDialogButtonBox::RejectRole);
    Q_UNUSED(later);
    lay->addWidget(bb);
    QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    static const QRegularExpression valid("^[A-Z0-9]{3,10}$");
    auto check = [pick, ok]() {
        ok->setEnabled(valid.match(pick->currentText().section('-', 0, 0).trimmed().toUpper()).hasMatch());
    };
    QObject::connect(pick, &QComboBox::currentTextChanged, &dlg, check);
    check();
    if (dlg.exec() != QDialog::Accepted) return;                 // later: ask again next start

    const QString call = pick->currentText().section('-', 0, 0).trimmed().toUpper();
    if (!valid.match(call).hasMatch()) return;

    // Two copies may have asked at the same moment: only ONE assigns the old
    // mail. The marker is created exclusively, AFTER the answer.
    {
        QFile claim(marker);
        if (!claim.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Text)) return;   // the other copy did it
        claim.write(QString("%1  (being copied, %2)\n").arg(call, QDateTime::currentDateTime().toString(Qt::ISODate)).toUtf8());
    }
    auto giveUp = [&marker]() { QFile::remove(marker); };   // not done: ask again next time

    // Copy the old mail into that callsign's mailbox (which may already hold
    // mail): a mail already there is not added twice.
    const QString box = dir + "/mail-" + call + ".json";
    // The mailbox is written under the SAME lock as the mail window uses.
    QLockFile boxLock(box + ".lock");
    boxLock.setStaleLockTime(15000);
    if (!boxLock.tryLock(5000)) {
        giveUp();
        QMessageBox::warning(nullptr, "Mesh25", "The mailbox of " + call + " is in use by another Mesh25 window.\n\n"
                             "Nothing was changed. Mesh25 will ask again next time.");
        return;
    }
    QJsonObject now;
    {
        QFile f(box);
        if (f.open(QIODevice::ReadOnly)) now = QJsonDocument::fromJson(f.readAll()).object();
    }
    int added = 0;
    for (const char *folder : { "inbox", "sent" }) {
        QJsonArray have = now.value(folder).toArray();
        QSet<QByteArray> seen;
        for (const QJsonValue &v : have) seen.insert(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
        for (const QJsonValue &v : old.value(folder).toArray()) {
            const QByteArray k = QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact);
            if (seen.contains(k)) continue;
            seen.insert(k); have.append(v); ++added;
        }
        now.insert(folder, have);
    }
    QSaveFile out(box);
    if (!out.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(nullptr, "Mesh25", "The mailbox of " + call + " could not be written:\n"
                             + out.errorString() + "\n\nNothing was changed. Mesh25 will ask again next time.");
        giveUp();
        return;
    }
    out.write(QJsonDocument(now).toJson(QJsonDocument::Compact));
    if (!out.commit()) {
        QMessageBox::warning(nullptr, "Mesh25", "The mailbox of " + call + " could not be saved.\n\n"
                             "Nothing was changed. Mesh25 will ask again next time.");
        giveUp();
        return;
    }
    remember(QString("%1  (%2 mail(s) copied, %3)\n").arg(call).arg(added)
                 .arg(QDateTime::currentDateTime().toString(Qt::ISODate)));
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName("liaisonos");
    app.setApplicationName("Mesh25");
    app.setApplicationVersion("1.2");

    // Bench facility: several instances on ONE PC without sharing settings,
    // token or history (the cluster bench runs four — test/bench-cluster.sh).
    // Field stations never set this; without it nothing changes.
    // (the CLEANED name, the same one the data folder uses: with the raw name
    // two radios differing only by a symbol shared one history but not settings)
    const QString inst = mesh25::instanceName();
    if (!inst.isEmpty()) {
        resolveNet(inst);                    // may ask the operator (a radio without CAT, once)
        // Settings follow the files: by net when it is known, else by radio.
        app.setApplicationName(mesh25::netName().isEmpty() ? "Mesh25-" + inst
                                                           : "Mesh25-net-" + mesh25::netName());
    }

    // One-time migration of saved settings (station SSID, window positions,
    // map options) into the lowercase "liaisonos" config folder — matching
    // /opt/liaisonos, ~/.config/liaisonos and user.json. Earlier builds wrote
    // to "LiaisonOS/<app>.conf" (capital) and, before that, to
    // "Unknown Organization/Mesh25.conf". Copy once so no station loses its
    // SSID; the old files are left in place and simply never read again.
    {
        QSettings neu;
        if (inst.isEmpty() && neu.allKeys().isEmpty()) {     // a named copy never takes old settings unasked
            const QString base =
                QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
            const QStringList oldPaths = {
                base + "/LiaisonOS/" + app.applicationName() + ".conf",
                base + "/Unknown Organization/Mesh25.conf",
            };
            for (const QString &oldPath : oldPaths) {
                if (QFile::exists(oldPath)) {
                    QSettings old(oldPath, QSettings::IniFormat);
                    for (const QString &k : old.allKeys()) neu.setValue(k, old.value(k));
                    neu.sync();
                    break;
                }
            }
        }
    }

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"kiss", "KISS device: kiss://host:port or a serial path.", "device"});
    parser.addOption({"baud", "Serial baud rate (default 9600).", "baud", "9600"});
    parser.addOption({"max-frame", "Largest frame (bytes) this station's radio/TNC sends well, "
                                   "80-250 (default 250). Lower it for built-in/Bluetooth "
                                   "KISS TNCs that fail on long frames. Overrides MESH25_MAX_FRAME.",
                      "bytes"});
    parser.addOption({"ssid", "AX.25 SSID for THIS station, 0-15 (base 24/7 vs "
                              "mobile). Overrides MESH25_SSID.", "ssid"});
    parser.process(app);

    // One operator, several stations: the SSID identifies the station, the
    // callsign identifies the operator (and holds the one signing key).
    if (parser.isSet("ssid")) qputenv("MESH25_SSID", parser.value("ssid").toUtf8());
    if (parser.isSet("max-frame")) qputenv("MESH25_MAX_FRAME", parser.value("max-frame").toUtf8());

    if (!mesh25::instanceName().isEmpty()) {
        bringRadioCopyToNet(mesh25::instanceName());
        firstStartOfNamedCopy(mesh25::instanceName());
    }

    const QString kiss = parser.value("kiss");       // empty -> env/default in MainWindow
    const int     baud = parser.value("baud").toInt();

    MainWindow w(kiss, baud);
    w.show();

    // "Whose mail is this?" is asked with the station already ON THE AIR: it
    // used to be asked before the window, the radio link and the engine
    // existed, so an unattended station sent no beacon and relayed nothing
    // until someone answered.
    QTimer::singleShot(1500, &w, []() { legacyMailQuestion(); });

    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, g_sigFd) == 0) {
        auto *sn = new QSocketNotifier(g_sigFd[1], QSocketNotifier::Read, &app);
        QObject::connect(sn, &QSocketNotifier::activated, &w, [&w]() {
            char c;
            (void)!::read(g_sigFd[1], &c, 1);
            w.close();
        });
        struct sigaction sa {};
        sa.sa_handler = onStopSignal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        sigaction(SIGTERM, &sa, nullptr);
        sigaction(SIGINT, &sa, nullptr);
    }
    return app.exec();
}
